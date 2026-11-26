#include "companion.h"

#ifdef LINK_APPLE

#include "config.h"
#include "display.h"
#include "face.h"
#include "logger.h"
#include "phone_link.h"
#include "power.h"
#include "settings.h"
#include "state.h"
#include "ui.h"
#include <FS.h>
#include <LittleFS.h>
#include <NimBLEDevice.h>
#if CONFIG_BT_NIMBLE_L2CAP_COC_MAX_NUM
#include <NimBLEL2CAPChannel.h> // pulls in the host L2CAP API
#endif
#include <esp_heap_caps.h>
#include <esp_rom_crc.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>

namespace
{
    // ---- identifiers (docs/PROTOCOL.md, section 2) -------------------------------
    constexpr const char *SVC_UUID = "4A414E49-5300-4A4E-4953-000000000000";
    constexpr const char *UUID_INFO = "4A414E49-5300-4A4E-4953-000000000001";
    constexpr const char *UUID_STATUS = "4A414E49-5300-4A4E-4953-000000000002";
    constexpr const char *UUID_NAV = "4A414E49-5300-4A4E-4953-000000000003";
    constexpr const char *UUID_CONFIG = "4A414E49-5300-4A4E-4953-000000000004";
    constexpr const char *UUID_CONTROL = "4A414E49-5300-4A4E-4953-000000000005";
    constexpr const char *UUID_XCTRL = "4A414E49-5300-4A4E-4953-000000000006";
    constexpr const char *UUID_XDATA = "4A414E49-5300-4A4E-4953-000000000007";

    constexpr uint8_t PROTOCOL_VERSION = 1;
    constexpr uint32_t NAV_TIMEOUT_MS = 20000;
    constexpr uint32_t XFER_TIMEOUT_MS = 15000;
    constexpr size_t XFER_MAX_BYTES = 64 * 1024;
    constexpr size_t SCREEN_BYTES = UI_W * UI_H * 2;
    constexpr int ACK_EVERY = 16;
    constexpr const char *TEMP_PATH = "/xfer.tmp";

    // transfer opcodes
    enum : uint8_t
    {
        OP_READ = 0x10,
        OP_WRITE = 0x11,
        OP_DELETE = 0x12,
        OP_FINISH = 0x13,
        OP_ABORT = 0x14,
        OP_STREAM_START = 0x20, // [fps]
        OP_STREAM_STOP = 0x21,
        OP_STREAM_ACK = 0x22,   // [frame number]
        EV_READ_OK = 0x90,
        EV_WRITE_OK = 0x91,
        EV_DONE = 0x92,
        EV_ACK = 0x93,
        EV_DELETE = 0x94,
    };
    enum : uint8_t
    {
        ST_OK = 0,
        ST_BAD_REQUEST = 1,
        ST_NOT_FOUND = 2,
        ST_NO_SPACE = 3,
        ST_BUSY = 4,
        ST_CRC = 5,
        ST_TOO_LARGE = 6,
        ST_IO = 7,
        ST_DENIED = 8,
    };

    NimBLEServer *server = nullptr;
    NimBLECharacteristic *cInfo, *cStatus, *cNav, *cConfig, *cControl, *cXCtrl, *cXData;

    volatile bool appConnected = false;
    volatile uint16_t connHandle = 0;
    volatile bool statusSub = false, configSub = false, xctrlSub = false, xdataSub = false;
    volatile bool statusNow = false;

    // ---- small helpers -----------------------------------------------------------

    void put16(uint8_t *p, uint16_t v)
    {
        p[0] = v & 0xFF;
        p[1] = v >> 8;
    }
    void put32(uint8_t *p, uint32_t v)
    {
        p[0] = v & 0xFF;
        p[1] = (v >> 8) & 0xFF;
        p[2] = (v >> 16) & 0xFF;
        p[3] = v >> 24;
    }
    uint16_t get16(const uint8_t *p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }
    uint32_t get32(const uint8_t *p)
    {
        return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) | (static_cast<uint32_t>(p[2]) << 16) |
               (static_cast<uint32_t>(p[3]) << 24);
    }

    // ---- navigation feed (section 5) --------------------------------------------

    void fmtDistance(char *out, size_t n, uint32_t m, bool imperial)
    {
        if (!imperial)
        {
            if (m < 1000)
            {
                const uint32_t r = m >= 100 ? (m + 5) / 10 * 10 : (m + 2) / 5 * 5;
                snprintf(out, n, "%u m", static_cast<unsigned>(r));
            }
            else if (m < 10000)
                snprintf(out, n, "%.1f km", m / 1000.0f);
            else
                snprintf(out, n, "%u km", static_cast<unsigned>((m + 500) / 1000));
        }
        else
        {
            const float ft = m * 3.28084f;
            if (ft < 528.0f)
                snprintf(out, n, "%u ft", static_cast<unsigned>((static_cast<uint32_t>(ft) + 5) / 10 * 10));
            else if (m < 16093)
                snprintf(out, n, "%.1f mi", m / 1609.344f);
            else
                snprintf(out, n, "%u mi", static_cast<unsigned>(m / 1609.344f + 0.5f));
        }
    }

    void fmtDuration(char *out, size_t n, uint32_t s)
    {
        const uint32_t min = (s + 30) / 60;
        if (min < 60)
            snprintf(out, n, "%u min", static_cast<unsigned>(s > 0 && min == 0 ? 1 : min));
        else
            snprintf(out, n, "%u h %02u min", static_cast<unsigned>(min / 60), static_cast<unsigned>(min % 60));
    }

    void fmtEta(char *out, size_t n, uint16_t minuteOfDay)
    {
        const unsigned h = (minuteOfDay / 60) % 24, m = minuteOfDay % 60;
        if (settings().clock24)
            snprintf(out, n, "%02u:%02u", h, m);
        else
            snprintf(out, n, "%u:%02u %s", h % 12 == 0 ? 12 : h % 12, m, h < 12 ? "AM" : "PM");
    }

    void handleNav(const uint8_t *d, size_t len)
    {
        if (len < 1)
            return;
        static uint8_t lastManeuver = 255;
        static char lastStreet[40] = "";

        if (d[0] == 2) // end of navigation
        {
            stateLock();
            AppState &s = stateRaw();
            if (s.navFromApp)
            {
                s.navActive = false;
                s.navFromApp = false;
                s.navManeuver = 0;
                s.navNext[0] = s.navRoad[0] = s.navEta[0] = s.navDuration[0] = s.navDistance[0] = '\0';
                s.speedDkmh = -1;
            }
            stateUnlock();
            lastManeuver = 255;
            LOGI("NAV", "navigation ended by the app");
            return;
        }
        if (d[0] != 1 || len < 23)
            return;

        const uint8_t flags = d[1];
        const uint8_t maneuver = d[2];
        const uint8_t exitNo = d[3];
        const uint32_t distM = get32(d + 4), remainM = get32(d + 8), remainS = get32(d + 12);
        const uint16_t eta = get16(d + 16), speed = get16(d + 18), limit = get16(d + 20);
        const size_t nameLen = min<size_t>(d[22], len - 23);
        const bool imperial = settings().units != 0;

        char next[24] = "", dur[24] = "", dist[24] = "", etaTxt[24] = "", road[96];
        if (distM != 0xFFFFFFFFu)
            fmtDistance(next, sizeof(next), distM, imperial);
        if (remainM != 0xFFFFFFFFu)
            fmtDistance(dist, sizeof(dist), remainM, imperial);
        if (remainS != 0xFFFFFFFFu)
            fmtDuration(dur, sizeof(dur), remainS);
        if (eta != 0xFFFF)
            fmtEta(etaTxt, sizeof(etaTxt), eta);

        if (flags & 0x08)
            strlcpy(road, "Re-routing...", sizeof(road));
        else if (flags & 0x04)
            strlcpy(road, "Off route", sizeof(road));
        else if (flags & 0x10)
            strlcpy(road, "You have arrived", sizeof(road));
        else
            copyAscii(road, sizeof(road), String(reinterpret_cast<const char *>(d + 23), nameLen));

        stateLock();
        AppState &s = stateRaw();
        s.navFromApp = true;
        s.navActive = (flags & 0x01) != 0;
        s.navIsRoute = (flags & 0x02) != 0;
        s.navOffRoute = (flags & 0x04) != 0;
        s.navRerouting = (flags & 0x08) != 0;
        s.navArrived = (flags & 0x10) != 0;
        s.navHasIcon = false;
        s.navManeuver = maneuver <= 20 ? maneuver : 0;
        s.navExit = exitNo;
        s.navDistM = distM == 0xFFFFFFFFu ? -1 : static_cast<int32_t>(distM);
        strlcpy(s.navNext, next, sizeof(s.navNext));
        strlcpy(s.navRoad, road, sizeof(s.navRoad));
        strlcpy(s.navDistance, dist, sizeof(s.navDistance));
        strlcpy(s.navDuration, dur, sizeof(s.navDuration));
        strlcpy(s.navEta, etaTxt, sizeof(s.navEta));
        s.speedDkmh = speed == 0xFFFF ? -1 : static_cast<int16_t>(min<uint16_t>(speed, 3000));
        s.speedLimit = limit;
        s.navUpdateMs = millis();
        stateUnlock();

        if (maneuver != lastManeuver || strncmp(lastStreet, road, sizeof(lastStreet) - 1) != 0)
        {
            lastManeuver = maneuver;
            strlcpy(lastStreet, road, sizeof(lastStreet));
            LOGI("NAV", "app: maneuver %u, flags 0x%02X, street %u chars", maneuver, flags,
                 static_cast<unsigned>(strlen(road)));
        }
    }

    // ---- status and info (sections 3 and 4) -------------------------------------

    void buildInfo(uint8_t *o) // 60 bytes
    {
        memset(o, 0, 60);
        o[0] = PROTOCOL_VERSION;
        o[1] = DISPLAY_TYPE;
        put16(o + 2, UI_W);
        put16(o + 4, UI_H);
        o[6] = 1; // Apple link
        o[7] = FACE_MAX_WIDGETS;
        put32(o + 8, ESP.getFlashChipSize());
        put32(o + 12, ESP.getPsramSize());
        size_t used, total;
        loggerStorageInfo(used, total);
        put32(o + 16, static_cast<uint32_t>(total));
        const uint8_t *a = NimBLEDevice::getAddress().getVal(); // little-endian; publish in reading order
        for (int i = 0; i < 6; i++)
            o[20 + i] = a[5 - i];
        put16(o + 26, 1);
        strlcpy(reinterpret_cast<char *>(o + 28), FIRMWARE_VERSION, 16);
        strlcpy(reinterpret_cast<char *>(o + 44), DEVICE_NAME, 16);
    }

    void buildStatus(uint8_t *o) // 32 bytes
    {
        memset(o, 0, 32);
        put32(o + 0, millis() / 1000);
        put32(o + 4, ESP.getFreeHeap());
        put32(o + 8, ESP.getMinFreeHeap());
        put32(o + 12, ESP.getFreePsram());
        o[16] = static_cast<uint8_t>(static_cast<int8_t>(batteryPercent()));
        uint8_t flags = 0;
        int8_t phoneBat = -1;
        if (batteryCharging())
            flags |= 0x01;
        stateLock();
        const AppState &a = stateRaw();
        if (a.connected)
            flags |= 0x02;
        if (a.navActive)
            flags |= 0x04;
        if (a.callActive)
            flags |= 0x08;
        if (a.musicPlaying)
            flags |= 0x10;
        phoneBat = static_cast<int8_t>(a.phoneBattery);
        stateUnlock();
        if (uiScreenIsOff())
            flags |= 0x20;
        if (linkTimeValid())
            flags |= 0x40;
        o[17] = flags;
        o[18] = uiScreenId();
        o[19] = uiBacklight();
        size_t used, total;
        loggerStorageInfo(used, total);
        put32(o + 20, static_cast<uint32_t>(used));
        put16(o + 24, static_cast<uint16_t>(min<uint32_t>(loggerLineCount(), 65535)));
        o[26] = loggerResetReasonCode();
        o[27] = loggerPreviousWasClean() ? 1 : 0;
        o[28] = static_cast<uint8_t>(phoneBat);
        o[29] = settings().face;
    }

    // ---- control commands (section 7), run from the main loop -------------------

    struct Control
    {
        uint8_t cmd;
        uint32_t arg;
    };
    QueueHandle_t ctlQueue = nullptr;

    void wipeDir(const char *dir)
    {
        File root = LittleFS.open(dir);
        if (!root)
            return;
        String names[20];
        int n = 0;
        for (File f = root.openNextFile(); f && n < 20; f = root.openNextFile())
            names[n++] = String(dir) + "/" + f.name();
        root.close();
        for (int i = 0; i < n; i++)
            LittleFS.remove(names[i]);
    }

    void runControl(const Control &c)
    {
        switch (c.cmd)
        {
        case 0x01:
            LOGI("CTRL", "reboot requested by the app");
            settingsFlush();
            loggerMarkCleanShutdown();
            delay(100);
            ESP.restart();
            break;
        case 0x02:
            LOGI("CTRL", "sleep requested by the app");
            settingsFlush();
            enterDeepSleep();
            break;
        case 0x03:
            loggerClear();
            break;
        case 0x04:
            if (c.arg == 0xA5)
            {
                LOGW("CTRL", "factory reset requested by the app");
                settingsReset();
                wipeDir("/face");
                wipeDir("/img");
                loggerMarkCleanShutdown();
                delay(150);
                ESP.restart();
            }
            break;
        case 0x05:
            uiIdentify(static_cast<uint8_t>(c.arg ? c.arg : 5));
            break;
        case 0x06:
            uiWake();
            break;
        case 0x07:
            linkSetTime(c.arg);
            break;
        case 0x08:
            uiShowScreen(static_cast<uint8_t>(c.arg));
            break;
        case 0x09:
            facePreview(static_cast<uint8_t>(c.arg));
            break;
        default:
            LOGW("CTRL", "unknown command 0x%02X", c.cmd);
            break;
        }
    }

    void handleControl(const uint8_t *d, size_t len)
    {
        if (len < 1 || !ctlQueue)
            return;
        Control c{d[0], 0};
        if (d[0] == 0x07 && len >= 5)
            c.arg = get32(d + 1);
        else if (len >= 2)
            c.arg = d[1];
        if (xQueueSend(ctlQueue, &c, 0) != pdTRUE)
            LOGW("CTRL", "command queue full, dropped 0x%02X", d[0]);
    }

    // ---- file and diagnostics transfer (section 8) -------------------------------

    struct XferMsg
    {
        uint8_t type; // 0 = control, 1 = data
        uint8_t len;
        uint8_t data[190];
    };
    QueueHandle_t xferQueue = nullptr;
    volatile bool disconnectedFlag = false;

    uint8_t *captureBuf = nullptr;
    volatile bool captureRequested = false;
    volatile bool captureReady = false;

    struct Xfer
    {
        bool active = false;
        bool reading = false;
        uint8_t reqId = 0;
        uint32_t size = 0, pos = 0, crc = 0, lastMs = 0;
        uint16_t seq = 0;       // next chunk to send (reads) or expected (writes)
        int ackCount = 0;
        File file;
        int logIndex = 0;       // /log: 0 = older file, 1 = current file
        bool isLog = false;
        uint8_t *mem = nullptr; // /list and /screen
        bool memFromHeap = false;
        char finalPath[32] = "";
        bool isFace = false;
        uint8_t id = 0;
    } xf;

    // Control events are single packets the app waits for, so a dropped one stalls the whole transfer.
    // While music plays, the phone's media and notification traffic can leave the BLE stack briefly out of
    // buffers and notify() fails; retry for up to a second instead of giving up on the first attempt.
    bool notifyCtrl(const uint8_t *d, size_t n)
    {
        for (int attempt = 0; attempt < 100 && appConnected; attempt++)
        {
            if (cXCtrl->notify(d, n))
                return true;
            vTaskDelay(pdMS_TO_TICKS(10));
        }
        LOGW("XFER", "control event dropped (BLE buffers full)");
        return false;
    }

    void ctrlEvent(uint8_t ev, uint8_t req, uint8_t status)
    {
        const uint8_t m[3] = {ev, req, status};
        notifyCtrl(m, 3);
    }

    void freeXfer()
    {
        if (xf.file)
            xf.file.close();
        if (xf.mem && xf.memFromHeap)
            heap_caps_free(xf.mem);
        if (captureBuf && xf.mem == captureBuf)
            captureBuf = nullptr;
        xf.mem = nullptr;
        xf.memFromHeap = false;
        xf.active = false;
        xf.isLog = false;
        xf.isFace = false;
    }

    void failXfer(uint8_t status)
    {
        if (!xf.active)
            return;
        const bool writing = !xf.reading;
        const uint8_t req = xf.reqId;
        freeXfer();
        if (writing)
            LittleFS.remove(TEMP_PATH);
        uint8_t m[7] = {EV_DONE, req, status, 0, 0, 0, 0};
        notifyCtrl(m, 7);
        LOGW("XFER", "transfer %u failed, status %u", req, status);
    }

    // Accepts "/face/<0..15>.jfc" and "/img/<0..15>.bin"; fills final path and the id.
    bool userPath(const char *path, char *out, size_t n, bool &isFace, uint8_t &id)
    {
        int kind = 0;
        const char *p = nullptr;
        if (strncmp(path, "/face/", 6) == 0)
        {
            kind = 1;
            p = path + 6;
        }
        else if (strncmp(path, "/img/", 5) == 0)
        {
            kind = 2;
            p = path + 5;
        }
        else
            return false;
        char *end = nullptr;
        const long v = strtol(p, &end, 10);
        if (end == p || v < 0 || v > 15)
            return false;
        if (strcmp(end, kind == 1 ? ".jfc" : ".bin") != 0)
            return false;
        id = static_cast<uint8_t>(v);
        isFace = kind == 1;
        snprintf(out, n, "%s/%ld%s", kind == 1 ? "/face" : "/img", v, kind == 1 ? ".jfc" : ".bin");
        return true;
    }

    String listFiles()
    {
        String out;
        const char *dirs[] = {"/face", "/img"};
        for (const char *d : dirs)
        {
            File root = LittleFS.open(d);
            if (!root)
                continue;
            for (File f = root.openNextFile(); f; f = root.openNextFile())
            {
                out += String(d) + "/" + f.name() + "\t" + String(static_cast<unsigned>(f.size())) + "\n";
            }
        }
        return out;
    }

    void startRead(uint8_t req, const char *path)
    {
        if (xf.active)
        {
            ctrlEvent(EV_READ_OK, req, ST_BUSY);
            return;
        }
        xf = Xfer();
        xf.reqId = req;
        xf.reading = true;
        xf.lastMs = millis();

        if (strcmp(path, "/log") == 0)
        {
            loggerFlush();
            xf.isLog = true;
            uint32_t total = 0;
            for (int i = 0; i < 2; i++)
            {
                File f = LittleFS.open(loggerFilePath(i), "r");
                if (f)
                    total += f.size();
            }
            xf.size = total;
            xf.logIndex = 0;
        }
        else if (strcmp(path, "/screen") == 0)
        {
            uint8_t *buf = static_cast<uint8_t *>(heap_caps_malloc(SCREEN_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
            if (!buf)
                buf = static_cast<uint8_t *>(heap_caps_malloc(SCREEN_BYTES, MALLOC_CAP_8BIT));
            if (!buf)
            {
                ctrlEvent(EV_READ_OK, req, ST_NO_SPACE);
                return;
            }
            captureBuf = buf;
            captureReady = false;
            captureRequested = true;
            const uint32_t t0 = millis();
            while (!captureReady && millis() - t0 < 800)
                vTaskDelay(pdMS_TO_TICKS(10));
            captureRequested = false;
            if (!captureReady)
            {
                captureBuf = nullptr;
                heap_caps_free(buf);
                ctrlEvent(EV_READ_OK, req, ST_IO);
                return;
            }
            xf.mem = buf;
            xf.memFromHeap = true;
            xf.size = SCREEN_BYTES;
        }
        else if (strcmp(path, "/list") == 0)
        {
            String l = listFiles();
            uint8_t *buf = static_cast<uint8_t *>(heap_caps_malloc(l.length() + 1, MALLOC_CAP_8BIT));
            if (!buf)
            {
                ctrlEvent(EV_READ_OK, req, ST_NO_SPACE);
                return;
            }
            memcpy(buf, l.c_str(), l.length());
            xf.mem = buf;
            xf.memFromHeap = true;
            xf.size = l.length();
        }
        else
        {
            bool isFace;
            uint8_t id;
            if (!userPath(path, xf.finalPath, sizeof(xf.finalPath), isFace, id))
            {
                ctrlEvent(EV_READ_OK, req, ST_BAD_REQUEST);
                return;
            }
            xf.file = LittleFS.open(xf.finalPath, "r");
            if (!xf.file)
            {
                ctrlEvent(EV_READ_OK, req, ST_NOT_FOUND);
                return;
            }
            xf.size = xf.file.size();
        }

        xf.active = true;
        uint8_t m[7] = {EV_READ_OK, req, ST_OK, 0, 0, 0, 0};
        put32(m + 3, xf.size);
        notifyCtrl(m, 7);
        LOGI("XFER", "read '%s' started (%u bytes)", path, static_cast<unsigned>(xf.size));
    }

    void startWrite(uint8_t req, uint32_t size, const char *path)
    {
        if (xf.active)
        {
            ctrlEvent(EV_WRITE_OK, req, ST_BUSY);
            return;
        }
        char fin[32];
        bool isFace;
        uint8_t id;
        if (!userPath(path, fin, sizeof(fin), isFace, id) || size == 0)
        {
            ctrlEvent(EV_WRITE_OK, req, ST_BAD_REQUEST);
            return;
        }
        if (size > XFER_MAX_BYTES || (isFace && size > FACE_MAX_BYTES))
        {
            ctrlEvent(EV_WRITE_OK, req, ST_TOO_LARGE);
            return;
        }
        if (LittleFS.totalBytes() - LittleFS.usedBytes() < size + 8192)
        {
            ctrlEvent(EV_WRITE_OK, req, ST_NO_SPACE);
            return;
        }
        LittleFS.remove(TEMP_PATH);
        File f = LittleFS.open(TEMP_PATH, "w");
        if (!f)
        {
            ctrlEvent(EV_WRITE_OK, req, ST_IO);
            return;
        }
        xf = Xfer();
        xf.file = f;
        xf.active = true;
        xf.reading = false;
        xf.reqId = req;
        xf.size = size;
        xf.lastMs = millis();
        xf.isFace = isFace;
        xf.id = id;
        strlcpy(xf.finalPath, fin, sizeof(xf.finalPath));
        ctrlEvent(EV_WRITE_OK, req, ST_OK);
        LOGI("XFER", "write '%s' started (%u bytes)", fin, static_cast<unsigned>(size));
    }

    void finishWrite(uint8_t req, uint32_t crc)
    {
        if (!xf.active || xf.reading || req != xf.reqId)
        {
            ctrlEvent(EV_DONE, req, ST_BAD_REQUEST);
            return;
        }
        xf.file.close();
        if (xf.pos != xf.size)
        {
            failXfer(ST_BAD_REQUEST);
            return;
        }
        if (xf.crc != crc)
        {
            failXfer(ST_CRC);
            return;
        }

        // Check the content before it replaces anything.
        char why[40] = "";
        bool ok = false;
        File f = LittleFS.open(TEMP_PATH, "r");
        if (f)
        {
            if (xf.isFace)
            {
                uint8_t buf[FACE_MAX_BYTES];
                const size_t n = f.read(buf, sizeof(buf));
                ok = faceValidate(buf, n, why, sizeof(why));
            }
            else
            {
                uint8_t hdr[4] = {0};
                f.read(hdr, 4);
                ok = faceImageValid(hdr, xf.size, why, sizeof(why)); // header against the real file length
            }
            f.close();
        }
        if (!ok)
        {
            LOGW("XFER", "upload rejected: %s", why);
            failXfer(ST_BAD_REQUEST);
            return;
        }

        LittleFS.remove(xf.finalPath);
        if (!LittleFS.rename(TEMP_PATH, xf.finalPath))
        {
            failXfer(ST_IO);
            return;
        }
        const bool wasFace = xf.isFace;
        const uint8_t id = xf.id;
        const uint32_t total = xf.size;
        const uint32_t sum = xf.crc;
        const char *fp = xf.finalPath;
        LOGI("XFER", "stored %s (%u bytes)", fp, static_cast<unsigned>(total));
        freeXfer();
        uint8_t m[7] = {EV_DONE, req, ST_OK, 0, 0, 0, 0};
        put32(m + 3, sum);
        notifyCtrl(m, 7);
        if (wasFace && id == settings().face)
            faceReload();
    }

    // ---- bulk data channel (L2CAP connection-oriented channel) --------------------
    //
    // Screen frames and file downloads go over an L2CAP channel instead of GATT notifications. The channel
    // has credit-based flow control built in, so the sender is told when to wait and the shared Bluetooth
    // buffers are never flooded. Each SDU carries one packet, prefixed with its length (the iPhone sees the
    // channel as a byte stream, so packet boundaries must be explicit): [len u16 LE][same bytes a GATT
    // notification on XFER_DATA would carry]. If the phone does not open the channel, GATT is used as before.

#if CONFIG_BT_NIMBLE_L2CAP_COC_MAX_NUM
    constexpr uint16_t L2_PSM = 0x0081;
    constexpr uint16_t L2_MTU = 512;
    constexpr size_t L2_BLOCK = 250;
    constexpr size_t L2_BLOCKS = 24;

    struct ble_l2cap_chan *l2Chan = nullptr;
    volatile bool l2Open = false;
    volatile bool l2Stalled = false;
    volatile uint16_t l2SduMax = 0; // largest SDU the channel accepts, including the 2-byte length prefix
    struct os_mempool l2Pool;
    struct os_mbuf_pool l2Mbufs;
    void *l2Mem = nullptr;

    int l2Event(struct ble_l2cap_event *ev, void *)
    {
        switch (ev->type)
        {
        case BLE_L2CAP_EVENT_COC_CONNECTED:
        {
            if (ev->connect.status != 0)
                break;
            l2Chan = ev->connect.chan;
            struct ble_l2cap_chan_info info;
            if (ble_l2cap_get_chan_info(l2Chan, &info) == 0)
                l2SduMax = info.peer_coc_mtu < info.our_coc_mtu ? info.peer_coc_mtu : info.our_coc_mtu;
            else
                l2SduMax = 0;
            l2Stalled = false;
            l2Open = l2SduMax >= 64;
            break;
        }
        case BLE_L2CAP_EVENT_COC_DISCONNECTED:
            l2Open = false;
            l2Stalled = false;
            l2Chan = nullptr;
            break;
        case BLE_L2CAP_EVENT_COC_ACCEPT:
        {
            struct os_mbuf *rx = os_mbuf_get_pkthdr(&l2Mbufs, 0);
            if (!rx)
                return BLE_HS_ENOMEM; // refuse; the phone falls back to GATT
            ble_l2cap_recv_ready(ev->accept.chan, rx);
            break;
        }
        case BLE_L2CAP_EVENT_COC_DATA_RECEIVED:
        {
            // The phone sends nothing on this channel; drop anything that arrives and keep the channel armed.
            os_mbuf_free_chain(ev->receive.sdu_rx);
            struct os_mbuf *next = os_mbuf_get_pkthdr(&l2Mbufs, 0);
            if (next)
                ble_l2cap_recv_ready(ev->receive.chan, next);
            break;
        }
        case BLE_L2CAP_EVENT_COC_TX_UNSTALLED:
            l2Stalled = false;
            break;
        default:
            break;
        }
        return 0;
    }

    void l2Begin()
    {
        l2Mem = malloc(OS_MEMPOOL_SIZE(L2_BLOCKS, L2_BLOCK) * sizeof(os_membuf_t));
        if (!l2Mem || os_mempool_init(&l2Pool, L2_BLOCKS, L2_BLOCK, l2Mem, "janis_l2") != 0 ||
            os_mbuf_pool_init(&l2Mbufs, &l2Pool, L2_BLOCK, L2_BLOCKS) != 0)
        {
            LOGW("L2CAP", "buffer pool setup failed; bulk channel disabled");
            return;
        }
        const int rc = ble_l2cap_create_server(L2_PSM, L2_MTU, l2Event, nullptr);
        if (rc != 0)
            LOGW("L2CAP", "server registration failed (%d); bulk channel disabled", rc);
        else
            LOGI("L2CAP", "bulk channel ready on PSM 0x%04X", L2_PSM);
    }

    // Sends one packet as one SDU. Waits (bounded) while the channel is out of credits.
    bool l2Send(const uint8_t *p, size_t n)
    {
        struct ble_l2cap_chan *chan = l2Chan;
        if (!l2Open || !chan || n + 2 > l2SduMax)
            return false;
        const uint32_t t0 = millis();
        while (l2Stalled && l2Open)
        {
            if (millis() - t0 > 2000)
                return false;
            vTaskDelay(pdMS_TO_TICKS(3));
        }
        for (int attempt = 0; attempt < 20 && l2Open; attempt++)
        {
            struct os_mbuf *m = os_mbuf_get_pkthdr(&l2Mbufs, 0);
            if (!m)
            {
                vTaskDelay(pdMS_TO_TICKS(5));
                continue;
            }
            const uint8_t hdr[2] = {static_cast<uint8_t>(n & 0xFF), static_cast<uint8_t>(n >> 8)};
            if (os_mbuf_append(m, hdr, 2) != 0 || os_mbuf_append(m, p, n) != 0)
            {
                os_mbuf_free_chain(m);
                vTaskDelay(pdMS_TO_TICKS(5));
                continue;
            }
            const int rc = ble_l2cap_send(chan, m);
            if (rc == 0)
                return true;
            if (rc == BLE_HS_ESTALLED) // accepted, but out of credits: wait for the unstall event
            {
                l2Stalled = true;
                return true;
            }
            if (rc == BLE_HS_ENOMEM || rc == BLE_HS_EAGAIN) // buffer already consumed
            {
                vTaskDelay(pdMS_TO_TICKS(10));
                continue;
            }
            if (rc == BLE_HS_EBUSY) // not consumed
            {
                os_mbuf_free_chain(m);
                vTaskDelay(pdMS_TO_TICKS(10));
                continue;
            }
            LOGW("L2CAP", "send failed (%d)", rc);
            return false;
        }
        return false;
    }
#endif // CONFIG_BT_NIMBLE_L2CAP_COC_MAX_NUM

    // Largest packet (header included) that sendData() can carry right now.
    size_t dataPacketMax()
    {
#if CONFIG_BT_NIMBLE_L2CAP_COC_MAX_NUM
        if (l2Open)
            return std::min<size_t>(480, l2SduMax - 2);
#endif
        const uint16_t mtu = server ? server->getPeerMTU(connHandle) : 23;
        return mtu > 26 ? std::min<size_t>(mtu - 3, 180) : 20;
    }

    bool sendData(const uint8_t *d, size_t n)
    {
#if CONFIG_BT_NIMBLE_L2CAP_COC_MAX_NUM
        if (l2Open)
            return l2Send(d, n);
#endif
        return cXData->notify(d, n);
    }

    // ---- live screen stream -------------------------------------------------------
    //
    // Remote-display style: the screen is split into 8x8 tiles. Only tiles that differ from what the phone
    // already has are sent, each as solid colour, run-length data or raw pixels, whichever is smallest.
    // A still screen costs nothing, a clock tick costs a few tiles. One frame is in flight at a time and the
    // phone acknowledges it; the reference image only advances on the acknowledgement, so a lost packet just
    // means the next frame carries the difference again. A byte budget keeps notifications, media and
    // navigation traffic from being starved, and file transfers pause the stream.

    constexpr int TILE = 8;
    constexpr int TILES_X = UI_W / TILE;
    constexpr int TILES_Y = UI_H / TILE;
    constexpr uint32_t STREAM_BYTES_PER_S = 6000;
    constexpr uint32_t STREAM_ACK_TIMEOUT_MS = 1500;

    uint8_t *sRef = nullptr; // what the phone has (advanced on acknowledgement)
    uint8_t *sCur = nullptr; // latest capture
    bool sOn = false;
    bool sForceFull = false;
    uint8_t sFps = 4;
    uint8_t sFrame = 0;
    bool sInFlight = false;
    uint32_t sSentMs = 0;
    uint32_t sNextMs = 0;
    volatile bool sCapReq = false;
    volatile bool sCapReady = false;

    uint8_t *allocScreenBuf()
    {
        uint8_t *b = static_cast<uint8_t *>(heap_caps_malloc(SCREEN_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (!b)
            b = static_cast<uint8_t *>(heap_caps_malloc(SCREEN_BYTES, MALLOC_CAP_8BIT));
        return b;
    }

    void streamStart(uint8_t fps)
    {
        if (!sRef)
            sRef = allocScreenBuf();
        if (!sCur)
            sCur = allocScreenBuf();
        if (!sRef || !sCur)
        {
            LOGW("STREAM", "not enough memory for the screen stream");
            return;
        }
        sFps = fps < 1 ? 1 : (fps > 10 ? 10 : fps);
        memset(sRef, 0, SCREEN_BYTES);
        sForceFull = true;
        sInFlight = false;
        sCapReq = false;
        sCapReady = false;
        sNextMs = 0;
        sOn = true;
        LOGI("STREAM", "started at up to %u fps", sFps);
    }

    void streamStop()
    {
        if (sOn)
            LOGI("STREAM", "stopped");
        sOn = false;
        sInFlight = false;
        sCapReq = false;
        sCapReady = false;
    }

    void streamAck(uint8_t frameNo)
    {
        if (!sOn || !sInFlight || frameNo != sFrame)
            return;
        memcpy(sRef, sCur, SCREEN_BYTES); // safe: no capture runs while a frame is in flight
        sForceFull = false;
        sInFlight = false;
    }

    bool streamNotify(const uint8_t *p, size_t n)
    {
        for (int attempt = 0; attempt < 12; attempt++)
        {
            if (!sOn || !appConnected)
                return false;
            if (sendData(p, n))
                return true;
            vTaskDelay(pdMS_TO_TICKS(15)); // buffers full: let the radio drain, do not spin
        }
        return false;
    }

    // Returns false if a packet could not be sent. `changed` is the number of tiles in the frame.
    bool streamSendFrame(size_t &changed, size_t &bytes)
    {
        changed = 0;
        bytes = 0;
        const size_t cap = dataPacketMax();
        if (cap < 140)
        {
            LOGW("STREAM", "packet size %u too small for streaming", static_cast<unsigned>(cap));
            return false;
        }
        const uint8_t frameNo = static_cast<uint8_t>(sFrame + 1);
        uint8_t pkt[480];
        size_t n = 4;
        uint8_t pktIdx = 0;
        auto flush = [&](bool last) {
            pkt[0] = 0; // request id 0 is reserved for the stream
            pkt[1] = frameNo;
            pkt[2] = pktIdx++;
            pkt[3] = last ? 1 : 0;
            if (!streamNotify(pkt, n))
                return false;
            bytes += n;
            return true;
        };

        for (int ty = 0; ty < TILES_Y; ty++)
        {
            for (int tx = 0; tx < TILES_X; tx++)
            {
                const size_t off = (static_cast<size_t>(ty) * TILE * UI_W + static_cast<size_t>(tx) * TILE) * 2;
                bool diff = sForceFull;
                for (int r = 0; r < TILE && !diff; r++)
                    diff = memcmp(sCur + off + r * UI_W * 2, sRef + off + r * UI_W * 2, TILE * 2) != 0;
                if (!diff)
                    continue;

                uint16_t px[TILE * TILE];
                for (int r = 0; r < TILE; r++)
                    for (int c = 0; c < TILE; c++)
                    {
                        const uint8_t *q = sCur + off + (r * UI_W + c) * 2;
                        px[r * TILE + c] = static_cast<uint16_t>(q[0] | (q[1] << 8));
                    }

                const uint16_t idx = static_cast<uint16_t>(ty * TILES_X + tx);
                uint8_t rec[3 + TILE * TILE * 2];
                rec[0] = idx & 0xFF;
                rec[1] = idx >> 8;
                size_t rl;

                bool solid = true;
                for (int i = 1; i < TILE * TILE && solid; i++)
                    solid = px[i] == px[0];
                if (solid)
                {
                    rec[2] = 1;
                    rec[3] = px[0] & 0xFF;
                    rec[4] = px[0] >> 8;
                    rl = 5;
                }
                else
                {
                    uint8_t rle[3 * TILE * TILE];
                    int runs = 0;
                    size_t ro = 0;
                    for (int i = 0; i < TILE * TILE;)
                    {
                        int j = i + 1;
                        while (j < TILE * TILE && px[j] == px[i])
                            j++;
                        rle[ro++] = static_cast<uint8_t>(j - i);
                        rle[ro++] = px[i] & 0xFF;
                        rle[ro++] = px[i] >> 8;
                        runs++;
                        i = j;
                    }
                    if (1 + ro < TILE * TILE * 2)
                    {
                        rec[2] = 2;
                        rec[3] = static_cast<uint8_t>(runs);
                        memcpy(rec + 4, rle, ro);
                        rl = 4 + ro;
                    }
                    else
                    {
                        rec[2] = 0;
                        for (int i = 0; i < TILE * TILE; i++)
                        {
                            rec[3 + i * 2] = px[i] & 0xFF;
                            rec[4 + i * 2] = px[i] >> 8;
                        }
                        rl = 3 + TILE * TILE * 2;
                    }
                }

                if (n + rl > cap)
                {
                    if (!flush(false))
                        return false;
                    n = 4;
                }
                memcpy(pkt + n, rec, rl);
                n += rl;
                changed++;
            }
        }
        if (changed == 0)
            return true;
        return flush(true);
    }

    void streamService()
    {
        if (!sOn || !appConnected || !xdataSub || xf.active)
            return; // file transfers have priority
        const uint32_t now = millis();
        if (sInFlight)
        {
            if (now - sSentMs < STREAM_ACK_TIMEOUT_MS)
                return;
            sInFlight = false; // no acknowledgement: the next frame re-sends the difference
            sNextMs = now;
        }
        if (sCapReady)
        {
            sCapReady = false;
            size_t changed = 0, bytes = 0;
            const bool ok = streamSendFrame(changed, bytes);
            const uint32_t interval = 1000 / sFps;
            const uint32_t budgetGap = static_cast<uint32_t>(bytes * 1000ull / STREAM_BYTES_PER_S);
            sNextMs = millis() + (ok ? std::max(interval, budgetGap) : 250);
            if (ok && changed > 0)
            {
                sFrame = static_cast<uint8_t>(sFrame + 1);
                sInFlight = true;
                sSentMs = millis();
            }
            return;
        }
        if (!sCapReq && now >= sNextMs)
            sCapReq = true;
    }

    void handleCtrl(const uint8_t *d, size_t len)
    {
        if (len < 2)
            return;
        const uint8_t op = d[0], req = d[1];
        char path[40];
        auto copyPath = [&](size_t from) {
            const size_t n = min<size_t>(len > from ? len - from : 0, sizeof(path) - 1);
            memcpy(path, d + from, n);
            path[n] = '\0';
        };
        switch (op)
        {
        case OP_READ:
            copyPath(2);
            startRead(req, path);
            break;
        case OP_WRITE:
            if (len < 7)
            {
                ctrlEvent(EV_WRITE_OK, req, ST_BAD_REQUEST);
                break;
            }
            copyPath(6);
            startWrite(req, get32(d + 2), path);
            break;
        case OP_DELETE:
        {
            copyPath(2);
            char fin[32];
            bool isFace;
            uint8_t id;
            if (!userPath(path, fin, sizeof(fin), isFace, id))
                ctrlEvent(EV_DELETE, req, ST_BAD_REQUEST);
            else if (!LittleFS.exists(fin))
                ctrlEvent(EV_DELETE, req, ST_NOT_FOUND);
            else
            {
                ctrlEvent(EV_DELETE, req, LittleFS.remove(fin) ? ST_OK : ST_IO);
                if (isFace && id == settings().face)
                    faceReload();
            }
            break;
        }
        case OP_FINISH:
            if (len >= 6)
                finishWrite(req, get32(d + 2));
            break;
        case OP_ABORT:
            if (xf.active && xf.reqId == req)
            {
                freeXfer();
                LittleFS.remove(TEMP_PATH);
                LOGI("XFER", "transfer %u aborted by the app", req);
            }
            break;
        default:
            break;
        }
    }

    void handleChunk(const uint8_t *d, size_t len)
    {
        if (len < 3 || !xf.active || xf.reading || d[0] != xf.reqId)
            return;
        const uint16_t seq = get16(d + 1);
        if (seq != xf.seq)
        {
            failXfer(ST_BAD_REQUEST);
            return;
        }
        const size_t n = len - 3;
        if (xf.pos + n > xf.size)
        {
            failXfer(ST_TOO_LARGE);
            return;
        }
        if (xf.file.write(d + 3, n) != n)
        {
            failXfer(ST_IO);
            return;
        }
        xf.crc = esp_rom_crc32_le(xf.crc, const_cast<uint8_t *>(d + 3), n);
        xf.pos += n;
        xf.seq++;
        xf.lastMs = millis();
        if (++xf.ackCount >= ACK_EVERY)
        {
            xf.ackCount = 0;
            uint8_t m[4] = {EV_ACK, xf.reqId, 0, 0};
            put16(m + 2, seq);
            notifyCtrl(m, 4);
        }
    }

    // Push the next chunk(s) of a read. Returns when the BLE stack has no room.
    bool pumpBlocked = false;

    void pumpRead()
    {
        if (!xf.active || !xf.reading || !appConnected || !xdataSub)
            return;
        const size_t pktMax = dataPacketMax();
        size_t payload = pktMax > 3 + 20 ? std::min<size_t>(pktMax - 3, 480) : 20;
        if (pktMax <= 183) // GATT path keeps the original 160-byte chunks
            payload = std::min<size_t>(payload, 160);

        pumpBlocked = false;
        for (int burst = 0; burst < 6; burst++)
        {
            if (xf.pos >= xf.size)
            {
                uint8_t m[7] = {EV_DONE, xf.reqId, ST_OK, 0, 0, 0, 0};
                put32(m + 3, xf.crc);
                notifyCtrl(m, 7);
                LOGI("XFER", "read finished (%u bytes)", static_cast<unsigned>(xf.size));
                freeXfer();
                return;
            }
            uint8_t buf[3 + 480];
            buf[0] = xf.reqId;
            put16(buf + 1, xf.seq);
            const size_t want = min<size_t>(payload, xf.size - xf.pos);
            size_t got = 0;
            if (xf.mem)
            {
                memcpy(buf + 3, xf.mem + xf.pos, want);
                got = want;
            }
            else if (xf.isLog)
            {
                while (got < want && xf.logIndex < 2)
                {
                    if (!xf.file)
                    {
                        xf.file = LittleFS.open(loggerFilePath(xf.logIndex), "r");
                        if (!xf.file)
                        {
                            xf.logIndex++;
                            continue;
                        }
                    }
                    const int r = xf.file.read(buf + 3 + got, want - got);
                    if (r <= 0)
                    {
                        xf.file.close();
                        xf.logIndex++;
                    }
                    else
                        got += r;
                }
                if (got == 0) // the log shrank while reading: finish with what was sent
                    xf.size = xf.pos;
            }
            else
            {
                const int r = xf.file.read(buf + 3, want);
                got = r > 0 ? r : 0;
                if (got == 0)
                    xf.size = xf.pos;
            }
            if (got == 0)
                continue;
            if (!sendData(buf, 3 + got))
            {
                pumpBlocked = true; // BLE buffers are full; wait for the radio to drain them instead of spinning
                return;
            }
            xf.crc = esp_rom_crc32_le(xf.crc, buf + 3, got);
            xf.pos += got;
            xf.seq++;
            xf.lastMs = millis();
        }
    }

    void xferTask(void *)
    {
        XferMsg m;
        for (;;)
        {
            if (disconnectedFlag)
            {
                disconnectedFlag = false;
                streamStop();
                if (xf.active)
                {
                    const bool writing = !xf.reading;
                    freeXfer();
                    if (writing)
                        LittleFS.remove(TEMP_PATH);
                    LOGW("XFER", "transfer dropped: phone disconnected");
                }
                while (xQueueReceive(xferQueue, &m, 0) == pdTRUE)
                {
                }
            }

            const TickType_t wait = (xf.active && xf.reading) ? (pumpBlocked ? pdMS_TO_TICKS(15) : pdMS_TO_TICKS(2)) : (sOn ? pdMS_TO_TICKS(10) : pdMS_TO_TICKS(50));
            if (xQueueReceive(xferQueue, &m, wait) == pdTRUE)
            {
                do
                {
                    if (m.type == 0)
                        handleCtrl(m.data, m.len);
                    else
                        handleChunk(m.data, m.len);
                } while (xQueueReceive(xferQueue, &m, 0) == pdTRUE);
            }
            pumpRead();
            streamService();

            if (xf.active && millis() - xf.lastMs > XFER_TIMEOUT_MS)
                failXfer(ST_IO);
        }
    }

    // ---- periodic task: status and configuration notifications -------------------

    void compTask(void *)
    {
        uint32_t lastStatus = 0;
        uint32_t seenRev = 0;
        uint8_t lastScreen = 255;
        for (;;)
        {
            const uint32_t now = millis();
            if (appConnected)
            {
                const uint8_t screenNow = uiScreenId();
                if (statusNow || screenNow != lastScreen || now - lastStatus >= 1000)
                {
                    statusNow = false;
                    lastScreen = screenNow;
                    lastStatus = now;
                    uint8_t st[32];
                    buildStatus(st);
                    cStatus->setValue(st, sizeof(st));
                    if (statusSub)
                        cStatus->notify();
                }
                const uint32_t rev = settingsRevision();
                if (rev != seenRev)
                {
                    seenRev = rev;
                    uint8_t cfg[120];
                    const size_t n = settingsEncode(cfg, sizeof(cfg));
                    cConfig->setValue(cfg, n);
                    if (configSub)
                        cConfig->notify();
                }
            }
            vTaskDelay(pdMS_TO_TICKS(100));
        }
    }

    // ---- GATT callbacks (NimBLE host task: copy and queue only) -------------------

    class CharCb : public NimBLECharacteristicCallbacks
    {
        void onRead(NimBLECharacteristic *c, NimBLEConnInfo &) override
        {
            if (c == cConfig)
            {
                uint8_t cfg[120];
                const size_t n = settingsEncode(cfg, sizeof(cfg));
                c->setValue(cfg, n);
            }
            else if (c == cStatus)
            {
                uint8_t st[32];
                buildStatus(st);
                c->setValue(st, sizeof(st));
            }
        }

        void onWrite(NimBLECharacteristic *c, NimBLEConnInfo &) override
        {
            const NimBLEAttValue v = c->getValue();
            const uint8_t *d = v.data();
            const size_t n = v.size();
            if (c == cNav)
            {
                handleNav(d, n);
            }
            else if (c == cConfig)
            {
                settingsApply(d, n);
            }
            else if (c == cControl)
            {
                handleControl(d, n);
            }
            else if (c == cXCtrl || c == cXData)
            {
                XferMsg m;
                m.type = c == cXCtrl ? 0 : 1;
                m.len = static_cast<uint8_t>(min<size_t>(n, sizeof(m.data)));
                memcpy(m.data, d, m.len);
                if (xQueueSend(xferQueue, &m, 0) != pdTRUE)
                    LOGW("XFER", "queue full, dropped a %s packet", m.type ? "data" : "control");
            }
        }

        void onSubscribe(NimBLECharacteristic *c, NimBLEConnInfo &, uint16_t sub) override
        {
            const bool on = sub != 0;
            if (c == cStatus)
            {
                statusSub = on;
                statusNow = true;
            }
            else if (c == cConfig)
                configSub = on;
            else if (c == cXCtrl)
                xctrlSub = on;
            else if (c == cXData)
                xdataSub = on;
        }
    } charCb;
}

// ---- public interface ----------------------------------------------------------------

void companionBegin(NimBLEServer *srv)
{
    server = srv;
    LittleFS.mkdir("/face");
    LittleFS.mkdir("/img");

    ctlQueue = xQueueCreate(6, sizeof(Control));
    xferQueue = xQueueCreate(28, sizeof(XferMsg));
#if CONFIG_BT_NIMBLE_L2CAP_COC_MAX_NUM
    l2Begin();
#endif

    NimBLEService *svc = server->createService(SVC_UUID);
    cInfo = svc->createCharacteristic(UUID_INFO, NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::READ_ENC);
    cStatus = svc->createCharacteristic(UUID_STATUS,
                                        NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::READ_ENC | NIMBLE_PROPERTY::NOTIFY);
    cNav = svc->createCharacteristic(UUID_NAV,
                                     NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR | NIMBLE_PROPERTY::WRITE_ENC);
    cConfig = svc->createCharacteristic(UUID_CONFIG, NIMBLE_PROPERTY::READ | NIMBLE_PROPERTY::READ_ENC |
                                                         NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_ENC |
                                                         NIMBLE_PROPERTY::NOTIFY);
    cControl = svc->createCharacteristic(UUID_CONTROL, NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_ENC);
    cXCtrl = svc->createCharacteristic(UUID_XCTRL, NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR |
                                                       NIMBLE_PROPERTY::WRITE_ENC | NIMBLE_PROPERTY::NOTIFY);
    cXData = svc->createCharacteristic(UUID_XDATA, NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR |
                                                       NIMBLE_PROPERTY::WRITE_ENC | NIMBLE_PROPERTY::NOTIFY);

    for (NimBLECharacteristic *c : {cStatus, cNav, cConfig, cControl, cXCtrl, cXData})
        c->setCallbacks(&charCb);

    uint8_t info[60];
    buildInfo(info);
    cInfo->setValue(info, sizeof(info));
    uint8_t st[32];
    buildStatus(st);
    cStatus->setValue(st, sizeof(st));
    uint8_t cfg[120];
    cConfig->setValue(cfg, settingsEncode(cfg, sizeof(cfg)));

    svc->start();
    xTaskCreatePinnedToCore(compTask, "janis_comp", 4096, nullptr, 1, nullptr, 1);
    xTaskCreatePinnedToCore(xferTask, "janis_xfer", 8192, nullptr, 1, nullptr, 1);
    LOGI("COMP", "companion service ready (protocol %u)", PROTOCOL_VERSION);
}

void companionOnConnect(uint16_t handle)
{
    connHandle = handle;
    appConnected = true;
    disconnectedFlag = false;
    statusNow = true;
}

void companionOnDisconnect()
{
    appConnected = false;
    statusSub = configSub = xctrlSub = xdataSub = false;
    disconnectedFlag = true;
    // The navigation feed dies with the connection.
    stateLock();
    AppState &s = stateRaw();
    if (s.navFromApp)
    {
        s.navFromApp = false;
        s.navActive = false;
        s.navManeuver = 0;
        s.speedDkmh = -1;
        s.navNext[0] = s.navRoad[0] = s.navEta[0] = s.navDuration[0] = s.navDistance[0] = '\0';
    }
    stateUnlock();
}

void companionPoll()
{
    // navigation feed timeout: the app was killed or went out of range
    stateLock();
    AppState &s = stateRaw();
    if (s.navFromApp && millis() - s.navUpdateMs > NAV_TIMEOUT_MS)
    {
        s.navFromApp = false;
        s.navActive = false;
        s.navManeuver = 0;
        s.speedDkmh = -1;
        s.navNext[0] = s.navRoad[0] = s.navEta[0] = s.navDuration[0] = s.navDistance[0] = '\0';
        stateUnlock();
        LOGW("NAV", "no navigation update for %u s, navigation cleared", static_cast<unsigned>(NAV_TIMEOUT_MS / 1000));
    }
    else
        stateUnlock();

    Control c;
    while (ctlQueue && xQueueReceive(ctlQueue, &c, 0) == pdTRUE)
        runControl(c);

}

static void captureCanvas(uint8_t *dst)
{
    RGBColor row[UI_W];
    for (int y = 0; y < UI_H; y++)
    {
        canvas.readRectRGB(0, y, UI_W, 1, row);
        uint8_t *o = dst + y * UI_W * 2;
        for (int x = 0; x < UI_W; x++)
        {
            const uint16_t v = static_cast<uint16_t>(((row[x].r >> 3) << 11) | ((row[x].g >> 2) << 5) | (row[x].b >> 3));
            o[x * 2] = v & 0xFF;
            o[x * 2 + 1] = v >> 8;
        }
    }
}

void companionAfterFrame()
{
    if (sCapReq && sCur && !sCapReady)
    {
        captureCanvas(sCur);
        sCapReq = false;
        sCapReady = true;
    }
    if (!captureRequested || !captureBuf)
        return;
    captureCanvas(captureBuf);
    captureRequested = false;
    captureReady = true;
}

#endif // LINK_APPLE
