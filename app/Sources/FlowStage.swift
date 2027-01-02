import AppKit

/// What stands on the stage: a game, an app, or the empty place where one can be dropped
struct ShelfItem: Equatable {
    let id: String
    let title: String
    let status: String
    let app: URL?
    let onChip: Bool
    var names = SearchText([])
}

/// The boxes of the games in a row, turned to the middle, with the icon of the one in the middle in front of it
final class FlowStage: NSView {
    var chosen: (String?) -> Void = { _ in }
    var passed: (String) -> Void = { _ in }
    var turnedOver: () -> Void = {}
    var fillMenu: (NSMenu) -> Void = { _ in }
    var first: String? // the one in the middle when the stage was last shown

    var search = ShelfSearch("games")

    private var all: [ShelfItem] = []
    private(set) var items: [ShelfItem] = [] // without those that the search left out
    private var places: [String: Int] = [:] // of the items
    private var boxes: [String: GameBox] = [:]
    private var leaving: [GameBox] = [] // no longer among the items, or on the way to a place outside the window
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
    private let note = CATextLayer() // that nothing was found
    private var link: Heartbeat?
    private var lastTick: CFTimeInterval = 0
    private var sky: SkyWindow?

    private static let side: CGFloat = 64 * .pi / 180 // how far the boxes beside the middle are turned
    private static let reach = 9 // how many boxes there are on each side of the middle
    static var wantsCalm = { NSWorkspace.shared.accessibilityDisplayShouldReduceMotion }
    private var isCalm: Bool { Self.wantsCalm() }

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
        note.alignmentMode = .center
        note.truncationMode = .end
        note.font = NSFont.systemFont(ofSize: 17)
        note.fontSize = 17
        note.foregroundColor = CGColor(gray: 1, alpha: 0.6)
        note.opacity = 0
        for part in [backlight, ground, space, pool, front, note] { layer?.addSublayer(part) }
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
        guard new != all else { return }
        all = new
        arrange()
    }

    func searchChanged() { arrange() }

    /// Gives a place to each box that the search left. The others fly away, and new ones in, each from wherever it is by now, so that
    /// the next letter can come at any time.
    private func arrange() {
        let old = items, new = search.filter(all) { $0.names }, before = search.before
        if search.query.isEmpty { search.before = nil } else if before == nil { search.before = wanted(in: old) ?? first }
        defer { tellNothing() }
        guard new != old else { return }
        items = new
        guard new.map({ $0.id }) != old.map({ $0.id }) else {
            for (id, box) in boxes { if let place = places[id] { box.item = new[place] } }
            return wake()
        }
        CATransaction.begin()
        CATransaction.setDisableActions(true) // or the whole row would fade from one picture to the next
        defer { CATransaction.commit() }
        let kept = (search.query.isEmpty ? before ?? wanted(in: old) : wanted(in: old) ?? before) ?? first
        let oldPlaces = places, oldPosition = position
        places = Dictionary(new.enumerated().map { ($1.id, $0) }) { first, _ in first }
        let dropped = old.isEmpty ? nil : new.first { $0.app != nil && $0.id == Shelf.droppedID && oldPlaces[$0.id] == nil }
        let goal = CGFloat(dropped.flatMap { places[$0.id] } ?? kept.flatMap { places[$0] ?? nearest(to: $0, in: old) } ?? 0)
        let live = Array(boxes.values) + leaving
        if isMoved, let id = kept, let place = oldPlaces[id], places[id] == Int(goal) {
            position += goal - CGFloat(place)
            press?.position += goal - CGFloat(place)
        } else {
            if press?.moved == true, press?.holds == false { press = nil }
            for box in live { box.drift -= speed }
            (position, speed, isMoved) = (goal, 0, false)
        }
        target = goal
        boxes = [:]
        leaving = []
        for box in live { move(box, from: box.place - oldPosition + box.offset) }
        if hasBegun {
            ArtStore.shared.hurry()
            for item in items[inReach] { bringIn(item, from: oldPlaces[item.id].map { CGFloat($0) - oldPosition }) }
        } else if !new.isEmpty {
            hasBegun = true
            position = isCalm || first != nil ? target : target + min(5, CGFloat(new.count))
        }
        if let dropped = dropped { arrive(dropped) }
        needsLayout = true
        noteMiddle()
        wake()
    }

    private func wanted(in items: [ShelfItem]) -> String? {
        let place = Int(target.rounded())
        return isMoved ? middle : items.indices.contains(place) ? items[place].id : nil
    }

    private func nearest(to id: String, in old: [ShelfItem]) -> Int? {
        let order = all.contains { $0.id == id } ? all : old
        guard let here = order.firstIndex(where: { $0.id == id }) else { return nil }
        return order.indices.filter { places[order[$0].id] != nil }.min { abs($0 - here) < abs($1 - here) }.flatMap { places[order[$0].id] }
    }

    /// The place for a new app and the app that was dropped there take turns.
    private func isReplaced(_ id: String) -> Bool {
        id == Shelf.emptyID && places[Shelf.droppedID] != nil || id == Shelf.droppedID && places[Shelf.emptyID] != nil
    }

    private func move(_ box: GameBox, from away: CGFloat) {
        let id = box.item.id, place = places[id].map { CGFloat($0) }, isNear = places[id].map(inReach.contains) ?? false
        if isReplaced(id) { return box.layer.removeFromSuperlayer() }
        if box.out > 0.95 { // not seen yet, or no longer
            guard isNear, boxes[id] == nil else { return box.layer.removeFromSuperlayer() }
            boxes[id] = box
            box.item = items[Int(place!)]
            return start(box, from: nil)
        }
        if box.drift != 0 || box.rush != 0 {
            box.wait = min(box.wait, 0)
        } else if !box.isMoving {
            box.wait = isCalm ? 0 : min(8, abs(away)) * (place == nil ? 0.018 : 0.012)
        }
        if isNear, boxes[id] == nil, !isCalm || box.goal == 0 && abs(away - place! + position) < 0.01 {
            box.item = items[Int(place!)]
            (box.place, box.goal) = (place!, 0)
            boxes[id] = box
        } else {
            // It flies off, or it goes on along the row until it is out of the window.
            let slides = place != nil && box.goal == 0 && !isCalm
            box.place = position + (slides ? (place! < position ? -1 : 1) * CGFloat(Self.reach + 3) : away)
            if !slides { box.goal = 1 }
            box.isOut = false
            leaving.append(box)
        }
        box.offset = away - (box.place - position)
    }

    private func bringIn(_ item: ShelfItem, from away: CGFloat?) {
        guard boxes[item.id] == nil else { return }
        let box = make(item)
        if !isReplaced(item.id) { start(box, from: away) }
    }

    private func start(_ box: GameBox, from away: CGFloat?) {
        box.place = CGFloat(places[box.item.id] ?? 0)
        (box.offset, box.drift, box.goal, box.rush) = (0, 0, 0, 0)
        let edge = CGFloat(Self.reach + 3), distance = abs(box.place - position)
        if let away = away, !isCalm {
            box.offset = max(-edge, min(edge, away)) - (box.place - position)
            box.wait = distance * 0.012
        } else {
            box.out = 1
            box.wait = isCalm ? 0 : 0.05 + distance * 0.026
        }
    }

    private func tellNothing() {
        let isShown = items.isEmpty && !search.query.isEmpty
        if isShown { note.string = search.nothing }
        note.opacity = isShown ? 1 : 0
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

    /// The row follows the work, unless the search left that game out.
    private var isBusy: Bool { working.map { places[$0] != nil } ?? false }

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
            && turned == (isTurned ? 1 : 0) && leaving.isEmpty && boxes.values.allSatisfy { $0.isStill }
            && (!icon.isAway || current == nil || current!.isBlank)
    }

    private var current: GameBox? { middle.flatMap { boxes[$0] } }

    func advance(by dt: CGFloat) {
        CATransaction.begin()
        CATransaction.setDisableActions(true)
        defer { CATransaction.commit() }
        if !isMoved {
            if isCalm {
                for box in leaving { box.place += target - position }
                position = target
            }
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
        for box in boxes.values { place(box, dt: dt) }
        for box in leaving { place(box, dt: dt) }
        leaving.removeAll { box in
            guard box.goal == 1 ? box.out > 0.97 : abs(box.place - position + box.offset) > CGFloat(Self.reach + 1) || box.isStill else { return false }
            box.layer.removeFromSuperlayer()
            return true
        }
        actOut()
        icon.isWorking = working != nil && working == middle
        for _ in 0..<4 { icon.advance(by: dt / 4) }
        floor.advance(by: dt)
        draw()
    }

    private func noteMiddle() {
        guard !items.isEmpty else {
            guard middle != nil else { return }
            icon.leave(to: boxX, animated: !isCalm)
            middle = nil
            told.id = nil
            isPassing = false
            chosen(nil)
            if isTurned { turnedOver() }
            return
        }
        let item = items[max(0, min(items.count - 1, Int(position.rounded())))]
        guard item.id != middle else { return }
        if middle != nil { // whose box may be gone already
            current?.isOut = false
            icon.leave(to: position == target ? boxX : pose(position > target ? 1 : -1).x, animated: !isCalm)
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

    private var inReach: Range<Int> {
        let first = min(items.count, max(0, Int(position) - Self.reach + 1))
        return first..<max(first, min(items.count, Int(position) + Self.reach + 1))
    }

    private func makeBoxes() {
        let reach = inReach
        for item in items[reach] where boxes[item.id] == nil { _ = make(item) }
        for (id, box) in boxes where !reach.contains(Int(box.place)) && abs(box.place - position + box.offset) >= CGFloat(Self.reach) {
            box.layer.removeFromSuperlayer()
            boxes[id] = nil
        }
    }

    private func make(_ item: ShelfItem) -> GameBox {
        let box = GameBox(item)
        box.place = CGFloat(places[item.id] ?? 0)
        boxes[item.id] = box
        space.addSublayer(box.layer)
        box.load { [weak self] in self?.wake() }
        return box
    }

    private func place(_ box: GameBox, dt: CGFloat) {
        box.move(dt, isCalm: isCalm)
        box.rise = min(1, box.rise + dt * 2.4)
        let away = box.place - position + box.offset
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
        let up = 1 - pow(1 - box.rise, 3), out = max(0, min(1, box.out)), far = out * out, near = max(-1, min(1, away))
        var pose = GameBox.Pose(x: x, z: z, turn: turn, bottom: floorY - (1 - up) * boxHeight * 1.15,
                                shade: 0.42 * abs(near) + 0.045 * max(0, abs(away) - 1), rise: box.rise, hidden: hidden)
        if isCalm {
            pose.opacity = 1 - out
        } else if out > 0 {
            // Up, back and to its side, while it shows its front
            let side = near + box.lean * (1 - abs(near))
            pose.x += side * boxWidth * 0.9 * far
            pose.z -= 420 * far
            pose.lift = boxHeight * (0.12 * out + far)
            pose.turn += (side * 0.7 - turn) * out * (2 - out)
            pose.tilt = -side * 0.4 * far
            pose.lean = -0.35 * far
            let seen = max(0, min(1, (0.92 - out) / 0.47))
            pose.opacity = seen * seen * (3 - 2 * seen)
        }
        box.set(pose, size: CGSize(width: boxWidth, height: boxHeight))
    }

    /// The icon's part: it comes out of the box that stopped in the middle, and shows what became of the work on its game.
    private func actOut() {
        icon.home = iconHome
        icon.side = iconSide
        icon.width = 0...bounds.width
        icon.step = ChipFloor.height * floor.shown
        guard let box = current else { return floor.wanted = floor.isCalled ? 1 : 0 }
        let settled = abs(position - target) < 0.12 && !isMoved && Int(target.rounded()) == middle.flatMap { places[$0] }
            && abs(box.offset) < 0.12 && box.out < 0.03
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
        note.contentsScale = window?.backingScaleFactor ?? 2
        note.frame = CGRect(x: 40, y: (floorY + boxHeight / 2).rounded(), width: max(0, bounds.width - 80), height: 24)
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
            if !isBusy {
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
        } else if let place = place(at: point), !isBusy {
            if items[place].id == middle { if items[place].app != nil { turnedOver() } } else { move(to: CGFloat(place)) }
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
        guard !items.isEmpty, !isBusy else { return }
        let sideways = abs(event.scrollingDeltaX) > abs(event.scrollingDeltaY)
        let delta = sideways ? event.scrollingDeltaX : event.scrollingDeltaY
        if !event.hasPreciseScrollingDeltas {
            guard delta != 0 else { return }
            return move(to: target - (delta > 0 ? 1 : -1))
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
        move(to: (position + max(-6, min(6, speed * 0.16))).rounded())
    }

    override func keyDown(with event: NSEvent) {
        if event.keyCode == 53, !isTurned, !search.query.isEmpty { return search.clear() }
        guard !items.isEmpty, !isBusy, event.modifierFlags.intersection([.command, .control, .option]).isEmpty else { return super.keyDown(with: event) }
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
        if !search.query.isEmpty { search.before = wanted(in: items) }
        wake()
    }

    // MARK: VoiceOver

    override func accessibilityChildren() -> [Any]? {
        guard let window = window else { return [] }
        return items.enumerated().map { place, item in
            let element = ShelfElement { [weak self] in
                guard let self = self, let place = self.places[item.id] else { return }
                if self.middle == item.id { self.turnedOver() } else { self.move(to: CGFloat(place)) }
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
final class GameBox {
    var item: ShelfItem
    let layer = CATransformLayer()
    private let front = CALayer(), left = CALayer(), right = CALayer()
    private let mirroredFront = CALayer(), mirroredLeft = CALayer(), mirroredRight = CALayer()
    private let shades: [CALayer]
    private(set) var picture: Cutout?
    private(set) var glow: CGColor?
    var place: CGFloat = 0, offset: CGFloat = 0, drift: CGFloat = 0 // in the row, how far it is from there, and how fast
    var goal: CGFloat = 0, out: CGFloat = 0, rush: CGFloat = 0 // 1 where a box is gone, and again how far and how fast
    var wait: CGFloat = 0
    let lean: CGFloat // to which side it flies out of the middle
    var rise: CGFloat = 1, spread: CGFloat = 0
    var isArriving = false
    private(set) var isBlank = false // there is no picture of it
    private var art: BoxArt?
    var isPrinted: Bool { art?.left != nil }
    var isOut = false { didSet { if let art = art, isOut != oldValue { front.contents = (isOut ? art.left ?? art.front : art.front).contents } } }

    var isMoving: Bool { offset != 0 || drift != 0 || rush != 0 || out != 0 && out != 1 }
    var isStill: Bool { !isMoving && out == goal && rise == 1 && spread == 0 }

    func move(_ dt: CGFloat, isCalm: Bool) {
        if wait > -0.35 { wait -= dt }
        guard wait <= 0, out < 1 || goal == 1 || art != nil || isBlank || item.app == nil || wait <= -0.35 else { return }
        Self.spring(&offset, &drift, to: 0, pace: 11.4, dt: dt)
        Self.spring(&out, &rush, to: goal, pace: isCalm ? 14 : 9, dt: dt)
    }

    /// As far as a spring that doesn't swing gets in that time
    private static func spring(_ value: inout CGFloat, _ speed: inout CGFloat, to goal: CGFloat, pace: CGFloat, dt: CGFloat) {
        let left = value - goal, pull = speed + pace * left, rest = exp(-pace * dt)
        value = goal + (left + pull * dt) * rest
        speed = (speed - pace * pull * dt) * rest
        if abs(value - goal) < 0.002, abs(speed) < 0.02 { (value, speed) = (goal, 0) }
    }

    init(_ item: ShelfItem) {
        self.item = item
        lean = item.id.utf8.reduce(0) { $0 &+ Int($1) } % 2 == 0 ? 0.5 : -0.5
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

    struct Pose: Equatable {
        var x: CGFloat, z: CGFloat, turn: CGFloat, bottom: CGFloat, shade: CGFloat, rise: CGFloat, hidden: Bool
        var lift: CGFloat = 0, tilt: CGFloat = 0, lean: CGFloat = 0, opacity: CGFloat = 1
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

    func set(_ new: Pose, size: CGSize) {
        fit(size)
        guard new != pose else { return }
        let isEmpty = item.app == nil, turn = new.turn, shade = new.shade, lifted = pose?.lift ?? 0
        pose = new
        layer.isHidden = new.hidden
        layer.position = CGPoint(x: new.x, y: new.bottom + new.lift)
        layer.zPosition = new.z
        var turned = CATransform3DMakeRotation(turn, 0, 1, 0)
        if new.lift > 0 { // around its middle
            turned = CATransform3DConcat(CATransform3DMakeTranslation(0, -size.height / 2, 0), turned)
            turned = CATransform3DConcat(turned, CATransform3DMakeRotation(new.lean, 1, 0, 0))
            turned = CATransform3DConcat(turned, CATransform3DMakeRotation(new.tilt, 0, 0, 1))
            turned = CATransform3DConcat(turned, CATransform3DMakeTranslation(0, size.height / 2, 0))
        }
        layer.transform = turned
        if new.lift != lifted { for part in [mirroredFront, mirroredLeft, mirroredRight] { part.position.y = -size.height * BoxArt.mirrored / 2 - 2 * new.lift } }
        for (part, mirrored, side) in [(left, mirroredLeft, -1), (right, mirroredRight, 1)] as [(CALayer, CALayer, CGFloat)] {
            part.isHidden = isEmpty || turn * side >= 0
            mirrored.isHidden = part.isHidden
        }
        for (part, dark) in zip([front, left, right], shades) { dark.opacity = isEmpty ? 0 : Float(min(0.85, part === front ? shade : shade * 0.5)) }
        for part in [mirroredFront, mirroredLeft, mirroredRight] { part.opacity = Float(max(0, 1 - shade) * min(1, max(0, rise)) * max(0, 1 - 3 * new.lift / size.height)) }
        layer.opacity = Float(new.opacity * (isEmpty ? 1 - 0.5 * min(1, shade) : 1))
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
