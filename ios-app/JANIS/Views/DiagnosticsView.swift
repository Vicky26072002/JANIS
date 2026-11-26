import SwiftUI

struct DiagnosticsView: View {
    @ObservedObject var link = JanisLink.shared
    @State private var logText: String?
    @State private var files: [DeviceFile] = []
    @State private var busy = false
    @State private var confirmReset = false
    @State private var showEvents = false

    var body: some View {
        NavigationStack {
            List {
                Section { ConnectionCard() }

                if let i = link.info {
                    Section("Hardware and firmware") {
                        row("Firmware", i.firmware)
                        row("Protocol", "\(i.protocolVersion)")
                        row("Display", "\(i.displayName), \(i.width)x\(i.height)")
                        row("Phone link", i.linkName)
                        row("Bluetooth address", i.address)
                        row("Flash", mb(i.flashSize))
                        row("PSRAM", mb(i.psramSize))
                        row("Storage", "\(kb(link.status?.fsUsed ?? 0)) of \(kb(i.fsTotal)) used")
                    }
                }

                if let s = link.status {
                    Section("Health") {
                        row("Free heap", kb(s.heapFree))
                        row("Lowest free heap", kb(s.heapMin))
                        row("Free PSRAM", kb(s.psramFree))
                        row("Last restart", s.resetReasonText)
                        if s.resetWasAbnormal || !s.cleanShutdown {
                            Label("The last session ended abnormally. Download the log to see why.", systemImage: "exclamationmark.triangle")
                                .foregroundStyle(.orange).font(.footnote)
                        }
                        row("Log lines on device", "\(s.logLines)")
                    }
                }

                if link.state == .ready {
                    Section("Log") {
                        Button(busy ? "Working..." : "Download log") { Task { await loadLog() } }.disabled(busy)
                        if let t = logText {
                            ShareLink(item: t) { Label("Share log", systemImage: "square.and.arrow.up") }
                            NavigationLink("Read log (\(t.split(separator: "\n").count) lines)") { LogReader(text: t) }
                        }
                        Button("Clear log on device", role: .destructive) { link.send(.clearLog) }
                    }

                    Section("Files on the device") {
                        Button(busy ? "Working..." : "Refresh list") { Task { await loadFiles() } }.disabled(busy)
                        ForEach(files) { f in
                            HStack { Text(f.path).font(.system(.footnote, design: .monospaced)); Spacer(); Text("\(f.size) B").foregroundStyle(.secondary) }
                                .swipeActions {
                                    Button("Delete", role: .destructive) { Task { await delete(f.path) } }
                                }
                        }
                    }

                    Section("Show on device") {
                        // screen ids match the firmware enum: 0 Home, 1 Navigation, 2 Media, 3 Menu, 4 Messages, 6 Brightness, 7 About
                        ForEach([("Home", 0), ("Navigation", 1), ("Media", 2), ("Menu", 3), ("Messages", 4), ("Brightness", 6), ("About", 7)], id: \.1) { item in
                            Button(item.0) { link.send(.showScreen(item.1)) }
                        }
                    }
                    Section("Control") {
                        Button("Reboot") { link.send(.reboot) }
                        Button("Deep sleep (wake with OK)") { link.send(.sleep) }
                        Button("Factory reset", role: .destructive) { confirmReset = true }
                    }
                }

                if let p = link.transferProgress {
                    Section("Transfer") {
                        ProgressView(value: p) { Text(link.transferLabel).font(.footnote) }
                    }
                }

                Section {
                    DisclosureGroup("Connection events", isExpanded: $showEvents) {
                        ForEach(Array(link.events.reversed().enumerated()), id: \.offset) { _, e in
                            Text(e).font(.system(.caption2, design: .monospaced))
                        }
                    }
                }
            }
            .navigationTitle("Diagnostics")
            .confirmationDialog("Erase settings, faces and images and restart JANIS?", isPresented: $confirmReset, titleVisibility: .visible) {
                Button("Factory reset", role: .destructive) { link.send(.factoryReset) }
            }
        }
    }

    private func row(_ k: String, _ v: String) -> some View {
        HStack { Text(k); Spacer(); Text(v).foregroundStyle(.secondary).multilineTextAlignment(.trailing) }
    }
    private func kb(_ b: Int) -> String { b >= 1_048_576 ? String(format: "%.1f MB", Double(b) / 1_048_576) : "\(b / 1024) KB" }
    private func mb(_ b: Int) -> String { "\(b / 1_048_576) MB" }

    @MainActor private func loadLog() async {
        busy = true
        defer { busy = false }
        do { logText = try await link.downloadLog() } catch { link.lastError = error.localizedDescription }
    }

    @MainActor private func loadFiles() async {
        busy = true
        defer { busy = false }
        do { files = try await link.listFiles() } catch { link.lastError = error.localizedDescription }
    }

    @MainActor private func delete(_ path: String) async {
        do {
            try await link.deleteFile(path)
            files.removeAll { $0.path == path }
        } catch { link.lastError = error.localizedDescription }
    }
}

struct LogReader: View {
    let text: String
    var body: some View {
        ScrollView {
            Text(text).font(.system(.caption2, design: .monospaced))
                .frame(maxWidth: .infinity, alignment: .leading).padding()
                .textSelection(.enabled)
        }
        .navigationTitle("Device log")
    }
}
