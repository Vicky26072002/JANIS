// Wire format of the JANIS companion protocol (version 1).
// The firmware side is docs/PROTOCOL.md in the AVJ_JANIS project; keep both in step.

import Foundation
import CoreBluetooth

enum Janis {
    static let service = CBUUID(string: "4A414E49-5300-4A4E-4953-000000000000")
    static let info = CBUUID(string: "4A414E49-5300-4A4E-4953-000000000001")
    static let status = CBUUID(string: "4A414E49-5300-4A4E-4953-000000000002")
    static let nav = CBUUID(string: "4A414E49-5300-4A4E-4953-000000000003")
    static let config = CBUUID(string: "4A414E49-5300-4A4E-4953-000000000004")
    static let control = CBUUID(string: "4A414E49-5300-4A4E-4953-000000000005")
    static let xferCtrl = CBUUID(string: "4A414E49-5300-4A4E-4953-000000000006")
    static let xferData = CBUUID(string: "4A414E49-5300-4A4E-4953-000000000007")

    static let protocolVersion = 1
    static let screenWidth = 128
    static let screenHeight = 128
    static let faceMaxBytes = 2048
    static let maxWidgets = 32
    static let deviceName = "JANIS"
}

// MARK: - Byte helpers

/// Little-endian reader over a copy of the bytes, so slices and index offsets never matter.
struct ByteReader {
    let bytes: [UInt8]

    init(_ data: Data) { bytes = [UInt8](data) }

    var count: Int { bytes.count }

    func u8(_ o: Int) -> Int { o >= 0 && o < bytes.count ? Int(bytes[o]) : 0 }
    func i8(_ o: Int) -> Int { Int(Int8(bitPattern: UInt8(u8(o)))) }
    func u16(_ o: Int) -> Int { u8(o) | (u8(o + 1) << 8) }
    func u32(_ o: Int) -> Int { u16(o) | (u16(o + 2) << 16) }

    func string(_ o: Int, _ n: Int) -> String {
        var out: [UInt8] = []
        var i = o
        while i < o + n && i < bytes.count && bytes[i] != 0 {
            out.append(bytes[i])
            i += 1
        }
        return String(decoding: out, as: UTF8.self)
    }
}

func le16(_ v: Int) -> [UInt8] { [UInt8(v & 0xFF), UInt8((v >> 8) & 0xFF)] }
func le32(_ v: Int) -> [UInt8] { [UInt8(v & 0xFF), UInt8((v >> 8) & 0xFF), UInt8((v >> 16) & 0xFF), UInt8((v >> 24) & 0xFF)] }

/// Printable ASCII only, which is all the display can draw. Accents are stripped, other characters become "?".
func asciiSanitized(_ text: String, maxBytes: Int) -> [UInt8] {
    let folded = text.folding(options: [.diacriticInsensitive, .widthInsensitive], locale: nil)
    var out: [UInt8] = []
    for scalar in folded.unicodeScalars {
        if out.count >= maxBytes { break }
        switch scalar.value {
        case 0x20...0x7E: out.append(UInt8(scalar.value))
        case 0x2018, 0x2019: out.append(0x27)
        case 0x201C, 0x201D: out.append(0x22)
        case 0x2013, 0x2014: out.append(0x2D)
        case 0x0A, 0x0D, 0x09: out.append(0x20)
        default: out.append(0x3F)
        }
    }
    return out
}

enum CRC32 {
    static let table: [UInt32] = (0..<256).map { i -> UInt32 in
        var c = UInt32(i)
        for _ in 0..<8 {
            c = (c & 1) != 0 ? (0xEDB88320 ^ (c >> 1)) : (c >> 1)
        }
        return c
    }

    /// Standard CRC-32 (IEEE 802.3), the same as zlib's crc32.
    static func checksum(_ data: Data) -> UInt32 {
        var c: UInt32 = 0xFFFFFFFF
        for b in data {
            c = table[Int((c ^ UInt32(b)) & 0xFF)] ^ (c >> 8)
        }
        return ~c
    }
}

// MARK: - INFO and STATUS

struct DeviceInfo: Equatable {
    var protocolVersion = 0
    var displayType = 0
    var width = 128
    var height = 128
    var linkType = 0
    var maxWidgets = 32
    var flashSize = 0
    var psramSize = 0
    var fsTotal = 0
    var address = ""
    var configSchema = 0
    var firmware = ""
    var name = ""

    init?(data: Data) {
        let r = ByteReader(data)
        guard r.count >= 60 else { return nil }
        protocolVersion = r.u8(0)
        displayType = r.u8(1)
        width = r.u16(2)
        height = r.u16(4)
        linkType = r.u8(6)
        maxWidgets = r.u8(7)
        flashSize = r.u32(8)
        psramSize = r.u32(12)
        fsTotal = r.u32(16)
        address = (0..<6).map { String(format: "%02X", r.u8(20 + $0)) }.joined(separator: ":")
        configSchema = r.u16(26)
        firmware = r.string(28, 16)
        name = r.string(44, 16)
    }

    var displayName: String { displayType == 1 ? "ST7789 240x280" : "ST7735 128x128" }
    var linkName: String { linkType == 1 ? "iPhone (Apple services)" : (linkType == 2 ? "Android (Chronos)" : "unknown") }
}

struct DeviceStatus: Equatable {
    var uptime = 0
    var heapFree = 0
    var heapMin = 0
    var psramFree = 0
    var battery = -1
    var charging = false
    var phoneLink = false
    var navActive = false
    var callActive = false
    var musicPlaying = false
    var screenOff = false
    var clockSet = false
    var screen = 0
    var backlight = 0
    var fsUsed = 0
    var logLines = 0
    var resetReason = 0
    var cleanShutdown = true
    var phoneBattery = -1
    var activeFace = 0xFF

    init?(data: Data) {
        let r = ByteReader(data)
        guard r.count >= 30 else { return nil }
        uptime = r.u32(0)
        heapFree = r.u32(4)
        heapMin = r.u32(8)
        psramFree = r.u32(12)
        battery = r.i8(16)
        let f = r.u8(17)
        charging = f & 0x01 != 0
        phoneLink = f & 0x02 != 0
        navActive = f & 0x04 != 0
        callActive = f & 0x08 != 0
        musicPlaying = f & 0x10 != 0
        screenOff = f & 0x20 != 0
        clockSet = f & 0x40 != 0
        screen = r.u8(18)
        backlight = r.u8(19)
        fsUsed = r.u32(20)
        logLines = r.u16(24)
        resetReason = r.u8(26)
        cleanShutdown = r.u8(27) != 0
        phoneBattery = r.i8(28)
        activeFace = r.u8(29)
    }

    static let screenNames = ["Home", "Navigation", "Media", "Menu", "Messages", "Message", "Brightness", "About", "Game"]
    var screenName: String { screen < Self.screenNames.count ? Self.screenNames[screen] : "?" }

    /// esp_reset_reason_t
    var resetReasonText: String {
        switch resetReason {
        case 1: return "power-on"
        case 2: return "external pin"
        case 3: return "software restart"
        case 4: return "crash (panic)"
        case 5: return "interrupt watchdog"
        case 6: return "task watchdog"
        case 7: return "other watchdog"
        case 8: return "wake from deep sleep"
        case 9: return "brownout (supply dipped)"
        default: return "unknown"
        }
    }
    var resetWasAbnormal: Bool { [4, 5, 6, 7, 9].contains(resetReason) }
}

// MARK: - Navigation feed

enum Maneuver: Int, CaseIterable, Identifiable {
    case none = 0, depart, straight, slightLeft, left, sharpLeft, slightRight, right, sharpRight
    case uTurnLeft, uTurnRight, roundaboutCW, roundaboutCCW, merge, forkLeft, forkRight
    case exitLeft, exitRight, arrive, arriveLeft, arriveRight

    var id: Int { rawValue }

    var title: String {
        switch self {
        case .none: return "Text only"
        case .depart: return "Depart"
        case .straight: return "Straight"
        case .slightLeft: return "Slight left"
        case .left: return "Left"
        case .sharpLeft: return "Sharp left"
        case .slightRight: return "Slight right"
        case .right: return "Right"
        case .sharpRight: return "Sharp right"
        case .uTurnLeft: return "U-turn left"
        case .uTurnRight: return "U-turn right"
        case .roundaboutCW: return "Roundabout (clockwise)"
        case .roundaboutCCW: return "Roundabout (anticlockwise)"
        case .merge: return "Merge"
        case .forkLeft: return "Fork left"
        case .forkRight: return "Fork right"
        case .exitLeft: return "Exit left"
        case .exitRight: return "Exit right"
        case .arrive: return "Arrive"
        case .arriveLeft: return "Arrive, on left"
        case .arriveRight: return "Arrive, on right"
        }
    }

    var symbol: String {
        switch self {
        case .none: return "text.alignleft"
        case .depart, .straight, .merge: return "arrow.up"
        case .slightLeft, .forkLeft, .exitLeft: return "arrow.up.left"
        case .left: return "arrow.turn.up.left"
        case .sharpLeft: return "arrow.turn.down.left"
        case .slightRight, .forkRight, .exitRight: return "arrow.up.right"
        case .right: return "arrow.turn.up.right"
        case .sharpRight: return "arrow.turn.down.right"
        case .uTurnLeft: return "arrow.uturn.left"
        case .uTurnRight: return "arrow.uturn.right"
        case .roundaboutCW: return "arrow.clockwise"
        case .roundaboutCCW: return "arrow.counterclockwise"
        case .arrive, .arriveLeft, .arriveRight: return "mappin.circle.fill"
        }
    }
}

struct NavPacket {
    var active = true
    var route = true
    var offRoute = false
    var rerouting = false
    var arrived = false
    var maneuver: Maneuver = .none
    var exitNumber = 0
    var distanceToManeuver: Int?     // metres
    var remainingDistance: Int?      // metres
    var remainingSeconds: Int?
    var etaMinuteOfDay: Int?
    var speedDkmh: Int?              // 0.1 km/h
    var speedLimit = 0               // km/h, 0 = unknown
    var street = ""

    func encode() -> Data {
        var flags = 0
        if active { flags |= 0x01 }
        if route { flags |= 0x02 }
        if offRoute { flags |= 0x04 }
        if rerouting { flags |= 0x08 }
        if arrived { flags |= 0x10 }

        let unknown32 = 0xFFFF_FFFF
        let text = asciiSanitized(street, maxBytes: 72)

        var b: [UInt8] = [1, UInt8(flags), UInt8(maneuver.rawValue), UInt8(min(max(exitNumber, 0), 255))]
        b += le32(distanceToManeuver.map { max($0, 0) } ?? unknown32)
        b += le32(remainingDistance.map { max($0, 0) } ?? unknown32)
        b += le32(remainingSeconds.map { max($0, 0) } ?? unknown32)
        b += le16(etaMinuteOfDay ?? 0xFFFF)
        b += le16(speedDkmh.map { min(max($0, 0), 3000) } ?? 0xFFFF)
        b += le16(min(max(speedLimit, 0), 400))
        b.append(UInt8(text.count))
        b += text
        return Data(b)
    }

    static func end() -> Data { Data([2]) }
}

// MARK: - Settings (TLV)

struct DeviceSettings: Equatable {
    var brightness = 200
    var dimAfterS = 20
    var offAfterS = 60
    var turnAlertM = 150
    var led = true
    var units = 0            // 0 metric, 1 imperial
    var clock24 = true
    var face = 0xFF          // 0xFF = built-in
    var longPressMs = 800
    var keepOnNav = true
    var showSpeed = true
    var accent = 0           // RGB565, 0 = default
    var accentUrgent = 0
    var label = ""

    init() {}

    init(tlv data: Data) {
        let b = [UInt8](data)
        var i = 0
        while i + 2 <= b.count {
            let key = Int(b[i])
            let len = Int(b[i + 1])
            guard i + 2 + len <= b.count else { break }
            let v = Array(b[(i + 2)..<(i + 2 + len)])
            let u8 = v.count >= 1 ? Int(v[0]) : 0
            let u16 = v.count >= 2 ? Int(v[0]) | (Int(v[1]) << 8) : 0
            switch key {
            case 0x01: brightness = u8
            case 0x02: dimAfterS = u16
            case 0x03: offAfterS = u16
            case 0x04: turnAlertM = u16
            case 0x05: led = u8 != 0
            case 0x06: units = u8
            case 0x07: clock24 = u8 != 0
            case 0x08: face = u8
            case 0x09: longPressMs = u16
            case 0x0A: keepOnNav = u8 != 0
            case 0x0B: showSpeed = u8 != 0
            case 0x10: accent = u16
            case 0x11: accentUrgent = u16
            case 0x12: label = String(decoding: v, as: UTF8.self)
            default: break
            }
            i += 2 + len
        }
    }

    func encode() -> Data {
        var b: [UInt8] = []
        func add(_ key: UInt8, _ value: [UInt8]) {
            b.append(key)
            b.append(UInt8(value.count))
            b += value
        }
        add(0x01, [UInt8(min(max(brightness, 15), 255))])
        add(0x02, le16(dimAfterS))
        add(0x03, le16(offAfterS))
        add(0x04, le16(turnAlertM))
        add(0x05, [led ? 1 : 0])
        add(0x06, [UInt8(units)])
        add(0x07, [clock24 ? 1 : 0])
        add(0x08, [UInt8(face)])
        add(0x09, le16(longPressMs))
        add(0x0A, [keepOnNav ? 1 : 0])
        add(0x0B, [showSpeed ? 1 : 0])
        add(0x10, le16(accent))
        add(0x11, le16(accentUrgent))
        add(0x12, asciiSanitized(label, maxBytes: 16))
        return Data(b)
    }
}

// MARK: - Commands

enum ControlCommand {
    case reboot
    case sleep
    case clearLog
    case factoryReset
    case identify(seconds: Int)
    case wakeScreen
    case setTime(localUnixSeconds: Int)
    case showScreen(Int)
    case previewFace(Int)       // 0xFF stops the preview

    func encode() -> Data {
        switch self {
        case .reboot: return Data([0x01])
        case .sleep: return Data([0x02])
        case .clearLog: return Data([0x03])
        case .factoryReset: return Data([0x04, 0xA5])
        case .identify(let s): return Data([0x05, UInt8(min(max(s, 1), 30))])
        case .wakeScreen: return Data([0x06])
        case .setTime(let t): return Data([0x07] + le32(t))
        case .showScreen(let id): return Data([0x08, UInt8(id)])
        case .previewFace(let id): return Data([0x09, UInt8(id)])
        }
    }

    /// Local time as the firmware wants it: Unix seconds shifted by the time zone offset.
    static func syncTime() -> ControlCommand {
        let local = Int(Date().timeIntervalSince1970) + TimeZone.current.secondsFromGMT()
        return .setTime(localUnixSeconds: local)
    }
}

// MARK: - Errors

nonisolated enum JanisError: LocalizedError {
    case notConnected
    case busy
    case timeout
    case device(status: Int)
    case badData(String)
    case crc

    var errorDescription: String? {
        switch self {
        case .notConnected: return "JANIS is not connected."
        case .busy: return "Another transfer is running."
        case .timeout: return "JANIS did not answer in time."
        case .device(let s): return "JANIS refused the request (\(Self.statusText(s)))."
        case .badData(let m): return m
        case .crc: return "The data was damaged in transit (checksum mismatch)."
        }
    }

    static func statusText(_ s: Int) -> String {
        switch s {
        case 1: return "bad request"
        case 2: return "not found"
        case 3: return "no space"
        case 4: return "busy"
        case 5: return "checksum error"
        case 6: return "too large"
        case 7: return "I/O error"
        case 8: return "denied"
        default: return "status \(s)"
        }
    }
}
