import AppKit
import Combine
import Foundation

/// Asks GitHub for the number of the newest release: once a day at most, when the app opens, unless Settings says no.
/// It only shows that there is one. Getting it is left to the browser.
final class ReleaseModel: ObservableObject {
    static let page = URL(string: "https://github.com/JacksonDam/32Silicon/releases/latest")!
    static let question = URL(string: "https://api.github.com/repos/JacksonDam/32Silicon/releases/latest")!

    @Published private(set) var newer: Version?

    func look(at address: URL = question, for current: Version? = .current, now: Date = Date(), finished: @escaping () -> Void = {}) {
        let looks = Settings.releases()
        let known = looks.newest.flatMap { Version($0) }
        if let current = current, let known = known, known > current { newer = known }
        let age = looks.last.map { now.timeIntervalSince($0) } ?? .infinity
        guard let current = current, looks.wanted, !(0..<86400).contains(age), ProcessInfo.processInfo.environment["S32_NO_NETWORK"] == nil,
              (try? Settings.save(looked: now)) != nil else { return finished() }
        ReleaseModel.newest(at: address) { found in
            DispatchQueue.main.async {
                if let found = found {
                    try? Settings.save(newest: found.description)
                    self.newer = found > current ? found : nil
                }
                finished()
            }
        }
    }

    /// The request says what every one to GitHub has to, and nothing about this Mac: macOS would add its version and languages.
    private static func newest(at address: URL, then: @escaping (Version?) -> Void) {
        let configuration = URLSessionConfiguration.ephemeral
        configuration.httpCookieStorage = nil
        configuration.urlCredentialStorage = nil
        configuration.urlCache = nil
        configuration.timeoutIntervalForResource = 30
        var request = URLRequest(url: address)
        for (name, value) in ["User-Agent": "32Silicon", "Accept": "application/vnd.github+json", "Accept-Language": "en"] {
            request.setValue(value, forHTTPHeaderField: name)
        }
        let session = URLSession(configuration: configuration)
        session.dataTask(with: request) { data, response, _ in
            let answer = (response as? HTTPURLResponse)?.statusCode == 200 ? data : nil
            let release = answer.flatMap { try? JSONSerialization.jsonObject(with: $0) } as? [String: Any]
            then((release?["tag_name"] as? String).flatMap { Version($0) })
        }.resume()
        session.finishTasksAndInvalidate()
    }

    func open() { NSWorkspace.shared.open(ReleaseModel.page) }
}
