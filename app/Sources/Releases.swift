import AppKit
import Combine
import Foundation

/// What GitHub says about a release
struct Release {
    struct Archive {
        let address: URL
        let size: Int64
        let digest: String // SHA-256, in hex
    }

    static let site = "https://github.com/JacksonDam/32Silicon/releases/"

    let version: Version
    let notes: String
    let archive: Archive? // the app, if it is one that can be checked

    init?(_ answer: Data, site: String = Release.site) {
        guard let release = try? JSONSerialization.jsonObject(with: answer) as? [String: Any],
              let version = (release["tag_name"] as? String).flatMap({ Version($0) }) else { return nil }
        self.version = version
        notes = release["body"] as? String ?? ""
        archive = (release["assets"] as? [[String: Any]] ?? []).first { $0["name"] as? String == "32Silicon.app.zip" }.flatMap { asset in
            guard let address = asset["browser_download_url"] as? String, address.hasPrefix(site + "download/"), let url = URL(string: address),
                  let size = asset["size"] as? Int64, (1..<1 << 30).contains(size),
                  let digest = asset["digest"] as? String, digest.hasPrefix("sha256:"), digest.count == 71 else { return nil }
            return Archive(address: url, size: size, digest: String(digest.dropFirst(7)).lowercased())
        }
    }
}

/// Asks GitHub for the newest release, once a day at most when the app opens, unless Settings says no, and whenever the user does.
/// It gets the app from there only if the user wants it.
final class ReleaseModel: ObservableObject {
    enum Step: Equatable {
        case idle, asking, loading(Int64), installing, failed(String), installed
    }

    static let page = URL(string: Release.site + "latest")!

    @Published private(set) var newer: Version?
    @Published private(set) var release: Release?
    @Published private(set) var step = Step.idle
    @Published var isShown = false

    private let question: URL, site: String, app: URL
    private var download: Download?

    init(question: URL = URL(string: "https://api.github.com/repos/JacksonDam/32Silicon/releases/latest")!, site: String = Release.site,
         app: URL = Bundle.main.bundleURL) {
        self.question = question
        self.site = site
        self.app = app
    }

    var isWorking: Bool {
        switch step {
        case .asking, .loading, .installing: return true
        default: return false
        }
    }

    // MARK: Asking

    func look(for current: Version? = .current, now: Date = Date(), finished: @escaping () -> Void = {}) {
        let looks = Settings.releases()
        let known = looks.newest.flatMap { Version($0) }
        if let current = current, let known = known, known > current { newer = known }
        let age = looks.last.map { now.timeIntervalSince($0) } ?? .infinity
        guard let current = current, looks.wanted, !(0..<86400).contains(age), !Network.isOff,
              (try? Settings.save(looked: now)) != nil else { return finished() }
        ask(for: current) { found in
            // The user sees the notes of each new version once without asking for them.
            if case .success(let release) = found, release.version > current, release.version != known { self.isShown = true }
            finished()
        }
    }

    func show(askingAgain: Bool = false) {
        isShown = true
        guard !isWorking else { return }
        step = .idle
        if askingAgain || release == nil { check() }
    }

    func check(for current: Version? = .current, then: @escaping () -> Void = {}) {
        guard !isWorking else { return }
        step = .asking
        ask(for: current) { found in
            switch found {
            case .success: self.step = .idle
            case .failure(let error): self.step = .failed(error.localizedDescription)
            }
            then()
        }
    }

    private func ask(for current: Version?, then: @escaping (Result<Release, Error>) -> Void) {
        let site = self.site
        Network.get(question) { answer in
            let found = answer.flatMap { data -> Result<Release, Error> in
                Release(data, site: site).map { .success($0) } ?? .failure(ToolError("GitHub's answer can't be read."))
            }
            DispatchQueue.main.async {
                if case .success(let release) = found {
                    try? Settings.save(newest: release.version.description)
                    self.release = release
                    self.newer = current.map { release.version > $0 } == true ? release.version : nil
                }
                then(found)
            }
        }
    }

    // MARK: Getting it

    func update(then: @escaping (URL) -> Void = SelfUpdate.reopen) {
        guard !isWorking else { return }
        isShown = true
        guard let release = release else {
            return check { if self.release != nil, self.newer != nil { self.update(then: then) } }
        }
        do {
            guard let archive = release.archive else { throw ToolError("This release has no app that 32Silicon can check. Get it from GitHub.") }
            try SelfUpdate.checkPlace(of: app)
            let work = try WorkFolder(beside: app), file = work.item("32Silicon.app.zip")
            step = .loading(0)
            download = Download(archive, to: file, progress: { got in
                if case .loading = self.step { self.step = .loading(got) }
            }, finished: { error in
                self.download = nil
                if let error = error {
                    work.remove()
                    self.step = (error as? URLError)?.code == .cancelled ? .idle : .failed(error.localizedDescription)
                } else {
                    self.install(release, from: file, in: work, then: then)
                }
            })
        } catch {
            step = .failed(error.localizedDescription)
        }
    }

    func cancel() { download?.cancel() }

    private func install(_ release: Release, from file: URL, in work: WorkFolder, then: @escaping (URL) -> Void) {
        step = .installing
        let app = self.app
        DispatchQueue.global(qos: .userInitiated).async {
            let result = Result { try SelfUpdate.install(release, from: file, over: app, in: work) }
            work.remove()
            DispatchQueue.main.async {
                switch result {
                case .success:
                    self.step = .installed
                    then(app)
                case .failure(let error): self.step = .failed(error.localizedDescription)
                }
            }
        }
    }

    func open() { NSWorkspace.shared.open(ReleaseModel.page) }
}

/// Requests say what every one to GitHub has to, and nothing about this Mac: macOS would add its version and languages.
enum Network {
    static var isOff: Bool { ProcessInfo.processInfo.environment["S32_NO_NETWORK"] != nil }

    static var configuration: URLSessionConfiguration {
        let configuration = URLSessionConfiguration.ephemeral
        configuration.httpCookieStorage = nil
        configuration.urlCredentialStorage = nil
        configuration.urlCache = nil
        return configuration
    }

    static func request(_ address: URL, accepting type: String) -> URLRequest {
        var request = URLRequest(url: address)
        for (name, value) in ["User-Agent": "32Silicon", "Accept": type, "Accept-Language": "en"] { request.setValue(value, forHTTPHeaderField: name) }
        return request
    }

    static func get(_ address: URL, then: @escaping (Result<Data, Error>) -> Void) {
        guard !isOff else { return then(.failure(ToolError("S32_NO_NETWORK keeps 32Silicon off the network."))) }
        let configuration = self.configuration
        configuration.timeoutIntervalForResource = 30
        let session = URLSession(configuration: configuration)
        session.dataTask(with: request(address, accepting: "application/vnd.github+json")) { data, response, error in
            let status = (response as? HTTPURLResponse)?.statusCode ?? 0
            if let error = error { return then(.failure(error)) }
            then(status == 200 && data != nil ? .success(data!) : .failure(ToolError("GitHub answered with error \(status). Try again later.")))
        }.resume()
        session.finishTasksAndInvalidate()
    }
}

/// Calls back on the main queue.
private final class Download: NSObject, URLSessionDownloadDelegate {
    private let archive: Release.Archive, place: URL
    private let progress: (Int64) -> Void, finished: (Error?) -> Void
    private var task: URLSessionDownloadTask?
    private var failure: Error?

    init(_ archive: Release.Archive, to place: URL, progress: @escaping (Int64) -> Void, finished: @escaping (Error?) -> Void) {
        self.archive = archive
        self.place = place
        self.progress = progress
        self.finished = finished
        super.init()
        let session = URLSession(configuration: Network.configuration, delegate: self, delegateQueue: .main)
        task = session.downloadTask(with: Network.request(archive.address, accepting: "application/octet-stream"))
        task?.resume()
        session.finishTasksAndInvalidate()
    }

    func cancel() { task?.cancel() }

    func urlSession(_: URLSession, task: URLSessionTask, willPerformHTTPRedirection _: HTTPURLResponse, newRequest request: URLRequest,
                    completionHandler: @escaping (URLRequest?) -> Void) {
        completionHandler(request.url?.scheme == archive.address.scheme ? request : nil)
    }

    func urlSession(_: URLSession, downloadTask task: URLSessionDownloadTask, didWriteData _: Int64, totalBytesWritten got: Int64,
                    totalBytesExpectedToWrite _: Int64) {
        progress(min(got, archive.size))
        if got > archive.size {
            failure = ToolError("The download is larger than GitHub says. Nothing was changed.")
            task.cancel()
        }
    }

    func urlSession(_: URLSession, downloadTask task: URLSessionDownloadTask, didFinishDownloadingTo file: URL) {
        do {
            let status = (task.response as? HTTPURLResponse)?.statusCode ?? 0
            guard status == 200 else { throw ToolError("GitHub answered with error \(status). Try again later.") }
            try FileManager.default.moveItem(at: file, to: place)
        } catch {
            failure = error
        }
    }

    func urlSession(_: URLSession, task _: URLSessionTask, didCompleteWithError error: Error?) { finished(failure ?? error) }
}
