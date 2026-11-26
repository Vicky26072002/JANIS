import SwiftUI

struct ConnectionCard: View {
    @ObservedObject var link = JanisLink.shared

    var body: some View {
        HStack(spacing: 12) {
            Circle()
                .fill(link.state == .ready ? Color.green : (link.state == .connecting || link.state == .scanning || link.state == .discovering ? Color.orange : Color.red))
                .frame(width: 12, height: 12)
            VStack(alignment: .leading, spacing: 2) {
                Text(link.info?.name.isEmpty == false ? link.info!.name : "JANIS").font(.headline)
                Text(link.state.text).font(.subheadline).foregroundStyle(.secondary)
            }
            Spacer()
            if link.state == .unpaired || link.state == .scanning {
                Button(link.state == .scanning ? "Searching" : "Find JANIS") { link.findDevice() }
                    .buttonStyle(.borderedProminent)
                    .disabled(link.state == .scanning)
            }
        }
    }
}

struct DashboardView: View {
    @ObservedObject var link = JanisLink.shared
    @State private var screenshot: UIImage?
    @State private var busy = false
    @State private var shotError: String?

    var body: some View {
        NavigationStack {
            List {
                Section { ConnectionCard() }

                if link.state == .ready {
                    Section("Live screen") {
                        HStack {
                            Spacer()
                            Group {
                                if let img = link.streaming ? (link.liveScreen ?? screenshot) : screenshot {
                                    Image(uiImage: img).interpolation(.none).resizable().scaledToFit()
                                } else {
                                    Rectangle().fill(Color.black.opacity(0.85))
                                        .overlay(Text("No capture yet").foregroundStyle(.secondary).font(.footnote))
                                }
                            }
                            .frame(width: 256, height: 256)
                            .clipShape(RoundedRectangle(cornerRadius: 6))
                            Spacer()
                        }
                        Toggle("Live view", isOn: Binding(get: { link.streaming },
                                                          set: { $0 ? link.startStream(fps: 5) : link.stopStream() }))
                        if link.streaming {
                            Text("\(link.streamFPS) frames/s via \(link.bulkActive ? "high-speed channel" : "standard link"). Only changed parts of the screen are sent.")
                                .font(.footnote).foregroundStyle(.secondary)
                        }
                        Button(busy ? "Capturing..." : "Capture now") { Task { await capture() } }.disabled(busy || link.streaming)
                        if let e = shotError { Text(e).font(.footnote).foregroundStyle(.red) }
                    }

                    if let s = link.status {
                        Section("Status") {
                            row("Battery", s.battery < 0 ? "unknown" : "\(s.battery)%" + (s.charging ? " (charging)" : ""))
                            row("Screen", s.screenOff ? "off" : s.screenName)
                            row("Backlight", "\(s.backlight) / 255")
                            row("Phone link", s.phoneLink ? "up" : "down")
                            row("Navigation", s.navActive ? "active" : "idle")
                            row("Call", s.callActive ? "ringing or active" : "none")
                            row("Music", s.musicPlaying ? "playing" : "stopped")
                            row("Clock", s.clockSet ? "set" : "not set")
                            row("Active face", s.activeFace == 0xFF ? "built-in" : "slot \(s.activeFace)")
                            row("Uptime", uptime(s.uptime))
                        }
                    }

                    Section("Quick actions") {
                        Button("Find it (flash LED and screen)") { link.send(.identify(seconds: 5)) }
                        Button("Wake screen") { link.send(.wakeScreen) }
                        Button("Sync clock from this phone") { link.syncTime() }
                    }
                }
            }
            .navigationTitle("JANIS")
            .onDisappear { link.stopStream() }
        }
    }

    private func row(_ k: String, _ v: String) -> some View {
        HStack { Text(k); Spacer(); Text(v).foregroundStyle(.secondary) }
    }

    private func uptime(_ s: Int) -> String {
        let h = s / 3600, m = (s % 3600) / 60
        return h > 0 ? "\(h) h \(m) min" : "\(m) min \(s % 60) s"
    }

    @MainActor private func capture() async {
        guard !busy, link.state == .ready else { return }
        busy = true
        defer { busy = false }
        do {
            let shot = try await link.screenshotRGBA()
            screenshot = FaceImage.image(rgba: shot.pixels, width: shot.width, height: shot.height)
            shotError = nil
        } catch {
            shotError = error.localizedDescription
        }
    }
}
