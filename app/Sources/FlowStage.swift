import AppKit

/// What stands on the stage: a game, an app, or the empty place where one can be dropped
struct ShelfItem: Equatable {
    let id: String
    let title: String
    let status: String
    let app: URL?
    let onChip: Bool
}

/// The boxes of the games in a row, turned to the middle, with the icon of the one in the middle in front of it
final class FlowStage: NSView {
    var chosen: (String) -> Void = { _ in }
    var passed: (String) -> Void = { _ in }
    var turnedOver: () -> Void = {}
    var fillMenu: (NSMenu) -> Void = { _ in }
    var first: String? // the one in the middle when the stage was last shown

    private(set) var items: [ShelfItem] = [] { didSet { places = Dictionary(items.enumerated().map { ($1.id, $0) }) { first, _ in first } } }
    private var places: [String: Int] = [:]
    private var boxes: [String: GameBox] = [:]
    private var position: CGFloat = 0, target: CGFloat = 0, speed: CGFloat = 0
    private var isMoved = false // by hand, or by a swipe that is still going
    private var middle: String?
    private var told: (id: String?, at: CFTimeInterval) = (nil, 0)
    private var isPassing = false, seen: CGFloat = 0
    private var turned: CGFloat = 0
    private var isTurned = false
    private var working: String?
    private var pending: [(id: String, worked: Bool)] = []
    private var dropPoint: CGPoint?
    private var typed = "", typedAt = 0.0
    private var press: (point: CGPoint, position: CGFloat, holds: Bool, moved: Bool)?
    private var lastMove: (time: TimeInterval, x: CGFloat) = (0, 0)
    private var isHovering = false
    private var pokes = 0
    private var hasBegun = false

    private let ground = CALayer(), space = CALayer(), front = CALayer(), backlight = CAGradientLayer(), pool = CALayer(), poolFade = CAGradientLayer()
    private let floor = ChipFloor(), icon = FlyingIcon()
    private var link: Heartbeat?
    private var lastTick: CFTimeInterval = 0
    private var sky: SkyWindow?

    private static let side: CGFloat = 64 * .pi / 180 // how far the boxes beside the middle are turned
    private var isCalm: Bool { NSWorkspace.shared.accessibilityDisplayShouldReduceMotion }

    override init(frame: NSRect) {
        super.init(frame: frame)
        layer = CALayer()
        wantsLayer = true
        layerContentsRedrawPolicy = .never
        backlight.type = .radial
        backlight.startPoint = CGPoint(x: 0.5, y: 0.5)
        backlight.endPoint = CGPoint(x: 1, y: 1)
        backlight.opacity = 0.5
        backlight.colors = [CGColor.clear, CGColor.clear]
        var view = CATransform3DIdentity
        view.m34 = -1 / 1250
        for part in [ground, space, front] { part.sublayerTransform = view }
        poolFade.colors = [CGColor(gray: 0, alpha: 0.36), CGColor(gray: 0, alpha: 0)]
        poolFade.startPoint = CGPoint(x: 0.5, y: 1)
        poolFade.endPoint = CGPoint(x: 0.5, y: 0)
        pool.mask = poolFade
        pool.addSublayer(icon.mirror)
        ground.addSublayer(floor.ground)
        front.addSublayer(floor.layer)
        for part in [backlight, ground, space, pool, front] { layer?.addSublayer(part) }
        icon.landed = { [weak self] in self?.landed($0) }
        setAccessibilityElement(false)
        setAccessibilityRole(.list)
        setAccessibilityLabel("Games and apps")
    }

    required init?(coder: NSCoder) { nil }

    // MARK: Measures

    private var boxHeight: CGFloat { max(150, min(480, (bounds.height - 30) * 0.7)) }
    private var boxWidth: CGFloat { boxHeight * BoxArt.shape.width / BoxArt.shape.height }
    private var floorY: CGFloat { (bounds.height - boxHeight) * 0.56 }
    private var iconSide: CGFloat { boxHeight * 0.4 }
    private var gap: CGFloat { boxWidth * 0.36 }
    private var boxX: CGFloat { bounds.midX - boxWidth * 0.2 }
    private var boxFrame: CGRect { CGRect(x: boxX - boxWidth / 2, y: floorY, width: boxWidth, height: boxHeight) }
    private var iconHome: CGPoint {
        CGPoint(x: isTurned ? min(bounds.maxX - iconSide * 0.7, bounds.midX + 230 + iconSide * 0.62) : bounds.midX + boxWidth * 0.52, y: floorY)
    }

    /// Where the box is that is so many places away from the middle
    private func pose(_ away: CGFloat) -> (x: CGFloat, z: CGFloat, turn: CGFloat) {
        let near = max(-1, min(1, away)), ease = sin(near * .pi / 2)
        let beside = boxWidth * (away < 0 ? 0.95 : 1.42)
        return (boxX + ease * beside + (away - near) * gap, -150 * abs(ease) - 26 * max(0, abs(away) - 1), -ease * Self.side)
    }

    // MARK: What the window tells it

    func show(_ new: [ShelfItem]) {
        guard new != items else { return }
        let old = items, kept = middle ?? first
        items = new
        guard !new.isEmpty else {
            boxes.values.forEach { $0.layer.removeFromSuperlayer() }
            boxes = [:]
            middle = nil
            told.id = nil
            icon.leave(to: boxX, animated: false)
            return wake()
        }
        var goal = CGFloat(max(0, min(new.count - 1, Int(target.rounded()))))
        let dropped = old.isEmpty ? nil : new.first { item in item.app != nil && !old.contains { $0.id == item.id } && item.id == Shelf.droppedID }
        if let place = dropped.flatMap({ places[$0.id] }) ?? kept.flatMap({ places[$0] }) { goal = CGFloat(place) }
        let shift = goal - target
        for (id, box) in boxes {
            guard let place = places[id], let before = old.firstIndex(where: { $0.id == id }) else {
                box.layer.removeFromSuperlayer()
                boxes[id] = nil
                continue
            }
            box.item = new[place]
            box.lag += CGFloat(before) - CGFloat(place) + shift
        }
        position += shift
        target = goal
        if let dropped = dropped { arrive(dropped) }
        if !hasBegun {
            hasBegun = true
            position = isCalm || first != nil ? target : target + min(5, CGFloat(new.count))
        }
        needsLayout = true
        noteMiddle()
        wake()
    }

    func go(to id: String) {
        guard let place = places[id], CGFloat(place) != target else { return }
        isMoved = false
        target = CGFloat(place)
        wake()
    }

    func turn(over: Bool) {
        guard over != isTurned else { return }
        isTurned = over
        if isCalm { turned = over ? 1 : 0 }
        wake()
    }

    func work(on id: String?) {
        guard id != working else { return }
        working = id
        followWork()
        wake()
    }

    func finish(_ id: String, worked: Bool) {
        pending.append((id, worked))
        wake()
    }

    func call(_ isTargeted: Bool) {
        guard floor.isCalled != isTargeted else { return }
        floor.isCalled = isTargeted
        wake()
    }

    func dropped(at screenPoint: CGPoint) {
        guard let window = window else { return }
        dropPoint = convert(window.convertPoint(fromScreen: screenPoint), from: nil)
        DispatchQueue.main.asyncAfter(deadline: .now() + 2) { [weak self] in self?.dropPoint = nil }
    }

    private func followWork() {
        if let working = working, !icon.isInTheAir || middle != working { go(to: working) }
    }

    // MARK: Time

    override func viewDidMoveToWindow() {
        super.viewDidMoveToWindow()
        guard let window = window else { return }
        sky = SkyWindow.over(window)
        layer?.addSublayer(icon.world)
        NotificationCenter.default.addObserver(self, selector: #selector(windowChanged), name: NSWindow.didResizeNotification, object: window)
        NotificationCenter.default.addObserver(self, selector: #selector(screenChanged), name: NSWindow.didChangeScreenNotification, object: window)
        window.makeFirstResponder(self)
        needsLayout = true
        wake()
    }

    override func viewWillMove(toWindow new: NSWindow?) {
        super.viewWillMove(toWindow: new)
        guard new == nil else { return }
        sleep()
        if let window = window { sky?.close(over: window) }
        icon.world.removeFromSuperlayer()
        NotificationCenter.default.removeObserver(self)
    }

    @objc private func windowChanged() {
        if let window = window { sky?.cover(window) }
        needsLayout = true
    }

    @objc private func screenChanged() {
        sleep()
        wake()
    }

    private func wake() {
        guard link == nil, window != nil else { return }
        lastTick = 0
        link = Heartbeat(for: self) { [weak self] in self?.tick($0) }
    }

    private func sleep() {
        link?.end()
        link = nil
    }

    private func tick(_ now: CFTimeInterval) {
        let passed = lastTick == 0 ? 1 / 120 : max(0, min(1 / 20, now - lastTick))
        lastTick = now
        advance(by: CGFloat(passed))
        if isStill { sleep() }
    }

    private var isStill: Bool {
        position == target && told.id == middle && !isPassing && press == nil && !isMoved && pending.isEmpty && icon.isStill && floor.isStill
            && turned == (isTurned ? 1 : 0) && boxes.values.allSatisfy { $0.isStill }
            && (!icon.isAway || current == nil || current!.isBlank)
    }

    private var current: GameBox? { middle.flatMap { boxes[$0] } }

    func advance(by dt: CGFloat) {
        CATransaction.begin()
        CATransaction.setDisableActions(true)
        defer { CATransaction.commit() }
        if !isMoved {
            if isCalm { position = target }
            speed += ((target - position) * 130 - speed * 22) * dt
            position += speed * dt
            if abs(target - position) < 0.001, abs(speed) < 0.01 {
                position = target
                speed = 0
            }
        }
        let wanted: CGFloat = isTurned ? 1 : 0
        turned = wanted > turned ? min(1, turned + dt / 0.45) : max(0, turned - dt / 0.45)
        noteMiddle()
        tellMiddle(abs(position - seen) / max(dt, 0.001))
        seen = position
        makeBoxes()
        for (id, box) in boxes { if let index = places[id] { place(box, at: CGFloat(index), dt: dt) } }
        actOut()
        icon.isWorking = working != nil && working == middle
        for _ in 0..<4 { icon.advance(by: dt / 4) }
        floor.advance(by: dt)
        draw()
    }

    private func noteMiddle() {
        guard !items.isEmpty else { return }
        let item = items[max(0, min(items.count - 1, Int(position.rounded())))]
        guard item.id != middle else { return }
        if middle != nil { // whose box may be gone already
            current?.isOut = false
            icon.leave(to: pose(position > target ? 1 : -1).x, animated: !isCalm)
            if isMoved { NSHapticFeedbackManager.defaultPerformer.perform(.alignment, performanceTime: .now) }
        }
        middle = item.id
        if isTurned { turnedOver() }
    }

    /// While the boxes rush past, only their names are shown, and no more of them than can be read.
    private func tellMiddle(_ pace: CGFloat) {
        guard let middle = middle, told.id != middle || isPassing else { return }
        if isMoved ? pace < 5 : abs(target - position) < (isPassing ? 0.12 : 0.5) {
            told = (middle, CACurrentMediaTime())
            isPassing = false
            chosen(middle)
        } else if told.id != middle, CACurrentMediaTime() - told.at > 0.1, let place = places[middle] {
            told = (middle, CACurrentMediaTime())
            isPassing = true
            passed(items[place].title)
        }
    }

    private func makeBoxes() {
        let first = max(0, Int(position) - 8), last = min(items.count - 1, Int(position) + 9)
        guard first <= last else { return }
        let shown = Set(items[first...last].map { $0.id })
        for item in items[first...last] where boxes[item.id] == nil {
            let box = GameBox(item)
            boxes[item.id] = box
            space.addSublayer(box.layer)
            box.load { [weak self] in self?.wake() }
        }
        for (id, box) in boxes where !shown.contains(id) {
            box.layer.removeFromSuperlayer()
            boxes[id] = nil
        }
    }

    private func place(_ box: GameBox, at place: CGFloat, dt: CGFloat) {
        box.lag += -box.lag * min(1, dt * 8)
        if abs(box.lag) < 0.002 { box.lag = 0 }
        box.rise = min(1, box.rise + dt * 2.4)
        let away = place - position + box.lag
        var (x, z, turn) = pose(away)
        if floor.isCalled { box.spread += (1 - box.spread) * min(1, dt * 9) } else { box.spread -= box.spread * min(1, dt * 9) }
        if box.spread < 0.002 { box.spread = 0 }
        x += box.spread * 40 * max(-1, min(1, away))
        var hidden = false
        if box.item.id == middle, turned > 0 {
            let ease = turned * turned * (3 - 2 * turned)
            turn += ease * .pi
            x += (bounds.midX - boxX) * ease
            hidden = ease > 0.5
        }
        let up = 1 - pow(1 - box.rise, 3)
        box.set(x: x, z: z, turn: turn, bottom: floorY - (1 - up) * boxHeight * 1.15, size: CGSize(width: boxWidth, height: boxHeight),
                shade: 0.42 * min(1, abs(away)) + 0.045 * max(0, abs(away) - 1), hidden: hidden)
    }

    /// The icon's part: it comes out of the box that stopped in the middle, and shows what became of the work on its game.
    private func actOut() {
        icon.home = iconHome
        icon.side = iconSide
        icon.width = 0...bounds.width
        icon.step = ChipFloor.height * floor.shown
        guard let box = current else { return }
        let settled = abs(position - target) < 0.12 && !isMoved && Int(target.rounded()) == middle.flatMap { places[$0] }
        if icon.isAway {
            floor.wanted = box.item.onChip || floor.isCalled ? 1 : 0
            guard settled, let picture = box.picture else { return }
            if isCalm || box.isArriving && dropPoint == nil && box.rise < 0.2 {
                icon.stand(picture)
            } else if box.isArriving {
                icon.drop(picture, from: dropPoint ?? CGPoint(x: iconHome.x, y: bounds.maxY + 160))
            } else {
                icon.appear(picture, from: boxFrame, isPrinted: box.isPrinted)
            }
            box.isOut = true
            box.isArriving = false
            dropPoint = nil
            return
        }
        while let (id, worked) = pending.first {
            guard id == middle else {
                pending.removeFirst()
                continue
            }
            guard !icon.isInTheAir || isCalm else { break }
            pending.removeFirst()
            if worked, !isCalm { icon.leap(height: bounds.maxY - floorY + 90, turns: 2) } else if !worked { icon.refuse() }
        }
        // The chip changes places while the icon is out of the way.
        if icon.isInTheAir && icon.place.y > floorY + iconSide * 0.5 || isCalm || !icon.isInTheAir && pending.isEmpty && working != middle {
            floor.wanted = box.item.onChip || floor.isCalled ? 1 : 0
        }
        followWork()
    }

    private func landed(_ impact: CGFloat) {
        floor.strike(impact)
        if impact > 900 { NSHapticFeedbackManager.defaultPerformer.perform(.levelChange, performanceTime: .now) }
    }

    private func draw() {
        icon.draw()
        pool.isHidden = icon.isAway || icon.place.y > floorY + min(iconSide, floorY)
        floor.draw(at: iconHome, side: iconSide * 1.22)
        placeIcon()
        if let glow = current?.glow, glow != shownGlow {
            shownGlow = glow
            CATransaction.setDisableActions(false)
            backlight.colors = [glow, glow.copy(alpha: 0) ?? glow]
            CATransaction.setDisableActions(true)
        }
    }

    /// It stands in this view and is in the clear window for as long as it moves.
    private func placeIcon() {
        guard let window = window, let sky = sky else { return }
        if icon.isAway || icon.isStill {
            guard icon.world.superlayer !== layer else { return }
            icon.world.position = .zero
            layer?.addSublayer(icon.world)
            DispatchQueue.main.asyncAfter(deadline: .now() + 0.3) { [weak self] in
                if let self = self, self.icon.world.superlayer === self.layer { sky.close(over: window) }
            }
        } else if sky.parent == nil {
            sky.open(over: window) // the icon follows with the next frame, so that it never misses one
        } else {
            let corner = convert(CGPoint.zero, to: nil)
            icon.world.position = CGPoint(x: corner.x + SkyWindow.margin, y: corner.y + SkyWindow.margin)
            if icon.world.superlayer !== sky.sky { sky.sky.addSublayer(icon.world) }
        }
    }

    private var shownGlow: CGColor?

    override func layout() {
        super.layout()
        CATransaction.begin()
        CATransaction.setDisableActions(true)
        let eye = floorY + boxHeight * 0.55
        for part in [ground, space, front] {
            part.bounds = bounds
            part.anchorPoint = CGPoint(x: 0.5, y: bounds.height > 0 ? eye / bounds.height : 0.5)
            part.position = CGPoint(x: bounds.midX, y: eye)
        }
        backlight.frame = CGRect(x: bounds.midX - bounds.width * 0.6, y: floorY + boxHeight * 0.5 - bounds.height * 0.75,
                                 width: bounds.width * 1.2, height: bounds.height * 1.5)
        pool.masksToBounds = true
        pool.frame = CGRect(x: 0, y: 0, width: bounds.width, height: floorY)
        let deep = min(iconSide, floorY)
        poolFade.frame = CGRect(x: 0, y: floorY - deep, width: bounds.width, height: deep)
        CATransaction.commit()
        wake()
    }

    private func arrive(_ item: ShelfItem) {
        icon.leave(to: boxX, animated: false)
        let box = GameBox(item)
        box.rise = isCalm ? 1 : -0.7
        box.isArriving = true
        boxes[item.id]?.layer.removeFromSuperlayer()
        boxes[item.id] = box
        space.addSublayer(box.layer)
        box.load { [weak self] in self?.wake() }
        position = target
        middle = item.id
    }

    // MARK: Hand

    override var acceptsFirstResponder: Bool { true }
    override func acceptsFirstMouse(for event: NSEvent?) -> Bool { true }
    override var mouseDownCanMoveWindow: Bool { false }

    override func updateTrackingAreas() {
        super.updateTrackingAreas()
        trackingAreas.forEach(removeTrackingArea)
        addTrackingArea(NSTrackingArea(rect: .zero, options: [.mouseMoved, .activeInKeyWindow, .inVisibleRect], owner: self))
    }

    override func mouseMoved(with event: NSEvent) {
        let over = icon.isAt(convert(event.locationInWindow, from: nil))
        if over, !isHovering, !isCalm {
            icon.hop()
            wake()
        }
        isHovering = over
    }

    private func place(at point: CGPoint) -> Int? {
        items.indices.sorted { abs(CGFloat($0) - position) < abs(CGFloat($1) - position) }.first { place in
            boxes[items[place].id]?.outline(from: space.position, size: CGSize(width: boxWidth, height: boxHeight)).contains(point) == true
        }
    }

    override func mouseDown(with event: NSEvent) {
        window?.makeFirstResponder(self)
        let point = convert(event.locationInWindow, from: nil)
        press = (point, position, icon.isAt(point) && !isCalm, false)
        lastMove = (event.timestamp, point.x)
        wake()
    }

    override func mouseDragged(with event: NSEvent) {
        guard var press = press else { return }
        let point = convert(event.locationInWindow, from: nil)
        if !press.moved, hypot(point.x - press.point.x, point.y - press.point.y) < 4 { return }
        if press.holds {
            if !press.moved { icon.pickUp(at: point) }
            icon.carry(to: point)
        } else {
            if working == nil {
                isMoved = true
                let passed = max(0.001, event.timestamp - lastMove.time)
                speed = speed * 0.6 - (point.x - lastMove.x) / 120 / CGFloat(passed) * 0.4
                position = limited(press.position - (point.x - press.point.x) / 120)
            }
        }
        lastMove = (event.timestamp, point.x)
        press.moved = true
        self.press = press
        wake()
    }

    override func mouseUp(with event: NSEvent) {
        guard let press = press else { return }
        self.press = nil
        let point = convert(event.locationInWindow, from: nil)
        if press.moved {
            if press.holds {
                icon.letGo()
            } else {
                if event.timestamp - lastMove.time > 0.08 { speed = 0 }
                settle()
            }
        } else if press.holds {
            poke()
        } else if let place = place(at: point), working == nil {
            if items[place].id == middle { if items[place].app != nil { turnedOver() } } else { go(to: items[place].id) }
        }
        wake()
    }

    override func menu(for event: NSEvent) -> NSMenu? {
        let point = convert(event.locationInWindow, from: nil)
        guard icon.isAt(point) || place(at: point).map({ items[$0].id == middle }) == true else { return nil }
        let menu = NSMenu()
        fillMenu(menu)
        return menu.items.isEmpty ? nil : menu
    }

    private func poke() {
        pokes += 1
        let out = bounds.maxY - floorY
        icon.leap(height: pokes % 4 == 0 ? out + 220 : pokes % 2 == 0 ? out * 0.8 : out * 0.45,
                  turns: pokes % 4 == 0 ? 3 : pokes % 2 == 0 ? -1 : 0)
    }

    override func scrollWheel(with event: NSEvent) {
        guard !items.isEmpty, working == nil else { return }
        let sideways = abs(event.scrollingDeltaX) > abs(event.scrollingDeltaY)
        let delta = sideways ? event.scrollingDeltaX : event.scrollingDeltaY
        if !event.hasPreciseScrollingDeltas {
            guard delta != 0 else { return }
            isMoved = false
            target = limited(target - (delta > 0 ? 1 : -1)).rounded()
            return wake()
        }
        if delta != 0 {
            isMoved = true
            speed = 0
            position = limited(position - delta / 95)
        }
        if event.phase.contains(.ended) || event.phase.contains(.cancelled) || event.momentumPhase.contains(.ended) || event.phase.isEmpty && event.momentumPhase.isEmpty {
            settle()
        }
        wake()
    }

    private func limited(_ position: CGFloat) -> CGFloat { max(-0.4, min(CGFloat(items.count) - 0.6, position)) }

    private func settle() {
        isMoved = false
        target = max(0, min(CGFloat(items.count - 1), (position + max(-6, min(6, speed * 0.16))).rounded()))
    }

    override func keyDown(with event: NSEvent) {
        guard !items.isEmpty, working == nil, event.modifierFlags.intersection([.command, .control, .option]).isEmpty else { return super.keyDown(with: event) }
        switch event.keyCode {
        case 123: move(to: target - 1)
        case 124: move(to: target + 1)
        case 115: move(to: 0)
        case 119: move(to: CGFloat(items.count - 1))
        case 49, 36, 76: if current?.item.app != nil { turnedOver() }
        case 53: if isTurned { turnedOver() } else { super.keyDown(with: event) }
        default:
            guard let text = event.characters?.lowercased(), text.unicodeScalars.allSatisfy(CharacterSet.alphanumerics.contains), !text.isEmpty else {
                return super.keyDown(with: event)
            }
            typed = event.timestamp - typedAt < 1 ? typed + text : text
            typedAt = event.timestamp
            if let place = items.firstIndex(where: { $0.title.lowercased().hasPrefix(typed) }) { move(to: CGFloat(place)) }
        }
    }

    private func move(to place: CGFloat) {
        isMoved = false
        target = max(0, min(CGFloat(items.count - 1), place))
        wake()
    }

    // MARK: VoiceOver

    override func accessibilityChildren() -> [Any]? {
        guard let window = window else { return [] }
        return items.enumerated().map { place, item in
            let element = ShelfElement { [weak self] in
                if self?.middle == item.id { self?.turnedOver() } else { self?.go(to: item.id) }
            }
            element.setAccessibilityParent(self)
            element.setAccessibilityRole(.button)
            element.setAccessibilityLabel(item.status.isEmpty ? item.title : "\(item.title), \(item.status)")
            let x = pose(CGFloat(place) - position).x
            element.setAccessibilityFrame(window.convertToScreen(convert(CGRect(x: x - boxWidth / 4, y: floorY, width: boxWidth / 2, height: boxHeight), to: nil)))
            return element
        }
    }
}

private final class ShelfElement: NSAccessibilityElement {
    private let press: () -> Void
    init(_ press: @escaping () -> Void) {
        self.press = press
        super.init()
    }
    override func accessibilityPerformPress() -> Bool {
        press()
        return true
    }
}

/// One box: its front, the spine on the side that shows, and what the floor mirrors of both
private final class GameBox {
    var item: ShelfItem
    let layer = CATransformLayer()
    private let front = CALayer(), left = CALayer(), right = CALayer()
    private let mirroredFront = CALayer(), mirroredLeft = CALayer(), mirroredRight = CALayer()
    private let shades: [CALayer]
    private(set) var picture: Cutout?
    private(set) var glow: CGColor?
    var lag: CGFloat = 0, rise: CGFloat = 1, spread: CGFloat = 0
    var isArriving = false
    private(set) var isBlank = false // there is no picture of it
    private var art: BoxArt?
    var isPrinted: Bool { art?.left != nil }
    var isOut = false { didSet { if let art = art, isOut != oldValue { front.contents = (isOut ? art.left ?? art.front : art.front).contents } } }

    var isStill: Bool { lag == 0 && rise == 1 && spread == 0 }

    init(_ item: ShelfItem) {
        self.item = item
        shades = (0..<3).map { _ in CALayer() }
        for part in [front, left, right] {
            part.backgroundColor = CGColor(srgbRed: 0.1, green: 0.1, blue: 0.15, alpha: 1)
            part.allowsEdgeAntialiasing = true
        }
        for (part, shade) in zip([front, left, right], shades) {
            shade.backgroundColor = CGColor(gray: 0, alpha: 1)
            part.addSublayer(shade)
        }
        for part in [mirroredFront, mirroredLeft, mirroredRight, left, right, front] { layer.addSublayer(part) }
    }

    func load(_ done: @escaping () -> Void) {
        guard let app = item.app else {
            picture = Self.chip
            glow = CGColor(srgbRed: 0.36, green: 0.3, blue: 0.75, alpha: 1)
            front.contents = Self.emptyPlace
            front.contentsGravity = .resize
            for part in [front, left, right] { part.backgroundColor = nil }
            return
        }
        ArtStore.shared.box(for: app, title: item.title) { [weak self] art in
            guard let self = self else { return }
            defer { done() }
            self.isBlank = art == nil
            guard let art = art else { return }
            self.art = art
            self.picture = art.icon
            self.glow = art.glow
            self.front.contents = art.front.contents
            self.left.contents = art.spine.contents
            self.right.contents = art.spine.contents
            self.mirroredFront.contents = art.mirroredFront.contents
            self.mirroredLeft.contents = art.mirroredSpine.contents
            self.mirroredRight.contents = art.mirroredSpine.contents
        }
    }

    private struct Pose: Equatable {
        var x: CGFloat, z: CGFloat, turn: CGFloat, bottom: CGFloat, shade: CGFloat, rise: CGFloat, hidden: Bool
    }
    private var pose: Pose?, size = CGSize.zero

    private func fit(_ new: CGSize) {
        guard new != size else { return }
        size = new
        let deep = size.width * BoxArt.thickness, pool = size.height * BoxArt.mirrored
        front.bounds.size = size
        front.position = CGPoint(x: 0, y: size.height / 2)
        front.transform = CATransform3DMakeTranslation(0, 0, deep / 2)
        mirroredFront.bounds.size = CGSize(width: size.width, height: pool)
        mirroredFront.position = CGPoint(x: 0, y: -pool / 2)
        mirroredFront.transform = front.transform
        for (part, mirrored, side) in [(left, mirroredLeft, -1), (right, mirroredRight, 1)] as [(CALayer, CALayer, CGFloat)] {
            part.bounds.size = CGSize(width: deep, height: size.height)
            part.position = CGPoint(x: side * size.width / 2, y: size.height / 2)
            part.transform = CATransform3DMakeRotation(side * .pi / 2, 0, 1, 0)
            mirrored.bounds.size = CGSize(width: deep, height: pool)
            mirrored.position = CGPoint(x: side * size.width / 2, y: -pool / 2)
            mirrored.transform = part.transform
        }
        for (part, dark) in zip([front, left, right], shades) { dark.frame = part.bounds }
    }

    func set(x: CGFloat, z: CGFloat, turn: CGFloat, bottom: CGFloat, size: CGSize, shade: CGFloat, hidden: Bool) {
        fit(size)
        let new = Pose(x: x, z: z, turn: turn, bottom: bottom, shade: shade, rise: rise, hidden: hidden), isEmpty = item.app == nil
        guard new != pose else { return }
        pose = new
        layer.isHidden = hidden
        layer.position = CGPoint(x: x, y: bottom)
        layer.zPosition = z
        layer.transform = CATransform3DMakeRotation(turn, 0, 1, 0)
        for (part, mirrored, side) in [(left, mirroredLeft, -1), (right, mirroredRight, 1)] as [(CALayer, CALayer, CGFloat)] {
            part.isHidden = isEmpty || turn * side >= 0
            mirrored.isHidden = part.isHidden
        }
        for (part, dark) in zip([front, left, right], shades) { dark.opacity = isEmpty ? 0 : Float(min(0.85, part === front ? shade : shade * 0.5)) }
        for part in [mirroredFront, mirroredLeft, mirroredRight] { part.opacity = Float(max(0, 1 - shade) * min(1, max(0, rise))) }
        layer.opacity = isEmpty ? Float(1 - 0.5 * min(1, shade)) : 1
    }

    /// Its front as it is seen from the eye, which is over this point
    func outline(from eye: CGPoint, size: CGSize) -> CGRect {
        let scale = 1250 / (1250 - layer.zPosition), turn = atan2(layer.transform.m31, layer.transform.m33)
        let wide = (abs(cos(turn)) + abs(sin(turn)) * BoxArt.thickness) * size.width * scale
        return CGRect(x: eye.x + (layer.position.x - eye.x) * scale - wide / 2, y: eye.y + (layer.position.y - eye.y) * scale,
                      width: wide, height: size.height * scale)
    }

    private static let chip = Cutout(AppPicture.icon(of: Bundle.main.bundleURL))
    private static let emptyPlace: CGImage? = {
        guard let canvas = BoxArt.canvas(480, 720) else { return nil }
        canvas.setStrokeColor(CGColor(gray: 1, alpha: 0.5))
        canvas.setLineWidth(6)
        canvas.setLineCap(.round)
        canvas.setLineDash(phase: 0, lengths: [26, 24])
        canvas.addPath(CGPath(roundedRect: CGRect(x: 6, y: 6, width: 468, height: 708), cornerWidth: 26, cornerHeight: 26, transform: nil))
        canvas.strokePath()
        canvas.setLineDash(phase: 0, lengths: [])
        canvas.setLineWidth(14)
        canvas.setLineJoin(.round)
        canvas.move(to: CGPoint(x: 240, y: 500))
        canvas.addLine(to: CGPoint(x: 240, y: 330))
        canvas.move(to: CGPoint(x: 170, y: 398))
        canvas.addLine(to: CGPoint(x: 240, y: 328))
        canvas.addLine(to: CGPoint(x: 310, y: 398))
        canvas.strokePath()
        return canvas.makeImage()
    }()
}
