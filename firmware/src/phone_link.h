// Phone link: the one interface between the UI and whatever talks to the phone.
//
// Exactly one backend is compiled in, chosen by the PlatformIO environment:
//   LINK_APPLE   - iPhone, using Apple's built-in BLE services (ANCS/AMS/CTS)
//   LINK_CHRONOS - Android, using the Chronos app (ChronosESP32 library)
//
// A backend fills AppState (see state.h) from the phone and executes the few
// commands the UI can send back. Backends must never block the UI task.
#pragma once
#include <Arduino.h>

enum class MediaCmd : uint8_t
{
    PlayPause,
    Next,
    Previous,
    VolumeUp,
    VolumeDown,
};

enum class CallAction : uint8_t
{
    Answer,
    Decline,
};

void linkBegin();                       // start BLE, advertise, register callbacks
void linkLoop();                        // call from loop(); cheap, non-blocking
void linkMedia(MediaCmd cmd);           // no-op while no phone is connected
void linkCall(CallAction action);       // no-op if the backend cannot do it
bool linkCanControlCall();              // true if answer/decline is supported
bool linkTimeValid();                   // the clock has been set by the phone
String linkTime(const char *strftimeFmt);
String linkAddress();                   // BLE address, for the About screen
void linkReportBattery(int percent, bool charging); // device battery to the phone, if supported
const char *linkName();                 // "iPhone" or "Android", shown on About

#ifdef LINK_APPLE
void linkSetTime(uint32_t localUnixSeconds); // companion app: set the clock to local time
#endif
