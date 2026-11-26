import SwiftUI

struct ContentView: View {
    @ObservedObject var link = JanisLink.shared

    var body: some View {
        TabView {
            DashboardView()
                .tabItem { Label("Device", systemImage: "gauge.with.dots.needle.bottom.50percent") }
            NavigateView()
                .tabItem { Label("Navigate", systemImage: "location.north.line") }
            FacesView()
                .tabItem { Label("Faces", systemImage: "rectangle.on.rectangle") }
            SettingsView()
                .tabItem { Label("Settings", systemImage: "slider.horizontal.3") }
            DiagnosticsView()
                .tabItem { Label("Diagnostics", systemImage: "stethoscope") }
        }
        .alert("JANIS", isPresented: Binding(get: { JanisLink.shared.lastError != nil },
                                               set: { if !$0 { JanisLink.shared.lastError = nil } })) {
            Button("OK", role: .cancel) {}
        } message: {
            Text(JanisLink.shared.lastError ?? "")
        }
    }
}

#Preview {
    ContentView()
}
