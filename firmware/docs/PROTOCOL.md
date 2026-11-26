# JANIS companion protocol, version 1

This is the contract between the JANIS firmware and the iOS companion app. Both sides are written against this file; change it first, then the code.

JANIS is the BLE peripheral. The phone is the central. Calls, messages, media and time still come from Apple's own services (ANCS, AMS, CTS); this protocol adds navigation, status, configuration, faceplates and diagnostics on top of the same connection.

## 1. Conventions

* All integers are little-endian. `i` = signed, `u` = unsigned.
* Strings are UTF-8 on the wire. The firmware can only draw printable ASCII, so other characters are replaced by `?` (common punctuation is mapped).
* Every characteristic requires an encrypted (bonded) link. The existing ANCS pairing covers it.
* The firmware asks for ATT MTU 185. The app must use `maximumWriteValueLength(for:)` and never send a packet larger than the negotiated size. All packets in this document are 180 bytes or less.
* Discovery: the advertisement has no room for the service UUID (ANCS and AMS solicitations use it). The app finds JANIS once by scanning for the local name `JANIS` in the foreground, stores the peripheral identifier, and from then on uses `connect(peripheral)` (a pending connect that completes in the background).

## 2. Service and characteristics

Service UUID: `4A414E49-5300-4A4E-4953-000000000000` (the first bytes spell "JANIS").
Characteristic UUID: the same with the last byte replaced by the id below.

| Id | Name | Properties | Purpose |
|----|------|-----------|---------|
| 01 | INFO | read | static device facts |
| 02 | STATUS | read, notify | live health and state, about once per second while subscribed |
| 03 | NAV | write, write without response | navigation feed from the app |
| 04 | CONFIG | read, write, notify | settings as TLV records |
| 05 | CONTROL | write | one-shot commands (reboot, sleep, identify, ...) |
| 06 | XFER_CTRL | write, notify | file and diagnostics transfer: requests and results |
| 07 | XFER_DATA | write without response, notify | file and diagnostics transfer: data chunks |

## 3. INFO (read, 60 bytes)

| Offset | Type | Field |
|--------|------|-------|
| 0 | u8 | protocol version (1) |
| 1 | u8 | display type: 0 = ST7735 128x128, 1 = ST7789 240x280 |
| 2 | u16 | UI width (128) |
| 4 | u16 | UI height (128) |
| 6 | u8 | phone link type: 1 = Apple, 2 = Chronos |
| 7 | u8 | maximum face widgets (32) |
| 8 | u32 | flash size, bytes |
| 12 | u32 | PSRAM size, bytes |
| 16 | u32 | LittleFS total, bytes |
| 20 | u8[6] | BLE address, in reading order (most significant byte first) |
| 26 | u16 | config schema version (1) |
| 28 | char[16] | firmware version, zero padded |
| 44 | char[16] | device name, zero padded |

## 4. STATUS (read and notify, 32 bytes)

Notified once per second while subscribed, and immediately after a screen change.

| Offset | Type | Field |
|--------|------|-------|
| 0 | u32 | uptime, seconds |
| 4 | u32 | free heap |
| 8 | u32 | minimum free heap since boot |
| 12 | u32 | free PSRAM |
| 16 | i8 | device battery percent, -1 = no battery source |
| 17 | u8 | flags: b0 charging, b1 phone link up, b2 navigation active, b3 call active, b4 music playing, b5 screen off, b6 clock set |
| 18 | u8 | current screen: 0 home, 1 nav, 2 media, 3 menu, 4 messages, 5 message view, 6 brightness, 7 about, 8 game |
| 19 | u8 | applied backlight 0..255 |
| 20 | u32 | LittleFS used, bytes |
| 24 | u16 | lines in the saved log |
| 26 | u8 | last reset reason code (ESP-IDF `esp_reset_reason_t`) |
| 27 | u8 | 1 if the previous shutdown was clean |
| 28 | i8 | phone battery percent, -1 = unknown |
| 29 | u8 | active face id, 0xFF = built-in |
| 30 | u16 | reserved (0) |

## 5. NAV (write, at most 95 bytes)

The app sends one packet whenever the maneuver, street or instruction changes, and refreshes distances at 1 to 2 Hz while navigating. The firmware formats distances itself using the units setting, and draws the maneuver icon itself.

| Offset | Type | Field |
|--------|------|-------|
| 0 | u8 | packet type: 1 = update, 2 = end of navigation |
| 1 | u8 | flags: b0 active, b1 route (trip bar valid), b2 off route, b3 re-routing, b4 arrived |
| 2 | u8 | maneuver code (table below) |
| 3 | u8 | roundabout exit number, 0 = not applicable |
| 4 | u32 | metres to the maneuver, 0xFFFFFFFF = unknown |
| 8 | u32 | metres remaining on the route, 0xFFFFFFFF = unknown |
| 12 | u32 | seconds remaining, 0xFFFFFFFF = unknown |
| 16 | u16 | arrival time as minutes since local midnight, 0xFFFF = unknown |
| 18 | u16 | current speed in 0.1 km/h, 0xFFFF = unknown |
| 20 | u16 | speed limit in km/h, 0 = unknown |
| 22 | u8 | street name length N (0..72) |
| 23 | u8[N] | street name or instruction text |

If no NAV packet arrives for 20 seconds, the firmware treats navigation as ended (phone app killed, phone out of range).

Maneuver codes:

| Code | Meaning | Code | Meaning |
|------|---------|------|---------|
| 0 | none (text only) | 11 | roundabout, clockwise |
| 1 | depart | 12 | roundabout, anticlockwise |
| 2 | straight | 13 | merge |
| 3 | slight left | 14 | fork, keep left |
| 4 | left | 15 | fork, keep right |
| 5 | sharp left | 16 | exit left |
| 6 | slight right | 17 | exit right |
| 7 | right | 18 | arrive |
| 8 | sharp right | 19 | arrive, destination on left |
| 9 | U-turn left | 20 | arrive, destination on right |
| 10 | U-turn right | | |

## 6. CONFIG (read, write, notify)

A sequence of TLV records: `key u8`, `len u8`, `value[len]`. A read returns every key. A write applies the records it contains; unknown keys are ignored and out-of-range values are clamped. After any change (including one made with the buttons on the device) the firmware notifies the full configuration. Values persist in flash.

| Key | Type | Meaning | Default |
|-----|------|---------|---------|
| 0x01 | u8 | brightness 15..255 | 200 |
| 0x02 | u16 | dim after, seconds (0 = never) | 20 |
| 0x03 | u16 | backlight off after, seconds (0 = never) | 60 |
| 0x04 | u16 | turn alert distance, metres | 150 |
| 0x05 | u8 | alert LED enabled | 1 |
| 0x06 | u8 | units: 0 metric, 1 imperial | 0 |
| 0x07 | u8 | 24 hour clock | 1 |
| 0x08 | u8 | active face id (0xFF = built-in home screen) | 0xFF |
| 0x09 | u16 | long press, milliseconds (400..2000) | 800 |
| 0x0A | u8 | keep screen on while navigating | 1 |
| 0x0B | u8 | show speed on the navigation screen | 1 |
| 0x10 | u16 | accent colour, RGB565 (0 = built-in mint) | 0 |
| 0x11 | u16 | urgent accent colour, RGB565 (0 = built-in amber) | 0 |
| 0x12 | string | device label (at most 16 characters) | "" |

## 7. CONTROL (write)

`cmd u8`, then arguments.

| Cmd | Arguments | Effect |
|-----|-----------|--------|
| 0x01 | none | reboot |
| 0x02 | none | deep sleep (wake with OK) |
| 0x03 | none | clear the saved log |
| 0x04 | u8 0xA5 | factory reset: settings, faces and images; then reboot |
| 0x05 | u8 seconds | identify: flash the LED and backlight |
| 0x06 | none | wake the screen |
| 0x07 | u32 | set the clock: local time as Unix seconds |
| 0x08 | u8 screen id | show a screen (preview, same ids as STATUS) |
| 0x09 | u8 face id, 0xFF to stop | preview a face without saving it as active |

## 8. File and diagnostics transfer (XFER_CTRL and XFER_DATA)

One transfer at a time. `reqId` is a u8 chosen by the app. Max file size 64 KB.

Requests, written to XFER_CTRL:

| Op | Arguments | Meaning |
|----|-----------|---------|
| 0x10 READ | reqId, path (UTF-8, rest of packet) | stream a file or virtual path to the app |
| 0x11 WRITE | reqId, u32 size, path | start an upload |
| 0x12 DELETE | reqId, path | delete a file |
| 0x13 FINISH | reqId, u32 crc32 | the app has sent every chunk of an upload |
| 0x14 ABORT | reqId | cancel the current transfer |

Responses, notified on XFER_CTRL:

| Op | Arguments | Meaning |
|----|-----------|---------|
| 0x90 | reqId, status, u32 size | READ accepted, with the total size |
| 0x91 | reqId, status | WRITE accepted, send the chunks |
| 0x92 | reqId, status, u32 crc32 | transfer finished (crc is of all bytes) |
| 0x93 | reqId, u16 seq | upload flow control: chunks up to seq are stored |
| 0x94 | reqId, status | DELETE result |

Data chunks on XFER_DATA, in both directions: `reqId u8`, `seq u16`, then payload of at most 160 bytes and at most (MTU - 6) bytes. `seq` starts at 0 and counts chunks. For uploads, the app may have at most 16 chunks outstanding: it waits for a 0x93 acknowledgement (sent every 16 chunks) before sending further ones. The firmware writes into a temporary file and only replaces the target after FINISH and a matching CRC.

The CRC is the standard CRC-32 (IEEE 802.3, the same as zlib's `crc32`) over all payload bytes of the transfer. For reads the firmware reports it in the final 0x92 event so the app can verify what it received.

Status codes: 0 OK, 1 bad request, 2 not found, 3 no space, 4 busy, 5 CRC error, 6 too large, 7 I/O error, 8 denied.

Paths:

| Path | Read | Write | Content |
|------|------|-------|---------|
| `/log` | yes | no | the saved log, older file first, text |
| `/screen` | yes | no | live screenshot: 128x128 pixels, 16-bit RGB565 little-endian words (value = r5<<11 or g6<<5 or b5), row by row from the top left, 32768 bytes |
| `/list` | yes | no | text, one `path<TAB>size` per line, for `/face/` and `/img/` |
| `/face/<n>.jfc` | yes | yes | face definition, n = 0..15 (section 9) |
| `/img/<n>.bin` | yes | yes | image, n = 0..15: `u16 width`, `u16 height`, then width x height RGB565 little-endian words (same pixel format as `/screen`); width and height at most 128 |

## 9. Face file format (`.jfc`, "JANIS face")

A face replaces the built-in home screen. Maximum 2048 bytes.

Header (16 bytes): `magic "JFC1"` (4), `widgetCount u8`, `flags u8` (b0: background image), `background colour u16 RGB565`, `background image id u8` (a 128x128 image from `/img/`), 7 reserved bytes.

Text widgets are drawn inside their box (x, y, width, height): horizontally by the alignment (box left edge, box centre, box right edge), vertically centred, clipped to the box, and scrolling sideways if the text is wider than the box. Width 0 means "to the right edge of the screen" and height 0 means one text line. Widgets are drawn in file order, so later widgets sit on top.

Then `widgetCount` records of 24 bytes:

| Offset | Type | Field |
|--------|------|-------|
| 0 | u8 | type (table below) |
| 1 | u8 | flags: b0 visible |
| 2 | i16 | x |
| 4 | i16 | y |
| 6 | u16 | width |
| 8 | u16 | height |
| 10 | u16 | colour, RGB565 |
| 12 | u16 | second colour, RGB565 |
| 14 | u8 | font: 0 Font0, 1 Font2, 2 Font4, 3 FreeSans 9pt, 4 FreeSansBold 12pt, 5 FreeSansBold 18pt, 6 FreeSansBold 24pt |
| 15 | u8 | alignment: 0 left, 1 centre, 2 right |
| 16 | u8 | p0 |
| 17 | u8 | p1 |
| 18 | u16 | p2 |
| 20 | u16 | p3 |
| 22 | u16 | reserved |

Then the string table: `count u8`, then `count` strings, each `len u8` + bytes.

Widget types:

| Type | Widget | Parameters |
|------|--------|------------|
| 1 | time | p0: 0 HH:MM, 1 HH:MM:SS, 2 h:MM AM/PM |
| 2 | date | p0: 0 "Mon 16 Nov", 1 "16/11", 2 "Mon" |
| 3 | static text | p2: string index |
| 4 | device battery | p0: 0 icon, 1 text, 2 bar |
| 5 | phone battery | p0: 0 icon, 1 text, 2 bar |
| 6 | link indicator | dot, colours = connected / disconnected |
| 7 | media title | scrolls if too long |
| 8 | navigation summary | next maneuver icon and distance; blank when not navigating |
| 9 | rectangle | p0: 1 = filled |
| 10 | line | from (x, y) to (x + w, y + h) |
| 11 | image | p0: image id; drawn at its natural size at (x, y), width and height are ignored |
| 12 | analogue clock | w = diameter; colour = hands, second colour = face |
| 13 | speed | from the NAV feed, blank when unknown |
| 14 | status text | "Phone connected", "Waiting for phone", "Route active" |

An invalid or oversized face is rejected on upload; a face that fails to parse at boot falls back to the built-in home screen and logs a warning.

## 10. Versioning

INFO byte 0 is the protocol version. A new version may add fields at the end of structs, new TLV keys, new commands and new widget types; it never changes the meaning of existing ones within the same major version. The app reads INFO first and refuses to talk to a version it does not know.

## 8b. Live screen stream (XFER_CTRL and XFER_DATA)

A remote-display style stream of the 128x128 screen. The screen is divided into 8x8 tiles (16 x 16 of them); only tiles that differ from the phone's copy are sent.

Requests on XFER_CTRL: `0x20 fps` start (1..10 frames per second at most; the first frame carries every tile), `0x21 0` stop, `0x22 frameNo` acknowledge a complete frame. Streaming pauses while a file transfer runs and stops when the phone disconnects.

Frame packets are notified on XFER_DATA with request id 0 (file transfers never use id 0): `0x00`, `frameNo u8`, `packetIndex u8` (0 for the first packet of a frame), `flags u8` (b0 = last packet), then tile records. A record never spans packets: `tileIndex u16` (row-major), `mode u8`, then data. Mode 0: 64 raw RGB565 little-endian pixels (128 bytes). Mode 1: one RGB565 value (2 bytes), solid tile. Mode 2: `runs u8`, then `runs` entries of `count u8, RGB565 u16`; counts sum to 64.

One frame is in flight at a time. The phone acknowledges only complete frames. The firmware advances its reference image only on the acknowledgement; with no acknowledgement for 1.5 s it sends the difference again. The data rate is limited to about 6 KB/s so notifications, media and navigation keep their share of the link. A still screen sends nothing.

## 8c. Bulk channel (L2CAP connection-oriented channel)

Optional, for speed and flow control. The phone opens an L2CAP channel on PSM 0x0081 after the GATT service is ready. While it is open, everything the device would send as a notification on XFER_DATA (file download chunks and screen stream packets) is sent on the channel instead. Each packet is one SDU, prefixed with its length: `len u16 little-endian`, then the same bytes a GATT notification would carry. The prefix is needed because iOS presents the channel as a byte stream. Packets can be up to 480 bytes instead of 180. Uploads (phone to device) and all XFER_CTRL events stay on GATT, so a completion event can arrive before the last data on the channel; the phone must wait for both. If the channel cannot be opened, or closes, the device falls back to GATT notifications. The firmware needs `-DCONFIG_BT_NIMBLE_L2CAP_COC_MAX_NUM=1`.
