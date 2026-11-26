// Route model and routing providers (Apple MapKit, OpenRouteService) behind one interface.

import Foundation
import MapKit
import CoreLocation

// MARK: - Geometry helpers

enum Geo {
    static let earthRadius = 6_371_000.0

    static func distance(_ a: CLLocationCoordinate2D, _ b: CLLocationCoordinate2D) -> Double {
        let dLat = (b.latitude - a.latitude) * .pi / 180
        let dLon = (b.longitude - a.longitude) * .pi / 180
        let la = a.latitude * .pi / 180, lb = b.latitude * .pi / 180
        let h = sin(dLat / 2) * sin(dLat / 2) + cos(la) * cos(lb) * sin(dLon / 2) * sin(dLon / 2)
        return 2 * earthRadius * asin(min(1, sqrt(h)))
    }

    /// Initial bearing in degrees, 0..360.
    static func bearing(_ a: CLLocationCoordinate2D, _ b: CLLocationCoordinate2D) -> Double {
        let la = a.latitude * .pi / 180, lb = b.latitude * .pi / 180
        let dLon = (b.longitude - a.longitude) * .pi / 180
        let y = sin(dLon) * cos(lb)
        let x = cos(la) * sin(lb) - sin(la) * cos(lb) * cos(dLon)
        let deg = atan2(y, x) * 180 / .pi
        return (deg + 360).truncatingRemainder(dividingBy: 360)
    }

    /// Signed smallest angle from a to b, in -180..180 (positive = clockwise = right turn).
    static func angleDelta(from a: Double, to b: Double) -> Double {
        var d = (b - a).truncatingRemainder(dividingBy: 360)
        if d > 180 { d -= 360 }
        if d < -180 { d += 360 }
        return d
    }

    /// Projects p onto segment a-b using a local flat approximation (fine over a few hundred metres).
    /// Returns the lateral distance and the distance from a along the segment, both in metres.
    static func project(_ p: CLLocationCoordinate2D, onto a: CLLocationCoordinate2D, _ b: CLLocationCoordinate2D)
        -> (lateral: Double, along: Double, segment: Double) {
        let k = cos(a.latitude * .pi / 180)
        let mx = 111_320.0 * k, my = 110_540.0
        let bx = (b.longitude - a.longitude) * mx, by = (b.latitude - a.latitude) * my
        let px = (p.longitude - a.longitude) * mx, py = (p.latitude - a.latitude) * my
        let len2 = bx * bx + by * by
        let seg = sqrt(len2)
        if len2 < 0.01 { return (sqrt(px * px + py * py), 0, 0) }
        let t = max(0, min(1, (px * bx + py * by) / len2))
        let dx = px - t * bx, dy = py - t * by
        return (sqrt(dx * dx + dy * dy), t * seg, seg)
    }
}

// MARK: - Route model

struct RouteStep {
    var maneuver: Maneuver
    var exitNumber: Int
    var text: String            // instruction or street name, shown on the device
    var pointIndex: Int         // index into Route.points where the manoeuvre happens
    var distanceFromStart = 0.0 // metres along the route; filled by Route.init
}

struct Route {
    var points: [CLLocationCoordinate2D]
    var steps: [RouteStep]
    var distance: Double
    var duration: Double
    var cumulative: [Double]    // metres from the start to each point

    init(points: [CLLocationCoordinate2D], steps: [RouteStep], distance: Double, duration: Double) {
        self.points = points
        var cum = [Double](repeating: 0, count: points.count)
        if points.count > 1 {
            for i in 1..<points.count { cum[i] = cum[i - 1] + Geo.distance(points[i - 1], points[i]) }
        }
        cumulative = cum
        var s = steps
        for i in s.indices { s[i].distanceFromStart = cum[min(max(s[i].pointIndex, 0), max(points.count - 1, 0))] }
        self.steps = s
        self.distance = distance > 0 ? distance : (cum.last ?? 0)
        self.duration = duration
    }

    var length: Double { cumulative.last ?? 0 }
}

enum TravelMode: String, CaseIterable, Identifiable {
    case motorcycle, car, bicycle, walking
    var id: String { rawValue }
    var title: String {
        switch self {
        case .motorcycle: return "Motorcycle"
        case .car: return "Car"
        case .bicycle: return "Bicycle"
        case .walking: return "Walking"
        }
    }
}

struct Place: Identifiable, Hashable {
    let id = UUID()
    var name: String
    var subtitle: String
    var latitude: Double
    var longitude: Double
    var coordinate: CLLocationCoordinate2D { CLLocationCoordinate2D(latitude: latitude, longitude: longitude) }
}

nonisolated enum RoutingError: LocalizedError {
    case noRoute
    case missingKey
    case http(Int, String)
    case parse

    var errorDescription: String? {
        switch self {
        case .noRoute: return "No route found."
        case .missingKey: return "OpenRouteService needs an API key. Add it in Navigate > Routing."
        case .http(let c, let m): return "Routing service answered \(c). \(m)"
        case .parse: return "The routing answer could not be read."
        }
    }
}

protocol RoutingProvider {
    var name: String { get }
    func route(from: CLLocationCoordinate2D, to: CLLocationCoordinate2D, mode: TravelMode) async throws -> Route
}

// MARK: - Apple MapKit

/// MapKit gives a polyline and step instructions, but no turn types and no live guidance. The turn type is
/// derived from the route geometry (the change of heading at the junction), which is language independent.
struct MapKitProvider: RoutingProvider {
    let name = "Apple Maps"

    func route(from: CLLocationCoordinate2D, to: CLLocationCoordinate2D, mode: TravelMode) async throws -> Route {
        let req = MKDirections.Request()
        req.source = MKMapItem(placemark: MKPlacemark(coordinate: from))
        req.destination = MKMapItem(placemark: MKPlacemark(coordinate: to))
        switch mode {
        case .motorcycle, .car: req.transportType = .automobile
        case .bicycle: req.transportType = .cycling
        case .walking: req.transportType = .walking
        }
        req.requestsAlternateRoutes = false
        let response = try await MKDirections(request: req).calculate()
        guard let r = response.routes.first else { throw RoutingError.noRoute }

        var points: [CLLocationCoordinate2D] = []
        var starts: [(index: Int, text: String)] = []
        for step in r.steps {
            let poly = step.polyline
            var coords = [CLLocationCoordinate2D](repeating: CLLocationCoordinate2D(), count: poly.pointCount)
            if poly.pointCount > 0 { poly.getCoordinates(&coords, range: NSRange(location: 0, length: poly.pointCount)) }
            var begin = 0
            if let last = points.last, let first = coords.first, Geo.distance(last, first) < 1 { begin = 1 }
            // The step's manoeuvre happens at its first point (the shared junction point when begin == 1).
            starts.append((begin == 1 ? points.count - 1 : points.count, step.instructions))
            if begin < coords.count { points.append(contentsOf: coords[begin...]) }
        }
        guard points.count >= 2 else { throw RoutingError.noRoute }

        var steps: [RouteStep] = []
        for (i, s) in starts.enumerated() {
            let idx = min(max(s.index, 0), points.count - 1)
            if i == 0 {
                steps.append(RouteStep(maneuver: .depart, exitNumber: 0, text: s.text, pointIndex: 0))
                continue
            }
            if i == starts.count - 1 {
                let low = s.text.lowercased()
                var m: Maneuver = .arrive
                if low.contains("left") || low.contains("izquierda") { m = .arriveLeft }
                if low.contains("right") || low.contains("derecha") { m = .arriveRight }
                steps.append(RouteStep(maneuver: m, exitNumber: 0, text: s.text, pointIndex: idx))
                continue
            }
            let (m, exit) = classify(points: points, at: idx, text: s.text, rightHandTraffic: false)
            steps.append(RouteStep(maneuver: m, exitNumber: exit, text: s.text, pointIndex: idx))
        }
        // Guarantee a final arrival step at the end of the polyline.
        if steps.last?.maneuver.rawValue ?? 0 < Maneuver.arrive.rawValue {
            steps.append(RouteStep(maneuver: .arrive, exitNumber: 0, text: "", pointIndex: points.count - 1))
        }
        return Route(points: points, steps: steps, distance: r.distance, duration: r.expectedTravelTime)
    }

    /// Turn type from heading change over roughly 15 m before and after the junction.
    private func classify(points: [CLLocationCoordinate2D], at i: Int, text: String, rightHandTraffic: Bool) -> (Maneuver, Int) {
        let low = text.lowercased()
        if low.contains("roundabout") || low.contains("traffic circle") || low.contains("rotary") {
            var exit = 0
            if let m = low.range(of: "[0-9]+", options: .regularExpression) { exit = Int(low[m]) ?? 0 }
            else {
                let words = ["first": 1, "second": 2, "third": 3, "fourth": 4, "fifth": 5, "sixth": 6]
                for (w, n) in words where low.contains(w) { exit = n }
            }
            return (rightHandTraffic ? .roundaboutCCW : .roundaboutCW, exit)
        }
        var a = i
        var acc = 0.0
        while a > 0 && acc < 15 { acc += Geo.distance(points[a - 1], points[a]); a -= 1 }
        var b = i
        acc = 0
        while b < points.count - 1 && acc < 15 { acc += Geo.distance(points[b], points[b + 1]); b += 1 }
        guard a < i, b > i else { return (.straight, 0) }
        let delta = Geo.angleDelta(from: Geo.bearing(points[a], points[i]), to: Geo.bearing(points[i], points[b]))
        let mag = abs(delta)
        var right = delta > 0

        // MapKit's own wording knows the intended direction; the 15 m geometry window can read a real turn
        // as nearly straight (or a curve as the wrong side). Trust the text for direction, geometry for sharpness.
        let saysLeft = low.contains("left") || low.contains("izquierda")
        let saysRight = low.contains("right") || low.contains("derecha")
        let textDir = saysLeft == saysRight ? 0 : (saysRight ? 1 : -1)
        if textDir != 0 && !(low.contains("u-turn") || low.contains("u turn")) {
            right = textDir > 0
            if low.contains("sharp") { return (right ? .sharpRight : .sharpLeft, 0) }
            if low.contains("slight") || low.contains("bear") || low.contains("keep") { return (right ? .slightRight : .slightLeft, 0) }
            if low.contains("exit") || low.contains("ramp") { return (right ? .exitRight : .exitLeft, 0) }
            if mag >= 125 { return (right ? .sharpRight : .sharpLeft, 0) }
            if mag < 20 || mag >= 20 && mag < 55 && low.contains("turn") { return (right ? .right : .left, 0) }
            return (mag < 55 ? (right ? .slightRight : .slightLeft) : (right ? .right : .left), 0)
        }

        if low.contains("u-turn") || low.contains("u turn") || mag > 160 { return (right ? .uTurnRight : .uTurnLeft, 0) }
        if mag < 20 { return (.straight, 0) }
        if mag < 55 { return (right ? .slightRight : .slightLeft, 0) }
        if mag < 125 { return (right ? .right : .left, 0) }
        return (right ? .sharpRight : .sharpLeft, 0)
    }
}

// MARK: - OpenRouteService (OpenStreetMap data)

struct OpenRouteServiceProvider: RoutingProvider {
    let name = "OpenRouteService"
    let apiKey: String

    func route(from: CLLocationCoordinate2D, to: CLLocationCoordinate2D, mode: TravelMode) async throws -> Route {
        guard !apiKey.trimmingCharacters(in: .whitespaces).isEmpty else { throw RoutingError.missingKey }
        let profile: String
        switch mode {
        case .motorcycle, .car: profile = "driving-car"
        case .bicycle: profile = "cycling-regular"
        case .walking: profile = "foot-walking"
        }
        var req = URLRequest(url: URL(string: "https://api.openrouteservice.org/v2/directions/\(profile)/geojson")!)
        req.httpMethod = "POST"
        req.timeoutInterval = 20
        req.setValue(apiKey, forHTTPHeaderField: "Authorization")
        req.setValue("application/json", forHTTPHeaderField: "Content-Type")
        let body: [String: Any] = [
            "coordinates": [[from.longitude, from.latitude], [to.longitude, to.latitude]],
            "instructions": true,
            "instructions_format": "text",
            "language": "en",
            "geometry_simplify": false,
        ]
        req.httpBody = try JSONSerialization.data(withJSONObject: body)
        let (data, resp) = try await URLSession.shared.data(for: req)
        if let http = resp as? HTTPURLResponse, http.statusCode != 200 {
            throw RoutingError.http(http.statusCode, String(decoding: data.prefix(160), as: UTF8.self))
        }
        guard let root = try JSONSerialization.jsonObject(with: data) as? [String: Any],
              let feature = (root["features"] as? [[String: Any]])?.first,
              let geometry = feature["geometry"] as? [String: Any],
              let coords = geometry["coordinates"] as? [[Double]],
              let props = feature["properties"] as? [String: Any],
              let segment = (props["segments"] as? [[String: Any]])?.first,
              let rawSteps = segment["steps"] as? [[String: Any]]
        else { throw RoutingError.parse }

        let points = coords.compactMap { $0.count >= 2 ? CLLocationCoordinate2D(latitude: $0[1], longitude: $0[0]) : nil }
        guard points.count >= 2 else { throw RoutingError.noRoute }

        var steps: [RouteStep] = []
        for s in rawSteps {
            let type = s["type"] as? Int ?? 6
            let wp = s["way_points"] as? [Int] ?? [0, 0]
            let name = (s["name"] as? String).flatMap { $0 == "-" ? nil : $0 }
            let text = name ?? (s["instruction"] as? String ?? "")
            let exit = s["exit_number"] as? Int ?? 0
            let m: Maneuver
            switch type {
            case 0: m = .left
            case 1: m = .right
            case 2: m = .sharpLeft
            case 3: m = .sharpRight
            case 4: m = .slightLeft
            case 5: m = .slightRight
            case 6: m = .straight
            case 7: m = .roundaboutCW      // India and other left-hand traffic: clockwise
            case 8: m = .straight
            case 9: m = .uTurnLeft
            case 10: m = .arrive
            case 11: m = .depart
            case 12: m = .forkLeft
            case 13: m = .forkRight
            default: m = .straight
            }
            steps.append(RouteStep(maneuver: m, exitNumber: exit, text: text, pointIndex: wp.first ?? 0))
        }
        let summary = segment["distance"] as? Double ?? 0
        let duration = segment["duration"] as? Double ?? 0
        return Route(points: points, steps: steps, distance: summary, duration: duration)
    }
}

// MARK: - Place search

enum PlaceSearch {
    static func search(_ query: String, near: CLLocationCoordinate2D?) async throws -> [Place] {
        let req = MKLocalSearch.Request()
        req.naturalLanguageQuery = query
        if let c = near {
            req.region = MKCoordinateRegion(center: c, latitudinalMeters: 60_000, longitudinalMeters: 60_000)
        }
        let resp = try await MKLocalSearch(request: req).start()
        return resp.mapItems.prefix(15).map { item in
            Place(name: item.name ?? "Place",
                  subtitle: item.placemark.title ?? "",
                  latitude: item.placemark.coordinate.latitude,
                  longitude: item.placemark.coordinate.longitude)
        }
    }
}
