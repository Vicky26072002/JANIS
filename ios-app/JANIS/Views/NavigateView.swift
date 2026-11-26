import SwiftUI

struct NavigateView: View {
    @ObservedObject var nav = NavigationManager.shared
    @ObservedObject var link = JanisLink.shared
    @State private var query = ""

    var body: some View {
        NavigationStack {
            List {
                Section { ConnectionCard() }

                if nav.phase == .navigating || nav.phase == .arrived {
                    activeSection
                } else {
                    searchSection
                }

                routingSection
            }
            .navigationTitle("Navigate")
            .onAppear { nav.startPassiveLocation() }
            .alert("Navigation", isPresented: Binding(get: { nav.message != nil }, set: { if !$0 { nav.message = nil } })) {
                Button("OK", role: .cancel) {}
            } message: { Text(nav.message ?? "") }
        }
    }

    private var searchSection: some View {
        Section("Where to?") {
            HStack {
                TextField("Search a place or address", text: $query)
                    .submitLabel(.search)
                    .onSubmit { Task { await nav.search(query) } }
                if nav.searching { ProgressView() }
                else { Button { Task { await nav.search(query) } } label: { Image(systemName: "magnifyingglass") } }
            }
            if nav.authorization == .denied || nav.authorization == .restricted {
                Text("Location access is off. Enable it in Settings > Privacy > Location Services > JANIS.")
                    .font(.footnote).foregroundStyle(.red)
            }
            if nav.phase == .routing { HStack { ProgressView(); Text("Planning route...") } }
            ForEach(nav.results) { place in
                Button {
                    Task { await nav.start(to: place) }
                } label: {
                    VStack(alignment: .leading) {
                        Text(place.name).foregroundStyle(.primary)
                        Text(place.subtitle).font(.footnote).foregroundStyle(.secondary).lineLimit(2)
                    }
                }
                .disabled(nav.phase == .routing)
            }
        }
    }

    private var activeSection: some View {
        Section(nav.phase == .arrived ? "Arrived" : "Navigating to \(nav.destination?.name ?? "")") {
            let p = nav.current
            HStack(spacing: 16) {
                Image(systemName: p.maneuver.symbol).font(.system(size: 44)).frame(width: 60)
                VStack(alignment: .leading) {
                    Text(p.maneuver.title).font(.headline)
                    if let d = p.distanceToManeuver { Text(formatMetres(d)).font(.title2.monospacedDigit()) }
                    if !p.street.isEmpty { Text(p.street).font(.footnote).foregroundStyle(.secondary).lineLimit(2) }
                }
            }
            if let r = p.remainingDistance, let s = p.remainingSeconds {
                HStack {
                    Text("Remaining"); Spacer()
                    Text("\(formatMetres(r)), \(s / 60) min").foregroundStyle(.secondary)
                }
            }
            if p.offRoute { Label(p.rerouting ? "Off route, re-routing" : "Off route", systemImage: "exclamationmark.triangle").foregroundStyle(.orange) }
            if !link.isReady { Label("JANIS disconnected. It will pick up again when it reconnects.", systemImage: "wifi.slash").foregroundStyle(.orange) }
            Button("Stop navigation", role: .destructive) { nav.stop() }
        }
    }

    private var routingSection: some View {
        Section("Routing") {
            Picker("Vehicle", selection: $nav.mode) {
                ForEach(TravelMode.allCases) { Text($0.title).tag($0) }
            }
            Toggle("Use OpenRouteService (OpenStreetMap)", isOn: $nav.useORS)
            if nav.useORS {
                SecureField("OpenRouteService API key", text: $nav.orsKey)
                    .textInputAutocapitalization(.never).autocorrectionDisabled()
                Text("Free key from openrouteservice.org, no card needed. Limit about 2000 routes per day.")
                    .font(.footnote).foregroundStyle(.secondary)
            } else {
                Text("Apple Maps routing. MapKit has no motorcycle profile, so Motorcycle uses the car profile.")
                    .font(.footnote).foregroundStyle(.secondary)
            }
        }
    }

    private func formatMetres(_ m: Int) -> String {
        if link.settings.units == 1 {
            let ft = Double(m) * 3.28084
            return ft < 1000 ? "\(Int(ft / 10) * 10) ft" : String(format: "%.1f mi", Double(m) / 1609.344)
        }
        return m < 1000 ? "\(m) m" : String(format: "%.1f km", Double(m) / 1000)
    }
}
