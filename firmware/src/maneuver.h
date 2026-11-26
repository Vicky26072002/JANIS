// Turn icons drawn with primitives, so the phone only has to send a maneuver code.
#pragma once
#include <Arduino.h>
#include "display.h"

enum Maneuver : uint8_t
{
    MAN_NONE = 0,
    MAN_DEPART = 1,
    MAN_STRAIGHT = 2,
    MAN_SLIGHT_LEFT = 3,
    MAN_LEFT = 4,
    MAN_SHARP_LEFT = 5,
    MAN_SLIGHT_RIGHT = 6,
    MAN_RIGHT = 7,
    MAN_SHARP_RIGHT = 8,
    MAN_UTURN_LEFT = 9,
    MAN_UTURN_RIGHT = 10,
    MAN_ROUNDABOUT_CW = 11,
    MAN_ROUNDABOUT_CCW = 12,
    MAN_MERGE = 13,
    MAN_FORK_LEFT = 14,
    MAN_FORK_RIGHT = 15,
    MAN_EXIT_LEFT = 16,
    MAN_EXIT_RIGHT = 17,
    MAN_ARRIVE = 18,
    MAN_ARRIVE_LEFT = 19,
    MAN_ARRIVE_RIGHT = 20,
    MAN_LAST = 20,
};

// Draw maneuver `code` into the square (x, y, size, size). `color` is the main
// stroke, `dim` the colour for the road that is not taken.
void drawManeuver(LGFX_Sprite &c, int x, int y, int size, uint8_t code, uint8_t exitNo, uint16_t color, uint16_t dim);
const char *maneuverName(uint8_t code); // for logs and the About screen
