// Shared application state.
//
// The Chronos library invokes its callbacks from the BLE host task, while the
// UI runs in the Arduino loop task. To avoid sharing Arduino Strings between
// tasks, callbacks copy what they need into this plain struct under a mutex,
// and the UI takes a snapshot of it once per frame.
#pragma once
#include <Arduino.h>

constexpr int NAV_ICON_BYTES = 48 * 48 / 8;
constexpr int MSG_HISTORY = 8;

struct Message
{
    char app[20];
    char title[40];
    char text[160];
    char time[12];
};

struct AppState
{
    bool connected = false;

    // navigation
    bool navActive = false;
    bool navIsRoute = false;      // false = informational text from the app
    char navNext[24] = "";        // distance to the next manoeuvre, e.g. "100 m"
    char navRoad[96] = "";        // road name / instruction
    char navEta[24] = "";         // arrival time
    char navDuration[24] = "";    // time remaining
    char navDistance[24] = "";    // distance remaining
    bool navHasIcon = false;
    uint8_t navIcon[NAV_ICON_BYTES] = {0}; // 48x48, 1 bit per pixel, MSB first

    // Navigation fed by the iOS companion app (see docs/PROTOCOL.md). The text
    // fields above are filled in by the firmware from these numbers.
    bool navFromApp = false;
    uint8_t navManeuver = 0;      // maneuver code, 0 = none (use navIcon / text)
    uint8_t navExit = 0;          // roundabout exit number, 0 = n/a
    bool navOffRoute = false;
    bool navRerouting = false;
    bool navArrived = false;
    int32_t navDistM = -1;        // metres to the next maneuver, -1 = unknown
    int16_t speedDkmh = -1;       // current speed in 0.1 km/h, -1 = unknown
    uint16_t speedLimit = 0;      // km/h, 0 = unknown
    uint32_t navUpdateMs = 0;     // millis() of the last app navigation packet

    // media
    bool musicPlaying = false;
    char musicTitle[64] = "";
    char musicArtist[48] = "";

    // phone
    int phoneBattery = -1; // -1 = unknown
    bool phoneCharging = false;

    // call
    bool callActive = false;
    char caller[40] = "";

    // messages, newest first
    Message messages[MSG_HISTORY];
    int messageCount = 0;
    uint32_t lastMessageMs = 0; // millis() of the newest message, 0 = none yet
};

void stateBegin();
void stateLock();
void stateUnlock();
AppState &stateRaw();         // only touch between stateLock()/stateUnlock()
void stateSnapshot(AppState &out);

// Copy text into a fixed buffer, replacing anything outside printable ASCII
// (the built-in fonts have no glyphs for it).
void copyAscii(char *dst, size_t dstSize, const String &src);
