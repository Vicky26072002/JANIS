// Persistent user settings, editable from the buttons and from the companion app.
//
// Reads are plain field reads and need no lock (every field is a single byte or
// word, so a concurrent write can at worst give the old or the new value).
// Writes go through the functions below, which take a mutex and persist to
// flash a few seconds later so that repeated changes do not wear the flash.
#pragma once
#include <Arduino.h>

struct Settings
{
    uint8_t brightness;      // 15..255
    uint16_t dimAfterS;      // 0 = never dim
    uint16_t offAfterS;      // 0 = never switch the backlight off
    uint16_t turnAlertM;     // LED and highlight when the next turn is closer than this
    uint8_t led;             // alert LED enabled
    uint8_t units;           // 0 metric, 1 imperial
    uint8_t clock24;         // 24 hour clock
    uint8_t face;            // active face id, 0xFF = built-in home screen
    uint16_t longPressMs;    // 400..2000
    uint8_t keepOnNav;       // keep the screen on while navigating
    uint8_t showSpeed;       // show speed on the navigation screen
    uint16_t accent;         // RGB565, 0 = default
    uint16_t accentUrgent;   // RGB565, 0 = default
    char label[17];          // device label
};

constexpr uint8_t FACE_BUILTIN = 0xFF;

void settingsBegin();
const Settings &settings();

// Companion protocol, section 6: TLV records (key u8, length u8, value).
size_t settingsEncode(uint8_t *out, size_t cap);
bool settingsApply(const uint8_t *data, size_t len); // true if anything changed

void settingsSetBrightness(uint8_t value);           // from the buttons
void settingsSetFace(uint8_t id);
void settingsPoll();                                  // call from loop(); writes flash when dirty
void settingsFlush();                                 // write now (before sleep or reboot)
void settingsReset();                                 // back to defaults, erased from flash
uint32_t settingsRevision();                          // changes whenever any value changes
