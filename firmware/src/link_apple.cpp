// iPhone backend: Apple's built-in BLE services, no companion app.
//
//   ANCS  Apple Notification Center Service  notifications, calls (answer/decline)
//   AMS   Apple Media Service                track info, play state, media keys
//   CTS   Current Time Service               clock
//
// Unlike the Android link, JANIS here is a BLE *peripheral* (the iPhone connects
// to it) that then acts as a GATT *client* of the iPhone over that same
// connection. NimBLE-Arduino supports this through NimBLEServer::getClient().
//
// Threading: the GATT subscription callbacks run in the NimBLE host task and
// may not make GATT calls. They only copy data into queues or AppState. One
// worker task does every blocking GATT operation.
//
// Navigation: ANCS has no turn data. As an experiment, notifications from
// Google Maps and Apple Maps are shown as navigation text, and everything that
// arrives is logged to Serial so we can see what the iPhone really sends.
#ifdef LINK_APPLE

#include "phone_link.h"
#include "companion.h"
#include "config.h"
#include "state.h"
#include "logger.h"
#include <NimBLEDevice.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>
#include <sys/time.h>
#include <time.h>

namespace
{
    // ---- Apple service and characteristic UUIDs --------------------------------
    const char *ANCS_SVC = "7905F431-B5CE-4E99-A40F-4B1E122D00D0";
    const char *ANCS_NS = "9FBF120D-6301-42D9-8C58-25E699A21DBD"; // notification source
    const char *ANCS_CP = "69D1D8F3-45E1-49A8-9821-9BBDFDAAD9D9"; // control point
    const char *ANCS_DS = "22EAC6E9-24D6-4BB5-BE44-B36ACE7C7BFB"; // data source
    const char *AMS_SVC = "89D3502B-0F36-433A-8EF4-C502AD55F8DC";
    const char *AMS_RC = "9B3C81D8-57B1-4A8A-B8DF-0E56F7CA51C2"; // remote command
    const char *AMS_EU = "2F7CABCE-808D-411F-9A0C-BB92BA96C102"; // entity update
    const char *CTS_SVC = "1805";
    const char *CTS_CT = "2A2B"; // current time

    // Service solicitation (AD type 0x15), 128-bit UUIDs in little-endian order.
    // Tells the iPhone which Apple services this accessory wants to use.
    const uint8_t SOLICIT_ANCS[] = {17, 0x15, 0xD0, 0x00, 0x2D, 0x12, 0x1E, 0x4B, 0x0F, 0xA4,
                                    0x99, 0x4E, 0xCE, 0xB5, 0x31, 0xF4, 0x05, 0x79};
    const uint8_t SOLICIT_AMS[] = {17, 0x15, 0xDC, 0xF8, 0x55, 0xAD, 0x02, 0xC5, 0xF4, 0x8E,
                                   0x3A, 0x43, 0x36, 0x0F, 0x2B, 0x50, 0xD3, 0x89};

    // ANCS flags and categories
    constexpr uint8_t EVT_ADDED = 0, EVT_MODIFIED = 1, EVT_REMOVED = 2;
    constexpr uint8_t FLAG_SILENT = 0x01, FLAG_PREEXISTING = 0x04, FLAG_POSITIVE = 0x08, FLAG_NEGATIVE = 0x10;
    constexpr uint8_t CAT_INCOMING_CALL = 1;

    constexpr size_t TITLE_MAX = 48;
    constexpr size_t MSG_MAX = 160;
    constexpr size_t DS_CHUNK_MAX = 512;
    constexpr uint16_t NO_CONN = BLE_HS_CONN_HANDLE_NONE;

    struct NsEvent
    {
        uint8_t id, flags, cat;
        uint32_t uid;
    };
    struct DsChunk
    {
        uint16_t len;
        uint8_t data[DS_CHUNK_MAX];
    };
    struct Parsed
    {
        char app[64];
        char title[TITLE_MAX + 1];
        char msg[MSG_MAX + 1];
    };

    NimBLEServer *server = nullptr;
    QueueHandle_t nsQueue = nullptr;
    QueueHandle_t dsQueue = nullptr;

    volatile bool setupRequested = false;
    volatile uint16_t setupHandle = NO_CONN;
    volatile bool linkUp = false;
    volatile bool timeSynced = false;
    volatile int8_t mediaReq = -1; // AMS remote command id, -1 = none
    volatile int8_t callReq = -1;  // 0 = answer, 1 = decline, -1 = none

    NimBLERemoteCharacteristic *ancsCp = nullptr;
    NimBLERemoteCharacteristic *amsRc = nullptr;
    NimBLERemoteCharacteristic *amsEu = nullptr;
    NimBLERemoteCharacteristic *ctsCt = nullptr;

    uint32_t callUid = 0;
    uint8_t callFlags = 0;
    uint32_t navUid = 0;
    uint32_t lastNavFetchMs = 0;

    // ---- small helpers ----------------------------------------------------------

    void bytesToAscii(char *dst, size_t n, const uint8_t *src, size_t len)
    {
        String t;
        t.reserve(len);
        for (size_t i = 0; i < len; i++)
            t += static_cast<char>(src[i]);
        copyAscii(dst, n, t);
    }

    // "com.apple.MobileSMS" -> "Messages". Unknown ids show their last component.
    void prettyApp(const char *id, char *out, size_t n)
    {
        struct Map
        {
            const char *id, *name;
        };
        static const Map map[] = {
            {"com.apple.MobileSMS", "Messages"},   {"com.apple.mobilephone", "Phone"},
            {"com.apple.facetime", "FaceTime"},    {"com.apple.mobilemail", "Mail"},
            {"net.whatsapp.WhatsApp", "WhatsApp"}, {"ph.telegra.Telegraph", "Telegram"},
            {"com.burbn.instagram", "Instagram"},  {"com.google.Maps", "Maps"},
            {"com.apple.Maps", "Maps"},            {"com.google.Gmail", "Gmail"},
            {"com.apple.reminders", "Reminders"},  {"com.apple.mobilecal", "Calendar"},
        };
        for (const Map &m : map)
        {
            if (strcmp(id, m.id) == 0)
            {
                strlcpy(out, m.name, n);
                return;
            }
        }
        const char *dot = strrchr(id, '.');
        strlcpy(out, dot ? dot + 1 : id, n);
    }

    bool isMapsApp(const char *id)
    {
        return strncmp(id, "com.google.Maps", 15) == 0 || strncmp(id, "com.apple.Maps", 14) == 0;
    }

    void put32(uint8_t *p, uint32_t v)
    {
        p[0] = v & 0xFF;
        p[1] = (v >> 8) & 0xFF;
        p[2] = (v >> 16) & 0xFF;
        p[3] = (v >> 24) & 0xFF;
    }

    // ---- subscription callbacks (NimBLE host task: copy only) -------------------

    void onNs(NimBLERemoteCharacteristic *, uint8_t *d, size_t n, bool)
    {
        if (n < 8)
            return;
        NsEvent e{d[0], d[1], d[2], static_cast<uint32_t>(d[4]) | (static_cast<uint32_t>(d[5]) << 8) |
                                        (static_cast<uint32_t>(d[6]) << 16) | (static_cast<uint32_t>(d[7]) << 24)};
        xQueueSend(nsQueue, &e, 0);
    }

    void onDs(NimBLERemoteCharacteristic *, uint8_t *d, size_t n, bool)
    {
        static DsChunk c; // only ever used from this callback, which is not re-entrant
        c.len = n > DS_CHUNK_MAX ? DS_CHUNK_MAX : n;
        memcpy(c.data, d, c.len);
        xQueueSend(dsQueue, &c, 0);
    }

    // AMS entity update: [entity, attribute, flags, value...]
    void onEu(NimBLERemoteCharacteristic *, uint8_t *d, size_t n, bool)
    {
        if (n < 3)
            return;
        const uint8_t entity = d[0], attr = d[1];
        const uint8_t *val = d + 3;
        const size_t len = n - 3;
        {
            char txt[80];
            bytesToAscii(txt, sizeof(txt), val, len);
            LOGD("AMS", "entity=%u attr=%u flags=0x%02X value=%s", entity, attr, d[2], txt);
        }

        stateLock();
        AppState &s = stateRaw();
        if (entity == 0 && attr == 1 && len > 0)
        {
            // PlaybackInfo is "state,rate,elapsed"; state 1 = playing
            s.musicPlaying = val[0] == '1';
        }
        else if (entity == 2 && attr == 0)
        {
            bytesToAscii(s.musicArtist, sizeof(s.musicArtist), val, len);
        }
        else if (entity == 2 && attr == 2)
        {
            bytesToAscii(s.musicTitle, sizeof(s.musicTitle), val, len);
        }
        stateUnlock();
    }

    // ---- server callbacks -------------------------------------------------------

    uint8_t encFailures = 0; // consecutive failed encryption attempts, reset on success

    class ServerCb : public NimBLEServerCallbacks
    {
        void onConnect(NimBLEServer *, NimBLEConnInfo &info) override
        {
            LOGI("BLE", "iPhone connected: %s", info.getAddress().toString().c_str());
            companionOnConnect(info.getConnHandle());
            // ANCS only works over an encrypted link; this starts pairing the
            // first time and re-encrypts with the stored bond afterwards.
            NimBLEDevice::startSecurity(info.getConnHandle());
        }

        void onDisconnect(NimBLEServer *, NimBLEConnInfo &, int reason) override
        {
            LOGW("BLE", "iPhone disconnected (reason %d)", reason);
            companionOnDisconnect();
            linkUp = false;
            setupRequested = false;
            stateLock();
            AppState &s = stateRaw();
            s.connected = false;
            s.navActive = false;
            s.callActive = false;
            s.musicPlaying = false;
            stateUnlock();
            callUid = navUid = 0;
        }

        void onAuthenticationComplete(NimBLEConnInfo &info) override
        {
            LOGI("BLE", "pairing/encryption finished: encrypted=%d bonded=%d authenticated=%d", info.isEncrypted(),
                 info.isBonded(), info.isAuthenticated());
            if (!info.isEncrypted())
            {
                // The iPhone no longer shares our bond (or pairing was refused).
                // Drop ours so the next connection can pair from scratch.
                NimBLEDevice::deleteBond(info.getIdAddress());
                if (++encFailures == 1)
                {
                    // First failure: our bond is gone, so ask for a fresh pairing on this same
                    // connection instead of dropping it (dropping makes the iPhone reconnect at once).
                    LOGW("APPLE", "encryption failed, bond removed, retrying pairing on this connection");
                    NimBLEDevice::startSecurity(info.getConnHandle());
                }
                else
                {
                    LOGW("APPLE", "encryption failed again (%u), disconnecting. On the iPhone: Settings > Bluetooth > JANIS > Forget This Device",
                         static_cast<unsigned>(encFailures));
                    NimBLEDevice::getServer()->disconnect(info.getConnHandle());
                }
                return;
            }
            encFailures = 0;
            setupHandle = info.getConnHandle();
            setupRequested = true;
        }
    };

    // ---- time -------------------------------------------------------------------

    void syncTime()
    {
        if (!ctsCt)
            return;
        NimBLEAttValue v = ctsCt->readValue();
        if (v.size() < 7)
        {
            LOGW("CTS", "no time returned");
            return;
        }
        const uint8_t *b = v.data();
        struct tm tm = {};
        tm.tm_year = (b[0] | (b[1] << 8)) - 1900;
        tm.tm_mon = b[2] - 1;
        tm.tm_mday = b[3];
        tm.tm_hour = b[4];
        tm.tm_min = b[5];
        tm.tm_sec = b[6];
        // CTS reports the phone's local time. Keep the system zone at UTC so the
        // local time we format is exactly what the phone said.
        setenv("TZ", "UTC0", 1);
        tzset();
        const time_t t = mktime(&tm);
        const timeval tv = {t, 0};
        settimeofday(&tv, nullptr);
        timeSynced = true;
        LOGI("CTS", "time set to %04d-%02d-%02d %02d:%02d", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                      tm.tm_hour, tm.tm_min);
    }

    // ---- connection setup (worker task) -----------------------------------------

    void setupConnection(uint16_t handle)
    {
        ancsCp = amsRc = amsEu = ctsCt = nullptr;
        callUid = navUid = 0;

        NimBLEClient *c = server->getClient(handle);
        if (!c)
        {
            LOGE("APPLE", "could not create a GATT client on the iPhone connection");
            return;
        }

        bool ancsOk = false;
        NimBLERemoteService *ancs = c->getService(ANCS_SVC);
        if (ancs)
        {
            auto *ns = ancs->getCharacteristic(ANCS_NS);
            auto *ds = ancs->getCharacteristic(ANCS_DS);
            ancsCp = ancs->getCharacteristic(ANCS_CP);
            if (ns && ds && ancsCp)
            {
                // Data source first, then notification source, as Apple specifies.
                ancsOk = ds->subscribe(true, onDs, true) && ns->subscribe(true, onNs, true);
                if (!ancsOk)
                {
                    delay(1000); // the very first subscribe can race the end of pairing
                    ancsOk = ds->subscribe(true, onDs, true) && ns->subscribe(true, onNs, true);
                }
            }
        }
        if (ancsOk)
            LOGI("ANCS", "ready");
        else
            LOGE("ANCS", "NOT available (iPhone: Settings > Bluetooth > JANIS > Show Notifications)");

        NimBLERemoteService *ams = c->getService(AMS_SVC);
        if (ams)
        {
            amsRc = ams->getCharacteristic(AMS_RC);
            amsEu = ams->getCharacteristic(AMS_EU);
            if (!amsEu)
            {
                LOGW("AMS", "entity update characteristic missing");
            }
            else if (!amsEu->subscribe(true, onEu, true))
            {
                LOGW("AMS", "subscribe to entity updates failed");
            }
            else
            {
                const uint8_t player[] = {0x00, 0x01};      // player: playback info
                const uint8_t track[] = {0x02, 0x00, 0x02}; // track: artist, title
                const bool a = amsEu->writeValue(player, sizeof(player), true);
                const bool b = amsEu->writeValue(track, sizeof(track), true);
                if (a && b)
                    LOGI("AMS", "ready");
                else
                    LOGW("AMS", "ready but registering for updates failed (player=%d track=%d)", a, b);
            }
        }
        else
        {
            LOGW("AMS", "service not available on this iPhone connection");
        }

        NimBLERemoteService *cts = c->getService(CTS_SVC);
        if (cts)
            ctsCt = cts->getCharacteristic(CTS_CT);
        syncTime();

        stateLock();
        stateRaw().connected = true;
        stateUnlock();
        linkUp = true;
    }

    // ---- notifications (worker task) --------------------------------------------

    // Parse an ANCS Data Source response. 1 = complete, 0 = need more bytes, -1 = not ours.
    int parseDs(const uint8_t *b, size_t n, uint32_t uid, Parsed &out)
    {
        if (n < 5)
            return 0;
        if (b[0] != 0)
            return -1;
        const uint32_t u = static_cast<uint32_t>(b[1]) | (static_cast<uint32_t>(b[2]) << 8) |
                           (static_cast<uint32_t>(b[3]) << 16) | (static_cast<uint32_t>(b[4]) << 24);
        if (u != uid)
            return -1;

        size_t pos = 5;
        int got = 0;
        while (pos < n)
        {
            if (pos + 3 > n)
                return 0;
            const uint8_t id = b[pos];
            const size_t len = b[pos + 1] | (b[pos + 2] << 8);
            if (pos + 3 + len > n)
                return 0;
            const uint8_t *d = b + pos + 3;
            if (id == 0)
            {
                bytesToAscii(out.app, sizeof(out.app), d, len);
                got |= 1;
            }
            else if (id == 1)
            {
                bytesToAscii(out.title, sizeof(out.title), d, len);
                got |= 2;
            }
            else if (id == 3)
            {
                bytesToAscii(out.msg, sizeof(out.msg), d, len);
                got |= 4;
            }
            pos += 3 + len;
        }
        return got == 7 ? 1 : 0;
    }

    bool fetchAttributes(uint32_t uid, Parsed &out)
    {
        static DsChunk chunk;
        static uint8_t buf[1024];
        size_t have = 0;
        out.app[0] = out.title[0] = out.msg[0] = '\0';

        xQueueReset(dsQueue);
        uint8_t req[12] = {0x00};            // command: get notification attributes
        put32(req + 1, uid);
        req[5] = 0x00;                       // app identifier
        req[6] = 0x01;                       // title, max length follows
        req[7] = TITLE_MAX & 0xFF;
        req[8] = TITLE_MAX >> 8;
        req[9] = 0x03;                       // message, max length follows
        req[10] = MSG_MAX & 0xFF;
        req[11] = MSG_MAX >> 8;
        if (!ancsCp->writeValue(req, sizeof(req), true))
            return false;

        const uint32_t start = millis();
        while (millis() - start < 1500)
        {
            if (xQueueReceive(dsQueue, &chunk, pdMS_TO_TICKS(50)) != pdTRUE)
                continue;
            if (have + chunk.len > sizeof(buf))
            {
                have = 0;
                continue;
            }
            memcpy(buf + have, chunk.data, chunk.len);
            have += chunk.len;
            const int r = parseDs(buf, have, uid, out);
            if (r == 1)
                return true;
            if (r < 0)
                have = 0; // a late reply for some other notification
        }
        return false;
    }

    void handleNotification(const NsEvent &ev)
    {
        LOGI("ANCS", "event=%u flags=0x%02X category=%u uid=%lu", ev.id, ev.flags, ev.cat,
                      static_cast<unsigned long>(ev.uid));

        if (ev.id == EVT_REMOVED)
        {
            stateLock();
            AppState &s = stateRaw();
            if (ev.uid == callUid)
            {
                s.callActive = false;
                callUid = 0;
            }
            if (ev.uid == navUid)
            {
                if (!s.navFromApp) // the companion app's navigation feed owns these fields while it runs
                {
                    s.navActive = false;
                    s.navNext[0] = s.navRoad[0] = '\0';
                }
                navUid = 0;
            }
            stateUnlock();
            return;
        }

        if (ev.flags & FLAG_PREEXISTING)
            return; // delivered on connect for old notifications; not new news

        const bool known = ev.uid == callUid || ev.uid == navUid;
        if (ev.id == EVT_MODIFIED)
        {
            if (!known)
                return;
            if (ev.uid == navUid && millis() - lastNavFetchMs < 800)
                return; // Maps updates about once a second; every other one is plenty
        }

        Parsed p;
        if (!fetchAttributes(ev.uid, p))
        {
            LOGW("ANCS", "no attributes returned for the notification (timeout)");
            return;
        }
        LOGI("ANCS", "app=%s title=%u chars message=%u chars", p.app, static_cast<unsigned>(strlen(p.title)),
             static_cast<unsigned>(strlen(p.msg)));
        LOGD("ANCS", "title=%s | message=%s", p.title, p.msg); // content stays off the saved log

        if (ev.cat == CAT_INCOMING_CALL)
        {
            callUid = ev.uid;
            callFlags = ev.flags;
            LOGI("ANCS", "incoming call (flags 0x%02X)", ev.flags);
            LOGD("ANCS", "caller: %s", p.title[0] ? p.title : p.msg);
            stateLock();
            AppState &s = stateRaw();
            s.callActive = true;
            strlcpy(s.caller, p.title[0] ? p.title : p.msg, sizeof(s.caller));
            stateUnlock();
        }
        else if (isMapsApp(p.app))
        {
            navUid = ev.uid;
            lastNavFetchMs = millis();
            stateLock();
            AppState &s = stateRaw();
            if (!s.navFromApp)
            {
                s.navActive = true;
                s.navIsRoute = false;
                s.navHasIcon = false;
                s.navManeuver = 0;
                strlcpy(s.navNext, p.title, sizeof(s.navNext));
                strlcpy(s.navRoad, p.msg, sizeof(s.navRoad));
            }
            stateUnlock();
        }
        else if (!(ev.flags & FLAG_SILENT) && ev.id == EVT_ADDED)
        {
            const String when = linkTime("%H:%M");
            stateLock();
            AppState &s = stateRaw();
            for (int i = MSG_HISTORY - 1; i > 0; i--)
                s.messages[i] = s.messages[i - 1];
            Message &m = s.messages[0];
            prettyApp(p.app, m.app, sizeof(m.app));
            strlcpy(m.title, p.title, sizeof(m.title));
            strlcpy(m.text, p.msg, sizeof(m.text));
            strlcpy(m.time, timeSynced ? when.c_str() : "", sizeof(m.time));
            if (s.messageCount < MSG_HISTORY)
                s.messageCount++;
            s.lastMessageMs = millis() | 1;
            stateUnlock();
        }
    }

    // ---- commands from the UI (worker task) --------------------------------------

    void handleRequests()
    {
        const int8_t m = mediaReq;
        if (m >= 0)
        {
            mediaReq = -1;
            if (amsRc)
            {
                const uint8_t cmd = static_cast<uint8_t>(m);
                const bool ok = amsRc->writeValue(&cmd, 1, true);
                LOGD("AMS", "remote command %u %s", cmd, ok ? "sent" : "FAILED");
                if (!ok)
                    LOGW("AMS", "remote command %u failed", cmd);
            }
        }

        const int8_t c = callReq;
        if (c >= 0)
        {
            callReq = -1;
            if (callUid && ancsCp)
            {
                const uint8_t need = c == 0 ? FLAG_POSITIVE : FLAG_NEGATIVE;
                if (!(callFlags & need))
                    LOGW("ANCS", "the iPhone did not offer that call action");
                uint8_t pkt[6] = {0x02}; // command: perform notification action
                put32(pkt + 1, callUid);
                pkt[5] = static_cast<uint8_t>(c); // 0 positive (answer), 1 negative (decline)
                const bool ok = ancsCp->writeValue(pkt, sizeof(pkt), true);
                LOGI("ANCS", "call %s %s", c == 0 ? "answer" : "decline", ok ? "sent" : "FAILED");
            }
        }
    }

    void worker(void *)
    {
        uint32_t lastTimeSync = millis();
        for (;;)
        {
            if (setupRequested)
            {
                setupRequested = false;
                setupConnection(setupHandle);
                lastTimeSync = millis();
            }
            if (linkUp)
            {
                NsEvent ev;
                while (linkUp && xQueueReceive(nsQueue, &ev, 0) == pdTRUE)
                {
                    handleNotification(ev);
                    handleRequests();
                }
                handleRequests();
                if (millis() - lastTimeSync > 30UL * 60UL * 1000UL)
                {
                    lastTimeSync = millis();
                    syncTime();
                }
            }
            vTaskDelay(pdMS_TO_TICKS(10));
        }
    }
}

// ---- public interface ---------------------------------------------------------

void linkBegin()
{
    nsQueue = xQueueCreate(16, sizeof(NsEvent));
    dsQueue = xQueueCreate(8, sizeof(DsChunk));

    NimBLEDevice::init(DEVICE_NAME);
    // Bonding with Just Works pairing: the iPhone shows one pairing prompt.
    NimBLEDevice::setSecurityAuth(true, false, true);
    NimBLEDevice::setSecurityIOCap(BLE_HS_IO_NO_INPUT_OUTPUT);
    NimBLEDevice::setSecurityInitKey(BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID);
    NimBLEDevice::setSecurityRespKey(BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID);
    NimBLEDevice::setMTU(185);

    server = NimBLEDevice::createServer();
    server->setCallbacks(new ServerCb());
    server->advertiseOnDisconnect(true);
    companionBegin(server); // the JANIS companion service, next to the services Apple reads
    server->start();

    NimBLEAdvertisementData adv, scan;
    adv.setFlags(BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP);
    adv.addData(SOLICIT_ANCS, sizeof(SOLICIT_ANCS));
    adv.setName(DEVICE_NAME);
    scan.addData(SOLICIT_AMS, sizeof(SOLICIT_AMS));

    NimBLEAdvertising *a = NimBLEDevice::getAdvertising();
    a->setAdvertisementData(adv);
    a->setScanResponseData(scan);
    a->start();
    LOGI("BLE", "advertising as %s, address %s, %d stored bond(s)", DEVICE_NAME,
         NimBLEDevice::getAddress().toString().c_str(), NimBLEDevice::getNumBonds());

    xTaskCreatePinnedToCore(worker, "janis_apple", 8192, nullptr, 2, nullptr, 1);
}

void linkLoop() {} // everything runs in the worker task and BLE callbacks

void linkMedia(MediaCmd cmd)
{
    if (!linkUp)
        return;
    switch (cmd)
    {
    case MediaCmd::PlayPause:
        mediaReq = 2;
        break;
    case MediaCmd::Next:
        mediaReq = 3;
        break;
    case MediaCmd::Previous:
        mediaReq = 4;
        break;
    case MediaCmd::VolumeUp:
        mediaReq = 5;
        break;
    case MediaCmd::VolumeDown:
        mediaReq = 6;
        break;
    }
}

void linkCall(CallAction action)
{
    if (linkUp)
        callReq = action == CallAction::Answer ? 0 : 1;
}

bool linkCanControlCall() { return true; }
bool linkTimeValid() { return timeSynced; }

void linkSetTime(uint32_t localUnixSeconds)
{
    setenv("TZ", "UTC0", 1);
    tzset();
    const timeval tv = {static_cast<time_t>(localUnixSeconds), 0};
    settimeofday(&tv, nullptr);
    timeSynced = true;
    LOGI("CTS", "time set by the companion app");
}

String linkTime(const char *fmt)
{
    const time_t now = time(nullptr);
    struct tm tm;
    localtime_r(&now, &tm);
    char buf[40];
    strftime(buf, sizeof(buf), fmt, &tm);
    return String(buf);
}

String linkAddress() { return String(NimBLEDevice::getAddress().toString().c_str()); }
void linkReportBattery(int, bool) {} // iOS has no accessory-to-phone battery path
const char *linkName() { return "iPhone"; }

#endif // LINK_APPLE
