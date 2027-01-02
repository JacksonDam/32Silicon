import AppKit

/// A clear window over the app's, so that nothing cuts off what jumps out of it. Clicks go through to the windows below.
final class SkyWindow: NSWindow {
    static let margin: CGFloat = 460
    let sky = CALayer()

    private init() {
        super.init(contentRect: .zero, styleMask: .borderless, backing: .buffered, defer: true)
        isOpaque = false
        backgroundColor = .clear
        hasShadow = false
        ignoresMouseEvents = true
        isReleasedWhenClosed = false
        collectionBehavior = [.fullScreenAuxiliary, .ignoresCycle]
        let view = NSView()
        view.layer = sky
        view.wantsLayer = true
        contentView = view
    }

    override var canBecomeKey: Bool { false }
    override func isAccessibilityElement() -> Bool { false }
    override func constrainFrameRect(_ frame: NSRect, to screen: NSScreen?) -> NSRect { frame }

    static func over(_ window: NSWindow) -> SkyWindow {
        let sky = SkyWindow()
        for (name, alpha) in [(NSWindow.willBeginSheetNotification, 0), (NSWindow.didEndSheetNotification, 1)] as [(Notification.Name, CGFloat)] {
            NotificationCenter.default.addObserver(forName: name, object: window, queue: .main) { [weak sky] _ in sky?.animator().alphaValue = alpha }
        }
        return sky
    }

    /// Only while something is in it: macOS counts it as a part of the window, in a picture of it too.
    func open(over window: NSWindow) {
        guard parent == nil, window.isVisible else { return }
        cover(window)
        window.addChildWindow(self, ordered: .above)
    }

    func close(over window: NSWindow) {
        guard parent != nil else { return }
        window.removeChildWindow(self)
        orderOut(nil)
    }

    func cover(_ window: NSWindow) {
        let wanted = window.frame.insetBy(dx: -Self.margin, dy: -Self.margin)
        if frame != wanted { setFrame(wanted, display: false) }
    }
}

/// The icon of the box in the middle. It has weight: it jumps, lands, can be picked up and thrown, and finds its way back.
final class FlyingIcon {
    private enum State { case away, standing, crouching, flying, held }

    let world = CALayer() // has the stage's coordinates
    let mirror = CALayer() // on the stage, below the floor
    private let clip = CALayer()
    private let body = CALayer()
    private var state = State.away
    private(set) var place = CGPoint.zero // of its feet
    private var speed = CGVector.zero
    private var angle: CGFloat = 0, spin: CGFloat = 0
    private var squash: CGFloat = 0, squashSpeed: CGFloat = 0
    private var grown: CGFloat = 1
    private var shake: CGFloat = 0, time: CGFloat = 0
    private var crouch: CGFloat = 0
    private var next: (x: CGFloat, height: CGFloat, turns: CGFloat)?
    private var hand = CGPoint.zero
    private var boxTop: CGFloat?
    private var picture: Cutout?
    private var size = CGSize(width: 1, height: 1)

    var home = CGPoint.zero // on the floor
    var side: CGFloat = 100 { didSet { fit() } }
    var step: CGFloat = 0 // how high the chip under it is
    var width: ClosedRange<CGFloat> = 0...1 // where the floor is
    var isWorking = false
    var landed: (CGFloat) -> Void = { _ in }

    private static let gravity: CGFloat = 2700

    init() {
        mirror.contentsGravity = .resizeAspect
        clip.addSublayer(body)
        world.addSublayer(clip)
        world.isHidden = true
        mirror.isHidden = true
    }

    var isAway: Bool { state == .away }
    var isStill: Bool {
        guard state == .standing || state == .away else { return false }
        return state == .away || (abs(squash) < 0.002 && abs(squashSpeed) < 0.02 && abs(angle) < 0.1 && shake < 0.01 && !isWorking
            && grown > 0.995 && abs(place.x - home.x) < 0.3 && abs(place.y - ground) < 0.3)
    }
    var isInTheAir: Bool { state == .flying || state == .crouching }
    private var ground: CGFloat { home.y + step }
    private var frame: CGRect { CGRect(x: place.x - size.width / 2, y: place.y, width: size.width, height: size.height) }

    func isAt(_ point: CGPoint) -> Bool { state != .away && frame.insetBy(dx: -4, dy: -4).contains(point) }

    private func wear(_ picture: Cutout) {
        self.picture = picture
        body.contents = picture.shaded.contents
        mirror.contents = picture.plain.contents
        fit()
    }

    private func fit() {
        guard let picture = picture else { return }
        let scale = side / CGFloat(max(picture.plain.width, picture.plain.height))
        size = CGSize(width: CGFloat(picture.plain.width) * scale, height: CGFloat(picture.plain.height) * scale)
        body.bounds.size = CGSize(width: CGFloat(picture.shaded.width) * scale, height: CGFloat(picture.shaded.height) * scale)
        mirror.bounds.size = size
    }

    // MARK: What it does

    /// Out of the box in the middle, whose upper edge hides it until it is through, or out of the picture on its front
    func appear(_ picture: Cutout, from box: CGRect, isPrinted: Bool) {
        wear(picture)
        world.isHidden = false
        mirror.isHidden = false
        rest()
        if isPrinted {
            place = CGPoint(x: box.midX, y: box.minY + box.height * BoxArt.printed.minY)
            boxTop = nil
            grown = box.width * BoxArt.printed.width / side
        } else {
            place = CGPoint(x: box.midX, y: box.minY + box.height * 0.3)
            boxTop = box.maxY - 2
            grown = 0.55
        }
        fly(to: home.x, height: box.maxY + side * 0.55 - place.y, turns: 0)
    }

    /// From where it was let go, or from above the window
    func drop(_ picture: Cutout, from point: CGPoint) {
        wear(picture)
        world.isHidden = false
        mirror.isHidden = false
        boxTop = nil
        grown = 1
        rest()
        place = CGPoint(x: point.x, y: max(point.y - size.height / 2, ground + 40))
        fly(to: home.x, height: 30, turns: 0)
    }

    func stand(_ picture: Cutout) {
        wear(picture)
        world.isHidden = false
        mirror.isHidden = false
        boxTop = nil
        grown = 1
        rest()
        place = CGPoint(x: home.x, y: ground)
        state = .standing
    }

    /// Back into its box, which is on its way out of the middle
    func leave(to x: CGFloat, animated: Bool) {
        guard state != .away else { return }
        state = .away
        mirror.isHidden = true
        guard animated, let picture = picture else { return world.isHidden = true }
        let shadow = CALayer()
        shadow.contents = picture.shaded.contents
        shadow.bounds = body.bounds
        shadow.position = body.position
        shadow.transform = body.transform
        world.superlayer?.addSublayer(shadow)
        shadow.position = world.convert(body.position, to: world.superlayer)
        let small = CABasicAnimation(keyPath: "transform.scale"), way = CABasicAnimation(keyPath: "position.x"), fade = CABasicAnimation(keyPath: "opacity")
        small.toValue = 0.3
        way.byValue = x - place.x
        fade.toValue = 0
        let all = CAAnimationGroup()
        all.animations = [small, way, fade]
        all.duration = 0.16
        all.isRemovedOnCompletion = false
        all.fillMode = .forwards
        CATransaction.begin()
        CATransaction.setCompletionBlock {
            CATransaction.setDisableActions(true) // or the layer that it was in fades
            shadow.removeFromSuperlayer()
        }
        shadow.add(all, forKey: nil)
        CATransaction.commit()
        world.isHidden = true
    }

    func leap(height: CGFloat, turns: CGFloat) {
        guard state == .standing else { return }
        next = (home.x, height, turns)
        crouch = min(0.2, 0.07 + height / 4000)
        state = .crouching
    }

    func hop() { if state == .standing { fly(to: home.x, height: 16, turns: 0) } }

    func refuse() { shake = 1 }

    func pickUp(at point: CGPoint) {
        boxTop = nil
        state = .held
        hand = point
    }

    func carry(to point: CGPoint) { hand = point }

    func letGo() {
        guard state == .held else { return }
        let most: CGFloat = 2600
        speed = CGVector(dx: max(-most, min(most, speed.dx)), dy: max(-most, min(most, speed.dy)))
        spin = -speed.dx * 0.35
        state = .flying
    }

    private func rest() {
        speed = .zero
        angle = 0
        spin = 0
        squash = 0
        squashSpeed = 0
        shake = 0
    }

    private func fly(to x: CGFloat, height: CGFloat, turns: CGFloat) {
        let up = max(8, height, ground - place.y + 8)
        speed.dy = (2 * Self.gravity * up).squareRoot()
        let seconds = speed.dy / Self.gravity + (2 * max(0, up + place.y - ground) / Self.gravity).squareRoot()
        speed.dx = (x - place.x) / seconds
        spin = 360 * turns / seconds
        squashSpeed -= min(7, speed.dy / 220)
        state = .flying
    }

    // MARK: Moving

    func advance(by dt: CGFloat) {
        guard state != .away else { return }
        time += dt
        shake = max(0, shake - dt * 1.7)
        grown += (1 - grown) * min(1, dt * 11)
        squashSpeed += (-squash * 640 - squashSpeed * 15) * dt
        squash = max(-0.3, min(0.55, squash + squashSpeed * dt))
        switch state {
        case .away: break
        case .crouching:
            crouch -= dt
            squash += (0.34 - squash) * min(1, dt * 26)
            squashSpeed = 0
            if crouch <= 0, let next = next { fly(to: next.x, height: next.height, turns: next.turns) }
        case .held:
            let pull = CGVector(dx: hand.x - place.x, dy: hand.y - size.height / 2 - place.y)
            speed = CGVector(dx: pull.dx * 20, dy: pull.dy * 20)
            place.x += speed.dx * dt
            place.y += speed.dy * dt
            let lean = max(-32, min(32, speed.dx * 0.03))
            angle += (lean - angle) * min(1, dt * 12)
        case .standing:
            if isWorking {
                fly(to: home.x, height: side * 0.42, turns: 0)
            } else if abs(home.x - place.x) > side * 0.4 {
                fly(to: home.x, height: 30 + min(90, abs(home.x - place.x) * 0.3), turns: 0)
            } else {
                place.x += (home.x - place.x) * min(1, dt * 12)
                place.y += (ground - place.y) * min(1, dt * 16)
                angle += -angle * min(1, dt * 14)
            }
        case .flying:
            let before = place.y
            speed.dy -= Self.gravity * dt
            place.x += speed.dx * dt
            place.y += speed.dy * dt
            angle += spin * dt
            if let top = boxTop, place.y > top || speed.dy < 0 && before > top { boxTop = nil }
            if speed.dy < 0, before >= ground, place.y < ground, width.contains(place.x) { land() }
            if place.y < -SkyWindow.margin * 0.7 { climbBack() }
        }
    }

    private func land() {
        let impact = -speed.dy
        boxTop = nil
        place.y = ground
        squashSpeed += min(13, impact * 0.0085)
        angle = angle.remainder(dividingBy: 360)
        landed(impact)
        if impact > 900 || abs(angle) > 25 {
            speed = CGVector(dx: speed.dx * 0.35, dy: max(230, impact * 0.27))
            spin = -angle / (2 * speed.dy / Self.gravity)
        } else {
            speed = .zero
            spin = 0
            state = .standing
        }
    }

    /// It fell past the window's lower edge.
    private func climbBack() {
        rest()
        place = CGPoint(x: home.x, y: -SkyWindow.margin * 0.7)
        fly(to: home.x, height: ground + side - place.y, turns: 1)
    }

    func draw() {
        guard state != .away else { return }
        let tall = grown * (1 - squash), wide = grown * (1 + squash * 0.62)
        let turn = (angle + sin(time * 46) * 9 * shake) * .pi / 180
        body.position = CGPoint(x: place.x, y: place.y + size.height * tall / 2)
        body.transform = CATransform3DScale(CATransform3DMakeRotation(turn, 0, 0, 1), wide, tall, 1)
        mirror.position = CGPoint(x: place.x, y: home.y - (place.y - home.y) - size.height * tall / 2)
        mirror.transform = CATransform3DScale(CATransform3DMakeRotation(-turn, 0, 0, 1), wide, -tall, 1)
        let far = CGRect(x: -4000, y: boxTop ?? -4000, width: 8000, height: 8000)
        clip.masksToBounds = boxTop != nil
        clip.bounds = far
        clip.position = CGPoint(x: far.midX, y: far.midY)
    }
}
