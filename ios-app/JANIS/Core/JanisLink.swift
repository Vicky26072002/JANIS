// CoreBluetooth link to the JANIS device: discovery, background reconnect, characteristics, file transfer.
//
// iOS limits that shape this file:
//  * JANIS's advertisement has no room for its 128-bit service UUID, so we cannot scan by service.
//    We scan once (foreground) for the local name "JANIS", remember the peripheral identifier, and from
//    then on use a pending connect(), which keeps working while the app is in the background.
//  * The device must be bonded. The ANCS pairing the iPhone already did provides that.

import Foundation
import CoreBluetooth
import Combine
import UIKit

enum LinkState: Equatable {
    case bluetoothOff
    case unauthorized
    case unpaired           // no stored device: tap "Find JANIS"
    case scanning
    case connecting
    case discovering
    case ready

    var text: String {
        switch self {
        case .bluetoothOff: return "Bluetooth is off"
        case .unauthorized: return "Bluetooth permission denied"
        case .unpaired: return "No device yet"
        case .scanning: return "Searching for JANIS..."
        case .connecting: return "Connecting..."
        case .discovering: return "Reading device..."
        case .ready: return "Connected"
        }
    }
}

struct DeviceFile: Identifiable, Hashable {
    let path: String
    let size: Int
    var id: String { path }
}

// MARK: - Transfer mailbox

private enum XferEvent {
    case ctrl([UInt8])
    case data([UInt8])
    case disconnected
}

/// Single-consumer event queue with timeouts, so the transfer code can be written as straight async code.
private final class XferMailbox {
    private var queue: [XferEvent] = []
    private var waiter: CheckedContinuation<XferEvent?, Never>?
    private var generation = 0

    func push(_ e: XferEvent) {
        if let w = waiter {
            waiter = nil
            w.resume(returning: e)
        } else {
            queue.append(e)
        }
    }

    func next(timeout: TimeInterval) async -> XferEvent? {
        if !queue.isEmpty { return queue.removeFirst() }
        generation += 1
        let mine = generation
        return await withCheckedContinuation { (c: CheckedContinuation<XferEvent?, Never>) in
            waiter = c
            Task { [weak self] in
                try? await Task.sleep(nanoseconds: UInt64(timeout * 1_000_000_000))
                guard let self, self.generation == mine, let w = self.waiter else { return }
                self.waiter = nil
                w.resume(returning: nil)
            }
        }
    }

    func reset() {
        queue.removeAll()
        if let w = waiter {
            waiter = nil
            w.resume(returning: nil)
        }
        generation += 1
    }
}

// MARK: - Bulk channel (L2CAP)

/// Reassembles length-prefixed packets from the L2CAP byte stream: [len u16 LE][len bytes].
/// iOS exposes the channel as a stream, so packet boundaries only exist because the device writes them.
final class BulkReader: NSObject, StreamDelegate {
    private var buffer: [UInt8] = []
    private let onPacket: ([UInt8]) -> Void
    private let onClosed: (String) -> Void

    init(onPacket: @escaping ([UInt8]) -> Void, onClosed: @escaping (String) -> Void) {
        self.onPacket = onPacket
        self.onClosed = onClosed
    }

    nonisolated func stream(_ aStream: Stream, handle eventCode: Stream.Event) {
        MainActor.assumeIsolated {
            switch eventCode {
            case .hasBytesAvailable:
                guard let input = aStream as? InputStream else { return }
                var chunk = [UInt8](repeating: 0, count: 2048)
                while input.hasBytesAvailable {
                    let n = input.read(&chunk, maxLength: chunk.count)
                    if n <= 0 { break }
                    buffer.append(contentsOf: chunk[0..<n])
                }
                drain()
            case .endEncountered:
                onClosed("closed by the device")
            case .errorOccurred:
                onClosed(aStream.streamError?.localizedDescription ?? "stream error")
            default:
                break
            }
        }
    }

    private func drain() {
        while buffer.count >= 2 {
            let len = Int(buffer[0]) | (Int(buffer[1]) << 8)
            if len == 0 || len > 1024 {      // corrupt framing: drop everything and resynchronise on the next packet
                buffer.removeAll()
                return
            }
            guard buffer.count >= 2 + len else { return }
            let packet = Array(buffer[2..<(2 + len)])
            buffer.removeFirst(2 + len)
            onPacket(packet)
        }
    }
}

// MARK: - Link

final class JanisLink: NSObject, ObservableObject {
    static let shared = JanisLink()

    @Published private(set) var state: LinkState = .unpaired
    @Published private(set) var info: DeviceInfo?
    @Published private(set) var status: DeviceStatus?
    @Published private(set) var settings = DeviceSettings()
    @Published private(set) var settingsLoaded = false
    @Published private(set) var transferProgress: Double?
    @Published private(set) var transferLabel = ""
    @Published var lastError: String?
    @Published private(set) var streaming = false
    @Published private(set) var liveScreen: UIImage?
    @Published private(set) var streamFPS = 0
    @Published private(set) var bulkActive = false
    @Published var useBulkChannel: Bool = UserDefaults.standard.object(forKey: "janis.useBulk") as? Bool ?? true {
        didSet {
            UserDefaults.standard.set(useBulkChannel, forKey: "janis.useBulk")
            if useBulkChannel { openBulkChannel() } else { closeBulkChannel("turned off") }
        }
    }
    @Published private(set) var events: [String] = []

    private static let storedKey = "janis.peripheral.id"
    private static let restoreID = "janis.central"

    private var central: CBCentralManager!
    private var peripheral: CBPeripheral?
    private var chars: [CBUUID: CBCharacteristic] = [:]
    private var scanTimer: Timer?
    private var forgotten = false

    private let mailbox = XferMailbox()
    private var transferRunning = false
    private var nextReqID: UInt8 = 1
    private var settingsWriteTask: Task<Void, Never>?
    private var discoveryQueue: [CBUUID] = []
    private var bulkChannel: CBL2CAPChannel?
    private var bulkReader: BulkReader?
    private var bulkOpening = false
    private static let bulkPSM: CBL2CAPPSM = 0x0081
    private var screen565 = [UInt16](repeating: 0, count: Janis.screenWidth * Janis.screenHeight)
    private var streamFrame: UInt8 = 0
    private var streamNextPacket: UInt8 = 0
    private var streamValid = false
    private var streamFramesThisSecond = 0
    private var streamClock = Date()
    private var failedChars: [String] = []
    private var discovering: CBUUID?

    var isReady: Bool { state == .ready }
    var hasStoredDevice: Bool { UserDefaults.standard.string(forKey: Self.storedKey) != nil }

    private override init() {
        super.init()
        // State restoration throws unless the bluetooth-central background mode is declared, so check first.
        let modes = Bundle.main.object(forInfoDictionaryKey: "UIBackgroundModes") as? [String] ?? []
        let options: [String: Any]? = modes.contains("bluetooth-central")
            ? [CBCentralManagerOptionRestoreIdentifierKey: Self.restoreID] : nil
        central = CBCentralManager(delegate: self, queue: nil, options: options)
    }

    /// Touch this at launch so the central manager exists before iOS delivers restored state.
    func start() { _ = central }

    func log(_ s: String) {
        let f = DateFormatter()
        f.dateFormat = "HH:mm:ss"
        events.append("\(f.string(from: Date()))  \(s)")
        if events.count > 300 { events.removeFirst(events.count - 300) }
    }

    // MARK: Discovery and connection

    func findDevice() {
        guard central.state == .poweredOn else { return }
        forgotten = false
        if let p = central.retrieveConnectedPeripherals(withServices: [Janis.service]).first {
            connect(p)
            return
        }
        state = .scanning
        central.scanForPeripherals(withServices: nil, options: [CBCentralManagerScanOptionAllowDuplicatesKey: false])
        scanTimer?.invalidate()
        scanTimer = Timer.scheduledTimer(withTimeInterval: 25, repeats: false) { [weak self] _ in
            MainActor.assumeIsolated {
                guard let self, self.state == .scanning else { return }
                self.central.stopScan()
                self.state = self.hasStoredDevice ? .connecting : .unpaired
                self.log("scan ended without finding JANIS")
                self.lastError = "JANIS was not found. Make sure it is on, the screen is awake, and it is close to the phone."
            }
        }
    }

    func forgetDevice() {
        forgotten = true
        if let p = peripheral { central.cancelPeripheralConnection(p) }
        peripheral = nil
        chars.removeAll()
        info = nil
        status = nil
        settingsLoaded = false
        UserDefaults.standard.removeObject(forKey: Self.storedKey)
        state = central.state == .poweredOn ? .unpaired : state
        log("device forgotten")
    }

    /// TWS-style behaviour: the very first connection is manual ("Find JANIS" + the system pairing prompt).
    /// Once this phone has connected to a JANIS, every launch and every disconnect reconnects on its own.
    /// Only the device identifier is remembered here; the pairing key lives in iOS and on the device, never in the app.
    private var autoConnect: Bool { hasStoredDevice && !forgotten }

    private func connectStored() {
        guard central.state == .poweredOn, !forgotten else { return }
        if let s = UserDefaults.standard.string(forKey: Self.storedKey),
           let id = UUID(uuidString: s),
           let p = central.retrievePeripherals(withIdentifiers: [id]).first {
            connect(p)
        } else if let p = central.retrieveConnectedPeripherals(withServices: [Janis.service]).first {
            connect(p)
        } else {
            state = .unpaired
        }
    }

    private func connect(_ p: CBPeripheral) {
        UserDefaults.standard.set(p.identifier.uuidString, forKey: Self.storedKey)   // identifier only
        scanTimer?.invalidate()
        central.stopScan()
        peripheral = p
        p.delegate = self
        if p.state == .connected {
            state = .discovering
            p.discoverServices([Janis.service])
        } else {
            state = .connecting
            central.connect(p, options: nil)   // pending connect: no timeout, works in the background
        }
        log("connecting to \(p.name ?? "peripheral")")
    }

    // MARK: Writes

    private func char(_ id: CBUUID) -> CBCharacteristic? { chars[id] }

    /// Newest-wins navigation packet. Dropped silently when the link cannot take it right now.
    func sendNav(_ data: Data) {
        guard let p = peripheral, state == .ready, let c = char(Janis.nav) else { return }
        guard p.canSendWriteWithoutResponse else { return }
        p.writeValue(data, for: c, type: .withoutResponse)
    }

    func send(_ command: ControlCommand) {
        guard let p = peripheral, state == .ready, let c = char(Janis.control) else {
            lastError = JanisError.notConnected.errorDescription
            return
        }
        p.writeValue(command.encode(), for: c, type: .withResponse)
    }

    func syncTime() { send(ControlCommand.syncTime()) }

    /// Applies new settings locally right away and writes them after a short pause, so a slider does not flood the link.
    func update(_ mutate: (inout DeviceSettings) -> Void) {
        mutate(&settings)
        settingsWriteTask?.cancel()
        let snapshot = settings
        settingsWriteTask = Task { [weak self] in
            try? await Task.sleep(nanoseconds: 250_000_000)
            guard !Task.isCancelled, let self else { return }
            self.writeSettings(snapshot)
        }
    }

    private func writeSettings(_ s: DeviceSettings) {
        guard let p = peripheral, state == .ready, let c = char(Janis.config) else { return }
        p.writeValue(s.encode(), for: c, type: .withResponse)
    }

    func refreshStatus() {
        guard let p = peripheral, state == .ready else { return }
        if let c = char(Janis.status) { p.readValue(for: c) }
        if let c = char(Janis.config) { p.readValue(for: c) }
    }

    // MARK: File transfer

    private func nextReq() -> UInt8 {
        defer { nextReqID = nextReqID == 255 ? 1 : nextReqID + 1 }
        return nextReqID
    }

    private func writeCtrl(_ bytes: [UInt8]) throws {
        guard let p = peripheral, state == .ready, let c = char(Janis.xferCtrl) else { throw JanisError.notConnected }
        p.writeValue(Data(bytes), for: c, type: .withResponse)
    }

    private func beginTransfer(_ label: String) throws {
        guard state == .ready else { throw JanisError.notConnected }
        guard !transferRunning else { throw JanisError.busy }
        transferRunning = true
        mailbox.reset()
        transferLabel = label
        transferProgress = 0
    }

    private func endTransfer() {
        transferRunning = false
        transferProgress = nil
        transferLabel = ""
    }

    func readFile(_ path: String) async throws -> Data {
        try beginTransfer("Reading \(path)")
        defer { endTransfer() }
        let req = nextReq()
        try writeCtrl([0x10, req] + Array(path.utf8))

        var expected: Int?
        var received = Data()
        var nextSeq = 0
        var finalCRC: UInt32?

        while true {
            // The completion event travels over GATT while data may travel over the L2CAP channel, so the two can
            // arrive in either order. Finish only when both the event and every byte are in.
            if let crc = finalCRC, let e = expected, received.count >= e {
                if received.count != e { throw JanisError.badData("Expected \(e) bytes but received \(received.count).") }
                guard CRC32.checksum(received) == crc else { throw JanisError.crc }
                transferProgress = 1
                return received
            }
            guard let ev = await mailbox.next(timeout: 15) else {
                try? writeCtrl([0x14, req])
                throw JanisError.timeout
            }
            switch ev {
            case .disconnected:
                throw JanisError.notConnected
            case .ctrl(let m):
                guard m.count >= 3, m[1] == req else { continue }
                if m[0] == 0x90 {
                    if m[2] != 0 { throw JanisError.device(status: Int(m[2])) }
                    guard m.count >= 7 else { throw JanisError.badData("Short READ response") }
                    expected = ByteReader(Data(m)).u32(3)
                    if let e = expected, e > 65536 * 2 { throw JanisError.device(status: 6) }
                } else if m[0] == 0x92 {
                    if m[2] != 0 { throw JanisError.device(status: Int(m[2])) }
                    guard m.count >= 7 else { throw JanisError.badData("Short FINISH response") }
                    finalCRC = UInt32(truncatingIfNeeded: ByteReader(Data(m)).u32(3))
                    if expected == nil { expected = received.count }
                }
            case .data(let d):
                guard d.count >= 3, d[0] == req else { continue }
                let seq = Int(d[1]) | (Int(d[2]) << 8)
                if seq != nextSeq & 0xFFFF {
                    throw JanisError.badData("Data chunk out of order.")
                }
                nextSeq += 1
                received.append(contentsOf: d[3...])
                if let e = expected, e > 0 { transferProgress = min(Double(received.count) / Double(e), 1) }
            }
        }
    }

    func writeFile(_ path: String, data: Data) async throws {
        guard data.count <= 65536 else { throw JanisError.device(status: 6) }
        try beginTransfer("Uploading \(path)")
        defer { endTransfer() }
        let req = nextReq()
        try writeCtrl([0x11, req] + le32(data.count) + Array(path.utf8))

        // Wait for the 0x91 acceptance.
        while true {
            guard let ev = await mailbox.next(timeout: 10) else { throw JanisError.timeout }
            if case .disconnected = ev { throw JanisError.notConnected }
            if case .ctrl(let m) = ev, m.count >= 3, m[1] == req, m[0] == 0x91 {
                if m[2] != 0 { throw JanisError.device(status: Int(m[2])) }
                break
            }
        }

        guard let p = peripheral, let dataChar = char(Janis.xferData) else { throw JanisError.notConnected }
        let maxWrite = p.maximumWriteValueLength(for: .withoutResponse)
        let chunk = max(20, min(160, maxWrite - 3))
        let total = data.count
        var offset = 0
        var seq = 0

        while offset < total {
            let n = min(chunk, total - offset)
            var packet = Data([req])
            packet.append(contentsOf: le16(seq & 0xFFFF))
            packet.append(data.subdata(in: offset..<(offset + n)))

            // Respect the radio's own flow control.
            var waited = 0
            while !p.canSendWriteWithoutResponse {
                try await Task.sleep(nanoseconds: 4_000_000)
                waited += 4
                if waited > 5000 { throw JanisError.timeout }
                if state != .ready { throw JanisError.notConnected }
            }
            p.writeValue(packet, for: dataChar, type: .withoutResponse)
            offset += n
            seq += 1
            transferProgress = Double(offset) / Double(total)

            if seq % 16 == 0 && offset < total {
                try await waitForAck(req: req, seq: seq - 1)
            }
        }

        try writeCtrl([0x13, req] + le32(Int(CRC32.checksum(data))))
        while true {
            guard let ev = await mailbox.next(timeout: 10) else { throw JanisError.timeout }
            switch ev {
            case .disconnected: throw JanisError.notConnected
            case .ctrl(let m):
                guard m.count >= 3, m[1] == req else { continue }
                if m[0] == 0x92 {
                    if m[2] != 0 { throw JanisError.device(status: Int(m[2])) }
                    return
                }
            case .data: continue
            }
        }
    }

    private func waitForAck(req: UInt8, seq: Int) async throws {
        while true {
            guard let ev = await mailbox.next(timeout: 8) else {
                try? writeCtrl([0x14, req])
                throw JanisError.timeout
            }
            switch ev {
            case .disconnected: throw JanisError.notConnected
            case .ctrl(let m):
                guard m.count >= 3, m[1] == req else { continue }
                if m[0] == 0x93 {
                    let acked = Int(m[2]) | (m.count > 3 ? Int(m[3]) << 8 : 0)
                    if acked >= seq { return }
                } else if m[0] == 0x92, m[2] != 0 {
                    throw JanisError.device(status: Int(m[2]))
                }
            case .data: continue
            }
        }
    }

    func deleteFile(_ path: String) async throws {
        try beginTransfer("Deleting \(path)")
        defer { endTransfer() }
        let req = nextReq()
        try writeCtrl([0x12, req] + Array(path.utf8))
        while true {
            guard let ev = await mailbox.next(timeout: 8) else { throw JanisError.timeout }
            if case .disconnected = ev { throw JanisError.notConnected }
            if case .ctrl(let m) = ev, m.count >= 3, m[1] == req, m[0] == 0x94 {
                if m[2] != 0 { throw JanisError.device(status: Int(m[2])) }
                return
            }
        }
    }

    // MARK: Bulk channel

    func openBulkChannel() {
        guard useBulkChannel, state == .ready, !bulkActive, !bulkOpening, let p = peripheral else { return }
        bulkOpening = true
        log("opening high-speed channel")
        p.openL2CAPChannel(Self.bulkPSM)
    }

    func closeBulkChannel(_ reason: String) {
        if let ch = bulkChannel {
            ch.inputStream.close()
            ch.outputStream.close()
            ch.inputStream.remove(from: .main, forMode: .default)
            ch.outputStream.remove(from: .main, forMode: .default)
        }
        bulkChannel = nil
        bulkReader = nil
        bulkOpening = false
        if bulkActive { log("high-speed channel closed: \(reason)") }
        bulkActive = false
    }

    fileprivate func bulkDidOpen(_ channel: CBL2CAPChannel?, error: Error?) {
        bulkOpening = false
        guard let channel, error == nil else {
            log("high-speed channel unavailable (\(error?.localizedDescription ?? "no channel")); using the standard link")
            return
        }
        let reader = BulkReader(
            onPacket: { [weak self] bytes in
                guard let self else { return }
                if bytes.first == 0 { self.handleStreamPacket(bytes) } else { self.mailbox.push(.data(bytes)) }
            },
            onClosed: { [weak self] reason in self?.closeBulkChannel(reason) })
        bulkReader = reader
        bulkChannel = channel
        for stream in [channel.inputStream, channel.outputStream] as [Stream] {
            stream.delegate = reader
            stream.schedule(in: .main, forMode: .default)
            stream.open()
        }
        bulkActive = true
        log("high-speed channel open")
    }

    // MARK: Live screen stream
    //
    // The device sends only the 8x8 tiles that changed (solid, run-length or raw), one frame at a time, and waits
    // for our acknowledgement. We apply tiles to a local 128x128 buffer and acknowledge complete frames only.

    func startStream(fps: Int = 5) {
        guard state == .ready else { return }
        screen565 = [UInt16](repeating: 0, count: screen565.count)
        streamValid = false
        streaming = true
        streamFramesThisSecond = 0
        streamClock = Date()
        try? writeCtrl([0x20, UInt8(min(max(fps, 1), 10))])
    }

    func stopStream() {
        guard streaming else { return }
        streaming = false
        streamFPS = 0
        if state == .ready { try? writeCtrl([0x21, 0]) }
    }

    private func handleStreamPacket(_ b: [UInt8]) {
        guard streaming, b.count >= 4 else { return }
        let frame = b[1], pkt = b[2], last = (b[3] & 1) != 0
        if pkt == 0 {
            streamFrame = frame
            streamNextPacket = 0
            streamValid = true
        }
        guard streamValid, frame == streamFrame, pkt == streamNextPacket else {
            streamValid = false   // missed a packet; the device resends the difference when it gets no acknowledgement
            return
        }
        streamNextPacket = pkt &+ 1

        let w = Janis.screenWidth, tile = 8, tilesX = Janis.screenWidth / tile
        var i = 4
        func put(_ idx: Int, _ px: (Int) -> UInt16) {
            let x0 = (idx % tilesX) * tile, y0 = (idx / tilesX) * tile
            guard y0 + tile <= Janis.screenHeight else { return }
            for r in 0..<tile { for c in 0..<tile { screen565[(y0 + r) * w + x0 + c] = px(r * tile + c) } }
        }
        while i + 3 <= b.count {
            let idx = Int(b[i]) | (Int(b[i + 1]) << 8)
            let mode = b[i + 2]
            i += 3
            switch mode {
            case 1:
                guard i + 2 <= b.count else { streamValid = false; return }
                let v = UInt16(b[i]) | (UInt16(b[i + 1]) << 8)
                i += 2
                put(idx) { _ in v }
            case 2:
                guard i < b.count else { streamValid = false; return }
                let runs = Int(b[i]); i += 1
                guard i + runs * 3 <= b.count else { streamValid = false; return }
                var pixels = [UInt16](); pixels.reserveCapacity(tile * tile)
                for _ in 0..<runs {
                    let n = Int(b[i]), v = UInt16(b[i + 1]) | (UInt16(b[i + 2]) << 8)
                    i += 3
                    pixels.append(contentsOf: repeatElement(v, count: n))
                }
                guard pixels.count == tile * tile else { streamValid = false; return }
                put(idx) { pixels[$0] }
            case 0:
                guard i + tile * tile * 2 <= b.count else { streamValid = false; return }
                let base = i
                i += tile * tile * 2
                put(idx) { UInt16(b[base + $0 * 2]) | (UInt16(b[base + $0 * 2 + 1]) << 8) }
            default:
                streamValid = false
                return
            }
        }

        if last {
            renderLiveScreen()
            try? writeCtrl([0x22, frame])
            streamFramesThisSecond += 1
            if Date().timeIntervalSince(streamClock) >= 1 {
                streamFPS = streamFramesThisSecond
                streamFramesThisSecond = 0
                streamClock = Date()
            }
        }
    }

    private func renderLiveScreen() {
        let w = Janis.screenWidth, h = Janis.screenHeight
        var rgba = [UInt8](repeating: 255, count: w * h * 4)
        for i in 0..<(w * h) {
            let v = Int(screen565[i])
            rgba[i * 4] = UInt8((((v >> 11) & 0x1F) * 255 + 15) / 31)
            rgba[i * 4 + 1] = UInt8((((v >> 5) & 0x3F) * 255 + 31) / 63)
            rgba[i * 4 + 2] = UInt8(((v & 0x1F) * 255 + 15) / 31)
        }
        liveScreen = FaceImage.image(rgba: rgba, width: w, height: h)
    }

    // MARK: Convenience reads

    func downloadLog() async throws -> String {
        let d = try await readFile("/log")
        return String(decoding: d, as: UTF8.self)
    }

    func listFiles() async throws -> [DeviceFile] {
        let d = try await readFile("/list")
        return String(decoding: d, as: UTF8.self)
            .split(whereSeparator: \.isNewline)
            .compactMap { line -> DeviceFile? in
                let parts = line.split(separator: "\t")
                guard parts.count >= 2, let size = Int(parts[1]) else { return nil }
                return DeviceFile(path: String(parts[0]), size: size)
            }
    }

    /// Returns the screen as RGB565 pixels converted to 8-bit RGBA, 128x128.
    func screenshotRGBA() async throws -> (pixels: [UInt8], width: Int, height: Int) {
        let d = try await readFile("/screen")
        let w = Janis.screenWidth, h = Janis.screenHeight
        guard d.count >= w * h * 2 else { throw JanisError.badData("Screenshot was truncated.") }
        let b = [UInt8](d)
        var out = [UInt8](repeating: 255, count: w * h * 4)
        for i in 0..<(w * h) {
            let v = Int(b[i * 2]) | (Int(b[i * 2 + 1]) << 8)
            let r = (v >> 11) & 0x1F, g = (v >> 5) & 0x3F, bl = v & 0x1F
            out[i * 4] = UInt8((r * 255 + 15) / 31)
            out[i * 4 + 1] = UInt8((g * 255 + 31) / 63)
            out[i * 4 + 2] = UInt8((bl * 255 + 15) / 31)
        }
        return (out, w, h)
    }
}

// MARK: - CBCentralManagerDelegate

extension JanisLink: CBCentralManagerDelegate {
    nonisolated func centralManagerDidUpdateState(_ central: CBCentralManager) {
        MainActor.assumeIsolated {
            switch central.state {
            case .poweredOn:
                if let p = peripheral, p.state == .connected {
                    if chars.isEmpty {
                        state = .discovering
                        p.delegate = self
                        p.discoverServices([Janis.service])   // restored/already-connected link: start reading it
                    } else {
                        state = .ready
                    }
                } else if autoConnect {
                    connectStored()
                } else if state != .scanning {
                    state = .unpaired
                }
            case .poweredOff:
                state = .bluetoothOff
            case .unauthorized:
                state = .unauthorized
            default:
                break
            }
            log("bluetooth state: \(central.state.rawValue)")
        }
    }

    nonisolated func centralManager(_ central: CBCentralManager, willRestoreState dict: [String: Any]) {
        MainActor.assumeIsolated {
            if let list = dict[CBCentralManagerRestoredStatePeripheralsKey] as? [CBPeripheral], let p = list.first {
                peripheral = p
                p.delegate = self
                UserDefaults.standard.set(p.identifier.uuidString, forKey: Self.storedKey)
                log("restored by system")
            }
        }
    }

    nonisolated func centralManager(_ central: CBCentralManager, didDiscover p: CBPeripheral,
                                    advertisementData: [String: Any], rssi RSSI: NSNumber) {
        MainActor.assumeIsolated {
            let name = (advertisementData[CBAdvertisementDataLocalNameKey] as? String) ?? p.name
            guard name == Janis.deviceName else { return }
            log("found \(name ?? "?") (rssi \(RSSI))")
            connect(p)
        }
    }

    nonisolated func centralManager(_ central: CBCentralManager, didConnect p: CBPeripheral) {
        MainActor.assumeIsolated {
            UserDefaults.standard.set(p.identifier.uuidString, forKey: Self.storedKey)
            state = .discovering
            log("connected")
            p.discoverServices([Janis.service])
        }
    }

    nonisolated func centralManager(_ central: CBCentralManager, didFailToConnect p: CBPeripheral, error: Error?) {
        MainActor.assumeIsolated {
            log("connect failed: \(error?.localizedDescription ?? "?")")
            if !forgotten { central.connect(p, options: nil) }
        }
    }

    nonisolated func centralManager(_ central: CBCentralManager, didDisconnectPeripheral p: CBPeripheral, error: Error?) {
        MainActor.assumeIsolated {
            log("disconnected\(error.map { ": \($0.localizedDescription)" } ?? "")")
            chars.removeAll()
            streaming = false
            streamFPS = 0
            closeBulkChannel("device disconnected")
            mailbox.push(.disconnected)
            guard !forgotten else { return }
            guard autoConnect else {
                state = .unpaired               // manual mode: the user taps "Find JANIS"
                return
            }
            state = .connecting
            central.connect(p, options: nil)    // iOS reconnects as soon as the device is back in range
        }
    }
}

// MARK: - CBPeripheralDelegate

extension JanisLink: CBPeripheralDelegate {
    nonisolated func peripheral(_ p: CBPeripheral, didDiscoverServices error: Error?) {
        MainActor.assumeIsolated {
            if let error {
                lastError = "Service discovery failed: \(error.localizedDescription) [\((error as NSError).domain) \((error as NSError).code)]"
                log(lastError ?? "")
                return
            }
            log("services: \((p.services ?? []).map { $0.uuid.uuidString }.joined(separator: ", "))")
            guard let s = p.services?.first(where: { $0.uuid == Janis.service }) else {
                lastError = "The device does not expose the JANIS service. Is it running firmware 0.3 or newer?"
                return
            }
            // Ask for characteristics one at a time with explicit UUIDs, so a refusal names the culprit.
            chars.removeAll()
            failedChars.removeAll()
            discoveryQueue = [Janis.info, Janis.status, Janis.nav, Janis.config, Janis.control, Janis.xferCtrl, Janis.xferData]
            discoverNext(p, s)
        }
    }

    private func discoverNext(_ p: CBPeripheral, _ s: CBService) {
        guard !discoveryQueue.isEmpty else { finishDiscovery(p); return }
        let id = discoveryQueue.removeFirst()
        discovering = id
        p.discoverCharacteristics([id], for: s)
    }

    private func finishDiscovery(_ p: CBPeripheral) {
        let essential = [Janis.info, Janis.status, Janis.nav, Janis.config]
        let missing = essential.filter { chars[$0] == nil }
        if !failedChars.isEmpty { log("characteristics refused: \(failedChars.joined(separator: "; "))") }
        guard missing.isEmpty else {
            lastError = "Could not access characteristics \(missing.map { String($0.uuidString.suffix(2)) }.joined(separator: ", ")). Details are in Diagnostics > Connection events."
            return
        }
        for id in [Janis.status, Janis.config, Janis.xferCtrl, Janis.xferData] {
            if let c = chars[id] { p.setNotifyValue(true, for: c) }
        }
        if let c = chars[Janis.info] { p.readValue(for: c) }
        if let c = chars[Janis.config] { p.readValue(for: c) }
        if let c = chars[Janis.status] { p.readValue(for: c) }
        state = .ready
        log("service ready (\(chars.count) of 7 characteristics)")
        syncTime()
        openBulkChannel()
    }

    nonisolated func peripheral(_ p: CBPeripheral, didDiscoverCharacteristicsFor s: CBService, error: Error?) {
        MainActor.assumeIsolated {
            if let error {
                let ns = error as NSError
                failedChars.append("\(discovering.map { String($0.uuidString.suffix(2)) } ?? "?"): \(error.localizedDescription) [\(ns.domain) \(ns.code)]")
            }
            for c in s.characteristics ?? [] { chars[c.uuid] = c }
            discoverNext(p, s)
        }
    }

    nonisolated func peripheral(_ p: CBPeripheral, didOpen channel: CBL2CAPChannel?, error: Error?) {
        MainActor.assumeIsolated { bulkDidOpen(channel, error: error) }
    }

    nonisolated func peripheral(_ p: CBPeripheral, didUpdateValueFor c: CBCharacteristic, error: Error?) {
        MainActor.assumeIsolated {
            if let error {
                let ns = error as NSError
                log("read/notify error on characteristic \(c.uuid.uuidString.suffix(2)): \(error.localizedDescription) [\(ns.domain) \(ns.code)]")
                return
            }
            guard let v = c.value else { return }
            switch c.uuid {
            case Janis.info:
                if let i = DeviceInfo(data: v) {
                    info = i
                    if i.protocolVersion != Janis.protocolVersion {
                        lastError = "Firmware speaks protocol \(i.protocolVersion), this app expects \(Janis.protocolVersion). Update one of them."
                    }
                }
            case Janis.status:
                if let s = DeviceStatus(data: v) { status = s }
            case Janis.config:
                settings = DeviceSettings(tlv: v)
                settingsLoaded = true
            case Janis.xferCtrl:
                mailbox.push(.ctrl([UInt8](v)))
            case Janis.xferData:
                let bytes = [UInt8](v)
                if bytes.first == 0 { handleStreamPacket(bytes) } else { mailbox.push(.data(bytes)) }
            default:
                break
            }
        }
    }

    nonisolated func peripheral(_ p: CBPeripheral, didWriteValueFor c: CBCharacteristic, error: Error?) {
        MainActor.assumeIsolated {
            if let error {
                let ns = error as NSError
                log("write error on characteristic \(c.uuid.uuidString.suffix(2)): \(error.localizedDescription) [\(ns.domain) \(ns.code)]")
            }
        }
    }
}
