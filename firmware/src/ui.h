// Screens, overlays and key handling.
#pragma once
#include "buttons.h"
#include "state.h"

void uiBegin();
void uiHandle(const ButtonEvent &ev, const AppState &s);
void uiUpdate(const AppState &s); // automatic screen changes, backlight, LED
void uiDraw(const AppState &s);   // render one frame into the canvas
bool uiScreenIsOff();             // true while the backlight is off from idling
uint8_t uiScreenId();             // protocol screen id (see docs/PROTOCOL.md, section 4)
uint8_t uiBacklight();            // backlight level currently applied, 0..255
void uiShowScreen(uint8_t id);    // companion app: show a screen
void uiWake();                    // companion app: switch the screen on
void uiIdentify(uint8_t seconds); // companion app: flash the LED and backlight
