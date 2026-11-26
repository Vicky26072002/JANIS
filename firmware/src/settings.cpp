#include "settings.h"
#include "config.h"
#include "logger.h"
#include <Preferences.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

namespace
{
    constexpr uint8_t BLOB_VERSION = 1;
    constexpr uint32_t SAVE_DELAY_MS = 3000;

    // What is stored in flash. A version byte lets later firmware migrate it.
    struct Stored
    {
        uint8_t version;
        Settings s;
    };

    Settings cur;
    SemaphoreHandle_t mutex = nullptr;
    volatile uint32_t revision = 1;
    bool dirty = false;
    uint32_t dirtyAt = 0;

    void defaults(Settings &s)
    {
        memset(&s, 0, sizeof(s));
        s.brightness = DEFAULT_BRIGHTNESS;
        s.dimAfterS = DIM_AFTER_MS / 1000;
        s.offAfterS = SCREEN_OFF_AFTER_MS / 1000;
        s.turnAlertM = TURN_ALERT_M;
        s.led = 1;
        s.units = 0;
        s.clock24 = 1;
        s.face = FACE_BUILTIN;
        s.longPressMs = LONG_PRESS_MS;
        s.keepOnNav = 1;
        s.showSpeed = 1;
        s.accent = 0;
        s.accentUrgent = 0;
        s.label[0] = '\0';
    }

    void markDirty()
    {
        dirty = true;
        dirtyAt = millis();
        revision = revision + 1;
    }

    void save()
    {
        Stored st;
        memset(&st, 0, sizeof(st));
        st.version = BLOB_VERSION;
        st.s = cur;
        Preferences p;
        if (!p.begin("cfg", false))
        {
            LOGE("CFG", "cannot open settings storage");
            return;
        }
        p.putBytes("s", &st, sizeof(st));
        p.end();
        dirty = false;
        LOGI("CFG", "settings saved");
    }

    template <typename T> T clampv(long v, long lo, long hi) { return static_cast<T>(v < lo ? lo : (v > hi ? hi : v)); }

    // Apply one record. Returns true if the stored value changed.
    template <typename T> bool setField(T &field, T value)
    {
        if (field == value)
            return false;
        field = value;
        return true;
    }

    bool applyOne(uint8_t key, const uint8_t *v, uint8_t len)
    {
        auto u8 = [&]() -> long { return len >= 1 ? v[0] : -1; };
        auto u16 = [&]() -> long { return len >= 2 ? static_cast<long>(v[0] | (v[1] << 8)) : -1; };

        switch (key)
        {
        case 0x01:
            return u8() >= 0 && setField<uint8_t>(cur.brightness, clampv<uint8_t>(u8(), 15, 255));
        case 0x02:
            return u16() >= 0 && setField<uint16_t>(cur.dimAfterS, clampv<uint16_t>(u16(), 0, 3600));
        case 0x03:
            return u16() >= 0 && setField<uint16_t>(cur.offAfterS, clampv<uint16_t>(u16(), 0, 3600));
        case 0x04:
            return u16() >= 0 && setField<uint16_t>(cur.turnAlertM, clampv<uint16_t>(u16(), 20, 2000));
        case 0x05:
            return u8() >= 0 && setField<uint8_t>(cur.led, u8() ? 1 : 0);
        case 0x06:
            return u8() >= 0 && setField<uint8_t>(cur.units, u8() ? 1 : 0);
        case 0x07:
            return u8() >= 0 && setField<uint8_t>(cur.clock24, u8() ? 1 : 0);
        case 0x08:
            return u8() >= 0 && setField<uint8_t>(cur.face, static_cast<uint8_t>(u8() > 15 ? FACE_BUILTIN : u8()));
        case 0x09:
            return u16() >= 0 && setField<uint16_t>(cur.longPressMs, clampv<uint16_t>(u16(), 400, 2000));
        case 0x0A:
            return u8() >= 0 && setField<uint8_t>(cur.keepOnNav, u8() ? 1 : 0);
        case 0x0B:
            return u8() >= 0 && setField<uint8_t>(cur.showSpeed, u8() ? 1 : 0);
        case 0x10:
            return u16() >= 0 && setField<uint16_t>(cur.accent, static_cast<uint16_t>(u16()));
        case 0x11:
            return u16() >= 0 && setField<uint16_t>(cur.accentUrgent, static_cast<uint16_t>(u16()));
        case 0x12:
        {
            char tmp[sizeof(cur.label)];
            const size_t n = min<size_t>(len, sizeof(tmp) - 1);
            for (size_t i = 0; i < n; i++)
                tmp[i] = (v[i] >= 0x20 && v[i] < 0x7F) ? static_cast<char>(v[i]) : '?';
            tmp[n] = '\0';
            if (strcmp(tmp, cur.label) == 0)
                return false;
            strlcpy(cur.label, tmp, sizeof(cur.label));
            return true;
        }
        default:
            return false; // unknown keys are ignored (forward compatibility)
        }
    }

    size_t put(uint8_t *out, size_t cap, size_t pos, uint8_t key, const void *v, uint8_t len)
    {
        if (pos + 2 + len > cap)
            return pos;
        out[pos++] = key;
        out[pos++] = len;
        memcpy(out + pos, v, len);
        return pos + len;
    }
}

void settingsBegin()
{
    mutex = xSemaphoreCreateMutex();
    defaults(cur);

    Preferences p;
    p.begin("cfg", false); // read-write so the namespace exists
    Stored st;
    const size_t got = p.getBytes("s", &st, sizeof(st));
    p.end();

    if (got == sizeof(st) && st.version == BLOB_VERSION)
    {
        cur = st.s;
        cur.label[sizeof(cur.label) - 1] = '\0';
        // distrust anything out of range (a corrupt or older blob)
        cur.brightness = clampv<uint8_t>(cur.brightness, 15, 255);
        cur.longPressMs = clampv<uint16_t>(cur.longPressMs, 400, 2000);
        cur.turnAlertM = clampv<uint16_t>(cur.turnAlertM, 20, 2000);
        if (cur.face > 15)
            cur.face = FACE_BUILTIN;
        LOGI("CFG", "settings loaded (brightness %u, face %u)", cur.brightness, cur.face);
    }
    else
    {
        // First boot of this firmware: carry over the brightness the older firmware saved.
        Preferences ui;
        ui.begin("ui", false);
        cur.brightness = clampv<uint8_t>(ui.getInt("bright", DEFAULT_BRIGHTNESS), 15, 255);
        ui.end();
        LOGI("CFG", "no stored settings (%u bytes found), using defaults", static_cast<unsigned>(got));
    }
}

const Settings &settings() { return cur; }

size_t settingsEncode(uint8_t *out, size_t cap)
{
    xSemaphoreTake(mutex, portMAX_DELAY);
    size_t n = 0;
    auto w16 = [&](uint8_t key, uint16_t v) {
        const uint8_t b[2] = {static_cast<uint8_t>(v & 0xFF), static_cast<uint8_t>(v >> 8)};
        n = put(out, cap, n, key, b, 2);
    };
    n = put(out, cap, n, 0x01, &cur.brightness, 1);
    w16(0x02, cur.dimAfterS);
    w16(0x03, cur.offAfterS);
    w16(0x04, cur.turnAlertM);
    n = put(out, cap, n, 0x05, &cur.led, 1);
    n = put(out, cap, n, 0x06, &cur.units, 1);
    n = put(out, cap, n, 0x07, &cur.clock24, 1);
    n = put(out, cap, n, 0x08, &cur.face, 1);
    w16(0x09, cur.longPressMs);
    n = put(out, cap, n, 0x0A, &cur.keepOnNav, 1);
    n = put(out, cap, n, 0x0B, &cur.showSpeed, 1);
    w16(0x10, cur.accent);
    w16(0x11, cur.accentUrgent);
    n = put(out, cap, n, 0x12, cur.label, static_cast<uint8_t>(strlen(cur.label)));
    xSemaphoreGive(mutex);
    return n;
}

bool settingsApply(const uint8_t *data, size_t len)
{
    bool changed = false;
    xSemaphoreTake(mutex, portMAX_DELAY);
    size_t i = 0;
    while (i + 2 <= len)
    {
        const uint8_t key = data[i];
        const uint8_t l = data[i + 1];
        if (i + 2 + l > len)
            break; // truncated record: ignore the rest
        if (applyOne(key, data + i + 2, l))
        {
            changed = true;
            LOGI("CFG", "key 0x%02X changed", key);
        }
        i += 2 + l;
    }
    if (changed)
        markDirty();
    xSemaphoreGive(mutex);
    return changed;
}

void settingsSetBrightness(uint8_t value)
{
    xSemaphoreTake(mutex, portMAX_DELAY);
    if (setField<uint8_t>(cur.brightness, clampv<uint8_t>(value, 15, 255)))
        markDirty();
    xSemaphoreGive(mutex);
}

void settingsSetFace(uint8_t id)
{
    xSemaphoreTake(mutex, portMAX_DELAY);
    if (setField<uint8_t>(cur.face, id > 15 ? FACE_BUILTIN : id))
        markDirty();
    xSemaphoreGive(mutex);
}

void settingsPoll()
{
    if (dirty && millis() - dirtyAt > SAVE_DELAY_MS)
    {
        xSemaphoreTake(mutex, portMAX_DELAY);
        save();
        xSemaphoreGive(mutex);
    }
}

void settingsFlush()
{
    if (!dirty)
        return;
    xSemaphoreTake(mutex, portMAX_DELAY);
    save();
    xSemaphoreGive(mutex);
}

void settingsReset()
{
    xSemaphoreTake(mutex, portMAX_DELAY);
    defaults(cur);
    Preferences p;
    p.begin("cfg", false);
    p.clear();
    p.end();
    dirty = false;
    revision = revision + 1;
    xSemaphoreGive(mutex);
    LOGW("CFG", "settings reset to defaults");
}

uint32_t settingsRevision() { return revision; }
