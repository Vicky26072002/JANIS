// Faceplates: user-defined home screens built from widgets (docs/PROTOCOL.md, section 9).
#pragma once
#include <Arduino.h>
#include "state.h"

constexpr size_t FACE_MAX_BYTES = 2048;
constexpr int FACE_MAX_WIDGETS = 32;

void faceBegin();                        // load the face chosen in the settings
bool faceActive();                       // a custom face is loaded and valid
void faceDraw(const AppState &s);        // render it into the shared canvas
void faceSync();                         // main loop: reload if the setting changed
void faceReload();                       // re-read the active face (after an upload or a setting change)
void facePreview(uint8_t id);            // show face `id` temporarily; FACE_BUILTIN (0xFF) stops the preview
bool faceValidate(const uint8_t *data, size_t len, char *why, size_t whySize); // for uploads
bool faceImageValid(const uint8_t *data, size_t len, char *why, size_t whySize);
