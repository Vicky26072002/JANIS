// JANIS companion service: the BLE interface used by the iOS app.
// The wire format is specified in docs/PROTOCOL.md; keep the two in step.
//
// Only the iPhone firmware (LINK_APPLE) includes the service; for other builds
// every function here is an empty stub so main.cpp needs no #ifdefs.
#pragma once
#include <Arduino.h>

#ifdef LINK_APPLE
class NimBLEServer;

void companionBegin(NimBLEServer *server);   // create the service; call before server->start()
void companionOnConnect(uint16_t connHandle);
void companionOnDisconnect();
void companionPoll();                        // main loop: navigation timeout, queued commands
void companionAfterFrame();                  // main loop, after drawing: screenshot capture
#else
inline void companionPoll() {}
inline void companionAfterFrame() {}
#endif
