// Faceplate (.jfc) model, binary encoder/decoder, and image conversion. Layout: docs/PROTOCOL.md section 9.

import Foundation
import SwiftUI
import UIKit

enum WidgetType: Int, CaseIterable, Identifiable {
    case time = 1, date, text, battery, phoneBattery, linkDot, mediaTitle, navSummary
    case rectangle, line, image, analogClock, speed, statusText

    var id: Int { rawValue }
    var title: String {
        switch self {
        case .time: return "Time"
        case .date: return "Date"
        case .text: return "Text"
        case .battery: return "Device battery"
        case .phoneBattery: return "Phone battery"
        case .linkDot: return "Link indicator"
        case .mediaTitle: return "Media"
        case .navSummary: return "Navigation summary"
        case .rectangle: return "Rectangle"
        case .line: return "Line"
        case .image: return "Image"
        case .analogClock: return "Analog clock"
        case .speed: return "Speed"
        case .statusText: return "Status text"
        }
    }
    var symbol: String {
        switch self {
        case .time: return "clock"
        case .date: return "calendar"
        case .text: return "textformat"
        case .battery: return "battery.75percent"
        case .phoneBattery: return "iphone"
        case .linkDot: return "dot.radiowaves.left.and.right"
        case .mediaTitle: return "music.note"
        case .navSummary: return "arrow.triangle.turn.up.right.diamond"
        case .rectangle: return "rectangle"
        case .line: return "line.diagonal"
        case .image: return "photo"
        case .analogClock: return "clock.circle"
        case .speed: return "speedometer"
        case .statusText: return "text.bubble"
        }
    }
    /// Variants the p0 byte selects, shown as a picker. Empty = no variant.
    var variants: [String] {
        switch self {
        case .time: return ["HH:MM", "HH:MM:SS", "12-hour AM/PM"]
        case .date: return ["Mon 16 Nov", "16/11", "Mon"]
        case .battery: return ["Icon", "Percent text", "Bar"]
        case .mediaTitle: return ["Title", "Artist"]
        case .rectangle: return ["Outline", "Filled"]
        case .analogClock: return ["Hours and minutes", "With seconds hand"]
        case .speed: return ["Number", "Number and unit"]
        default: return []
        }
    }
    var usesText: Bool { self == .text }
    var usesFont: Bool { [.time, .date, .text, .battery, .phoneBattery, .mediaTitle, .navSummary, .speed, .statusText].contains(self) }
    var usesImage: Bool { self == .image }
    var defaultSize: (w: Int, h: Int) {
        switch self {
        case .rectangle: return (60, 30)
        case .line: return (60, 0)
        case .image: return (0, 0)
        case .analogClock: return (80, 0)
        case .linkDot: return (8, 8)
        default: return (0, 0)
        }
    }
}

let faceFontNames = ["Font0 (tiny)", "Font2 (small)", "Font4 (medium)", "FreeSans 9", "FreeSans Bold 12", "FreeSans Bold 18", "FreeSans Bold 24"]
let faceAlignNames = ["Left", "Centre", "Right"]

struct FaceWidget: Identifiable, Equatable {
    let id = UUID()
    var type: WidgetType
    var visible = true
    var x = 0
    var y = 0
    var w = 0
    var h = 0
    var color: UInt16 = 0xFFFF
    var color2: UInt16 = 0x7BEF
    var font = 4
    var align = 0
    var p0 = 0
    var p1 = 0
    var p2 = 0            // string index for text widgets
    var p3 = 0
    var text = ""         // resolved string for text widgets

    static func == (a: FaceWidget, b: FaceWidget) -> Bool { a.id == b.id && a.x == b.x && a.y == b.y && a.w == b.w && a.h == b.h && a.text == b.text && a.color == b.color && a.p0 == b.p0 && a.visible == b.visible && a.font == b.font && a.align == b.align }
}

struct Face {
    var background: UInt16 = 0x0000
    var backgroundImage: Int?       // /img/<n>.bin
    var widgets: [FaceWidget] = []

    static func i16(_ v: Int) -> [UInt8] { le16(v & 0xFFFF) }

    func encode() throws -> Data {
        guard widgets.count <= Janis.maxWidgets else { throw JanisError.badData("A face holds at most \(Janis.maxWidgets) widgets.") }
        var strings: [[UInt8]] = []
        var records: [UInt8] = []
        for w in widgets {
            var p2 = w.p2
            if w.type.usesText {
                let bytes = asciiSanitized(w.text, maxBytes: 40)
                if let i = strings.firstIndex(of: bytes) { p2 = i } else {
                    guard strings.count < 16 else { throw JanisError.badData("A face holds at most 16 distinct texts.") }
                    strings.append(bytes)
                    p2 = strings.count - 1
                }
            }
            var r: [UInt8] = [UInt8(w.type.rawValue), w.visible ? 1 : 0]
            r += Face.i16(w.x) + Face.i16(w.y) + le16(max(w.w, 0)) + le16(max(w.h, 0))
            r += le16(Int(w.color)) + le16(Int(w.color2))
            r += [UInt8(w.font), UInt8(w.align), UInt8(w.p0), UInt8(w.p1)]
            r += le16(p2) + le16(w.p3) + [0, 0]
            records += r
        }
        var out: [UInt8] = Array("JFC1".utf8)
        out += [UInt8(widgets.count), backgroundImage != nil ? 1 : 0]
        out += le16(Int(background))
        out.append(UInt8(backgroundImage ?? 0))
        out += [UInt8](repeating: 0, count: 7)
        out += records
        out.append(UInt8(strings.count))
        for s in strings { out.append(UInt8(s.count)); out += s }
        guard out.count <= Janis.faceMaxBytes else {
            throw JanisError.badData("Face is \(out.count) bytes; the limit is \(Janis.faceMaxBytes). Remove widgets or shorten texts.")
        }
        return Data(out)
    }

    static func decode(_ data: Data) throws -> Face {
        let r = ByteReader(data)
        guard r.count >= 16, r.string(0, 4) == "JFC1" else { throw JanisError.badData("Not a JANIS face file.") }
        let n = r.u8(4)
        var face = Face()
        face.background = UInt16(r.u16(6))
        if r.u8(5) & 1 != 0 { face.backgroundImage = r.u8(8) }
        var strings: [String] = []
        var so = 16 + n * 24
        if so < r.count {
            let sc = r.u8(so)
            so += 1
            for _ in 0..<sc where so < r.count {
                let l = r.u8(so)
                strings.append(r.string(so + 1, l))
                so += 1 + l
            }
        }
        for i in 0..<n {
            let o = 16 + i * 24
            guard o + 24 <= r.count, let t = WidgetType(rawValue: r.u8(o)) else { continue }
            var w = FaceWidget(type: t)
            w.visible = r.u8(o + 1) & 1 != 0
            func s16(_ v: Int) -> Int { v >= 0x8000 ? v - 0x10000 : v }
            w.x = s16(r.u16(o + 2))
            w.y = s16(r.u16(o + 4))
            w.w = r.u16(o + 6)
            w.h = r.u16(o + 8)
            w.color = UInt16(r.u16(o + 10))
            w.color2 = UInt16(r.u16(o + 12))
            w.font = min(r.u8(o + 14), 6)
            w.align = min(r.u8(o + 15), 2)
            w.p0 = r.u8(o + 16)
            w.p1 = r.u8(o + 17)
            w.p2 = r.u16(o + 18)
            w.p3 = r.u16(o + 20)
            if t.usesText, w.p2 < strings.count { w.text = strings[w.p2] }
            face.widgets.append(w)
        }
        return face
    }
}

// MARK: - Colour helpers

enum RGB565 {
    static func from(_ c: Color) -> UInt16 {
        var r: CGFloat = 0, g: CGFloat = 0, b: CGFloat = 0, a: CGFloat = 0
        UIColor(c).getRed(&r, green: &g, blue: &b, alpha: &a)
        let R = Int((r * 31).rounded()), G = Int((g * 63).rounded()), B = Int((b * 31).rounded())
        return UInt16((R << 11) | (G << 5) | B)
    }

    static func color(_ v: UInt16) -> Color {
        let r = Double((v >> 11) & 0x1F) / 31, g = Double((v >> 5) & 0x3F) / 63, b = Double(v & 0x1F) / 31
        return Color(red: r, green: g, blue: b)
    }
}

// MARK: - Images

enum FaceImage {
    /// Scales to fit within 128x128 and encodes as `u16 w, u16 h, RGB565 little-endian pixels`.
    static func encode(_ image: UIImage, fill: Bool) -> Data? {
        let maxSide = CGFloat(Janis.screenWidth)
        let size = image.size
        guard size.width > 0, size.height > 0 else { return nil }
        let scale = fill ? max(maxSide / size.width, maxSide / size.height) : min(maxSide / size.width, maxSide / size.height)
        let target = CGSize(width: max(1, (size.width * scale).rounded()), height: max(1, (size.height * scale).rounded()))
        let outW = Int(min(target.width, maxSide)), outH = Int(min(target.height, maxSide))

        let fmt = UIGraphicsImageRendererFormat()
        fmt.scale = 1
        fmt.opaque = true
        let rendered = UIGraphicsImageRenderer(size: CGSize(width: outW, height: outH), format: fmt).image { _ in
            UIColor.black.setFill()
            UIRectFill(CGRect(x: 0, y: 0, width: outW, height: outH))
            image.draw(in: CGRect(x: (CGFloat(outW) - target.width) / 2, y: (CGFloat(outH) - target.height) / 2,
                                  width: target.width, height: target.height))
        }
        guard let cg = rendered.cgImage else { return nil }
        var rgba = [UInt8](repeating: 0, count: outW * outH * 4)
        guard let ctx = CGContext(data: &rgba, width: outW, height: outH, bitsPerComponent: 8, bytesPerRow: outW * 4,
                                  space: CGColorSpaceCreateDeviceRGB(),
                                  bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue) else { return nil }
        ctx.draw(cg, in: CGRect(x: 0, y: 0, width: outW, height: outH))

        var out = [UInt8]()
        out.reserveCapacity(4 + outW * outH * 2)
        out += le16(outW) + le16(outH)
        for i in 0..<(outW * outH) {
            let r = Int(rgba[i * 4]), g = Int(rgba[i * 4 + 1]), b = Int(rgba[i * 4 + 2])
            let v = ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3)
            out.append(UInt8(v & 0xFF))
            out.append(UInt8(v >> 8))
        }
        return Data(out)
    }

    static func decode(_ data: Data) -> UIImage? {
        let r = ByteReader(data)
        guard r.count >= 4 else { return nil }
        let w = r.u16(0), h = r.u16(2)
        guard w > 0, h > 0, w <= 128, h <= 128, r.count >= 4 + w * h * 2 else { return nil }
        let b = r.bytes
        var rgba = [UInt8](repeating: 255, count: w * h * 4)
        for i in 0..<(w * h) {
            let v = Int(b[4 + i * 2]) | (Int(b[5 + i * 2]) << 8)
            rgba[i * 4] = UInt8((((v >> 11) & 0x1F) * 255 + 15) / 31)
            rgba[i * 4 + 1] = UInt8((((v >> 5) & 0x3F) * 255 + 31) / 63)
            rgba[i * 4 + 2] = UInt8(((v & 0x1F) * 255 + 15) / 31)
        }
        return image(rgba: rgba, width: w, height: h)
    }

    static func image(rgba: [UInt8], width: Int, height: Int) -> UIImage? {
        var copy = rgba
        return copy.withUnsafeMutableBytes { buf -> UIImage? in
            guard let ctx = CGContext(data: buf.baseAddress, width: width, height: height, bitsPerComponent: 8,
                                      bytesPerRow: width * 4, space: CGColorSpaceCreateDeviceRGB(),
                                      bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue),
                  let cg = ctx.makeImage() else { return nil }
            return UIImage(cgImage: cg)
        }
    }
}
