# JANIS — Journey Assistance and Navigation Interface

**A handlebar / dashboard companion display for iPhone riders: turn-by-turn navigation, calls, notifications and music on a tiny ESP32 screen, with its own iOS app.**

<p align="center">
  <img src="docs/images/2.jpg" width="48%" alt="Turn-by-turn navigation on JANIS driven by the iOS app">
  <img src="docs/images/1.jpg" width="48%" alt="JANIS home screen mirrored live in the iOS app">
</p>

---

## 1. The problem

Riders want glanceable directions and call alerts without pulling out the phone. On **Android** this is already solved: the open *Chronos* app forwards Google Maps turn-by-turn and notifications to cheap DIY smart-watch / display builds.

On **iPhone** there is nothing equivalent:

* iOS does not let third-party apps read other apps' notifications (no Google Maps / Apple Maps turn data).
* Apple's only built-in Bluetooth services for accessories are **ANCS** (Apple Notification Center Service), **AMS** (Apple Media Service) and **CTS** (Current Time Service). ANCS carries notifications and calls, but **no navigation data at all**.
* Chronos-style apps don't exist on iOS for these security reasons (iOS sandboxing).

So an iPhone rider gets, at best, notifications on a DIY display — and no directions.

## 2. What I built

A complete, two-part system that gives an iPhone the same capability, done the iOS-native and privacy-respecting way:

| Part | Folder | What it does |
|---|---|---|
| **Firmware** | [`firmware/`](firmware) | ESP32-S3 + 1.44" 128×128 TFT + 5-button D-pad. Acts as a BLE peripheral that is *also* a GATT client of the iPhone over the same connection, consuming ANCS / AMS / CTS, and exposes its own **JANIS companion service** for the app. |
| **iOS app** | [`ios-app/`](ios-app) | SwiftUI + CoreBluetooth + CoreLocation + MapKit. Plans the route, follows GPS itself, and streams compact maneuver packets to the device. Also: live screen mirror, settings, custom watch faces, diagnostics. |
| **Protocol spec** | [`firmware/docs/PROTOCOL.md`](firmware/docs/PROTOCOL.md) | One written wire format that both sides are built against (GATT layout, NAV/STATUS/CONFIG packets, file transfer, faceplate format). |

### Key idea
Because iOS will never hand turn data to an accessory, **the app becomes the navigator**: it gets a route from Apple MapKit or OpenRouteService (OpenStreetMap data), tracks progress along the polyline from GPS fixes, detects off-route and re-routes, and sends a ≤95-byte NAV packet per change plus 1–2 Hz distance refreshes. The device draws the maneuver icon and formats distances locally, so the radio link stays tiny and the app keeps working in the background.

Notifications, calls and music don't need the app at all — they come straight from iOS through ANCS/AMS once the device is paired, exactly like an Apple-approved accessory.

## 3. Demo

### Turn-by-turn navigation (iOS app → device)
The app routes to *Nandanam Metro Station* (6.1 km, 20 min). The device shows the next maneuver (right turn), distance (80 m), street (*Alumni Avenue*), remaining time / distance and ETA. The app's routing card also shows the vehicle choice and the switch between Apple Maps and OpenRouteService routing.

<p align="center">
  <img src="docs/images/2.jpg" width="48%" alt="Navigate tab and device navigation screen">
  <img src="docs/images/3.jpg" width="48%" alt="Navigation screen, second angle">
</p>

### Device dashboard & live screen mirror
The app's **Device** tab shows link state, health and a **live view** of the device screen streamed over a BLE L2CAP channel — the image in the app is the device's own framebuffer, pixel for pixel.

<p align="center">
  <img src="docs/images/1.jpg" width="48%" alt="Device tab with live screen view">
  <img src="docs/images/4.jpg" width="48%" alt="Live screen view, second angle">
</p>

### Now playing (Apple Media Service — no app needed)
Track and artist from Apple Music appear on the home face with a scrolling ticker. D-pad controls play/pause, next/previous and volume on the phone.

<p align="center">
  <img src="docs/images/5.jpg" width="48%" alt="Now playing on the home face">
  <img src="docs/images/7.jpg" width="48%" alt="Now playing, scrolling title">
</p>

### Incoming call (ANCS — answer / decline from the device)
Caller name is shown instantly; **OK answers, hold OK declines** — the action is sent back to the iPhone through ANCS.

<p align="center">
  <img src="docs/images/6.jpg" width="48%" alt="Incoming call screen">
  <img src="docs/images/8.jpg" width="48%" alt="Incoming call, scrolling caller name">
</p>

## 4. Features

**Device (firmware v0.3)**
- Clock (auto-set from the iPhone via CTS), date, phone-link status dot
- Message / app notification banners and message list (ANCS)
- Incoming call screen with answer / decline (ANCS actions)
- Now playing + media keys and volume (AMS)
- Turn-by-turn screen: maneuver icon, distance, street, remaining time/distance, ETA, trip bar, off-route / re-routing / arrived states
- Custom **faceplates** (`.jfc`) designed in the app: time, date, text, battery, media title, nav summary, analog clock, images, shapes…
- Brightness control, deep sleep / wake on OK, a Snake game
- Persistent settings in LittleFS; rotating on-flash log with boot/crash/brown-out reasons and a per-minute health line
- Privacy: message text, caller names and street names are never written to flash

**iOS app**
- **Device** — connection, live screen mirror, capture screenshot, status (battery, memory, uptime), "find it" (flash LED and screen)
- **Navigate** — search destination, Apple Maps or OpenRouteService routing (motorcycle / car / bicycle / walking), on-device route following and re-routing, background location
- **Faces** — design and upload faceplates, including photos converted to the display's colour format
- **Settings** — all device settings over the CONFIG characteristic
- **Diagnostics** — reset reason and health, download device log and files, reboot, factory reset

## 5. Engineering highlights

- **Peripheral-as-client on one BLE link**: the ESP32 advertises as a peripheral, the iPhone connects and bonds, then the ESP32 discovers and subscribes to the iPhone's ANCS/AMS/CTS services over that same connection (NimBLE `NimBLEServer::getClient()`).
- **Threading discipline**: NimBLE host callbacks only enqueue data; one worker task does every blocking GATT operation — no deadlocks in the BLE stack.
- **Background-safe iOS reconnect**: the 128-bit service UUID doesn't fit in the advertisement, so the app scans once by name, remembers the peripheral identifier, and from then on uses a pending `connect()` that completes even when the app is backgrounded.
- **Bulk data over L2CAP CoC** (screen stream, file download) alongside small GATT packets for real-time nav.
- **Bandwidth-aware nav protocol**: semantic packets (maneuver code + distances + short strings) instead of images; the device renders icons and units itself.
- **Self-diagnosing hardware**: reset-reason tracking, clean-shutdown flag, stalled-loop warnings and a log that survives crashes, readable from the app.

## 6. Hardware

| Part | Detail |
|---|---|
| MCU | ESP32-S3-WROOM-1 N16R8 (16 MB flash, 8 MB PSRAM) |
| Display | ST7735 1.44" 128×128 SPI TFT |
| Input | 5 tactile switches as a D-pad (Up/Down/Left/Right/OK) |
| Other | Alert LED, optional battery sense, USB-C power |

Wiring table and pin config: [`firmware/README.md`](firmware/README.md) and [`firmware/include/config.h`](firmware/include/config.h).

## 7. Build & run

**Firmware** (VS Code + PlatformIO):
```bash
cd firmware
pio run -e janis-ios -t upload     # iPhone build (default)
pio run -e janis-android -t upload # Android / Chronos build
```

**iPhone pairing**: Settings → Bluetooth → *JANIS* → pair, then (i) → turn on **Show Notifications**.

**iOS app**: open `ios-app/JANIS.xcodeproj` in Xcode, set your own signing team, run on an iPhone (Bluetooth and location need a real device). To route with OpenRouteService instead of Apple Maps, enter a free OpenRouteService API key in the Navigate tab (stored only on the phone).

## 8. Repository layout

```
firmware/            ESP32-S3 PlatformIO project
  src/               link_apple.cpp (ANCS/AMS/CTS), companion.cpp (JANIS service),
                     ui.cpp, face.cpp, maneuver.cpp, settings.cpp, logger.cpp, power.cpp ...
  include/config.h   pins, display, options
  docs/PROTOCOL.md   app <-> device wire protocol
ios-app/             SwiftUI iOS companion app
  JANIS/Core/        JanisLink.swift (CoreBluetooth), Protocol.swift
  JANIS/Navigation/  NavigationManager.swift (route following), Routing.swift (MapKit / ORS)
  JANIS/Faces/       faceplate model and encoder
  JANIS/Views/       Device, Navigate, Faces, Settings, Diagnostics tabs
docs/images/         photos of the working prototype
```

## 9. What's next
- Custom PCB and enclosure for a handlebar mount, Li-ion battery with charging
- A true motorcycle routing profile (both MapKit and OpenRouteService currently use the car profile)
- Lane guidance and speed-limit display
- Offline map tiles / route caching for areas with no signal
