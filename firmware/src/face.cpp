#include "face.h"
#include "display.h"
#include "logger.h"
#include "maneuver.h"
#include "phone_link.h"
#include "power.h"
#include "settings.h"
#include <LittleFS.h>
#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <math.h>

namespace
{
    enum WidgetType : uint8_t
    {
        W_TIME = 1,
        W_DATE = 2,
        W_TEXT = 3,
        W_BATTERY = 4,
        W_PHONE_BATTERY = 5,
        W_LINK = 6,
        W_MEDIA = 7,
        W_NAV = 8,
        W_RECT = 9,
        W_LINE = 10,
        W_IMAGE = 11,
        W_ANALOG = 12,
        W_SPEED = 13,
        W_STATUS = 14,
        W_LAST = 14,
    };

    constexpr int MAX_STRINGS = 16;
    constexpr int STR_BUF = 512;
    constexpr int MAX_IMAGES = 5;
    constexpr size_t HEADER = 16;
    constexpr size_t RECORD = 24;
    constexpr uint32_t PREVIEW_MS = 60000;

    struct Widget
    {
        uint8_t type, flags;
        int16_t x, y;
        uint16_t w, h, color, color2;
        uint8_t font, align, p0, p1;
        uint16_t p2, p3;
    };

    struct Image
    {
        uint8_t id = 0xFF;
        uint16_t w = 0, h = 0;
        uint16_t *px = nullptr;
    };

    struct Face
    {
        uint16_t bg = 0;
        uint8_t bgImage = 0xFF; // image id or 0xFF
        uint8_t count = 0;
        Widget wd[FACE_MAX_WIDGETS];
        uint16_t strOff[MAX_STRINGS];
        uint8_t strCount = 0;
        char strBuf[STR_BUF];
        Image img[MAX_IMAGES];

        ~Face()
        {
            for (auto &i : img)
                if (i.px)
                    heap_caps_free(i.px);
        }
        const char *str(int idx) const { return idx >= 0 && idx < strCount ? strBuf + strOff[idx] : ""; }
        const Image *find(uint8_t id) const
        {
            for (const auto &i : img)
                if (i.px && i.id == id)
                    return &i;
            return nullptr;
        }
    };

    SemaphoreHandle_t mutex = nullptr;
    Face *active = nullptr;
    uint8_t previewId = FACE_BUILTIN;
    uint32_t previewUntil = 0;
    bool previewing = false;
    uint8_t loadedId = 0xFE; // face id behind `active`; 0xFE = nothing loaded yet

    uint16_t rd16(const uint8_t *p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }

    bool setWhy(char *why, size_t n, const char *msg)
    {
        if (why && n)
            strlcpy(why, msg, n);
        return false;
    }

    // Parse and check a face file. Fills `out` when it is not null.
    bool parse(const uint8_t *d, size_t len, Face *out, char *why, size_t whyN)
    {
        if (len < HEADER + 1 || len > FACE_MAX_BYTES)
            return setWhy(why, whyN, "bad size");
        if (memcmp(d, "JFC1", 4) != 0)
            return setWhy(why, whyN, "bad magic");
        const uint8_t count = d[4];
        if (count > FACE_MAX_WIDGETS)
            return setWhy(why, whyN, "too many widgets");
        const size_t strStart = HEADER + RECORD * count;
        if (len < strStart + 1)
            return setWhy(why, whyN, "truncated");

        // string table
        size_t pos = strStart;
        const uint8_t sc = d[pos++];
        if (sc > MAX_STRINGS)
            return setWhy(why, whyN, "too many strings");
        uint16_t off = 0;
        uint16_t offs[MAX_STRINGS];
        static char tmpBuf[STR_BUF]; // only used while the caller holds the single transfer slot or boot
        char *buf = out ? out->strBuf : tmpBuf;
        for (int i = 0; i < sc; i++)
        {
            if (pos >= len)
                return setWhy(why, whyN, "truncated strings");
            const uint8_t l = d[pos++];
            if (pos + l > len || off + l + 1 > STR_BUF)
                return setWhy(why, whyN, "string too long");
            offs[i] = off;
            for (int k = 0; k < l; k++)
                buf[off + k] = (d[pos + k] >= 0x20 && d[pos + k] < 0x7F) ? static_cast<char>(d[pos + k]) : '?';
            buf[off + l] = '\0';
            off += l + 1;
            pos += l;
        }

        // widgets
        for (int i = 0; i < count; i++)
        {
            const uint8_t *r = d + HEADER + RECORD * i;
            if (r[0] < 1 || r[0] > W_LAST)
                return setWhy(why, whyN, "unknown widget type");
            if (r[14] > 6)
                return setWhy(why, whyN, "bad font");
            if (r[0] == W_TEXT && rd16(r + 18) >= sc)
                return setWhy(why, whyN, "bad string index");
            if (out)
            {
                Widget &w = out->wd[i];
                w.type = r[0];
                w.flags = r[1];
                w.x = static_cast<int16_t>(rd16(r + 2));
                w.y = static_cast<int16_t>(rd16(r + 4));
                w.w = rd16(r + 6);
                w.h = rd16(r + 8);
                w.color = rd16(r + 10);
                w.color2 = rd16(r + 12);
                w.font = r[14];
                w.align = r[15];
                w.p0 = r[16];
                w.p1 = r[17];
                w.p2 = rd16(r + 18);
                w.p3 = rd16(r + 20);
            }
        }
        if (out)
        {
            out->count = count;
            out->bg = rd16(d + 6);
            out->bgImage = (d[5] & 1) ? d[8] : 0xFF;
            out->strCount = sc;
            memcpy(out->strOff, offs, sizeof(uint16_t) * sc);
        }
        return true;
    }

    // Load /img/<id>.bin into PSRAM (u16 width, u16 height, RGB565 little-endian pixels).
    bool loadImage(Face &f, uint8_t id)
    {
        if (f.find(id))
            return true;
        Image *slot = nullptr;
        for (auto &i : f.img)
            if (!i.px)
            {
                slot = &i;
                break;
            }
        if (!slot)
            return false;
        char path[24];
        snprintf(path, sizeof(path), "/img/%u.bin", id);
        File file = LittleFS.open(path, "r");
        if (!file)
            return false;
        uint8_t hdr[4];
        if (file.read(hdr, 4) != 4)
            return false;
        const uint16_t w = rd16(hdr), h = rd16(hdr + 2);
        if (w == 0 || h == 0 || w > UI_W || h > UI_H || file.size() != 4u + w * h * 2u)
            return false;
        uint16_t *px = static_cast<uint16_t *>(heap_caps_malloc(w * h * 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (!px)
            px = static_cast<uint16_t *>(heap_caps_malloc(w * h * 2, MALLOC_CAP_8BIT));
        if (!px)
            return false;
        if (file.read(reinterpret_cast<uint8_t *>(px), w * h * 2) != static_cast<int>(w * h * 2))
        {
            heap_caps_free(px);
            return false;
        }
        slot->id = id;
        slot->w = w;
        slot->h = h;
        slot->px = px;
        return true;
    }

    Face *loadFace(uint8_t id)
    {
        if (id > 15)
            return nullptr;
        char path[24];
        snprintf(path, sizeof(path), "/face/%u.jfc", id);
        File file = LittleFS.open(path, "r");
        if (!file)
        {
            LOGW("FACE", "face %u not found", id);
            return nullptr;
        }
        const size_t n = file.size();
        if (n == 0 || n > FACE_MAX_BYTES)
        {
            LOGW("FACE", "face %u has a bad size (%u)", id, static_cast<unsigned>(n));
            return nullptr;
        }
        uint8_t buf[FACE_MAX_BYTES];
        if (file.read(buf, n) != static_cast<int>(n))
        {
            LOGW("FACE", "face %u read failed", id);
            return nullptr;
        }
        Face *f = new (std::nothrow) Face();
        if (!f)
            return nullptr;
        char why[40] = "";
        if (!parse(buf, n, f, why, sizeof(why)))
        {
            LOGW("FACE", "face %u rejected: %s", id, why);
            delete f;
            return nullptr;
        }
        if (f->bgImage != 0xFF && !loadImage(*f, f->bgImage))
            LOGW("FACE", "background image %u missing", f->bgImage);
        for (int i = 0; i < f->count; i++)
            if (f->wd[i].type == W_IMAGE && !loadImage(*f, static_cast<uint8_t>(f->wd[i].p0)))
                LOGW("FACE", "image %u missing", f->wd[i].p0);
        LOGI("FACE", "face %u loaded: %u widgets", id, f->count);
        return f;
    }

    void install(Face *f)
    {
        xSemaphoreTake(mutex, portMAX_DELAY);
        Face *old = active;
        active = f;
        xSemaphoreGive(mutex);
        delete old;
    }

    // ---- drawing ---------------------------------------------------------------

    const lgfx::IFont *fontFor(uint8_t f)
    {
        switch (f)
        {
        case 0:
            return &fonts::Font0;
        case 1:
            return &fonts::Font2;
        case 2:
            return &fonts::Font4;
        case 3:
            return &fonts::FreeSans9pt7b;
        case 4:
            return &fonts::FreeSansBold12pt7b;
        case 5:
            return &fonts::FreeSansBold18pt7b;
        default:
            return &fonts::FreeSansBold24pt7b;
        }
    }

    // Draw text inside the widget's box: aligned horizontally by `align`, centred vertically,
    // clipped to the box, and scrolled sideways if it is too wide.
    void drawText(const Widget &w, const char *text, uint16_t color)
    {
        if (!text || !text[0])
            return;
        canvas.setFont(fontFor(w.font));
        canvas.setTextColor(color);
        const int tw = canvas.textWidth(text);
        const int boxW = w.w ? w.w : UI_W - w.x;
        const int boxH = w.h ? w.h : canvas.fontHeight();
        canvas.setClipRect(w.x, w.y, boxW, boxH);
        const int cy = w.y + boxH / 2;
        if (tw <= boxW)
        {
            int x = w.x;
            textdatum_t datum = textdatum_t::middle_left;
            if (w.align == 1)
            {
                x = w.x + boxW / 2;
                datum = textdatum_t::middle_center;
            }
            else if (w.align == 2)
            {
                x = w.x + boxW;
                datum = textdatum_t::middle_right;
            }
            canvas.setTextDatum(datum);
            canvas.drawString(text, x, cy);
        }
        else
        {
            const int gap = 24, period = tw + gap;
            const int shift = (millis() / 45) % period;
            canvas.setTextDatum(textdatum_t::middle_left);
            canvas.drawString(text, w.x - shift, cy);
            canvas.drawString(text, w.x - shift + period, cy);
        }
        canvas.clearClipRect();
    }

    void drawBatteryIcon(int x, int y, int pct, uint16_t color, uint16_t frame)
    {
        canvas.drawRect(x, y, 16, 9, frame);
        canvas.fillRect(x + 16, y + 3, 2, 3, frame);
        const int fill = constrain(pct, 0, 100) * 12 / 100;
        if (fill > 0)
            canvas.fillRect(x + 2, y + 2, fill, 5, color);
    }

    void drawLevel(const Widget &w, int pct, bool charging)
    {
        const uint16_t fill = charging ? 0x5E6F : w.color; // charging: mint
        if (pct < 0)
        {
            drawText(w, "--", w.color2);
            return;
        }
        if (w.p0 == 1)
        {
            char t[8];
            snprintf(t, sizeof(t), "%d%%", pct);
            drawText(w, t, w.color);
        }
        else if (w.p0 == 2)
        {
            canvas.drawRect(w.x, w.y, w.w, w.h, w.color2);
            const int iw = (w.w - 4) * pct / 100;
            if (iw > 0)
                canvas.fillRect(w.x + 2, w.y + 2, iw, max<int>(1, w.h - 4), fill);
        }
        else
        {
            drawBatteryIcon(w.x, w.y, pct, fill, w.color2 ? w.color2 : w.color);
        }
    }

    void drawAnalog(const Widget &w)
    {
        const int cx = w.x + w.w / 2, cy = w.y + w.w / 2;
        const int r = w.w / 2 - 1;
        canvas.drawCircle(cx, cy, r, w.color2);
        for (int i = 0; i < 12; i++)
        {
            const float a = i * 0.5236f;
            const int l = (i % 3 == 0) ? 5 : 2;
            canvas.drawLine(cx + sinf(a) * (r - l), cy - cosf(a) * (r - l), cx + sinf(a) * r, cy - cosf(a) * r,
                            w.color2);
        }
        if (!linkTimeValid())
            return;
        const int hh = linkTime("%H").toInt() % 12, mm = linkTime("%M").toInt(), ss = linkTime("%S").toInt();
        const float am = mm * 0.10472f + ss * 0.0017453f;
        const float ah = (hh + mm / 60.0f) * 0.5236f;
        canvas.drawWideLine(cx, cy, cx + sinf(ah) * r * 0.5f, cy - cosf(ah) * r * 0.5f, 2.2f, w.color);
        canvas.drawWideLine(cx, cy, cx + sinf(am) * r * 0.8f, cy - cosf(am) * r * 0.8f, 1.5f, w.color);
        if (w.p0 == 1)
        {
            const float as = ss * 0.10472f;
            canvas.drawLine(cx, cy, cx + sinf(as) * r * 0.9f, cy - cosf(as) * r * 0.9f, w.color2);
        }
        canvas.fillCircle(cx, cy, 2, w.color);
    }

    void drawWidget(const Face &f, const Widget &w, const AppState &s)
    {
        if (!(w.flags & 1))
            return;
        char t[48];
        switch (w.type)
        {
        case W_TIME:
        {
            if (!linkTimeValid())
            {
                drawText(w, w.p0 == 1 ? "--:--:--" : "--:--", w.color);
                break;
            }
            const bool h12 = w.p0 == 2 || (!settings().clock24 && w.p0 == 0);
            String v = w.p0 == 1 ? linkTime(h12 ? "%I:%M:%S" : "%H:%M:%S") : linkTime(h12 ? "%I:%M %p" : "%H:%M");
            if (h12 && v.length() && v[0] == '0')
                v.remove(0, 1);
            drawText(w, v.c_str(), w.color);
            break;
        }
        case W_DATE:
            if (linkTimeValid())
                drawText(w, linkTime(w.p0 == 1 ? "%d/%m" : (w.p0 == 2 ? "%a" : "%a %d %b")).c_str(), w.color);
            break;
        case W_TEXT:
            drawText(w, f.str(w.p2), w.color);
            break;
        case W_BATTERY:
            drawLevel(w, batteryPercent(), batteryCharging());
            break;
        case W_PHONE_BATTERY:
            drawLevel(w, s.connected ? s.phoneBattery : -1, s.phoneCharging);
            break;
        case W_LINK:
        {
            const int r = max<int>(2, min<int>(w.w, w.h) / 2);
            const int cx = w.x + r, cy = w.y + r;
            if (s.connected)
                canvas.fillCircle(cx, cy, r, w.color);
            else
                canvas.drawCircle(cx, cy, r, w.color2);
            break;
        }
        case W_MEDIA:
            drawText(w, w.p0 == 1 ? s.musicArtist : s.musicTitle, w.color);
            break;
        case W_NAV:
        {
            if (!s.navActive)
                break;
            const int size = max<int>(16, min<int>(w.h, 48));
            if (s.navManeuver)
                drawManeuver(canvas, w.x, w.y, size, s.navManeuver, s.navExit, w.color, w.color2);
            Widget tw = w;
            tw.x = w.x + size + 4;
            tw.w = w.w > size + 4 ? w.w - size - 4 : 0;
            tw.align = 0;
            drawText(tw, s.navNext, w.color);
            break;
        }
        case W_RECT:
            if (w.p0 == 1)
                canvas.fillRect(w.x, w.y, w.w, w.h, w.color);
            else
                canvas.drawRect(w.x, w.y, w.w, w.h, w.color);
            break;
        case W_LINE:
            canvas.drawLine(w.x, w.y, w.x + w.w, w.y + w.h, w.color);
            break;
        case W_IMAGE:
        {
            const Image *im = f.find(static_cast<uint8_t>(w.p0));
            if (im)
                canvas.pushImage(w.x, w.y, im->w, im->h, im->px);
            break;
        }
        case W_ANALOG:
            drawAnalog(w);
            break;
        case W_SPEED:
            if (s.speedDkmh >= 0)
            {
                const float kmh = s.speedDkmh / 10.0f;
                const int v = static_cast<int>(lroundf(settings().units ? kmh * 0.621371f : kmh));
                if (w.p0 == 1)
                    snprintf(t, sizeof(t), "%d %s", v, settings().units ? "mph" : "km/h");
                else
                    snprintf(t, sizeof(t), "%d", v);
                drawText(w, t, w.color);
            }
            break;
        case W_STATUS:
            drawText(w, s.connected ? (s.navActive ? "Route active" : "Phone connected") : "Waiting for phone",
                     s.connected ? w.color : w.color2);
            break;
        default:
            break;
        }
    }
}

void faceBegin()
{
    mutex = xSemaphoreCreateMutex();
    faceReload();
}

bool faceActive()
{
    return active != nullptr;
}

void faceReload()
{
    const uint8_t id = settings().face;
    loadedId = id;
    if (id == FACE_BUILTIN)
    {
        install(nullptr);
        return;
    }
    install(loadFace(id)); // falls back to the built-in screen if it fails (nullptr)
}

void faceSync()
{
    // The Bluetooth task only changes the setting; the main loop does the file work.
    if (!previewing && settings().face != loadedId)
        faceReload();
}

void facePreview(uint8_t id)
{
    if (id == FACE_BUILTIN)
    {
        previewing = false;
        faceReload();
        return;
    }
    Face *f = loadFace(id);
    if (!f)
        return;
    previewing = true;
    previewId = id;
    previewUntil = millis() + PREVIEW_MS;
    install(f);
}

void faceDraw(const AppState &s)
{
    if (previewing && millis() > previewUntil)
    {
        previewing = false;
        faceReload();
    }
    xSemaphoreTake(mutex, portMAX_DELAY);
    const Face *f = active;
    if (f)
    {
        canvas.fillScreen(f->bg);
        if (f->bgImage != 0xFF)
        {
            const Image *im = f->find(f->bgImage);
            if (im)
                canvas.pushImage(0, 0, im->w, im->h, im->px);
        }
        for (int i = 0; i < f->count; i++)
            drawWidget(*f, f->wd[i], s);
        canvas.setClipRect(0, 0, UI_W, UI_H);
        canvas.clearClipRect();
    }
    xSemaphoreGive(mutex);
}

bool faceValidate(const uint8_t *data, size_t len, char *why, size_t whySize)
{
    return parse(data, len, nullptr, why, whySize);
}

bool faceImageValid(const uint8_t *data, size_t len, char *why, size_t whySize)
{
    if (len < 4)
        return setWhy(why, whySize, "too short");
    const uint16_t w = rd16(data), h = rd16(data + 2);
    if (w == 0 || h == 0 || w > UI_W || h > UI_H)
        return setWhy(why, whySize, "bad dimensions");
    if (len != 4u + w * h * 2u)
        return setWhy(why, whySize, "size does not match dimensions");
    return true;
}
