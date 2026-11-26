// Battery measurement, alert LED and deep sleep.
#pragma once
#include <Arduino.h>

void powerBegin();
void powerPoll();           // call from loop(); samples the battery every few seconds
int batteryPercent();       // 0..100, or -1 when no battery source is configured
bool batteryCharging();
void ledSet(bool on);
void enterDeepSleep();      // does not return; wakes on the OK button
