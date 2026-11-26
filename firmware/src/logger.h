// Persistent, thread-safe logging for JANIS.
//
// Every line goes to the serial monitor and (Info and above) to a rotating log
// file in the board's flash (LittleFS), so a fault can be investigated after
// the fact. Logging never blocks the caller: lines are queued and written by a
// background task. It is safe to call from the BLE host task.
//
// Levels:
//   LOGD  serial monitor only, never saved. Use for anything personal
//         (message text, caller names) or very chatty.
//   LOGI  normal events, saved.
//   LOGW  something unexpected, saved immediately.
//   LOGE  a failure, saved immediately.
//
// Serial commands (type in the monitor, then Enter):
//   help       list commands
//   log        print the saved log (older file first)
//   logclear   delete the saved log
//   status     write a health line now
//   reboot     restart the device
#pragma once
#include <Arduino.h>

#ifndef LOG_MAX_LINES
#define LOG_MAX_LINES 200 // the saved log keeps between half of this and this many of the newest lines
#endif
#ifndef LOG_FILE_MAX_BYTES
#define LOG_FILE_MAX_BYTES (96 * 1024) // safety limit per file in case lines are unusually long
#endif
#ifndef LOG_FLUSH_MS
#define LOG_FLUSH_MS 5000 // how long Info lines may wait before being written to flash
#endif
#ifndef LOG_HEARTBEAT_MS
#define LOG_HEARTBEAT_MS 60000
#endif

enum class LogLevel : uint8_t
{
    Debug = 0,
    Info,
    Warn,
    Error
};

void loggerBegin(); // call right after Serial.begin()
void logWrite(LogLevel level, const char *tag, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
void loggerFlush();             // block (up to ~1.5 s) until pending lines are in flash
void loggerMarkCleanShutdown(); // call just before deliberate deep sleep or restart
bool loggerTakeStatusRequest(); // true once after the user types "status"
void loggerStorageInfo(size_t &used, size_t &total);
const char *loggerResetReasonText();
void loggerClear();                  // delete the saved log (done by the logger task)
uint32_t loggerLineCount();          // saved lines, both files
uint8_t loggerResetReasonCode();     // esp_reset_reason_t of this boot
bool loggerPreviousWasClean();       // false if the previous run ended in a crash or power loss
const char *loggerFilePath(int index); // 0 = older file, 1 = current file

#define LOGD(tag, ...) logWrite(LogLevel::Debug, tag, __VA_ARGS__)
#define LOGI(tag, ...) logWrite(LogLevel::Info, tag, __VA_ARGS__)
#define LOGW(tag, ...) logWrite(LogLevel::Warn, tag, __VA_ARGS__)
#define LOGE(tag, ...) logWrite(LogLevel::Error, tag, __VA_ARGS__)
