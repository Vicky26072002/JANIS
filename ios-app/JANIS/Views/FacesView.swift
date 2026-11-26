import SwiftUI
import PhotosUI

// MARK: - Slot list

struct FacesView: View {
    @ObservedObject var link = JanisLink.shared
    @State private var files: [DeviceFile] = []
    @State private var loading = false

    private func has(_ path: String) -> DeviceFile? { files.first { $0.path == path } }

    var body: some View {
        NavigationStack {
            List {
                Section { ConnectionCard() }
                if link.state == .ready {
                    Section("Face slots") {
                        ForEach(0..<16, id: \.self) { n in
                            NavigationLink {
                                FaceEditorView(slot: n, exists: has("/face/\(n).jfc") != nil) { Task { await reload() } }
                            } label: {
                                HStack {
                                    VStack(alignment: .leading) {
                                        Text("Slot \(n)")
                                        Text(has("/face/\(n).jfc").map { "\($0.size) bytes" } ?? "empty")
                                            .font(.footnote).foregroundStyle(.secondary)
                                    }
                                    Spacer()
                                    if link.status?.activeFace == n { Label("Active", systemImage: "checkmark.circle.fill").labelStyle(.iconOnly).foregroundStyle(.green) }
                                }
                            }
                        }
                    }
                    Section {
                        Button("Use built-in home screen") { link.update { $0.face = 0xFF } }
                        Button(loading ? "Loading..." : "Refresh") { Task { await reload() } }.disabled(loading)
                    } footer: {
                        Text("A face replaces the home screen. Up to 32 widgets and 2 KB per face.")
                    }
                }
            }
            .navigationTitle("Faces")
            .task(id: link.state == .ready) { if link.state == .ready { await reload() } }
        }
    }

    @MainActor private func reload() async {
        loading = true
        defer { loading = false }
        do { files = try await link.listFiles() } catch { link.lastError = error.localizedDescription }
    }
}

// MARK: - Editor

struct FaceEditorView: View {
    let slot: Int
    let exists: Bool
    var onChange: () -> Void

    @ObservedObject var link = JanisLink.shared
    @State private var face = Face()
    @State private var loaded = false
    @State private var editing: FaceWidget?
    @State private var busy = false
    @State private var status: String?
    @State private var imageSlot = 0
    @State private var photo: PhotosPickerItem?
    @State private var fillImage = false
    @State private var imageCache: [Int: UIImage] = [:]

    private var bgColour: Binding<Color> {
        Binding(get: { RGB565.color(face.background) }, set: { face.background = RGB565.from($0) })
    }

    var body: some View {
        Form {
            Section {
                HStack {
                    Spacer()
                    FacePreview(face: face, images: imageCache)
                        .frame(width: 256, height: 256)
                        .clipShape(RoundedRectangle(cornerRadius: 4))
                    Spacer()
                }
                ColorPicker("Background colour", selection: bgColour)
                Stepper("Background image: \(face.backgroundImage.map { "slot \($0)" } ?? "none")",
                        onIncrement: { face.backgroundImage = min((face.backgroundImage ?? -1) + 1, 15) },
                        onDecrement: { face.backgroundImage = (face.backgroundImage ?? 0) > 0 ? face.backgroundImage! - 1 : nil })
            } footer: { Text("Approximate preview. Use Preview on JANIS for the real rendering.") }

            Section("Widgets (drawn in this order)") {
                ForEach($face.widgets) { $w in
                    Button { editing = w } label: {
                        HStack {
                            Image(systemName: w.type.symbol).frame(width: 26)
                            VStack(alignment: .leading) {
                                Text(w.type == .text && !w.text.isEmpty ? "Text: \(w.text)" : w.type.title).foregroundStyle(.primary)
                                Text("x \(w.x)  y \(w.y)").font(.footnote).foregroundStyle(.secondary)
                            }
                            Spacer()
                            if !w.visible { Image(systemName: "eye.slash").foregroundStyle(.secondary) }
                        }
                    }
                }
                .onDelete { face.widgets.remove(atOffsets: $0) }
                .onMove { face.widgets.move(fromOffsets: $0, toOffset: $1) }

                Menu {
                    ForEach(WidgetType.allCases) { t in
                        Button { add(t) } label: { Label(t.title, systemImage: t.symbol) }
                    }
                } label: { Label("Add widget", systemImage: "plus.circle") }
            }

            Section("Images on the device") {
                Stepper("Image slot \(imageSlot)", value: $imageSlot, in: 0...15)
                Toggle("Fill and crop (otherwise fit)", isOn: $fillImage)
                PhotosPicker(selection: $photo, matching: .images) { Label("Choose photo and upload", systemImage: "photo.badge.plus") }
                    .onChange(of: photo) { _, item in
                        guard let item else { return }
                        Task { await upload(item) }
                    }
                Button("Load image slot \(imageSlot) for preview") { Task { await fetchImage(imageSlot) } }
                Button("Delete image slot \(imageSlot)", role: .destructive) { Task { await deleteImage(imageSlot) } }
            }

            Section {
                Button(busy ? "Working..." : "Save to slot \(slot)") { Task { await save(preview: false) } }.disabled(busy)
                Button("Save and preview on JANIS") { Task { await save(preview: true) } }.disabled(busy)
                Button("Stop preview") { link.send(.previewFace(0xFF)) }
                Button("Save and make active") { Task { await save(preview: false, activate: true) } }.disabled(busy)
                if let p = link.transferProgress { ProgressView(value: p) }
                if let s = status { Text(s).font(.footnote).foregroundStyle(.secondary) }
            }

            Section {
                Button("Start from a template") { face = Self.template() }
            }
        }
        .navigationTitle("Face \(slot)")
        .toolbar { EditButton() }
        .sheet(item: $editing) { w in
            WidgetEditor(widget: w) { updated in
                if let i = face.widgets.firstIndex(where: { $0.id == updated.id }) { face.widgets[i] = updated }
            }
        }
        .task {
            guard !loaded else { return }
            loaded = true
            if exists {
                do { face = try Face.decode(try await link.readFile("/face/\(slot).jfc")) }
                catch { status = "Could not load: \(error.localizedDescription)" }
            } else {
                face = Self.template()
            }
        }
    }

    private func add(_ t: WidgetType) {
        var w = FaceWidget(type: t)
        w.x = 4
        w.y = min(4 + face.widgets.count * 14, 110)
        w.w = t.defaultSize.w
        w.h = t.defaultSize.h
        if t.usesText { w.text = "Hello" }
        face.widgets.append(w)
    }

    static func template() -> Face {
        var f = Face()
        var time = FaceWidget(type: .time)
        time.x = 0; time.y = 40; time.w = 128; time.align = 1; time.font = 6; time.color = 0xFFFF
        var date = FaceWidget(type: .date)
        date.x = 0; date.y = 78; date.w = 128; date.align = 1; date.font = 3; date.color = 0x07E0
        var batt = FaceWidget(type: .battery)
        batt.x = 4; batt.y = 4; batt.w = 40; batt.font = 3; batt.p0 = 1
        var dot = FaceWidget(type: .linkDot)
        dot.x = 116; dot.y = 8; dot.w = 8; dot.h = 8; dot.color = 0x07E0; dot.color2 = 0xF800
        f.widgets = [time, date, batt, dot]
        return f
    }

    @MainActor private func save(preview: Bool, activate: Bool = false) async {
        busy = true
        defer { busy = false }
        do {
            let data = try face.encode()
            try await link.writeFile("/face/\(slot).jfc", data: data)
            status = "Saved \(data.count) bytes to slot \(slot)."
            onChange()
            if preview { link.send(.previewFace(slot)) }
            if activate { link.update { $0.face = slot } }
        } catch {
            status = error.localizedDescription
            link.lastError = error.localizedDescription
        }
    }

    @MainActor private func upload(_ item: PhotosPickerItem) async {
        busy = true
        defer { busy = false; photo = nil }
        do {
            guard let data = try await item.loadTransferable(type: Data.self), let ui = UIImage(data: data),
                  let enc = FaceImage.encode(ui, fill: fillImage) else {
                status = "That photo could not be read."
                return
            }
            try await link.writeFile("/img/\(imageSlot).bin", data: enc)
            if let img = FaceImage.decode(enc) { imageCache[imageSlot] = img }
            status = "Uploaded image to slot \(imageSlot) (\(enc.count) bytes)."
            onChange()
        } catch {
            status = error.localizedDescription
        }
    }

    @MainActor private func fetchImage(_ n: Int) async {
        busy = true
        defer { busy = false }
        do {
            let d = try await link.readFile("/img/\(n).bin")
            if let img = FaceImage.decode(d) { imageCache[n] = img; status = "Loaded image \(n)." }
            else { status = "Image \(n) could not be decoded." }
        } catch { status = error.localizedDescription }
    }

    @MainActor private func deleteImage(_ n: Int) async {
        do { try await link.deleteFile("/img/\(n).bin"); imageCache[n] = nil; status = "Deleted image \(n)."; onChange() }
        catch { status = error.localizedDescription }
    }
}

// MARK: - Widget editor

struct WidgetEditor: View {
    @State var widget: FaceWidget
    var onDone: (FaceWidget) -> Void
    @Environment(\.dismiss) private var dismiss

    private func colour(_ kp: WritableKeyPath<FaceWidget, UInt16>) -> Binding<Color> {
        Binding(get: { RGB565.color(widget[keyPath: kp]) }, set: { widget[keyPath: kp] = RGB565.from($0) })
    }

    var body: some View {
        NavigationStack {
            Form {
                Section(widget.type.title) {
                    Toggle("Visible", isOn: $widget.visible)
                    if widget.type.usesText { TextField("Text", text: $widget.text).autocorrectionDisabled() }
                    if !widget.type.variants.isEmpty {
                        Picker("Style", selection: $widget.p0) {
                            ForEach(Array(widget.type.variants.enumerated()), id: \.offset) { Text($1).tag($0) }
                        }
                    }
                    if widget.type.usesImage { Stepper("Image slot \(widget.p0)", value: $widget.p0, in: 0...15) }
                }
                Section("Position and size (screen is 128 x 128)") {
                    Stepper("X: \(widget.x)", value: $widget.x, in: -128...255)
                    Stepper("Y: \(widget.y)", value: $widget.y, in: -128...255)
                    Stepper("Width: \(widget.w)", value: $widget.w, in: 0...256)
                    Stepper("Height: \(widget.h)", value: $widget.h, in: 0...256)
                }
                Section("Appearance") {
                    ColorPicker(widget.type == .linkDot ? "Connected colour" : "Colour", selection: colour(\.color))
                    if widget.type == .linkDot { ColorPicker("Disconnected colour", selection: colour(\.color2)) }
                    if widget.type.usesFont {
                        Picker("Font", selection: $widget.font) {
                            ForEach(Array(faceFontNames.enumerated()), id: \.offset) { Text($1).tag($0) }
                        }
                        Picker("Alignment", selection: $widget.align) {
                            ForEach(Array(faceAlignNames.enumerated()), id: \.offset) { Text($1).tag($0) }
                        }
                    }
                }
                Section {
                    Text("Width 0 means to the right edge. Height 0 means one text line. Text is clipped to its box and scrolls if wider.")
                        .font(.footnote).foregroundStyle(.secondary)
                }
            }
            .navigationTitle("Widget")
            .toolbar {
                ToolbarItem(placement: .confirmationAction) { Button("Done") { onDone(widget); dismiss() } }
                ToolbarItem(placement: .cancellationAction) { Button("Cancel") { dismiss() } }
            }
        }
    }
}

// MARK: - Approximate preview

struct FacePreview: View {
    let face: Face
    let images: [Int: UIImage]

    private let fontSizes: [CGFloat] = [7, 10, 14, 11, 14, 20, 28]

    var body: some View {
        ZStack(alignment: .topLeading) {
            RGB565.color(face.background)
            if let bg = face.backgroundImage, let img = images[bg] {
                Image(uiImage: img).interpolation(.none)
            }
            ForEach(face.widgets) { w in
                if w.visible { widgetView(w) }
            }
        }
        .frame(width: 128, height: 128, alignment: .topLeading)
        .clipped()
        .scaleEffect(2, anchor: .topLeading)
        .frame(width: 256, height: 256, alignment: .topLeading)
    }

    @ViewBuilder
    private func widgetView(_ w: FaceWidget) -> some View {
        let c = RGB565.color(w.color)
        let width = w.w == 0 ? max(128 - CGFloat(w.x), 1) : CGFloat(w.w)
        let alignment: Alignment = w.align == 0 ? .leading : (w.align == 1 ? .center : .trailing)
        switch w.type {
        case .rectangle:
            Group {
                if w.p0 == 1 { Rectangle().fill(c) } else { Rectangle().stroke(c, lineWidth: 1) }
            }
            .frame(width: CGFloat(max(w.w, 1)), height: CGFloat(max(w.h, 1)))
            .offset(x: CGFloat(w.x), y: CGFloat(w.y))
        case .line:
            Path { p in
                p.move(to: CGPoint(x: w.x, y: w.y))
                p.addLine(to: CGPoint(x: w.x + w.w, y: w.y + w.h))
            }.stroke(c, lineWidth: 1)
        case .linkDot:
            Circle().fill(c).frame(width: CGFloat(max(w.w, 2)), height: CGFloat(max(w.h, 2)))
                .offset(x: CGFloat(w.x), y: CGFloat(w.y))
        case .analogClock:
            let d = CGFloat(max(w.w, 20))
            ZStack {
                Circle().stroke(c, lineWidth: 1)
                Path { p in p.move(to: CGPoint(x: d / 2, y: d / 2)); p.addLine(to: CGPoint(x: d / 2, y: d * 0.15)) }.stroke(c, lineWidth: 2)
                Path { p in p.move(to: CGPoint(x: d / 2, y: d / 2)); p.addLine(to: CGPoint(x: d * 0.75, y: d / 2)) }.stroke(c, lineWidth: 1)
            }
            .frame(width: d, height: d)
            .offset(x: CGFloat(w.x), y: CGFloat(w.y))
        case .image:
            Group {
                if let img = images[w.p0] { Image(uiImage: img).interpolation(.none) }
                else { Rectangle().fill(Color.gray.opacity(0.4)).frame(width: 40, height: 40).overlay(Image(systemName: "photo")) }
            }
            .offset(x: CGFloat(w.x), y: CGFloat(w.y))
        default:
            Text(sample(w))
                .font(.system(size: fontSizes[min(w.font, 6)], weight: w.font >= 4 ? .bold : .regular))
                .foregroundStyle(c)
                .lineLimit(1)
                .frame(width: width, height: w.h == 0 ? nil : CGFloat(w.h), alignment: alignment)
                .offset(x: CGFloat(w.x), y: CGFloat(w.y))
        }
    }

    private func sample(_ w: FaceWidget) -> String {
        switch w.type {
        case .time: return w.p0 == 1 ? "12:34:56" : (w.p0 == 2 ? "12:34 PM" : "12:34")
        case .date: return w.p0 == 1 ? "16/11" : (w.p0 == 2 ? "Mon" : "Mon 16 Nov")
        case .text: return w.text
        case .battery: return w.p0 == 1 ? "82%" : "[#### ]"
        case .phoneBattery: return "iPhone 64%"
        case .mediaTitle: return w.p0 == 1 ? "Artist" : "Song title"
        case .navSummary: return "> 350 m"
        case .speed: return w.p0 == 1 ? "42 km/h" : "42"
        case .statusText: return "Status"
        default: return ""
        }
    }
}
