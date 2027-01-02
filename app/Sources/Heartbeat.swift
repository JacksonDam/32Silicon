import AppKit

/// Calls at every frame of the display that a view is on, as often as the display can show one.
final class Heartbeat: NSObject {
    private let beat: (CFTimeInterval) -> Void
    private(set) var end: () -> Void = {}

    init(for view: NSView, _ beat: @escaping (CFTimeInterval) -> Void) {
        self.beat = beat
        super.init()
        let screen = view.window?.screen
        if #available(macOS 14.0, *) {
            let link = view.displayLink(target: self, selector: #selector(follow))
            let most = Float(screen?.maximumFramesPerSecond ?? 0)
            if most > 0 { link.preferredFrameRateRange = CAFrameRateRange(minimum: min(60, most), maximum: most, preferred: most) }
            link.add(to: .main, forMode: .common)
            end = link.invalidate
            return
        }
        var made: CVDisplayLink?
        CVDisplayLinkCreateWithActiveCGDisplays(&made)
        guard let link = made else {
            let timer = Timer(timeInterval: 1 / 60, repeats: true) { _ in beat(CACurrentMediaTime()) }
            RunLoop.main.add(timer, forMode: .common)
            end = timer.invalidate
            return
        }
        if let display = screen?.deviceDescription[NSDeviceDescriptionKey("NSScreenNumber")] as? CGDirectDisplayID {
            CVDisplayLinkSetCurrentCGDisplay(link, display)
        }
        let frames = DispatchSource.makeUserDataAddSource(queue: .main)
        frames.setEventHandler { beat(CACurrentMediaTime()) }
        frames.resume()
        CVDisplayLinkSetOutputHandler(link) { _, _, _, _, _ in
            frames.add(data: 1)
            return kCVReturnSuccess
        }
        CVDisplayLinkStart(link)
        end = {
            CVDisplayLinkStop(link)
            frames.cancel()
        }
    }

    @available(macOS 14.0, *)
    @objc private func follow(_ link: CADisplayLink) { beat(link.targetTimestamp) }
}
