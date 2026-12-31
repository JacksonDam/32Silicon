import Foundation

struct ImportReport {
    struct Missing: Decodable, Identifiable, Hashable {
        let name: String
        let symbol: String
        let kind: String
        let weak: Bool
        let library: String
        let image: String

        var id: String { symbol }
        var libraryName: String { (library as NSString).lastPathComponent }
    }

    struct Result: Decodable {
        struct Counts: Decodable {
            let bridged: Int
        }

        let program: String
        let ok: Bool
        let error: String
        let counts: Counts
        let missing: [Missing]
        let libraries_not_found: [Library]?
    }

    struct Library: Decodable {
        let name: String
        let weak: Bool
    }

    var programs: [String] = []
    var bridged = 0
    var missing: [Missing] = []
    var failure: String?
    var absent: [String] = []
    var powerPC: [String] = []

    var strong: [Missing] { missing.filter { !$0.weak } }
    var weak: [Missing] { missing.filter { $0.weak } }

    mutating func merge(_ result: Result) {
        programs.append(result.program)
        guard result.ok else {
            failure = failure ?? (result.error == "script" ? "It's started by a script." : result.error)
            return
        }
        bridged += result.counts.bridged
        for item in result.missing {
            if let index = missing.firstIndex(where: { $0.symbol == item.symbol }) {
                if missing[index].weak && !item.weak { missing[index] = item }
            } else {
                missing.append(item)
            }
        }
        for library in result.libraries_not_found ?? [] where !library.weak && !absent.contains(library.name) { absent.append(library.name) }
        missing.sort { ($0.weak ? 1 : 0, $0.name) < ($1.weak ? 1 : 0, $1.name) }
    }

    static func count(_ number: Int, _ noun: String) -> String {
        "\(number) \(noun)\(number == 1 ? "" : "s")"
    }

    var checked: Bool { failure == nil || bridged > 0 || !missing.isEmpty }

    var headline: String {
        if !checked { return "Couldn't check its imports: \(failure ?? "")" }
        if !strong.isEmpty { return Self.count(strong.count, "missing function") }
        if !weak.isEmpty { return "No missing required functions" }
        return "No missing functions"
    }

    /// What the check found besides functions.
    var remarks: [String] {
        var text: [String] = []
        if !absent.isEmpty { text.append("Needs \(absent.count == 1 ? "a library that isn't" : "libraries that aren't") there: " + absent.joined(separator: ", ")) }
        if !powerPC.isEmpty {
            text.append("PowerPC only, so the app can't use \(powerPC.count == 1 ? "it" : "them"): " + powerPC.joined(separator: ", "))
        }
        return text
    }

    var lines: [String] {
        var text = [headline]
        if checked { text.append("\(Self.count(bridged, "imported function")) provided by 32Silicon") }
        if !strong.isEmpty {
            text.append("missing (the app may stop or misbehave if it calls one):")
            text += strong.map { "  \($0.name)\($0.kind == "class" ? " (class)" : "")  \($0.libraryName)" }
        }
        if !weak.isEmpty {
            text.append("\(Self.count(weak.count, "optional function")) not available (weak imports; apps check for these):")
            text += weak.map { "  \($0.name)\($0.kind == "class" ? " (class)" : "")  \($0.libraryName)" }
        }
        return text + remarks
    }
}

enum ImportChecker {
    static func report(for bundle: URL, treatment: Treatment) -> ImportReport {
        var report = ImportReport()
        do {
            switch treatment {
            case .plain, .steamStub, .valveDRM:
                report.merge(try run([bundle.path]))
            case .intel64:
                guard let executable = BundleInfo(bundle)?.executableURL else { throw ToolError("Its program is missing.") }
                report.merge(try run([executable.path], with: .x86_64))
            case .macProtect(let payload, _):
                let folder = FileManager.default.temporaryDirectory
                    .appendingPathComponent("32Silicon-check-\(UUID().uuidString)")
                try FileManager.default.createDirectory(at: folder, withIntermediateDirectories: true)
                defer { try? FileManager.default.removeItem(at: folder) }
                let image = folder.appendingPathComponent(payload.deletingPathExtension().lastPathComponent)
                try Shell.thinI386(MachOFile.unswizzleMacProtect(try Data(contentsOf: payload)), to: image)
                var arguments = [image.path]
                if let executable = BundleInfo(bundle)?.executableURL {
                    arguments.insert("--as=\(executable.path)", at: 0)
                }
                report.merge(try run(arguments))
            case .script, .intel64Script:
                guard let executable = BundleInfo(bundle)?.executableURL else { throw ToolError("Its program is missing.") }
                for program in Guest.programs(in: bundle, besides: executable)
                where treatment.engine.runs(program.info) {
                    report.merge(try run([bundle.appendingPathComponent("Contents/MacOS/\(program.name)").path], with: treatment.engine))
                }
            case .noStarter: break
            }
        } catch {
            report.failure = error.localizedDescription
        }
        report.powerPC = Guest.powerPCParts(of: bundle)
        return report
    }

    static func report(forProgram program: URL, with engine: Engine) -> ImportReport {
        var report = ImportReport()
        do {
            report.merge(try run([program.path], with: engine))
        } catch {
            report.failure = error.localizedDescription
        }
        return report
    }

    static func run(_ arguments: [String], with engine: Engine = .i386) throws -> ImportReport.Result {
        try Runtime.check(engine)
        let process = Process()
        process.executableURL = Runtime.executable(engine)
        process.arguments = (engine == .i386 ? ["--check"] : ["--check", "--json"]) + arguments
        var environment = ProcessInfo.processInfo.environment
        environment["S32_MUTE"] = "1"
        environment["S32_NO_LOG_FILE"] = "1"
        environment.removeValue(forKey: "S32_RECORD")
        process.environment = environment
        let output = Pipe()
        process.standardOutput = output
        process.standardError = FileHandle.nullDevice
        process.standardInput = FileHandle.nullDevice
        try process.run()
        let data = output.fileHandleForReading.readDataToEndOfFile()
        process.waitUntilExit()
        guard let result = try? JSONDecoder().decode(ImportReport.Result.self, from: data) else {
            throw ToolError("The 32Silicon runtime couldn't read it (exit status \(process.terminationStatus)).")
        }
        return result
    }
}
