import AppKit

/// The 32Silicon chip that a patched game stands on, and the lines that run out from it over the floor
final class ChipFloor {
    let ground = CATransformLayer() // the lines, below the boxes
    let layer = CATransformLayer() // the chip, in front of them
    private let chip = CALayer(), edge = CALayer(), light = CALayer()
    private let lines = CAShapeLayer(), pulse = CAShapeLayer()
    private(set) var shown: CGFloat = 0
    var wanted: CGFloat = 0
    var isCalled = false // something is held over the window
    private var glow: CGFloat = 0, time: CGFloat = 0

    static let height: CGFloat = 7
    private static let flat = CATransform3DMakeRotation(-82 * .pi / 180, 1, 0, 0)

    init() {
        let picture = Self.picture()
        for (layer, dark) in [(edge, true), (chip, false)] {
            layer.contents = picture
            layer.bounds = CGRect(x: 0, y: 0, width: 1, height: 1)
            if dark { layer.opacity = 0.55 }
        }
        light.contents = Self.halo()
        lines.path = Self.circuit()
        pulse.path = lines.path
        for (line, color, width) in [(lines, NSColor(srgbRed: 0.5, green: 0.55, blue: 1, alpha: 1), CGFloat(1.5)),
                                     (pulse, NSColor(srgbRed: 1, green: 0.62, blue: 0.5, alpha: 1), CGFloat(3))] {
            line.bounds = CGRect(x: -500, y: -300, width: 1000, height: 600)
            line.fillColor = nil
            line.strokeColor = color.cgColor
            line.lineWidth = width
            line.lineCap = .round
            line.lineJoin = .round
        }
        pulse.strokeEnd = 0
        for part in [lines, pulse] { ground.addSublayer(part) }
        for part in [light, edge, chip] { layer.addSublayer(part) }
        draw(at: .zero, side: 1)
    }

    var isStill: Bool { abs(shown - wanted) < 0.002 && glow < 0.004 && !isCalled }

    /// Something came down on it.
    func strike(_ impact: CGFloat) {
        guard wanted == 1 else { return }
        glow = min(1, max(glow, impact / 1300))
        guard impact > 700 else { return }
        let start = CABasicAnimation(keyPath: "strokeStart"), end = CABasicAnimation(keyPath: "strokeEnd")
        start.fromValue = -0.25
        start.toValue = 1
        end.fromValue = 0
        end.toValue = 1.25
        let run = CAAnimationGroup()
        run.animations = [start, end]
        run.duration = 0.75
        run.timingFunction = CAMediaTimingFunction(name: .easeOut)
        pulse.add(run, forKey: "run")
    }

    func jump() { shown = wanted }

    func advance(by dt: CGFloat) {
        time += dt
        shown += (wanted - shown) * min(1, dt * 9)
        let least: CGFloat = isCalled ? 0.55 + 0.3 * sin(time * 7) : 0
        glow = max(least, glow - dt * 1.1)
    }

    func draw(at place: CGPoint, side: CGFloat) {
        let away = (1 - shown) * side * 3.2
        chip.bounds.size = CGSize(width: side, height: side)
        edge.bounds.size = chip.bounds.size
        light.bounds.size = CGSize(width: side * 2.6, height: side * 2.6)
        for (part, height) in [(light, 0.5), (edge, 2), (chip, Self.height - 1)] as [(CALayer, CGFloat)] {
            part.position = CGPoint(x: place.x + away, y: place.y + height)
            part.transform = Self.flat
        }
        for line in [lines, pulse] {
            line.position = place
            line.transform = CATransform3DScale(Self.flat, side / 130, side / 130, 1)
        }
        chip.opacity = Float(min(1, shown * 1.6))
        edge.opacity = chip.opacity * 0.5
        light.opacity = Float((0.22 + 0.78 * glow) * shown)
        lines.opacity = Float((0.13 + 0.4 * glow) * shown)
    }

    private static func picture() -> CGImage? {
        guard let canvas = BoxArt.canvas(400, 400) else { return nil }
        canvas.setFillColor(CGColor(srgbRed: 0.93, green: 0.92, blue: 1, alpha: 1))
        for index in 0..<8 {
            let along = 86 + CGFloat(index) * 32.6
            for pin in [CGRect(x: along - 8, y: 14, width: 16, height: 372), CGRect(x: 14, y: along - 8, width: 372, height: 16)] {
                canvas.addPath(CGPath(roundedRect: pin, cornerWidth: 8, cornerHeight: 8, transform: nil))
            }
        }
        canvas.fillPath()
        canvas.addPath(CGPath(roundedRect: CGRect(x: 50, y: 50, width: 300, height: 300), cornerWidth: 58, cornerHeight: 58, transform: nil))
        canvas.clip()
        let colors = [CGColor(srgbRed: 0.25, green: 0.45, blue: 1, alpha: 1), CGColor(srgbRed: 0.62, green: 0.36, blue: 0.95, alpha: 1),
                      CGColor(srgbRed: 1, green: 0.55, blue: 0.42, alpha: 1)] as CFArray
        if let gradient = CGGradient(colorsSpace: nil, colors: colors, locations: [0, 0.5, 1]) {
            canvas.drawLinearGradient(gradient, start: CGPoint(x: 50, y: 350), end: CGPoint(x: 350, y: 50), options: [])
        }
        return canvas.makeImage()
    }

    private static func halo() -> CGImage? {
        guard let canvas = BoxArt.canvas(256, 256) else { return nil }
        let colors = [CGColor(srgbRed: 0.62, green: 0.5, blue: 1, alpha: 0.75), CGColor(srgbRed: 0.45, green: 0.35, blue: 1, alpha: 0)] as CFArray
        if let gradient = CGGradient(colorsSpace: nil, colors: colors, locations: [0, 1]) {
            canvas.drawRadialGradient(gradient, startCenter: CGPoint(x: 128, y: 128), startRadius: 0,
                                      endCenter: CGPoint(x: 128, y: 128), endRadius: 128, options: [])
        }
        return canvas.makeImage()
    }

    /// Out from the chip's four sides, with a bend of 45 degrees and a pad at the end
    private static func circuit() -> CGPath {
        let path = CGMutablePath()
        for side in 0..<4 {
            let turn = CGAffineTransform(rotationAngle: CGFloat(side) * .pi / 2)
            let sideways = side % 2 == 0
            for pin in -3...3 {
                let along = CGFloat(pin) * 11, spread = CGFloat(pin) * (sideways ? 26 : 34)
                let first = 78 + CGFloat(3 - abs(pin)) * 14, last = sideways ? 330 + CGFloat((pin * 5 + 20) % 7) * 22 : 190 + CGFloat((pin * 3 + 12) % 5) * 16
                let bend = CGPoint(x: first + abs(spread - along), y: spread)
                path.move(to: CGPoint(x: 62, y: along), transform: turn)
                path.addLine(to: CGPoint(x: first, y: along), transform: turn)
                path.addLine(to: bend, transform: turn)
                path.addLine(to: CGPoint(x: last, y: spread), transform: turn)
                path.addEllipse(in: CGRect(x: last, y: spread - 5, width: 10, height: 10), transform: turn)
            }
        }
        return path
    }
}
