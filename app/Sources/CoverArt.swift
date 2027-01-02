import AppKit
import ImageIO
import IOSurface

/// A picture in memory that the window server shares. A layer takes it at once, where it would copy an image on the main thread.
struct Picture {
    let contents: Any
    let width: Int
    let height: Int

    init(_ image: CGImage) {
        (width, height) = (image.width, image.height)
        let shape: [IOSurfacePropertyKey: Any] = [.width: width, .height: height, .bytesPerElement: 4, .pixelFormat: kCVPixelFormatType_32BGRA]
        guard let surface = IOSurface(properties: shape), let sRGB = CGColorSpace(name: CGColorSpace.sRGB) else {
            contents = image
            return
        }
        surface.lock(options: [], seed: nil)
        defer { surface.unlock(options: [], seed: nil) }
        guard let canvas = CGContext(data: surface.baseAddress, width: width, height: height, bitsPerComponent: 8, bytesPerRow: surface.bytesPerRow,
                                     space: sRGB, bitmapInfo: BoxArt.format), let colors = sRGB.copyPropertyList() else {
            contents = image
            return
        }
        canvas.setBlendMode(.copy)
        canvas.draw(image, in: CGRect(x: 0, y: 0, width: width, height: height))
        IOSurfaceSetValue(unsafeBitCast(surface, to: IOSurfaceRef.self), kIOSurfaceColorSpace, colors)
        contents = surface
    }
}

/// The box that stands for a game or an app, and what the floor mirrors of it
struct BoxArt {
    let front: Picture
    let left: Picture? // the front of a box that shows the icon, once the icon has left it
    let spine: Picture
    let mirroredFront: Picture
    let mirroredSpine: Picture
    let icon: Cutout
    let glow: CGColor

    static let shape = CGSize(width: 2, height: 3)
    static let thickness: CGFloat = 0.11 // of the width
    static let mirrored: CGFloat = 0.5 // of the height
    static let printed = CGRect(x: 75.0 / 480, y: 60.0 / 720, width: 330.0 / 480, height: 330.0 / 720) // where that icon is

    init?(app: URL, title: String) {
        let cover = SteamCovers.file(for: app).flatMap { BoxArt.load($0, longest: 720) }
        guard let icon = app.pathExtension == "app" || cover == nil ? AppPicture.icon(of: app) : AppPicture.cut(from: cover!), let cutout = Cutout(icon),
              let front = cover.flatMap(BoxArt.fill) ?? BoxArt.print(icon, title: title, isThere: true),
              let color = BoxArt.average(front), let spine = BoxArt.spine(title, color: color),
              let mirroredFront = BoxArt.mirror(front), let mirroredSpine = BoxArt.mirror(spine) else { return nil }
        self.icon = cutout
        self.front = Picture(front)
        left = cover == nil ? BoxArt.print(icon, title: title, isThere: false).map(Picture.init) : nil
        self.spine = Picture(spine)
        self.mirroredFront = Picture(mirroredFront)
        self.mirroredSpine = Picture(mirroredSpine)
        glow = NSColor(hue: color.hueComponent, saturation: min(1, color.saturationComponent * 1.3),
                       brightness: max(0.35, min(0.7, color.brightnessComponent * 1.2)), alpha: 1).cgColor
    }

    /// The order of bytes that Core Animation takes without converting it
    static let format = CGImageAlphaInfo.premultipliedFirst.rawValue | CGBitmapInfo.byteOrder32Little.rawValue

    static func canvas(_ width: Int, _ height: Int) -> CGContext? {
        CGContext(data: nil, width: width, height: height, bitsPerComponent: 8, bytesPerRow: 0,
                  space: CGColorSpace(name: CGColorSpace.sRGB)!, bitmapInfo: format)
    }

    private static func load(_ file: URL, longest: Int) -> CGImage? {
        guard let source = CGImageSourceCreateWithURL(file as CFURL, nil) else { return nil }
        return CGImageSourceCreateThumbnailAtIndex(source, 0, [
            kCGImageSourceCreateThumbnailFromImageAlways: true, kCGImageSourceThumbnailMaxPixelSize: longest,
        ] as CFDictionary)
    }

    private static func fill(_ picture: CGImage) -> CGImage? {
        guard let canvas = canvas(480, 720) else { return nil }
        let scale = max(480 / CGFloat(picture.width), 720 / CGFloat(picture.height))
        let size = CGSize(width: CGFloat(picture.width) * scale, height: CGFloat(picture.height) * scale)
        canvas.interpolationQuality = .high
        canvas.draw(picture, in: CGRect(x: (480 - size.width) / 2, y: (720 - size.height) / 2, width: size.width, height: size.height))
        shine(canvas)
        return canvas.makeImage()
    }

    /// For an app without a cover: its title and its icon, or the hole that the icon left, on the icon's colours
    private static func print(_ icon: CGImage, title: String, isThere: Bool) -> CGImage? {
        guard let small = canvas(3, 4), let canvas = canvas(480, 720) else { return nil }
        small.setFillColor(CGColor(red: 0.2, green: 0.2, blue: 0.32, alpha: 1))
        small.fill(CGRect(x: 0, y: 0, width: 3, height: 4))
        small.interpolationQuality = .high
        small.draw(icon, in: CGRect(x: -1, y: -1, width: 5, height: 6))
        guard let colors = small.data?.assumingMemoryBound(to: UInt8.self) else { return nil }
        let color = { (row: Int) in
            CGColor(srgbRed: CGFloat(colors[row * small.bytesPerRow + 6]) / 255 * 0.8, green: CGFloat(colors[row * small.bytesPerRow + 5]) / 255 * 0.8,
                    blue: CGFloat(colors[row * small.bytesPerRow + 4]) / 255 * 0.8, alpha: 1)
        }
        if let ground = CGGradient(colorsSpace: nil, colors: [color(0), color(3)] as CFArray, locations: [0, 1]) {
            canvas.drawLinearGradient(ground, start: CGPoint(x: 0, y: 720), end: CGPoint(x: 120, y: 0), options: .drawsAfterEndLocation)
        }
        let place = CGRect(x: printed.minX * 480, y: printed.minY * 720, width: printed.width * 480, height: printed.height * 720)
        let halo = [CGColor(gray: 1, alpha: 0.28), CGColor(gray: 1, alpha: 0)] as CFArray
        if let light = CGGradient(colorsSpace: nil, colors: halo, locations: [0, 1]) {
            let middle = CGPoint(x: place.midX, y: place.midY)
            canvas.drawRadialGradient(light, startCenter: middle, startRadius: 0, endCenter: middle, endRadius: 300, options: [])
        }
        let scale = place.width / CGFloat(max(icon.width, icon.height))
        let size = CGSize(width: CGFloat(icon.width) * scale, height: CGFloat(icon.height) * scale)
        let frame = CGRect(x: place.midX - size.width / 2, y: place.minY, width: size.width, height: size.height)
        canvas.interpolationQuality = .high
        canvas.saveGState()
        if isThere {
            canvas.setShadow(offset: CGSize(width: 0, height: -10), blur: 30, color: CGColor(gray: 0, alpha: 0.6))
            canvas.draw(icon, in: frame)
        } else if let shape = shape(of: icon) {
            canvas.clip(to: frame, mask: shape)
            canvas.setFillColor(CGColor(gray: 0, alpha: 0.72))
            canvas.fill(frame)
        }
        canvas.restoreGState()
        canvas.saveGState()
        canvas.setShadow(offset: CGSize(width: 0, height: -3), blur: 8, color: CGColor(gray: 0, alpha: 0.5))
        write(title, on: canvas, in: CGRect(x: 36, y: 420, width: 408, height: 268), size: 92, lines: true)
        canvas.restoreGState()
        shine(canvas)
        return canvas.makeImage()
    }

    private static func shape(of icon: CGImage) -> CGImage? {
        guard let canvas = CGContext(data: nil, width: icon.width, height: icon.height, bitsPerComponent: 8, bytesPerRow: icon.width,
                                     space: CGColorSpaceCreateDeviceGray(), bitmapInfo: CGImageAlphaInfo.none.rawValue) else { return nil }
        let all = CGRect(x: 0, y: 0, width: icon.width, height: icon.height)
        guard let alpha = CGContext(data: nil, width: icon.width, height: icon.height, bitsPerComponent: 8, bytesPerRow: icon.width,
                                    space: CGColorSpaceCreateDeviceGray(), bitmapInfo: CGImageAlphaInfo.alphaOnly.rawValue) else { return nil }
        alpha.draw(icon, in: all)
        guard let from = alpha.data, let to = canvas.data else { return nil }
        memcpy(to, from, icon.width * icon.height)
        return canvas.makeImage()
    }

    private static func write(_ title: String, on canvas: CGContext, in rect: CGRect, size: CGFloat, lines: Bool) {
        let style = NSMutableParagraphStyle()
        style.lineBreakMode = lines ? .byWordWrapping : .byTruncatingTail
        style.lineHeightMultiple = 0.92
        var size = size
        var text = NSAttributedString()
        repeat {
            text = NSAttributedString(string: title, attributes: [
                .font: NSFont.systemFont(ofSize: size, weight: .heavy), .foregroundColor: NSColor.white, .paragraphStyle: style,
            ])
            size -= 4
        } while lines && size > 28 && !fits(text, rect.size)
        NSGraphicsContext.saveGraphicsState()
        NSGraphicsContext.current = NSGraphicsContext(cgContext: canvas, flipped: false)
        text.draw(with: rect, options: [.usesLineFragmentOrigin, .truncatesLastVisibleLine])
        NSGraphicsContext.restoreGraphicsState()
    }

    private static func fits(_ text: NSAttributedString, _ size: CGSize) -> Bool {
        let longest = text.string.split(separator: " ").map { word in
            NSAttributedString(string: String(word), attributes: text.attributes(at: 0, effectiveRange: nil)).size().width
        }.max() ?? 0
        return longest <= size.width
            && text.boundingRect(with: CGSize(width: size.width, height: 10_000), options: .usesLineFragmentOrigin).height <= size.height
    }

    private static func shine(_ canvas: CGContext) {
        let colors = [CGColor(gray: 1, alpha: 0.16), CGColor(gray: 1, alpha: 0)] as CFArray
        if let light = CGGradient(colorsSpace: nil, colors: colors, locations: [0, 1]) {
            canvas.drawLinearGradient(light, start: CGPoint(x: 0, y: 720), end: CGPoint(x: 220, y: 330), options: [])
        }
        canvas.setStrokeColor(CGColor(gray: 1, alpha: 0.18))
        canvas.stroke(CGRect(x: 1, y: 1, width: 478, height: 718), width: 2)
    }

    private static func spine(_ title: String, color: NSColor) -> CGImage? {
        guard let canvas = canvas(54, 720) else { return nil }
        canvas.setFillColor(NSColor(hue: color.hueComponent, saturation: color.saturationComponent,
                                    brightness: min(0.5, color.brightnessComponent * 0.6), alpha: 1).cgColor)
        canvas.fill(CGRect(x: 0, y: 0, width: 54, height: 720))
        canvas.setFillColor(CGColor(gray: 1, alpha: 0.12))
        canvas.fill(CGRect(x: 0, y: 0, width: 2, height: 720))
        canvas.translateBy(x: 0, y: 720)
        canvas.rotate(by: -.pi / 2)
        write(title, on: canvas, in: CGRect(x: 28, y: 11, width: 664, height: 34), size: 27, lines: false)
        return canvas.makeImage()
    }

    private static func mirror(_ picture: CGImage) -> CGImage? {
        let height = Int(CGFloat(picture.height) * mirrored)
        guard let canvas = canvas(picture.width, height),
              let fade = CGGradient(colorsSpace: nil, colors: [CGColor(gray: 0, alpha: 0.34), CGColor(gray: 0, alpha: 0)] as CFArray,
                                    locations: [0, 1]) else { return nil }
        canvas.saveGState()
        canvas.translateBy(x: 0, y: CGFloat(height))
        canvas.scaleBy(x: 1, y: -1)
        canvas.draw(picture, in: CGRect(x: 0, y: 0, width: picture.width, height: picture.height))
        canvas.restoreGState()
        canvas.setBlendMode(.destinationIn)
        canvas.drawLinearGradient(fade, start: CGPoint(x: 0, y: height), end: .zero, options: [.drawsAfterEndLocation])
        return canvas.makeImage()
    }

    private static func average(_ picture: CGImage) -> NSColor? {
        guard let canvas = canvas(1, 1) else { return nil }
        canvas.interpolationQuality = .medium
        canvas.draw(picture, in: CGRect(x: 0, y: 0, width: 1, height: 1))
        guard let bytes = canvas.data?.assumingMemoryBound(to: UInt8.self) else { return nil }
        return NSColor(srgbRed: CGFloat(bytes[2]) / 255, green: CGFloat(bytes[1]) / 255, blue: CGFloat(bytes[0]) / 255, alpha: 1)
    }
}

/// An icon, and the same with its shadow, which is drawn once instead of in every frame
struct Cutout {
    let plain: Picture
    let shaded: Picture

    init?(_ picture: CGImage?) {
        guard let picture = picture else { return nil }
        let side = CGFloat(max(picture.width, picture.height)), rim = Int(side * 0.17)
        guard let canvas = BoxArt.canvas(picture.width + 2 * rim, picture.height + 2 * rim) else { return nil }
        canvas.setShadow(offset: CGSize(width: 0, height: -side * 0.024), blur: side * 0.12, color: CGColor(gray: 0, alpha: 0.45))
        canvas.draw(picture, in: CGRect(x: rim, y: rim, width: picture.width, height: picture.height))
        guard let shaded = canvas.makeImage() else { return nil }
        plain = Picture(picture)
        self.shaded = Picture(shaded)
    }
}

/// An app's icon, without the empty rim around it, so that it can stand on something
enum AppPicture {
    private static let side = 384

    static func icon(of app: URL) -> CGImage? {
        guard let canvas = BoxArt.canvas(side, side) else { return nil }
        let image = drawn(for: app) ?? NSWorkspace.shared.icon(forFile: app.path)
        NSGraphicsContext.saveGraphicsState()
        NSGraphicsContext.current = NSGraphicsContext(cgContext: canvas, flipped: false)
        NSGraphicsContext.current?.imageInterpolation = .high
        let size = image.size, scale = CGFloat(side) / max(size.width, size.height, 1)
        image.draw(in: NSRect(x: (CGFloat(side) - size.width * scale) / 2, y: (CGFloat(side) - size.height * scale) / 2,
                              width: size.width * scale, height: size.height * scale))
        NSGraphicsContext.restoreGraphicsState()
        return trimmed(canvas)
    }

    /// The icon as it was drawn: macOS puts older ones on a tile.
    static func drawn(for app: URL) -> NSImage? {
        guard let name = BundleInfo(app)?.plist["CFBundleIconFile"] as? String, !name.isEmpty else { return nil }
        let file = app.appendingPathComponent("Contents/Resources").appendingPathComponent(name)
        guard let image = NSImage(contentsOf: file.pathExtension.isEmpty ? file.appendingPathExtension("icns") : file) else { return nil }
        let largest = image.representations.map { $0.pixelsWide }.max() ?? 0
        return largest >= 48 ? image : nil
    }

    /// For a game that is no app, a piece of its cover
    static func cut(from cover: CGImage) -> CGImage? {
        let width = CGFloat(cover.width), side = CGFloat(Self.side)
        guard let canvas = BoxArt.canvas(Self.side, Self.side),
              let piece = cover.cropping(to: CGRect(x: 0, y: CGFloat(cover.height) * 0.12, width: width, height: width)) else { return nil }
        canvas.addPath(CGPath(roundedRect: CGRect(x: 0, y: 0, width: side, height: side), cornerWidth: side * 0.22, cornerHeight: side * 0.22, transform: nil))
        canvas.clip()
        canvas.interpolationQuality = .high
        canvas.draw(piece, in: CGRect(x: 0, y: 0, width: side, height: side))
        return canvas.makeImage()
    }

    private static func trimmed(_ canvas: CGContext) -> CGImage? {
        guard let image = canvas.makeImage(), let bytes = canvas.data?.assumingMemoryBound(to: UInt8.self) else { return nil }
        var left = side, right = -1, top = side, bottom = -1
        for y in 0..<side {
            for x in 0..<side where bytes[y * canvas.bytesPerRow + x * 4 + 3] > 110 {
                left = min(left, x)
                right = max(right, x)
                top = min(top, y)
                bottom = max(bottom, y)
            }
        }
        guard right - left > 20, bottom - top > 20 else { return image }
        return image.cropping(to: CGRect(x: left, y: top, width: right - left + 1, height: bottom - top + 1))
    }
}

/// The covers that Steam keeps on this Mac for its library
enum SteamCovers {
    private static let names = ["library_600x900.jpg", "library_capsule.jpg"]

    static func file(for app: URL) -> URL? {
        guard let (directory, steamapps) = SteamLibrary.installation(of: app.appendingPathComponent("Contents")) else { return nil }
        let cache = SteamLibrary.root.appendingPathComponent("appcache/librarycache"), files = FileManager.default
        for id in SteamLibrary.appIDs(installedIn: directory.lastPathComponent, of: steamapps) {
            let folder = cache.appendingPathComponent(String(id))
            let places = [folder] + ((try? files.contentsOfDirectory(atPath: folder.path)) ?? []).sorted().map(folder.appendingPathComponent)
            for name in names {
                let found = places.map { $0.appendingPathComponent(name) } + [cache.appendingPathComponent("\(id)_\(name)")]
                if let file = found.first(where: { files.fileExists(atPath: $0.path) }) { return file }
            }
        }
        return nil
    }
}

/// Makes the boxes in the background and keeps the latest ones.
final class ArtStore {
    static let shared = ArtStore()
    private final class Kept { let art: BoxArt; init(_ art: BoxArt) { self.art = art } }
    private let kept = NSCache<NSString, Kept>()
    private var waiting: [String: [(BoxArt?) -> Void]] = [:]
    private let queue = OperationQueue()

    private init() {
        kept.countLimit = 60
        queue.maxConcurrentOperationCount = 3
        queue.qualityOfService = .userInitiated
    }

    func ready(_ app: URL) -> BoxArt? { kept.object(forKey: app.path as NSString)?.art }

    /// What is asked for from now on comes first.
    func hurry() { for work in queue.operations { work.queuePriority = .low } }

    func box(for app: URL, title: String, done: @escaping (BoxArt?) -> Void) {
        if let art = ready(app) { return done(art) }
        waiting[app.path, default: []].append(done)
        guard waiting[app.path]?.count == 1 else { return }
        queue.addOperation {
            let art = autoreleasepool { BoxArt(app: app, title: title) }
            DispatchQueue.main.async {
                if let art = art { self.kept.setObject(Kept(art), forKey: app.path as NSString) }
                self.waiting.removeValue(forKey: app.path)?.forEach { $0(art) }
            }
        }
    }
}
