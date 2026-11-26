// =============================================================================
//  AVJ_JANIS firmware
//  JANIS: Journey Assistance and Navigation Interface
//  ESP32-S3-WROOM-1 N16R8 + ST7735 128x128 + 7 buttons
//
//  Phone link: see phone_link.h. iPhone uses Apple's built-in BLE services;
//  Android uses the Chronos app. The backend is chosen by the PlatformIO env.
// =============================================================================
#include <Arduino.h>
#include <esp_heap_caps.h>

#include "buttons.h"
#include "companion.h"
#include "config.h"
#include "display.h"
#include "face.h"
#include "logger.h"
#include "phone_link.h"
#include "power.h"
#include "settings.h"
#include "state.h"
#include "ui.h"

LGFX lcd;
LGFX_Sprite canvas(&lcd);

// ---- display ----------------------------------------------------------------

void displayBegin()
{
    lcd.init();
    lcd.setRotation(LCD_ROTATION);
    lcd.setBrightness(0);
    lcd.fillScreen(TFT_BLACK);
    canvas.setColorDepth(16);
    canvas.createSprite(UI_W, UI_H);
    canvas.setTextWrap(false);
}

void displayPush()
{
    if (lcd.width() == UI_W && lcd.height() == UI_H)
    {
        canvas.pushSprite(0, 0);
    }
    else
    {
        // Larger panel: scale the 128x128 UI to the panel width and centre it.
        const float zoom = static_cast<float>(min(lcd.width(), lcd.height())) / UI_W;
        canvas.pushRotateZoom(lcd.width() / 2.0f, lcd.height() / 2.0f, 0.0f, zoom, zoom);
    }
}

// ---- diagnostics ------------------------------------------------------------

// Logs what the user would call "events": link up/down, navigation, calls,
// messages, music, battery, screen. Works for either phone backend because it
// watches the shared state. Message and caller text never reach the saved log.
void logStateChanges(const AppState &s)
{
    static bool connected = false, navActive = false, callActive = false, playing = false;
    static bool screenOff = false, charging = false;
    static uint32_t lastMessageMs = 0;
    static char track[sizeof(AppState::musicTitle)] = "";
    static char road[sizeof(AppState::navRoad)] = "";
    static char navNext[sizeof(AppState::navNext)] = "";
    static int loggedBattery = -100;

    if (s.connected != connected)
    {
        connected = s.connected;
        if (connected)
            LOGI("EVT", "phone link up (%s)", linkName());
        else
            LOGW("EVT", "phone link down");
    }
    if (s.navActive != navActive)
    {
        navActive = s.navActive;
        LOGI("NAV", "navigation %s", navActive ? "started" : "ended");
    }
    if (navActive)
    {
        if (strcmp(road, s.navRoad) != 0)
        {
            strlcpy(road, s.navRoad, sizeof(road));
            LOGI("NAV", "instruction changed (%u chars, icon=%d)", static_cast<unsigned>(strlen(road)), s.navHasIcon);
        }
        if (strcmp(navNext, s.navNext) != 0)
        {
            strlcpy(navNext, s.navNext, sizeof(navNext));
            LOGD("NAV", "%s | %s", s.navNext, s.navRoad);
        }
    }
    if (s.callActive != callActive)
    {
        callActive = s.callActive;
        LOGI("CALL", "call %s", callActive ? "ringing" : "ended");
    }
    if (s.lastMessageMs != lastMessageMs && s.lastMessageMs != 0)
    {
        lastMessageMs = s.lastMessageMs;
        LOGI("MSG", "new message from %s (history %d)", s.messages[0].app, s.messageCount);
        LOGD("MSG", "%s | %s", s.messages[0].title, s.messages[0].text);
    }
    if (s.musicPlaying != playing)
    {
        playing = s.musicPlaying;
        LOGI("MEDIA", "playback %s", playing ? "playing" : "paused/stopped");
    }
    if (strcmp(track, s.musicTitle) != 0)
    {
        strlcpy(track, s.musicTitle, sizeof(track));
        if (track[0])
            LOGI("MEDIA", "track: %s - %s", s.musicArtist, track);
    }

    const bool off = uiScreenIsOff();
    if (off != screenOff)
    {
        screenOff = off;
        LOGI("UI", "screen %s", off ? "off" : "on");
    }

    const int pct = batteryPercent();
    const bool chg = batteryCharging();
    if (pct >= 0 && (abs(pct - loggedBattery) >= 5 || chg != charging))
    {
        if (pct <= 15 && !chg)
            LOGW("BATT", "battery low: %d%%", pct);
        else
            LOGI("BATT", "battery %d%%%s", pct, chg ? " charging" : "");
        loggedBattery = pct;
        charging = chg;
    }
}

void logHealth(const AppState &s)
{
    size_t fsUsed, fsTotal;
    loggerStorageInfo(fsUsed, fsTotal);
    const uint32_t minHeap = ESP.getMinFreeHeap();
    const char *tag = minHeap < 20000 ? "LOW HEAP " : "";
    logWrite(minHeap < 20000 ? LogLevel::Warn : LogLevel::Info, "HEALTH",
             "%sup=%lus heap=%u min=%u maxblock=%u psram=%u batt=%d%%%s link=%s phone=%d nav=%d call=%d "
             "loopstack=%uB log=%u/%uB",
             tag, static_cast<unsigned long>(millis() / 1000), static_cast<unsigned>(ESP.getFreeHeap()),
             static_cast<unsigned>(minHeap), static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_8BIT)),
             static_cast<unsigned>(ESP.getFreePsram()), batteryPercent(), batteryCharging() ? "+" : "", linkName(),
             s.connected, s.navActive, s.callActive, static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr) * 4),
             static_cast<unsigned>(fsUsed), static_cast<unsigned>(fsTotal));
}

// ---- setup / loop -----------------------------------------------------------

void setup()
{
    Serial.setTxBufferSize(2048);
    Serial.begin(115200);
    loggerBegin();

    stateBegin();
    settingsBegin();
    powerBegin();
    buttonsBegin();
    displayBegin();
    uiBegin();
    faceBegin();
    LOGI("MAIN", "display and UI ready (%dx%d)", static_cast<int>(lcd.width()), static_cast<int>(lcd.height()));

    // boot splash
    canvas.fillScreen(TFT_BLACK);
    canvas.setTextDatum(textdatum_t::middle_center);
    canvas.setTextColor(TFT_WHITE);
    canvas.setFont(&fonts::FreeSansBold18pt7b);
    canvas.drawString(DEVICE_NAME, UI_W / 2, 54);
    canvas.setFont(&fonts::Font2);
    canvas.setTextColor(canvas.color565(170, 168, 160));
    canvas.drawString("Journey Assistance", UI_W / 2, 86);
    canvas.drawString("& Navigation Interface", UI_W / 2, 102);
    displayPush();
    lcd.setBrightness(settings().brightness);

    LOGI("MAIN", "starting %s link", linkName());
    linkBegin();

    const int pct = batteryPercent();
    if (pct >= 0)
        linkReportBattery(pct, batteryCharging());

    delay(1200); // keep the splash visible
    LOGI("MAIN", "%s ready (%s link), BLE address %s", DEVICE_NAME, linkName(), linkAddress().c_str());
}

void loop()
{
    static AppState snapshot;
    static uint32_t lastFrameMs = 0;
    static uint32_t lastBatteryReportMs = 0;
    static bool swallowUntilRelease = false;
    static uint32_t lastHealthMs = 0;
    const uint32_t loopStart = millis();

    linkLoop();
    buttonsPoll();
    powerPoll();
    companionPoll();
    settingsPoll();
    faceSync();

    stateSnapshot(snapshot);
    logStateChanges(snapshot);

    // The first press while the screen is off only wakes it.
    if (uiScreenIsOff())
        swallowUntilRelease = true;

    ButtonEvent ev;
    while (buttonsNext(ev))
    {
        LOGD("BTN", "button=%d action=%d%s", static_cast<int>(ev.button), static_cast<int>(ev.action),
             swallowUntilRelease ? " (swallowed: waking screen)" : "");
        if (!swallowUntilRelease)
            uiHandle(ev, snapshot);
    }
    if (swallowUntilRelease && !uiScreenIsOff())
    {
        bool anyHeld = false;
        for (int b = 0; b < BTN_COUNT; b++)
            anyHeld |= buttonHeld(static_cast<Button>(b));
        if (!anyHeld)
            swallowUntilRelease = false;
    }

    const uint32_t now = millis();
    if (now - lastFrameMs >= 50) // 20 frames per second
    {
        lastFrameMs = now;
        uiUpdate(snapshot);
        if (!uiScreenIsOff())
        {
            uiDraw(snapshot);
            displayPush();
        }
    }
    companionAfterFrame();

    if (now - lastBatteryReportMs >= 30000)
    {
        lastBatteryReportMs = now;
        const int pct = batteryPercent();
        if (pct >= 0)
            linkReportBattery(pct, batteryCharging());
    }

    if (now - lastHealthMs >= LOG_HEARTBEAT_MS || loggerTakeStatusRequest())
    {
        lastHealthMs = now;
        logHealth(snapshot);
    }

    const uint32_t spent = millis() - loopStart;
    if (spent > 250)
        LOGW("PERF", "main loop iteration took %lu ms", static_cast<unsigned long>(spent));

    delay(2);
}
