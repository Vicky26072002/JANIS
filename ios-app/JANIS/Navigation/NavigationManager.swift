// Turns a route plus GPS fixes into the NAV packets JANIS displays.
// MapKit/ORS only give a route; following it (progress, off-route, re-route, distance to turn) is done here.

import Foundation
import CoreLocation
import Combine

final class NavigationManager: NSObject, ObservableObject {
    static let shared = NavigationManager()

    enum Phase: Equatable { case idle, routing, navigating, arrived }

    @Published private(set) var phase: Phase = .idle
    @Published private(set) var route: Route?
    @Published private(set) var destination: Place?
    @Published private(set) var location: CLLocation?
    @Published private(set) var authorization: CLAuthorizationStatus = .notDetermined
    @Published private(set) var current = NavPacket()
    @Published private(set) var stepIndex = 0
    @Published var results: [Place] = []
    @Published var searching = false
    @Published var message: String?

    @Published var mode: TravelMode = TravelMode(rawValue: UserDefaults.standard.string(forKey: "nav.mode") ?? "") ?? .motorcycle {
        didSet { UserDefaults.standard.set(mode.rawValue, forKey: "nav.mode") }
    }
    @Published var useORS: Bool = UserDefaults.standard.bool(forKey: "nav.useORS") {
        didSet { UserDefaults.standard.set(useORS, forKey: "nav.useORS") }
    }
    @Published var orsKey: String = UserDefaults.standard.string(forKey: "nav.orsKey") ?? "" {
        didSet { UserDefaults.standard.set(orsKey, forKey: "nav.orsKey") }
    }

    private let manager = CLLocationManager()
    private let link = JanisLink.shared
    private var sendTimer: Timer?
    private var progressIndex = 0          // index of the polyline point at or before our position
    private var offRouteFixes = 0
    private var lastRerouteAt = Date.distantPast
    private var lastSentKey = ""
    private var arrivedAt: Date?
    private var rerouting = false

    private override init() {
        super.init()
        manager.delegate = self
        manager.desiredAccuracy = kCLLocationAccuracyBestForNavigation
        manager.activityType = .automotiveNavigation
        manager.distanceFilter = 3
        manager.pausesLocationUpdatesAutomatically = false
        authorization = manager.authorizationStatus
    }

    var provider: RoutingProvider {
        useORS ? OpenRouteServiceProvider(apiKey: orsKey) : MapKitProvider()
    }

    func requestPermission() {
        manager.requestWhenInUseAuthorization()
    }

    /// Keep a location fix available (for search bias and the speed readout) while the app is open.
    func startPassiveLocation() {
        guard manager.authorizationStatus == .authorizedWhenInUse || manager.authorizationStatus == .authorizedAlways else {
            requestPermission()
            return
        }
        manager.startUpdatingLocation()
    }

    // MARK: Search and route

    func search(_ query: String) async {
        let q = query.trimmingCharacters(in: .whitespaces)
        guard q.count >= 2 else { results = []; return }
        searching = true
        defer { searching = false }
        do {
            results = try await PlaceSearch.search(q, near: location?.coordinate)
            if results.isEmpty { message = "Nothing found for \"\(q)\"." }
        } catch {
            message = "Search failed: \(error.localizedDescription)"
        }
    }

    func start(to place: Place) async {
        guard let here = location?.coordinate else {
            message = "Waiting for a GPS fix. Go outside or try again in a moment."
            startPassiveLocation()
            return
        }
        guard link.isReady else {
            message = "JANIS is not connected. Navigation would have nowhere to show."
            return
        }
        phase = .routing
        destination = place
        message = nil
        do {
            let r = try await provider.route(from: here, to: place.coordinate, mode: mode)
            begin(route: r)
        } catch {
            phase = .idle
            destination = nil
            message = error.localizedDescription
        }
    }

    private func begin(route r: Route) {
        route = r
        progressIndex = 0
        stepIndex = min(1, r.steps.count - 1)
        offRouteFixes = 0
        arrivedAt = nil
        rerouting = false
        lastSentKey = ""
        phase = .navigating
        // Setting this without the "location" background mode in Info.plist crashes, so check first.
        let modes = Bundle.main.object(forInfoDictionaryKey: "UIBackgroundModes") as? [String] ?? []
        if modes.contains("location") {
            manager.allowsBackgroundLocationUpdates = true
            manager.showsBackgroundLocationIndicator = true
        } else {
            message = "Background location is not enabled for this build, so navigation will pause when the screen locks. Add Background Modes > Location updates in Xcode."
        }
        manager.startUpdatingLocation()
        sendTimer?.invalidate()
        sendTimer = Timer.scheduledTimer(withTimeInterval: 1.0, repeats: true) { [weak self] _ in
            MainActor.assumeIsolated { self?.tick() }
        }
        link.log("navigation started: \(r.steps.count) steps, \(Int(r.length)) m")
        update(force: true)
    }

    func stop() {
        sendTimer?.invalidate()
        sendTimer = nil
        phase = .idle
        route = nil
        destination = nil
        current = NavPacket()
        if (Bundle.main.object(forInfoDictionaryKey: "UIBackgroundModes") as? [String] ?? []).contains("location") {
            manager.allowsBackgroundLocationUpdates = false
            manager.showsBackgroundLocationIndicator = false
        }
        link.sendNav(NavPacket.end())
        link.log("navigation stopped")
    }

    // MARK: Following

    private func tick() {
        guard phase == .navigating || phase == .arrived else { return }
        if phase == .arrived, let t = arrivedAt, Date().timeIntervalSince(t) > 12 {
            stop()
            return
        }
        update(force: true)   // 1 Hz keep-alive; firmware drops the route after 20 s of silence
    }

    /// "Turn right onto Gandhi Mandapam Road" -> "Gandhi Mandapam Road". The direction is already shown by the
    /// icon, so the small screen only needs the street. Falls back to the full instruction.
    private static func streetName(from text: String) -> String {
        for key in [" onto ", " on to ", " toward ", " towards ", " on "] {
            if let r = text.range(of: key, options: .caseInsensitive) {
                var name = String(text[r.upperBound...]).trimmingCharacters(in: .whitespaces)
                if let c = name.range(of: ", ") { name = String(name[..<c.lowerBound]) }
                if !name.isEmpty { return name }
            }
        }
        return text
    }

    private func update(force: Bool) {
        guard let r = route, phase == .navigating || phase == .arrived else { return }

        var packet = NavPacket()
        packet.active = true
        packet.route = true
        packet.rerouting = rerouting
        if let loc = location, loc.speed >= 0 { packet.speedDkmh = Int((loc.speed * 3.6 * 10).rounded()) }

        let total = r.length
        var along = 0.0
        if let loc = location {
            let m = match(loc, in: r)
            along = m.along
            progressIndex = m.index
            if m.lateral > max(45, loc.horizontalAccuracy * 1.5) { offRouteFixes += 1 } else { offRouteFixes = 0 }
            if offRouteFixes >= 3 && phase == .navigating { triggerReroute() }
        }
        packet.offRoute = offRouteFixes >= 3

        // Advance to the first step whose manoeuvre is still ahead.
        var idx = max(stepIndex, 1)
        while idx < r.steps.count - 1 && r.steps[idx].distanceFromStart <= along + 5 { idx += 1 }
        if r.steps.count == 1 { idx = 0 }
        stepIndex = idx
        let step = r.steps[min(idx, r.steps.count - 1)]

        let remaining = max(total - along, 0)
        packet.maneuver = step.maneuver
        packet.exitNumber = step.exitNumber
        packet.street = Self.streetName(from: step.text)
        packet.distanceToManeuver = Int(max(step.distanceFromStart - along, 0).rounded())
        packet.remainingDistance = Int(remaining.rounded())
        let fraction = total > 0 ? remaining / total : 0
        let seconds = Int((r.duration * fraction).rounded())
        packet.remainingSeconds = seconds
        let eta = Date().addingTimeInterval(Double(seconds))
        let c = Calendar.current.dateComponents([.hour, .minute], from: eta)
        packet.etaMinuteOfDay = (c.hour ?? 0) * 60 + (c.minute ?? 0)

        if phase == .navigating, location != nil, remaining < 25 {
            phase = .arrived
            arrivedAt = Date()
        }
        if phase == .arrived {
            packet.arrived = true
            if packet.maneuver.rawValue < Maneuver.arrive.rawValue { packet.maneuver = .arrive }
            packet.distanceToManeuver = 0
        }

        current = packet
        link.sendNav(packet.encode())
    }

    /// Finds our position on the polyline. Searches near the previous position first, so a route that passes the
    /// same street twice does not make us jump forward.
    private func match(_ loc: CLLocation, in r: Route) -> (index: Int, along: Double, lateral: Double) {
        let pts = r.points
        func best(_ range: Range<Int>) -> (Int, Double, Double) {
            var bi = range.lowerBound, bl = Double.greatestFiniteMagnitude, ba = 0.0
            for i in range {
                let pr = Geo.project(loc.coordinate, onto: pts[i], pts[i + 1])
                if pr.lateral < bl {
                    bl = pr.lateral
                    bi = i
                    ba = r.cumulative[i] + pr.along
                }
            }
            return (bi, ba, bl)
        }
        guard pts.count >= 2 else { return (0, 0, 0) }
        let lo = max(progressIndex - 5, 0)
        let hi = min(progressIndex + 250, pts.count - 1)
        var result = best(lo..<max(hi, lo + 1))
        if result.2 > 60 {
            // Lost locally; look at the whole route before declaring off-route.
            let global = best(0..<(pts.count - 1))
            if global.2 < result.2 { result = global }
        }
        return result
    }

    private func triggerReroute() {
        guard !rerouting, Date().timeIntervalSince(lastRerouteAt) > 10,
              let loc = location, let dest = destination else { return }
        rerouting = true
        lastRerouteAt = Date()
        link.log("off route, re-routing")
        Task {
            do {
                let r = try await provider.route(from: loc.coordinate, to: dest.coordinate, mode: mode)
                route = r
                progressIndex = 0
                stepIndex = min(1, r.steps.count - 1)
                offRouteFixes = 0
            } catch {
                message = "Re-route failed: \(error.localizedDescription)"
            }
            rerouting = false
            update(force: true)
        }
    }
}

// MARK: - CLLocationManagerDelegate

extension NavigationManager: CLLocationManagerDelegate {
    nonisolated func locationManager(_ m: CLLocationManager, didUpdateLocations locations: [CLLocation]) {
        MainActor.assumeIsolated {
            guard let l = locations.last, l.horizontalAccuracy >= 0 else { return }
            location = l
            if phase == .navigating { update(force: false) }
        }
    }

    nonisolated func locationManagerDidChangeAuthorization(_ m: CLLocationManager) {
        MainActor.assumeIsolated {
            authorization = m.authorizationStatus
            if m.authorizationStatus == .authorizedWhenInUse || m.authorizationStatus == .authorizedAlways {
                m.startUpdatingLocation()
            }
        }
    }

    nonisolated func locationManager(_ m: CLLocationManager, didFailWithError error: Error) {
        MainActor.assumeIsolated { message = "Location error: \(error.localizedDescription)" }
    }
}
