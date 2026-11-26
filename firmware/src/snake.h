// Snake: the built-in standalone game.
#pragma once
#include "buttons.h"

void snakeStart();
void snakeHandle(const ButtonEvent &ev);
void snakeUpdate(); // advance game time
void snakeDraw();   // draw into the canvas
