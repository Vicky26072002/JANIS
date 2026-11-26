# AVJ_JANIS firmware (v0.3)

JANIS: Journey Assistance and Navigation Interface.

ESP32-S3-WROOM-1 N16R8, ST7735 1.44" 128x128 TFT, five buttons (D-pad), one alert LED.
The default build (`janis-ios`) talks to an iPhone: notifications, calls and media through Apple's
built-in ANCS / AMS / CTS services, plus turn-by-turn navigation, settings, faces and diagnostics through
the JANIS iOS companion app (`../ios-app`). An Android build (`janis-android`, Chronos app) still compiles.

## Wiring (change any pin in `include/config.h`)

| Signal                     | GPIO            | Notes                                                   |
|----------------------------|-----------------|---------------------------------------------------------|
| LCD SCK / MOSI (SDA)       | 12 / 11         |                                                         |
| LCD CS / DC (A0) / RST     | 10 / 13 / 14    |                                                         |
| LCD backlight (BL/LED)     | 38              | PWM. Direct drive is fine for a breakout module         |
| LCD VCC / GND              | 3V3 / GND       |                                                         |
| Up / Down / Left / Right   | 4 / 5 / 6 / 7   | Each button from GPIO to GND                            |
| OK (D-pad centre)          | 17              | Also wakes from sleep. Back and Menu are long presses   |
| Alert LED                  | 40              | GPIO -> resistor (330R) -> LED -> GND                   |
| Battery sense (optional)   | 1               | Set `BATTERY_SOURCE`; 100k + 100k divider from the cell |

GPIO35-37 are used by the module's PSRAM and GPIO19/20 by USB. Leave them alone.

## Build and flash
  
There is one firmware per phone link. Pick the environment that matches your phone:

    pio run -e janis-ios     -t upload     # iPhone (default)
    pio run -e janis-android -t upload     # Android, needs the Chronos app

1. Install VS Code with the PlatformIO extension (or the pioarduino fork).
2. Plug the board into its **USB** port (not UART) and upload.
3. If upload does not start, hold BOOT, tap RESET, release BOOT, then upload again.
4. Open the serial monitor (115200) to see the log.

## iPhone setup (janis-ios)

Notifications, calls, media and the clock need no app: they go through Apple's built-in Bluetooth
services. Turn-by-turn navigation, settings, faces and diagnostics use the JANIS iOS app (`../ios-app`).

1. Power JANIS. It advertises as "JANIS".
2. iPhone: Settings > Bluetooth > tap JANIS. Accept the pairing request.
3. Settings > Bluetooth > (i) next to JANIS > turn on **Show Notifications**
   (labelled "Share System Notifications" on some iOS versions). Without it no
   alerts, calls or messages arrive.
4. The status dot turns blue, the clock sets itself, and music info appears when
   something plays.

If JANIS was paired before and stops working, tap (i) > **Forget This Device** on the
iPhone and pair again. JANIS drops its own copy of the pairing automatically.

What works on iPhone: message and call alerts, answering or declining a call
(OK answers, hold OK declines), track title and artist, play/pause, next, previous, volume, the clock.
With the JANIS app: turn-by-turn navigation, settings, custom faces, live screen view and log download.

### Navigation on iPhone

Apple's notification service carries no turn data, so the JANIS iOS app does the routing itself
(Apple MapKit, or OpenRouteService for a real motorcycle profile), follows GPS, and streams each
maneuver, distance, street and ETA to the device over the JANIS companion service (`docs/PROTOCOL.md`).

### Maps probe

**Everything** the iPhone sends is logged as `[ANCS] app=... | title=... | message=...` (text on the
serial monitor only). Start a route, lock the phone and watch the log.

## Android setup (janis-android)

1. Install **Chronos** on the Android phone and grant it notification access.
2. In Chronos: Watches -> Pair new device -> select "JANIS".
   Do not pair it in Android's Bluetooth settings.
3. Enable navigation in the Chronos settings, and allow Google Maps notifications.
4. On Android 16, turn off "Live Updates" for Maps
   (Settings -> Apps -> Maps -> Notifications), or Maps data may not arrive.

## Controls

Five switches in a D-pad layout. There are no Back or Menu buttons: **hold OK = Back**, **hold Right = Menu**
(about 0.8 s). A held button does not also do its normal short-press action.

| Button            | Navigation / Media                  | Home                      | Menus and lists           |
|-------------------|-------------------------------------|---------------------------|---------------------------|
| Up / Down         | Volume                              | Brightness                | Move / scroll             |
| Left / Right      | Previous / next track               | Media / Navigation screen | Brightness screen: adjust |
| OK (tap)          | Play / pause                        | Open menu                 | Select                    |
| Hold OK (Back)    | Home, or dismiss a message banner   | **Deep sleep**            | Back one level            |
| Hold Right (Menu) | Open menu                           | Open menu                 | Close menu                |

- **During a call:** on Android (display only) OK hides the call screen. On iPhone, OK answers,
  hold OK declines, hold Right hides the screen.
- **Message banner:** hold OK to dismiss it.
- **Snake:** arrows steer, OK pauses (or restarts after game over), hold OK to quit.
- **Sleep:** hold OK on the Home screen, or pick Sleep in the menu. OK wakes the device.
  From a riding screen, hold OK once to reach Home, then again to sleep.

## If the picture looks wrong

- Shifted by 1-3 pixels, or a line of noise on an edge: adjust `LCD_OFFSET_X/Y`.
- Red and blue swapped: flip `LCD_BGR`.
- Colours inverted: flip `LCD_INVERT`.
- Upside down or sideways: change `LCD_ROTATION`.

## Logging and debugging

Everything JANIS does is logged. Lines go to the serial monitor and, except debug lines,
into a rotating file in the board's own flash (the newest 100 to 200 lines are kept, older lines are deleted),
so a fault can be investigated after the fact, even if no computer was connected at the time.

**Read the saved log:** open the serial monitor, type `log` and press Enter. Other commands:
`logclear` (delete it), `status` (print a health line now), `reboot`, `help`.

Each line looks like `2026-11-14 14:34:05   123.456 W BLE: iPhone disconnected (reason 520)`:
wall-clock time (dashes until the phone has set the clock), seconds since boot, level
(D debug, I info, W warning, E error), the area, and the message.

What is recorded:
- Every boot: number, reset reason (power-on, software, **crash**, **watchdog**, **brown-out**),
  firmware build time, and a warning when the previous session did not end cleanly
  (crash, or power lost while running).
- Bluetooth: connections, pairing, bond count, disconnect reasons; ANCS/AMS/CTS setup results.
- Events: phone link up/down, navigation start/end and instruction changes, calls, messages
  (sender app and length only), track changes, battery steps and low-battery warnings, screen on/off.
- A health line every minute: uptime, free and minimum free memory, largest free block,
  PSRAM, battery, link state, main-task stack headroom, log storage use.
- Warnings for a main loop that stalls over 250 ms, and any error printed by the ESP32 libraries.

**Privacy:** message text, titles, caller names and street names are written to the serial
monitor only (debug level). They are not saved to flash. Notification senders and lengths are.

**Crashes:** the reason and the last lines before the crash are saved. The backtrace itself is
not saved to flash; if the board is connected through `pio device monitor` when it crashes, the
exception decoder in `platformio.ini` turns it into file and line numbers. The monitor also
saves everything it receives to a `platformio-device-monitor-*.log` file in this folder.

## Companion app protocol (iPhone)

The iPhone firmware (`janis-ios`) exposes a JANIS service next to the Apple services. The iOS app uses it for turn-by-turn navigation, live status, settings, faceplates, screenshots and log download. The wire format is in [`docs/PROTOCOL.md`](docs/PROTOCOL.md); both firmware and app are written against that file.

Source map: `companion.cpp` (GATT service, navigation feed, transfers), `settings.cpp` (persistent settings), `face.cpp` (faceplate engine), `maneuver.cpp` (turn icons).

## Known limits

- Text is ASCII only; other scripts and emoji show as `?`.
- Calls are display-only on Android; iPhone can answer and decline.
- Distance to the turn updates in the steps Google Maps reports, not smoothly.
