import SwiftUI

struct SettingsView: View {
    @ObservedObject var link = JanisLink.shared

    private func bind<T>(_ kp: WritableKeyPath<DeviceSettings, T>) -> Binding<T> {
        Binding(get: { link.settings[keyPath: kp] }, set: { v in link.update { $0[keyPath: kp] = v } })
    }

    private func intBind(_ kp: WritableKeyPath<DeviceSettings, Int>) -> Binding<Double> {
        Binding(get: { Double(link.settings[keyPath: kp]) }, set: { v in link.update { $0[keyPath: kp] = Int(v.rounded()) } })
    }

    private func colourBind(_ kp: WritableKeyPath<DeviceSettings, Int>, fallback: Color) -> Binding<Color> {
        Binding(get: {
            let v = link.settings[keyPath: kp]
            return v == 0 ? fallback : RGB565.color(UInt16(v))
        }, set: { c in
            link.update { $0[keyPath: kp] = Int(RGB565.from(c)) }
        })
    }

    var body: some View {
        NavigationStack {
            Form {
                Section { ConnectionCard() }

                Section {
                    Toggle("High-speed channel (L2CAP)", isOn: $link.useBulkChannel)
                    Text(link.bulkActive ? "Active. Screen and file data use the credit-controlled channel."
                                         : "Off or unavailable. Standard Bluetooth notifications are used.")
                        .font(.footnote).foregroundStyle(.secondary)
                } header: { Text("Connection") } footer: {
                    Text("Turn this off if the device misbehaves right after connecting. It only changes how bulk data travels.")
                }

                if link.state != .ready || !link.settingsLoaded {
                    Section { Text("Connect to JANIS to change its settings.").foregroundStyle(.secondary) }
                } else {
                    Section("Display") {
                        slider("Brightness", intBind(\.brightness), 15...255, step: 5, unit: "")
                        slider("Dim after", intBind(\.dimAfterS), 0...120, step: 5, unit: " s", zero: "never")
                        slider("Backlight off after", intBind(\.offAfterS), 0...300, step: 5, unit: " s", zero: "never")
                        Toggle("Keep screen on while navigating", isOn: bind(\.keepOnNav))
                        Toggle("Show speed on navigation screen", isOn: bind(\.showSpeed))
                    }

                    Section("Colours") {
                        ColorPicker("Accent", selection: colourBind(\.accent, fallback: Color(red: 90 / 255, green: 205 / 255, blue: 165 / 255)))
                        ColorPicker("Urgent accent", selection: colourBind(\.accentUrgent, fallback: Color(red: 255 / 255, green: 190 / 255, blue: 60 / 255)))
                        Button("Reset colours to default") { link.update { $0.accent = 0; $0.accentUrgent = 0 } }
                    }

                    Section("Navigation") {
                        slider("Turn alert distance", intBind(\.turnAlertM), 30...500, step: 10, unit: " m")
                        Toggle("Alert LED", isOn: bind(\.led))
                        Picker("Units", selection: bind(\.units)) {
                            Text("Metric").tag(0)
                            Text("Imperial").tag(1)
                        }
                    }

                    Section("Clock") {
                        Toggle("24-hour clock", isOn: bind(\.clock24))
                        Button("Sync time from this phone") { link.syncTime() }
                    }

                    Section("Buttons") {
                        slider("Long press", intBind(\.longPressMs), 400...2000, step: 50, unit: " ms")
                        Text("Hold Right opens the menu. If track skipping feels hard to trigger, lengthen the long press a little.")
                            .font(.footnote).foregroundStyle(.secondary)
                    }

                    Section("Device label") {
                        TextField("Name shown on the device (16 characters)", text: bind(\.label))
                            .onChange(of: link.settings.label) { _, v in
                                if v.count > 16 { link.update { $0.label = String(v.prefix(16)) } }
                            }
                    }

                    Section("This device") {
                        Button("Forget this JANIS", role: .destructive) { link.forgetDevice() }
                    }
                }
            }
            .navigationTitle("Settings")
        }
    }

    private func slider(_ title: String, _ value: Binding<Double>, _ range: ClosedRange<Double>,
                        step: Double, unit: String, zero: String? = nil) -> some View {
        VStack(alignment: .leading) {
            HStack {
                Text(title)
                Spacer()
                Text(value.wrappedValue == 0 && zero != nil ? zero! : "\(Int(value.wrappedValue))\(unit)")
                    .foregroundStyle(.secondary).monospacedDigit()
            }
            Slider(value: value, in: range, step: step)
        }
    }
}
