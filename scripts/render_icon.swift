import AppKit
import Foundation

// Renders the Diskhopper vector logo, README logo PNG, and macOS AppIcon.icns.
// Usage: swift scripts/render_icon.swift  (from repository root)

func nsColor(_ hex: UInt32, alpha: CGFloat = 1.0) -> NSColor {
    let r = CGFloat((hex >> 16) & 0xFF) / 255.0
    let g = CGFloat((hex >> 8) & 0xFF) / 255.0
    let b = CGFloat(hex & 0xFF) / 255.0
    return NSColor(srgbRed: r, green: g, blue: b, alpha: alpha)
}

func renderIcon(px: Int) -> NSBitmapImageRep {
    let rep = NSBitmapImageRep(
        bitmapDataPlanes: nil,
        pixelsWide: px,
        pixelsHigh: px,
        bitsPerSample: 8,
        samplesPerPixel: 4,
        hasAlpha: true,
        isPlanar: false,
        colorSpaceName: .deviceRGB,
        bytesPerRow: 0,
        bitsPerPixel: 0
    )!
    rep.size = NSSize(width: px, height: px)

    NSGraphicsContext.saveGraphicsState()
    let ctx = NSGraphicsContext(bitmapImageRep: rep)!
    NSGraphicsContext.current = ctx
    ctx.cgContext.scaleBy(x: CGFloat(px) / 1024.0, y: CGFloat(px) / 1024.0)
    ctx.cgContext.interpolationQuality = .high

    // Squircle plate with soft outer shadow
    let plateRect = NSRect(x: 96, y: 96, width: 832, height: 832)
    let platePath = NSBezierPath(roundedRect: plateRect, xRadius: 186, yRadius: 186)

    NSGraphicsContext.saveGraphicsState()
    let shadow = NSShadow()
    shadow.shadowColor = nsColor(0x000000, alpha: 0.30)
    shadow.shadowBlurRadius = 32
    shadow.shadowOffset = NSSize(width: 0, height: -14)
    shadow.set()
    nsColor(0x0F766E).setFill()
    platePath.fill()
    NSGraphicsContext.restoreGraphicsState()

    NSGraphicsContext.saveGraphicsState()
    platePath.addClip()
    let gradient = NSGradient(colors: [
        nsColor(0x34D399),
        nsColor(0x10B981),
        nsColor(0x0D9488),
        nsColor(0x0F766E),
    ])!
    gradient.draw(in: platePath, angle: -45)

    // Subtle top glow
    let glow = NSGradient(colors: [
        nsColor(0xFFFFFF, alpha: 0.18),
        nsColor(0xFFFFFF, alpha: 0.0),
    ])!
    glow.draw(in: NSBezierPath(ovalIn: NSRect(x: -60, y: 560, width: 1140, height: 660)),
              relativeCenterPosition: NSPoint(x: 0, y: -0.2))

    // Inner rim highlight
    let rim = NSBezierPath(roundedRect: plateRect.insetBy(dx: 4, dy: 4),
                           xRadius: 182, yRadius: 182)
    rim.lineWidth = 5
    nsColor(0xFFFFFF, alpha: 0.20).setStroke()
    rim.stroke()
    NSGraphicsContext.restoreGraphicsState()

    // Hard-drive platter (with soft drop shadow)
    NSGraphicsContext.saveGraphicsState()
    let symShadow = NSShadow()
    symShadow.shadowColor = nsColor(0x064E3B, alpha: 0.32)
    symShadow.shadowBlurRadius = 18
    symShadow.shadowOffset = NSSize(width: 0, height: -10)
    symShadow.set()

    let body = NSBezierPath()
    body.move(to: NSPoint(x: 300, y: 340))
    body.line(to: NSPoint(x: 300, y: 286))
    body.curve(to: NSPoint(x: 724, y: 286),
               controlPoint1: NSPoint(x: 300, y: 200),
               controlPoint2: NSPoint(x: 724, y: 200))
    body.line(to: NSPoint(x: 724, y: 340))
    body.curve(to: NSPoint(x: 300, y: 340),
               controlPoint1: NSPoint(x: 724, y: 426),
               controlPoint2: NSPoint(x: 300, y: 426))
    body.close()
    nsColor(0xCBD5E1).setFill()
    body.fill()

    let topEllipse = NSBezierPath(ovalIn: NSRect(x: 300, y: 282, width: 424, height: 116))
    nsColor(0xFFFFFF).setFill()
    topEllipse.fill()

    let ring = NSBezierPath(ovalIn: NSRect(x: 392, y: 304, width: 240, height: 70))
    ring.lineWidth = 8
    nsColor(0x99F6E4).setStroke()
    ring.stroke()

    let hub = NSBezierPath(ovalIn: NSRect(x: 470, y: 322, width: 84, height: 32))
    nsColor(0x0F766E).setFill()
    hub.fill()
    NSGraphicsContext.restoreGraphicsState()

    // Hop arc: liftoff up out of the platter, arcing to a 45-degree up-right tangent
    NSGraphicsContext.saveGraphicsState()
    let arcShadow = NSShadow()
    arcShadow.shadowColor = nsColor(0x064E3B, alpha: 0.28)
    arcShadow.shadowBlurRadius = 16
    arcShadow.shadowOffset = NSSize(width: 0, height: -8)
    arcShadow.set()

    let p3 = NSPoint(x: 640, y: 720)
    let arc = NSBezierPath()
    arc.move(to: NSPoint(x: 380, y: 375))
    arc.curve(to: p3,
              controlPoint1: NSPoint(x: 355, y: 620),
              controlPoint2: NSPoint(x: 540, y: 620))
    arc.lineWidth = 52
    arc.lineCapStyle = .round
    nsColor(0xFFFFFF).setStroke()
    arc.stroke()

    // Arrowhead aligned with tangent u = (sqrt(2)/2, sqrt(2)/2)
    let u = NSPoint(x: 0.70710678, y: 0.70710678)
    let n = NSPoint(x: -0.70710678, y: 0.70710678)
    let tip = NSPoint(x: p3.x + u.x * 95, y: p3.y + u.y * 95)
    let base = NSPoint(x: p3.x - u.x * 12, y: p3.y - u.y * 12)
    let wingL = NSPoint(x: base.x + n.x * 72, y: base.y + n.y * 72)
    let wingR = NSPoint(x: base.x - n.x * 72, y: base.y - n.y * 72)

    let arrow = NSBezierPath()
    arrow.move(to: tip)
    arrow.line(to: wingL)
    arrow.line(to: wingR)
    arrow.close()
    arrow.lineJoinStyle = .round
    arrow.lineCapStyle = .round
    arrow.lineWidth = 28
    nsColor(0xFFFFFF).setFill()
    arrow.fill()
    arrow.stroke()
    NSGraphicsContext.restoreGraphicsState()

    // Hop bounce marks on the left
    NSGraphicsContext.saveGraphicsState()
    nsColor(0xFFFFFF, alpha: 0.88).setStroke()
    let dash1 = NSBezierPath()
    dash1.move(to: NSPoint(x: 252, y: 476))
    dash1.line(to: NSPoint(x: 296, y: 476))
    dash1.lineWidth = 24
    dash1.lineCapStyle = .round
    dash1.stroke()

    let dash2 = NSBezierPath()
    dash2.move(to: NSPoint(x: 236, y: 546))
    dash2.line(to: NSPoint(x: 288, y: 546))
    dash2.lineWidth = 24
    dash2.lineCapStyle = .round
    dash2.stroke()
    NSGraphicsContext.restoreGraphicsState()

    ctx.flushGraphics()
    NSGraphicsContext.restoreGraphicsState()
    return rep
}

func writePNG(_ rep: NSBitmapImageRep, to path: String) throws {
    guard let png = rep.representation(using: .png, properties: [.compressionFactor: 0.9]) else {
        throw NSError(domain: "DiskhopperIcon", code: 1)
    }
    try png.write(to: URL(fileURLWithPath: path))
}

let fm = FileManager.default
let root = fm.currentDirectoryPath

try fm.createDirectory(atPath: "\(root)/assets/brand", withIntermediateDirectories: true)
try writePNG(renderIcon(px: 512), to: "\(root)/assets/brand/logo.png")

let resDir = "\(root)/macos/Sources/DiskhopperApp/Resources"
try fm.createDirectory(atPath: resDir, withIntermediateDirectories: true)
try writePNG(renderIcon(px: 256), to: "\(resDir)/logo.png")

// Clean up any stale iconset from earlier runs in the repo tree.
try? fm.removeItem(atPath: "\(root)/assets/brand/AppIcon.iconset")

let iconset = fm.temporaryDirectory
    .appendingPathComponent("diskhopper-AppIcon-\(UUID().uuidString).iconset").path
defer { try? fm.removeItem(atPath: iconset) }
try fm.createDirectory(atPath: iconset, withIntermediateDirectories: true)
let iconSpecs: [(String, Int)] = [
    ("icon_16x16.png", 16),
    ("icon_16x16@2x.png", 32),
    ("icon_32x32.png", 32),
    ("icon_32x32@2x.png", 64),
    ("icon_128x128.png", 128),
    ("icon_128x128@2x.png", 256),
    ("icon_256x256.png", 256),
    ("icon_256x256@2x.png", 512),
    ("icon_512x512.png", 512),
    ("icon_512x512@2x.png", 1024),
]
for (name, px) in iconSpecs {
    try writePNG(renderIcon(px: px), to: "\(iconset)/\(name)")
}

let bundleDir = "\(root)/macos/AppBundle"
try fm.createDirectory(atPath: bundleDir, withIntermediateDirectories: true)
let task = Process()
task.executableURL = URL(fileURLWithPath: "/usr/bin/iconutil")
task.arguments = ["-c", "icns", iconset, "-o", "\(bundleDir)/AppIcon.icns"]
try task.run()
task.waitUntilExit()
guard task.terminationStatus == 0 else {
    throw NSError(domain: "DiskhopperIcon", code: Int(task.terminationStatus))
}
print("Rendered logo.png, resource logo, and AppIcon.icns")
