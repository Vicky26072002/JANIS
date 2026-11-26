// Debounced button input with short / long / auto-repeat events.
#pragma once
#include <Arduino.h>

enum Button : uint8_t
{
    BTN_UP,
    BTN_DOWN,
    BTN_LEFT,
    BTN_RIGHT,
    BTN_OK, // centre of the D-pad
    BTN_COUNT
};

enum ButtonAction : uint8_t
{
    ACT_DOWN,   // the instant a button goes down (use for games)
    ACT_SHORT,  // released before the long-press time
    ACT_LONG,   // held past the long-press time (fires once; Left, Right and OK only)
    ACT_REPEAT, // auto-repeat while held (Up/Down only)
};

struct ButtonEvent
{
    Button button;
    ButtonAction action;
};

void buttonsBegin();
void buttonsPoll();                  // call often from loop()
bool buttonsNext(ButtonEvent &ev);   // pop the next queued event
bool buttonHeld(Button b);           // current debounced level
uint32_t buttonsLastActivityMs();    // millis() of the last press
