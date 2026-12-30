import AppKit
import Foundation

struct DiagnosticItem {
    let path: String
    let source: URL?
    let generated: String?
}

enum Diagnostics {
    static let recentDays = 30.0
    static let maxRecords = 50
    static let maxCrashReports = 20
    static let maxLogBytes = 256 * 1024
    static let guestKeys = ["S32GuestApp", "S32GuestImage", "S32GuestImages", "S32Treatment"]

    static var home: URL {
        URL(fileURLWithPath: ProcessInfo.processInfo.environment["HOME"] ?? NSHomeDirectory())
    }

    static var logs: URL { home.appendingPathComponent("Library/Logs/32Silicon") }
    static var crashReports: URL { home.appendingPathComponent("Library/Logs/DiagnosticReports") }
    static var unityLogs: URL { home.appendingPathComponent("Library/Logs/Unity") }

    static func collect() -> [DiagnosticItem] {
        var items = [DiagnosticItem(path: "About.txt", source: nil, generated: about())]
        let records = recent(in: logs, limit: maxRecords) { $0.hasSuffix(".record.json") }
        items += records.map { DiagnosticItem(path: "Launch Records/\($0.lastPathComponent)", source: $0, generated: nil) }
        let logFiles = recent(in: logs, limit: maxRecords) { $0.hasSuffix(".log") }
        items += logFiles.map { DiagnosticItem(path: "Logs/\($0.lastPathComponent)", source: $0, generated: nil) }
        let bundles = records.compactMap { recordText($0, "bundle") }
        // every Unity player writes all but its first lines here, so it must be a recorded one that wrote last
        items += recent(in: unityLogs, limit: 1) { $0 == "Player.log" }
            .filter { log in records.contains { isUnity(recordText($0, "bundle")) && ran($0, when: log) } }
            .map { DiagnosticItem(path: "Logs/Unity Player.log", source: $0, generated: nil) }
        let identifiers = Set(records.compactMap { recordText($0, "identifier") })
        let reports = recent(in: crashReports, limit: .max) { $0.hasSuffix(".ips") || $0.hasSuffix(".crash") }
            .filter { isOurs($0, bundles: bundles, identifiers: identifiers) }
            .prefix(maxCrashReports)
        items += reports.map { DiagnosticItem(path: "Crash Reports/\($0.lastPathComponent)", source: $0, generated: nil) }
        return items
    }

    static func write(_ items: [DiagnosticItem], to output: URL) throws {
        let fileManager = FileManager.default
        let work = try DiskImage.scratch("diagnostics")
        defer { try? fileManager.removeItem(at: work) }
        let folder = work.appendingPathComponent(output.deletingPathExtension().lastPathComponent)
        for item in items {
            let target = folder.appendingPathComponent(item.path)
            try fileManager.createDirectory(at: target.deletingLastPathComponent(), withIntermediateDirectories: true)
            let text: String
            if let generated = item.generated {
                text = generated
            } else if let source = item.source, let contents = contents(of: source) {
                // a program may print bytes that aren't UTF-8; the home folder is hidden all the same
                text = String(decoding: contents, as: UTF8.self)
            } else {
                continue
            }
            try Data(hidingHome(in: text).utf8).write(to: target)
        }
        if fileManager.fileExists(atPath: output.path) { try fileManager.removeItem(at: output) }
        let result = Shell.run("/usr/bin/ditto", ["-c", "-k", "--keepParent", folder.path, output.path])
        guard result.succeeded else {
            throw ToolError("The diagnostics couldn't be saved: \(result.output.trimmingCharacters(in: .whitespacesAndNewlines))")
        }
    }

    static func hidingHome(in text: String) -> String {
        let homes = [home.path, NSHomeDirectory(), FileManager.default.homeDirectoryForCurrentUser.path].flatMap { path -> [String] in
            guard let resolved = realpath(path, nil) else { return [path] }
            defer { free(resolved) }
            return [path, String(cString: resolved)]
        }
        var result = text
        // in any case: some programs print the paths they open in lower case
        for path in Set(homes.filter { $0.count > 1 }).sorted(by: { $0.count > $1.count }) {
            result = result.replacingOccurrences(of: path, with: "~", options: .caseInsensitive)
            result = result.replacingOccurrences(of: path.replacingOccurrences(of: "/", with: "\\/"), with: "~", options: .caseInsensitive)
        }
        return result
    }

    static func about() -> String {
        let info = Bundle.main.infoDictionary ?? [:]
        let version = info["CFBundleShortVersionString"] as? String ?? "?"
        let build = info["CFBundleVersion"] as? String ?? "?"
        #if arch(arm64)
        let architecture = "arm64"
        #else
        let architecture = "x86_64"
        #endif
        return """
        32Silicon \(version) (\(build))
        macOS \(ProcessInfo.processInfo.operatingSystemVersionString)
        Mac: \(sysctl("hw.model") ?? "?"), \(architecture)
        Saved: \(ISO8601DateFormatter().string(from: Date()))

        """
    }

    private static func isUnity(_ bundle: String?) -> Bool {
        guard let bundle else { return false }
        return ["Contents/Data/Managed", "Contents/Resources/Data/Managed"].contains {
            FileManager.default.fileExists(atPath: (bundle as NSString).appendingPathComponent($0))
        }
    }

    /// Whether the recorded program was running when the file was last written. It writes its record again every five seconds.
    private static func ran(_ record: URL, when file: URL) -> Bool {
        guard let duration = recordValue(record, "duration") as? Double,
              let end = modified(record), let written = modified(file) else { return false }
        return written >= end.addingTimeInterval(-duration - 5) && written <= end.addingTimeInterval(10)
    }

    private static func modified(_ file: URL) -> Date? {
        (try? FileManager.default.attributesOfItem(atPath: file.path))?[.modificationDate] as? Date
    }

    private static func sysctl(_ name: String) -> String? {
        var size = 0
        guard sysctlbyname(name, nil, &size, nil, 0) == 0, size > 0 else { return nil }
        var buffer = [CChar](repeating: 0, count: size)
        guard sysctlbyname(name, &buffer, &size, nil, 0) == 0 else { return nil }
        return String(cString: buffer)
    }

    private static func recent(in folder: URL, limit: Int, matching: (String) -> Bool) -> [URL] {
        let keys: [URLResourceKey] = [.contentModificationDateKey, .isRegularFileKey]
        guard let urls = try? FileManager.default.contentsOfDirectory(at: folder, includingPropertiesForKeys: keys) else {
            return []
        }
        let cutoff = Date().addingTimeInterval(-recentDays * 86400)
        let dated = urls.compactMap { url -> (URL, Date)? in
            guard matching(url.lastPathComponent),
                  let values = try? url.resourceValues(forKeys: Set(keys)), values.isRegularFile == true,
                  let date = values.contentModificationDate, date >= cutoff else { return nil }
            return (url, date)
        }
        return dated.sorted { $0.1 > $1.1 }.prefix(limit).map { $0.0 }
    }

    /// A file's contents; of a log, which grows with every run, only whole lines from its end.
    private static func contents(of source: URL) -> Data? {
        guard source.pathExtension == "log" else { return try? Data(contentsOf: source) }
        guard let data = try? Data(contentsOf: source, options: .mappedIfSafe) else { return nil }
        guard data.count > maxLogBytes else { return data }
        let end = data.suffix(maxLogBytes)
        guard let newline = end.firstIndex(of: UInt8(ascii: "\n")) else { return Data() }
        return Data(end[end.index(after: newline)...])
    }

    private static func recordValue(_ record: URL, _ key: String) -> Any? {
        guard let data = try? Data(contentsOf: record) else { return nil }
        // records of 0.3 and older may hold bytes that aren't UTF-8
        let text = Data(String(decoding: data, as: UTF8.self).utf8)
        return (try? JSONSerialization.jsonObject(with: text) as? [String: Any])?[key]
    }

    private static func recordText(_ record: URL, _ key: String) -> String? {
        guard let text = recordValue(record, key) as? String, !text.isEmpty else { return nil }
        return text
    }

    static func isOurs(_ report: URL, bundles: [String], identifiers: Set<String>) -> Bool {
        guard let data = try? Data(contentsOf: report) else { return false }
        var identifier = "", names: [String] = [], path = ""
        if report.pathExtension == "ips" {
            let newline = data.firstIndex(of: UInt8(ascii: "\n")) ?? data.endIndex
            if let header = try? JSONSerialization.jsonObject(with: data[data.startIndex..<newline]) as? [String: Any] {
                identifier = header["bundleID"] as? String ?? ""
                names = ["app_name", "name", "procName"].compactMap { header[$0] as? String }
            }
            if newline < data.endIndex,
               let body = try? JSONSerialization.jsonObject(with: data[data.index(after: newline)...]) as? [String: Any] {
                path = body["procPath"] as? String ?? ""
                if let name = body["procName"] as? String { names.append(name) }
            }
        } else if let text = String(data: data.prefix(16384), encoding: .utf8) ?? String(data: data.prefix(16384), encoding: .isoLatin1) {
            for line in text.split(separator: "\n").prefix(60) {
                let parts = line.split(separator: ":", maxSplits: 1).map { $0.trimmingCharacters(in: .whitespaces) }
                guard parts.count == 2 else { continue }
                switch parts[0] {
                case "Identifier": identifier = parts[1]
                case "Path": path = parts[1]
                case "Process": names.append(String(parts[1].split(separator: " ").first ?? ""))
                default: break
                }
            }
        }
        if identifier.hasPrefix("32silicon.") || identifier == "local.32silicon.app" { return true }
        // macOS writes "/Users/USER/…/Steam/*/…" for the path of some programs, so a program's identifier counts too
        if identifiers.contains(identifier) { return true }
        if names.contains(where: { $0.lowercased() == "32silicon" }) { return true }
        guard !path.isEmpty else { return false }
        if path.contains("/32Silicon.app/") { return true }
        if bundles.contains(where: { path.hasPrefix($0 + "/") }) { return true }
        guard let range = path.range(of: "/Contents/MacOS/", options: .backwards),
              let info = BundleInfo(URL(fileURLWithPath: String(path[..<range.lowerBound]))) else { return false }
        return guestKeys.contains { info.plist[$0] != nil }
    }

    static func listing(_ items: [DiagnosticItem]) -> String {
        items.map { item in
            guard let source = item.source else { return item.path + "  (made now)" }
            return item.path + "  (from " + hidingHome(in: source.deletingLastPathComponent().path) + ")"
        }.joined(separator: "\n")
    }

    static func saveInteractively() {
        let items = collect()
        let alert = NSAlert()
        alert.messageText = "Save diagnostics?"
        alert.informativeText = "32Silicon puts these files in a .zip for you to attach to a bug report. Nothing is sent anywhere, and your home folder's path is replaced with ~."
        let scroll = NSScrollView(frame: NSRect(x: 0, y: 0, width: 460, height: 180))
        scroll.hasVerticalScroller = true
        scroll.borderType = .bezelBorder
        let text = NSTextView(frame: scroll.bounds)
        text.isEditable = false
        text.font = NSFont.monospacedSystemFont(ofSize: NSFont.smallSystemFontSize, weight: .regular)
        text.string = listing(items)
        text.autoresizingMask = [.width]
        scroll.documentView = text
        alert.accessoryView = scroll
        alert.addButton(withTitle: "Save…")
        alert.addButton(withTitle: "Cancel")
        guard alert.runModal() == .alertFirstButtonReturn else { return }
        let panel = NSSavePanel()
        panel.nameFieldStringValue = "32Silicon Diagnostics.zip"
        panel.allowedFileTypes = ["zip"]
        panel.message = "Choose where to save the diagnostics."
        guard panel.runModal() == .OK, var output = panel.url else { return }
        if output.pathExtension.lowercased() != "zip" { output.appendPathExtension("zip") }
        do {
            try write(items, to: output)
            NSWorkspace.shared.activateFileViewerSelecting([output])
        } catch {
            let failure = NSAlert()
            failure.messageText = "The diagnostics couldn't be saved."
            failure.informativeText = error.localizedDescription
            failure.runModal()
        }
    }
}
