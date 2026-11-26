#include "ui.h"
#include "config.h"
#include "display.h"
#include "power.h"
#include "snake.h"
#include "phone_link.h"
#include "settings.h"
#include "face.h"
#include "maneuver.h"
#include <math.h>

namespace
{
    enum Screen : uint8_t
    {
        SCR_HOME,
        SCR_NAV,
        SCR_MEDIA,
        SCR_MENU,
        SCR_MESSAGES,
        SCR_MESSAGE_VIEW,
        SCR_BRIGHTNESS,
        SCR_ABOUT,
        SCR_GAME,
    };

    const char *const MENU_ITEMS[] = {"Messages", "Snake", "Brightness", "About", "Sleep"};
    constexpr int MENU_COUNT = sizeof(MENU_ITEMS) / sizeof(MENU_ITEMS[0]);
    constexpr int BAR_H = 16;  // status bar height
    constexpr int ROW_H = 20;  // list row height
    constexpr int ROWS_VISIBLE = (UI_H - BAR_H) / ROW_H;

    Screen screen = SCR_HOME;
    Screen menuReturn = SCR_HOME;
    int menuIndex = 0;
    int msgIndex = 0;
    int msgScroll = 0;

    int brightness = DEFAULT_BRIGHTNESS;
    int appliedBacklight = -1;
    bool screenOff = false;

    bool prevNavActive = false;
    bool prevCallActive = false;
    bool callHidden = false;
    uint32_t seenMessageMs = 0;
    uint32_t bannerUntil = 0;
    uint32_t alertMs = 0; // last time something other than a button woke the screen

    uint16_t GREY, DARK, DARK2, BLUE, AMBER, MINT;

    // ---- small helpers ------------------------------------------------------

    void saveBrightness() { settingsFlush(); }

    uint32_t identifyUntil = 0; // set by the companion app's "identify" command
    uint32_t forceWakeMs = 0;

    // Accent colours can be changed from the app; 0 means "use the built-in colour".
    uint16_t accentColor(bool urgent)
    {
        const uint16_t c = urgent ? settings().accentUrgent : settings().accent;
        return c ? c : (urgent ? AMBER : MINT);
    }

    // Clock text honouring the 12/24 hour setting. `seconds` adds :SS.
    String clockText(bool seconds = false)
    {
        if (!linkTimeValid())
            return seconds ? "--:--:--" : "--:--";
        if (settings().clock24)
            return linkTime(seconds ? "%H:%M:%S" : "%H:%M");
        String t = linkTime(seconds ? "%I:%M:%S" : "%I:%M");
        if (t.length() && t[0] == '0')
            t.remove(0, 1);
        return t;
    }

    bool bannerActive() { return bannerUntil != 0 && millis() < bannerUntil; }

    // Parse "100 m", "1.2 km", "500 ft" into number text + unit text.
    // Returns the distance in metres, or -1 if the text is not a distance.
    float parseDistance(const char *text, String &number, String &unit)
    {
        number = "";
        unit = "";
        const char *p = text;
        while (*p == ' ')
            p++;
        const char *start = p;
        while ((*p >= '0' && *p <= '9') || *p == '.' || *p == ',')
            p++;
        if (p == start)
            return -1;
        number = String(start).substring(0, p - start);
        while (*p == ' ')
            p++;
        unit = String(p);
        unit.trim();

        String numeric = number;
        numeric.replace(',', '.');
        const float v = numeric.toFloat();
        String u = unit;
        u.toLowerCase();
        if (u == "m")
            return v;
        if (u == "km")
            return v * 1000.0f;
        if (u == "ft")
            return v * 0.3048f;
        if (u == "yd")
            return v * 0.9144f;
        if (u == "mi")
            return v * 1609.0f;
        return -1;
    }

    // Draw one line of text inside [x, x+w). Scrolls sideways if it does not fit.
    void drawLine(const char *text, int x, int y, int w, uint16_t color)
    {
        canvas.setTextDatum(textdatum_t::top_left);
        canvas.setTextColor(color);
        const int tw = canvas.textWidth(text);
        canvas.setClipRect(x, y, w, canvas.fontHeight());
        if (tw <= w)
        {
            canvas.drawString(text, x, y);
        }
        else
        {
            const int gap = 28;
            const int period = tw + gap;
            const int shift = (millis() / 45) % period;
            canvas.drawString(text, x - shift, y);
            canvas.drawString(text, x - shift + period, y);
        }
        canvas.clearClipRect();
    }

    void drawCentered(const char *text, int y, uint16_t color)
    {
        canvas.setTextDatum(textdatum_t::top_center);
        canvas.setTextColor(color);
        canvas.drawString(text, UI_W / 2, y);
    }

    void drawBattery(int x, int y, int pct, bool charging)
    {
        const uint16_t c = charging ? MINT : (pct <= 15 ? TFT_RED : (pct <= 30 ? AMBER : TFT_WHITE));
        canvas.drawRect(x, y, 16, 9, TFT_WHITE);
        canvas.fillRect(x + 16, y + 3, 2, 3, TFT_WHITE);
        const int fill = constrain(pct, 0, 100) * 12 / 100;
        if (fill > 0)
            canvas.fillRect(x + 2, y + 2, fill, 5, c);
    }

    void statusBar(const AppState &s, bool showClock)
    {
        canvas.setFont(&fonts::Font2);

        // link indicator: filled blue = phone connected, hollow red = not
        if (s.connected)
            canvas.fillCircle(6, 7, 3, BLUE);
        else
            canvas.drawCircle(6, 7, 3, TFT_RED);

        if (showClock)
        {
            canvas.setTextDatum(textdatum_t::top_left);
            canvas.setTextColor(GREY);
            canvas.drawString(clockText(), 14, 0);
        }

        int right = UI_W - 2;
        const int pct = batteryPercent();
        if (pct >= 0)
        {
            right -= 18;
            drawBattery(right, 3, pct, batteryCharging());
            right -= 5;
        }
        if (s.connected && s.phoneBattery >= 0)
        {
            // phone battery: small phone outline followed by the percentage
            canvas.setTextDatum(textdatum_t::top_right);
            canvas.setTextColor(s.phoneCharging ? MINT : GREY);
            const String txt = String(s.phoneBattery);
            canvas.drawString(txt, right, 0);
            right -= canvas.textWidth(txt) + 8;
            canvas.drawRect(right, 2, 6, 11, GREY);
        }
    }

    // ---- screens ------------------------------------------------------------

    constexpr int M = 6; // outer margin for every screen

    // Smallest text style: 8 px caps/captions.
    void caption(const char *text, int x, int y, uint16_t color, textdatum_t datum = textdatum_t::top_left)
    {
        canvas.setFont(&fonts::Font0);
        canvas.setTextDatum(datum);
        canvas.setTextColor(color);
        canvas.drawString(text, x, y);
    }

    // Now-playing card for Home. Small type on purpose: it is a glance, not a screen.
    void drawNowPlaying(const AppState &s)
    {
        constexpr int X = 4, Y = 94, W = UI_W - 8, H = 30;
        canvas.fillRoundRect(X, Y, W, H, 6, DARK);

        const uint16_t accent = accentColor(false);
        if (s.musicPlaying)
        {
            const uint32_t t = millis();
            for (int i = 0; i < 3; i++)
            {
                const float ph = t / (170.0f + 45.0f * i) + i * 2.1f;
                const int h = 4 + (int)(10.0f * (0.5f + 0.5f * sinf(ph)));
                canvas.fillRoundRect(X + 8 + i * 5, Y + H - 8 - h, 3, h, 1, accent);
            }
        }
        else
        {
            canvas.fillRoundRect(X + 9, Y + 9, 3, 12, 1, GREY);
            canvas.fillRoundRect(X + 15, Y + 9, 3, 12, 1, GREY);
        }

        const int tx = X + 28, tw = W - 28 - 6;
        canvas.setFont(&fonts::Font0);
        drawLine(s.musicTitle, tx, Y + 6, tw, s.musicPlaying ? TFT_WHITE : GREY);
        if (s.musicArtist[0] != '\0')
            drawLine(s.musicArtist, tx, Y + 17, tw, GREY);
    }

    void drawHome(const AppState &s)
    {
        statusBar(s, false);

        const bool hasTrack = s.connected && s.musicTitle[0] != '\0';
        const bool timeSet = linkTimeValid();
        const String t = clockText();
        canvas.setFont(&fonts::FreeSansBold24pt7b);
        if (canvas.textWidth(t) > UI_W - 4)
            canvas.setFont(&fonts::FreeSansBold18pt7b);
        canvas.setTextDatum(textdatum_t::middle_center);
        canvas.setTextColor(TFT_WHITE);
        canvas.drawString(t, UI_W / 2, hasTrack ? 44 : 54);

        canvas.setFont(&fonts::Font2);
        if (timeSet)
            drawCentered(linkTime("%a %d %b").c_str(), hasTrack ? 66 : 80, GREY);

        if (hasTrack)
            drawNowPlaying(s);
        else
            drawCentered(s.connected ? (s.navActive ? "Route active" : "Phone connected") : "Waiting for phone",
                         104, s.connected ? GREY : AMBER);
    }

    // Trip summary under the hero. Left: arrival time. Right: time left over distance left.
    // Numbers are 16 px, units 8 px; each value is "number unit" and the unit is drawn small.
    int drawValue(const String &v, int x, int y, bool rightAlign)
    {
        String num = v, unit = "";
        const int sp = num.indexOf(' ');
        if (sp > 0)
        {
            unit = num.substring(sp + 1);
            num = num.substring(0, sp);
        }
        canvas.setFont(&fonts::Font2);
        const int wn = canvas.textWidth(num.c_str());
        canvas.setFont(&fonts::Font0);
        const int wu = unit.length() ? canvas.textWidth(unit.c_str()) + 2 : 0;
        const int x0 = rightAlign ? x - (wn + wu) : x;
        canvas.setFont(&fonts::Font2);
        canvas.setTextDatum(textdatum_t::top_left);
        canvas.setTextColor(TFT_WHITE);
        canvas.drawString(num.c_str(), x0, y);
        if (unit.length())
        {
            canvas.setFont(&fonts::Font0);
            canvas.setTextColor(GREY);
            canvas.drawString(unit.c_str(), x0 + wn + 2, y + 6);
        }
        return wn + wu;
    }

    void drawTripColumns(const AppState &s)
    {
        String eta = s.navEta;
        const int comma = eta.indexOf(',');
        if (comma > 0)
            eta = eta.substring(0, comma); // keep the time, drop the date

        canvas.drawFastHLine(M, UI_H - 34, UI_W - 2 * M, DARK);
        drawValue(eta, M, UI_H - 31, false);
        caption("ARRIVE", M, UI_H - 12, DARK2);
        drawValue(String(s.navDuration), UI_W - M, UI_H - 32, true);
        drawValue(String(s.navDistance), UI_W - M, UI_H - 17, true);
    }

    void drawNoRoute(const AppState &s)
    {
        // navigation arrow
        const uint16_t c = s.connected ? accentColor(false) : DARK;
        canvas.fillTriangle(64, 22, 46, 60, 64, 51, c);
        canvas.fillTriangle(64, 22, 82, 60, 64, 51, c == DARK ? DARK : canvas.color565(60, 150, 120));
        canvas.setFont(&fonts::Font2);
        drawCentered("No route", 70, TFT_WHITE);
        if (s.connected)
        {
            caption("Start a route on", UI_W / 2, 92, GREY, textdatum_t::top_center);
            caption("your iPhone", UI_W / 2, 102, GREY, textdatum_t::top_center);
        }
        else
        {
            caption("Waiting for phone", UI_W / 2, 94, AMBER, textdatum_t::top_center);
        }
    }

    void drawNav(const AppState &s, int top)
    {
        if (!s.navActive)
        {
            drawNoRoute(s);
            return;
        }

        const bool compact = top > BAR_H; // a message banner is covering the top
        String number, unit;
        const float metres = parseDistance(s.navNext, number, unit);
        const bool urgent = metres >= 0 && metres <= settings().turnAlertM;
        const uint16_t accent = accentColor(urgent || s.navOffRoute);

        // Instruction text only (no icon, no parsable distance): show it across the full width.
        if (!s.navHasIcon && s.navManeuver == 0 && metres < 0)
        {
            canvas.setFont(&fonts::Font4);
            drawLine(s.navNext, M, top + 8, UI_W - 2 * M, TFT_WHITE);
            canvas.setFont(&fonts::Font2);
            drawLine(s.navRoad, M, top + 44, UI_W - 2 * M, GREY);
            return;
        }

        // current speed lives in the status bar, left of the batteries
        if (!compact && settings().showSpeed && s.speedDkmh >= 0)
        {
            const float kmh = s.speedDkmh / 10.0f;
            const int lim = settings().units ? static_cast<int>(lroundf(s.speedLimit * 0.621371f)) : s.speedLimit;
            const int v = static_cast<int>(lroundf(settings().units ? kmh * 0.621371f : kmh));
            const bool over = s.speedLimit > 0 && v > lim;
            canvas.setFont(&fonts::Font2);
            canvas.setTextDatum(textdatum_t::top_left);
            canvas.setTextColor(over ? AMBER : TFT_WHITE);
            const String num = String(v);
            canvas.drawString(num, 14, 0);
            caption(settings().units ? "mph" : "km/h", 14 + canvas.textWidth(num) + 3, 5, GREY);
        }

        // hero: manoeuvre icon left, distance right
        const int iy = top + 2;
        if (s.navManeuver)
        {
            drawManeuver(canvas, M, iy, 48, s.navManeuver, s.navExit, accent, DARK);
            if (s.navExit > 0 && (s.navManeuver == MAN_ROUNDABOUT_CW || s.navManeuver == MAN_ROUNDABOUT_CCW))
            {
                canvas.setFont(&fonts::Font2);
                canvas.setTextDatum(textdatum_t::top_left);
                canvas.setTextColor(TFT_WHITE);
                canvas.drawString(String(s.navExit), M, iy);
            }
        }
        else if (s.navHasIcon)
            canvas.drawBitmap(M, iy, s.navIcon, 48, 48, accent);
        else
            canvas.drawRoundRect(M, iy, 48, 48, 6, DARK);
        if (urgent && (millis() / 300) % 2)
            canvas.drawRoundRect(M - 3, iy - 3, 54, 54, 8, AMBER);

        if (s.navArrived)
        {
            canvas.setFont(&fonts::FreeSansBold12pt7b);
            canvas.setTextDatum(textdatum_t::middle_right);
            canvas.setTextColor(TFT_WHITE);
            canvas.drawString("Arrived", UI_W - M, iy + 24);
        }
        else if (metres >= 0)
        {
            const int availW = UI_W - M - (M + 48 + 8);
            canvas.setFont(&fonts::FreeSansBold18pt7b);
            if (canvas.textWidth(number) > availW)
                canvas.setFont(&fonts::FreeSansBold12pt7b);
            canvas.setTextDatum(textdatum_t::top_right);
            canvas.setTextColor(TFT_WHITE);
            canvas.drawString(number, UI_W - M, iy + 2);
            canvas.setFont(&fonts::Font2);
            canvas.setTextColor(GREY);
            canvas.drawString(unit, UI_W - M, iy + 32);
        }
        else
        {
            canvas.setFont(&fonts::Font2);
            drawLine(s.navNext, M + 48 + 8, iy + 16, UI_W - (M + 48 + 8) - M, TFT_WHITE);
        }

        if (compact)
            return;

        // approach bar: fills over the last 500 m before the manoeuvre
        if (metres >= 0 && metres <= 500)
        {
            const int bw = UI_W - 2 * M, by = iy + 52;
            canvas.fillRoundRect(M, by, bw, 3, 1, DARK);
            const int fw = static_cast<int>(bw * (1.0f - metres / 500.0f));
            if (fw >= 2)
                canvas.fillRoundRect(M, by, fw, 3, 1, accent);
        }

        const bool warn = s.navOffRoute || s.navRerouting;
        const char *line = s.navRerouting ? "Rerouting..." : (s.navOffRoute ? "Off route" : s.navRoad);
        canvas.setFont(&fonts::Font2);
        drawLine(line, M, iy + 58, UI_W - 2 * M, warn ? AMBER : TFT_WHITE);

        if (s.navIsRoute)
            drawTripColumns(s);
    }

    void drawMedia(const AppState &s)
    {
        if (!s.connected)
        {
            canvas.setFont(&fonts::Font2);
            drawCentered("Waiting for phone", 56, AMBER);
            return;
        }
        const bool hasTrack = s.musicTitle[0] != '\0';
        canvas.setFont(&fonts::Font2);
        drawLine(hasTrack ? s.musicTitle : "Nothing playing", M, 22, UI_W - 2 * M, hasTrack ? TFT_WHITE : GREY);
        if (hasTrack && s.musicArtist[0] != '\0')
        {
            canvas.setFont(&fonts::Font0);
            drawLine(s.musicArtist, M, 41, UI_W - 2 * M, GREY);
        }

        const int cy = 82;
        canvas.fillCircle(64, cy, 20, accentColor(false));
        if (s.musicPlaying)
        {
            canvas.fillRoundRect(55, cy - 9, 5, 18, 1, TFT_BLACK);
            canvas.fillRoundRect(66, cy - 9, 5, 18, 1, TFT_BLACK);
        }
        else
        {
            canvas.fillTriangle(58, cy - 10, 58, cy + 10, 74, cy, TFT_BLACK);
        }
        // previous / next
        canvas.fillRect(22, cy - 8, 3, 16, TFT_WHITE);
        canvas.fillTriangle(38, cy - 8, 38, cy + 8, 26, cy, TFT_WHITE);
        canvas.fillTriangle(90, cy - 8, 90, cy + 8, 102, cy, TFT_WHITE);
        canvas.fillRect(103, cy - 8, 3, 16, TFT_WHITE);

        caption("UP / DOWN   VOLUME", UI_W / 2, 114, GREY, textdatum_t::top_center);
    }

    void titleBar(const char *title)
    {
        canvas.setFont(&fonts::Font2);
        canvas.setTextDatum(textdatum_t::top_left);
        canvas.setTextColor(TFT_WHITE);
        canvas.setClipRect(0, 0, UI_W - M, BAR_H);
        canvas.drawString(title, M, 0);
        canvas.clearClipRect();
        canvas.drawFastHLine(0, BAR_H - 1, UI_W, DARK);
    }

    void drawRow(int row, const char *text, bool selected)
    {
        const int y = BAR_H + row * ROW_H;
        if (selected)
            canvas.fillRoundRect(4, y + 1, UI_W - 8, ROW_H - 2, 5, TFT_WHITE);
        canvas.setFont(&fonts::Font2);
        canvas.setTextDatum(textdatum_t::top_left);
        canvas.setTextColor(selected ? TFT_BLACK : TFT_WHITE);
        canvas.setClipRect(8, y, UI_W - 16, ROW_H);
        canvas.drawString(text, 10, y + 2);
        canvas.clearClipRect();
    }

    void drawMenu(const AppState &s)
    {
        titleBar("Menu");
        for (int i = 0; i < MENU_COUNT; i++)
        {
            String label = MENU_ITEMS[i];
            if (i == 0 && s.messageCount > 0)
                label += String(" (") + s.messageCount + ")";
            drawRow(i, label.c_str(), i == menuIndex);
        }
    }

    void drawMessages(const AppState &s)
    {
        titleBar("Messages");
        if (s.messageCount == 0)
        {
            drawCentered("No messages", 60, GREY);
            return;
        }
        int first = msgIndex - ROWS_VISIBLE + 1;
        if (first < 0)
            first = 0;
        for (int r = 0; r < ROWS_VISIBLE && first + r < s.messageCount; r++)
        {
            const Message &m = s.messages[first + r];
            drawRow(r, m.title[0] ? m.title : m.app, first + r == msgIndex);
        }
    }

    void drawMessageView(const AppState &s)
    {
        if (msgIndex >= s.messageCount)
        {
            titleBar("Messages");
            return;
        }
        const Message &m = s.messages[msgIndex];
        const String header = String(m.app) + "  " + m.time;
        titleBar(header.c_str());

        canvas.setClipRect(0, BAR_H, UI_W, UI_H - BAR_H);
        canvas.setFont(&fonts::Font2);
        canvas.setTextWrap(true);
        canvas.setTextDatum(textdatum_t::top_left);
        canvas.setCursor(2, BAR_H + 2 - msgScroll);
        canvas.setTextColor(AMBER);
        canvas.println(m.title);
        canvas.setCursor(2, canvas.getCursorY());
        canvas.setTextColor(TFT_WHITE);
        canvas.print(m.text);
        canvas.setTextWrap(false);
        canvas.clearClipRect();
    }

    void drawBrightness()
    {
        titleBar("Brightness");
        const int bw = UI_W - 2 * M;
        canvas.fillRoundRect(M, 58, bw, 8, 4, DARK);
        const int fw = bw * brightness / 255;
        if (fw >= 3)
            canvas.fillRoundRect(M, 58, fw, 8, 4, TFT_WHITE);
        canvas.setFont(&fonts::FreeSansBold12pt7b);
        canvas.setTextDatum(textdatum_t::top_center);
        canvas.setTextColor(TFT_WHITE);
        canvas.drawString((String(brightness * 100 / 255) + "%").c_str(), UI_W / 2, 76);
        caption("LEFT / RIGHT", UI_W / 2, 112, GREY, textdatum_t::top_center);
    }

    void drawKV(int y, const char *label, const char *value)
    {
        caption(label, M, y, GREY);
        canvas.setFont(&fonts::Font2);
        canvas.setTextDatum(textdatum_t::top_left);
        canvas.setTextColor(TFT_WHITE);
        canvas.drawString(value, M, y + 8);
    }

    void drawAbout(const AppState &s)
    {
        titleBar("About");
        drawKV(20, "DEVICE", (String(DEVICE_NAME) + "  v" FIRMWARE_VERSION).c_str());
        drawKV(44, "LINK", linkName());
        drawKV(68, "PHONE", s.connected ? "Connected" : "Not linked");
        const int pct = batteryPercent();
        drawKV(92, "BATTERY", pct >= 0 ? (String(pct) + " %").c_str() : "--");
        caption(linkAddress().c_str(), M, 118, DARK);
    }

    void drawBanner(const AppState &s)
    {
        if (s.messageCount == 0)
            return;
        const Message &m = s.messages[0];
        canvas.fillRect(0, 0, UI_W, 34, BLUE);
        caption(m.app, M, 2, canvas.color565(190, 215, 245));
        canvas.setFont(&fonts::Font2);
        drawLine(m.title[0] ? m.title : m.app, M, 9, UI_W - 2 * M, TFT_WHITE);
        canvas.setFont(&fonts::Font0);
        canvas.setClipRect(M, 26, UI_W - 2 * M, 8);
        canvas.setTextDatum(textdatum_t::top_left);
        canvas.setTextColor(canvas.color565(190, 215, 245));
        canvas.drawString(m.text, M, 26); // truncated, never scrolled
        canvas.clearClipRect();
    }

    void drawCall(const AppState &s)
    {
        canvas.fillScreen(TFT_BLACK);
        const int pulse = 12 + (millis() / 120) % 6;
        canvas.drawCircle(UI_W / 2, 26, pulse, MINT);
        canvas.fillCircle(UI_W / 2, 26, 9, MINT);

        canvas.setFont(&fonts::Font2);
        drawCentered("Incoming call", 48, GREY);

        const char *who = s.caller[0] ? s.caller : "Unknown";
        canvas.setFont(&fonts::FreeSansBold12pt7b);
        if (canvas.textWidth(who) > UI_W - 6)
            canvas.setFont(&fonts::FreeSansBold9pt7b);
        if (canvas.textWidth(who) > UI_W - 6)
        {
            canvas.setFont(&fonts::Font2);
            drawLine(who, 4, 74, UI_W - 8, TFT_WHITE);
        }
        else
        {
            canvas.setTextDatum(textdatum_t::middle_center);
            canvas.setTextColor(TFT_WHITE);
            canvas.drawString(who, UI_W / 2, 82);
        }

        canvas.setFont(&fonts::Font2);
        if (linkCanControlCall())
        {
            canvas.fillRect(0, UI_H - 34, UI_W, 34, DARK);
            drawCentered("OK: answer", UI_H - 33, MINT);
            drawCentered("Hold OK: decline", UI_H - 17, GREY);
        }
        else
        {
            canvas.fillRect(0, UI_H - 18, UI_W, 18, DARK);
            drawCentered("OK: hide", UI_H - 17, GREY);
        }
    }

    // ---- key handling -------------------------------------------------------

    // Five-way D-pad: there are no Back or Menu buttons, so they are long presses.
    //   hold OK    = Back (up one level, dismiss, leave the game, hide the call; on Home: deep sleep)
    //   hold Right = Menu
    bool isBack(const ButtonEvent &ev) { return ev.button == BTN_OK && ev.action == ACT_LONG; }
    bool isMenu(const ButtonEvent &ev) { return ev.button == BTN_RIGHT && ev.action == ACT_LONG; }

    void openMenu()
    {
        if (screen != SCR_MENU)
            menuReturn = screen;
        screen = SCR_MENU;
    }

    void changeBrightness(int delta)
    {
        settingsSetBrightness(static_cast<uint8_t>(constrain(brightness + delta, 15, 255)));
        brightness = settings().brightness;
    }

    void handleRiding(const ButtonEvent &ev, const AppState &s)
    {
        // Navigation and media screens share the media keys, so a rider never
        // has to change screens to control music.
        const bool tap = ev.action == ACT_DOWN || ev.action == ACT_REPEAT;
        if (isBack(ev))
        {
            screen = SCR_HOME;
            return;
        }
        if (isMenu(ev))
        {
            openMenu();
            return;
        }
        switch (ev.button)
        {
        case BTN_UP:
            if (tap && s.connected)
                linkMedia(MediaCmd::VolumeUp);
            break;
        case BTN_DOWN:
            if (tap && s.connected)
                linkMedia(MediaCmd::VolumeDown);
            break;
        case BTN_LEFT:
            if (ev.action == ACT_SHORT && s.connected)
                linkMedia(MediaCmd::Previous);
            break;
        case BTN_RIGHT:
            if (ev.action == ACT_SHORT && s.connected)
                linkMedia(MediaCmd::Next);
            break;
        case BTN_OK:
            if (ev.action == ACT_SHORT && s.connected)
                linkMedia(MediaCmd::PlayPause);
            break;
        default:
            break;
        }
    }

    void handleHome(const ButtonEvent &ev)
    {
        const bool tap = ev.action == ACT_DOWN || ev.action == ACT_REPEAT;
        if (isBack(ev)) // hold OK on Home = deep sleep
        {
            saveBrightness();
            enterDeepSleep();
            return;
        }
        if (isMenu(ev))
        {
            openMenu();
            return;
        }
        switch (ev.button)
        {
        case BTN_UP:
            if (tap)
                changeBrightness(+20);
            break;
        case BTN_DOWN:
            if (tap)
                changeBrightness(-20);
            break;
        case BTN_LEFT:
            if (ev.action == ACT_SHORT)
                screen = SCR_MEDIA;
            break;
        case BTN_RIGHT:
            if (ev.action == ACT_SHORT)
                screen = SCR_NAV;
            break;
        case BTN_OK:
            if (ev.action == ACT_SHORT)
                openMenu();
            break;
        default:
            break;
        }
    }

    void handleMenu(const ButtonEvent &ev)
    {
        const bool tap = ev.action == ACT_DOWN || ev.action == ACT_REPEAT;
        if (ev.button == BTN_UP && tap)
            menuIndex = (menuIndex + MENU_COUNT - 1) % MENU_COUNT;
        else if (ev.button == BTN_DOWN && tap)
            menuIndex = (menuIndex + 1) % MENU_COUNT;
        else if (isBack(ev) || isMenu(ev))
            screen = menuReturn;
        else if (ev.button == BTN_OK && ev.action == ACT_SHORT)
        {
            switch (menuIndex)
            {
            case 0:
                msgIndex = 0;
                screen = SCR_MESSAGES;
                break;
            case 1:
                snakeStart();
                screen = SCR_GAME;
                break;
            case 2:
                screen = SCR_BRIGHTNESS;
                break;
            case 3:
                screen = SCR_ABOUT;
                break;
            case 4:
                saveBrightness();
                enterDeepSleep();
                break;
            }
        }
    }

    void handleMessages(const ButtonEvent &ev, const AppState &s)
    {
        const bool tap = ev.action == ACT_DOWN || ev.action == ACT_REPEAT;
        if (ev.button == BTN_UP && tap && msgIndex > 0)
            msgIndex--;
        else if (ev.button == BTN_DOWN && tap && msgIndex < s.messageCount - 1)
            msgIndex++;
        else if (ev.button == BTN_OK && ev.action == ACT_SHORT && s.messageCount > 0)
        {
            msgScroll = 0;
            screen = SCR_MESSAGE_VIEW;
        }
        else if (isBack(ev))
            screen = SCR_MENU;
    }

    void handleMessageView(const ButtonEvent &ev)
    {
        const bool tap = ev.action == ACT_DOWN || ev.action == ACT_REPEAT;
        if (ev.button == BTN_UP && tap)
            msgScroll = max(0, msgScroll - 16);
        else if (ev.button == BTN_DOWN && tap)
            msgScroll = min(msgScroll + 16, 400);
        else if (isBack(ev) || (ev.button == BTN_OK && ev.action == ACT_SHORT))
            screen = SCR_MESSAGES;
    }

    void handleBrightness(const ButtonEvent &ev)
    {
        const bool tap = ev.action == ACT_DOWN || ev.action == ACT_REPEAT;
        if ((ev.button == BTN_RIGHT && ev.action == ACT_SHORT) || (ev.button == BTN_UP && tap))
            changeBrightness(+20);
        else if ((ev.button == BTN_LEFT && ev.action == ACT_SHORT) || (ev.button == BTN_DOWN && tap))
            changeBrightness(-20);
        else if (ev.button == BTN_OK && (ev.action == ACT_SHORT || ev.action == ACT_LONG))
        {
            saveBrightness();
            screen = SCR_MENU;
        }
    }
}

// ---- public -----------------------------------------------------------------

void uiBegin()
{
    GREY = canvas.color565(170, 168, 160);
    DARK = canvas.color565(48, 48, 46);
    DARK2 = canvas.color565(110, 110, 105);
    BLUE = canvas.color565(40, 110, 200);
    AMBER = canvas.color565(240, 160, 40);
    MINT = canvas.color565(90, 205, 165);

    brightness = settings().brightness;
}

bool uiScreenIsOff() { return screenOff; }

void uiHandle(const ButtonEvent &ev, const AppState &s)
{
    // An incoming call owns the screen until it is hidden or ends.
    if (s.callActive && !callHidden)
    {
        if (ev.action != ACT_SHORT && ev.action != ACT_LONG)
            return;
        if (linkCanControlCall())
        {
            // OK answers, hold OK declines, hold Right hides the call screen
            if (ev.button == BTN_OK && ev.action == ACT_SHORT)
                linkCall(CallAction::Answer);
            else if (isBack(ev))
                linkCall(CallAction::Decline);
            else if (isMenu(ev))
                callHidden = true;
        }
        else if (ev.button == BTN_OK || isMenu(ev))
        {
            callHidden = true; // calls cannot be controlled from this phone link; OK just hides the screen
        }
        return;
    }

    if (screen == SCR_GAME)
    {
        if (isBack(ev)) // hold OK to leave the game
            screen = SCR_MENU;
        else
            snakeHandle(ev);
        return;
    }

    // Hold OK dismisses a message banner before doing anything else.
    if (bannerActive() && isBack(ev))
    {
        bannerUntil = 0;
        return;
    }

    switch (screen)
    {
    case SCR_HOME:
        handleHome(ev);
        break;
    case SCR_NAV:
    case SCR_MEDIA:
        handleRiding(ev, s);
        break;
    case SCR_MENU:
        handleMenu(ev);
        break;
    case SCR_MESSAGES:
        handleMessages(ev, s);
        break;
    case SCR_MESSAGE_VIEW:
        handleMessageView(ev);
        break;
    case SCR_BRIGHTNESS:
        handleBrightness(ev);
        break;
    case SCR_ABOUT:
        if (ev.button == BTN_OK && (ev.action == ACT_SHORT || ev.action == ACT_LONG))
            screen = SCR_MENU;
        break;
    default:
        break;
    }
}

void uiUpdate(const AppState &s)
{
    const uint32_t now = millis();
    brightness = settings().brightness; // the companion app may have changed it
    const bool identifying = identifyUntil != 0 && now < identifyUntil;
    if (identifyUntil != 0 && !identifying)
        identifyUntil = 0;
    if (forceWakeMs != 0)
    {
        alertMs = now;
        forceWakeMs = 0;
    }

    // Follow the phone: jump to navigation when a route starts, leave when it ends.
    if (s.navActive && !prevNavActive && screen == SCR_HOME)
        screen = SCR_NAV;
    if (!s.navActive && prevNavActive && screen == SCR_NAV)
        screen = SCR_HOME;
    if (s.navActive != prevNavActive)
        alertMs = now;
    prevNavActive = s.navActive;

    if (s.callActive && !prevCallActive)
    {
        callHidden = false;
        alertMs = now;
    }
    prevCallActive = s.callActive;

    if (s.lastMessageMs != seenMessageMs)
    {
        seenMessageMs = s.lastMessageMs;
        if (screen != SCR_GAME)
            bannerUntil = now + BANNER_MS;
        alertMs = now;
    }

    if (screen == SCR_GAME)
        snakeUpdate();

    // Backlight: stay bright while there is something to look at, otherwise
    // dim and then switch off after a period with no buttons and no alerts.
    const uint32_t lastActivity = max(buttonsLastActivityMs(), alertMs);
    const uint32_t idle = now - lastActivity;
    const bool keepOn = (s.navActive && settings().keepOnNav) || (s.callActive && !callHidden) || screen == SCR_GAME || identifying;
    int target = brightness;
    if (!keepOn)
    {
        const uint32_t offMs = static_cast<uint32_t>(settings().offAfterS) * 1000UL;
        const uint32_t dimMs = static_cast<uint32_t>(settings().dimAfterS) * 1000UL;
        if (offMs != 0 && idle > offMs)
            target = 0;
        else if (dimMs != 0 && idle > dimMs)
            target = max(8, brightness / 5);
    }
    if (target != appliedBacklight)
    {
        appliedBacklight = target;
        lcd.setBrightness(target);
    }
    screenOff = target == 0;

    // Alert LED: fast for a call, medium for a new message, slow for a close turn.
    bool led = false;
    if (identifying)
        led = (now / 100) % 2;
    else if (s.callActive && !callHidden)
        led = (now / 150) % 2;
    else if (bannerActive())
        led = (now / 250) % 2;
    else if (s.navActive)
    {
        String n, u;
        const float m = parseDistance(s.navNext, n, u);
        if (m >= 0 && m <= settings().turnAlertM)
            led = (now / 400) % 2;
    }
    ledSet(led && settings().led);
}

void uiDraw(const AppState &s)
{
    if (s.callActive && !callHidden)
    {
        drawCall(s);
        return;
    }
    if (screen == SCR_GAME)
    {
        snakeDraw();
        return;
    }

    canvas.fillScreen(TFT_BLACK);
    const bool banner = bannerActive();

    switch (screen)
    {
    case SCR_HOME:
        if (faceActive())
            faceDraw(s);
        else
            drawHome(s);
        break;
    case SCR_NAV:
        if (!banner)
            statusBar(s, false);
        drawNav(s, banner ? 34 : BAR_H);
        break;
    case SCR_MEDIA:
        statusBar(s, true);
        drawMedia(s);
        break;
    case SCR_MENU:
        drawMenu(s);
        break;
    case SCR_MESSAGES:
        drawMessages(s);
        break;
    case SCR_MESSAGE_VIEW:
        drawMessageView(s);
        break;
    case SCR_BRIGHTNESS:
        drawBrightness();
        break;
    case SCR_ABOUT:
        drawAbout(s);
        break;
    default:
        break;
    }

    if (banner)
        drawBanner(s);
}

uint8_t uiScreenId() { return static_cast<uint8_t>(screen); }
uint8_t uiBacklight() { return static_cast<uint8_t>(appliedBacklight < 0 ? 0 : appliedBacklight); }

void uiShowScreen(uint8_t id)
{
    // Only the screens that make sense without extra context.
    switch (id)
    {
    case SCR_HOME:
    case SCR_NAV:
    case SCR_MEDIA:
    case SCR_MENU:
    case SCR_MESSAGES:
    case SCR_BRIGHTNESS:
    case SCR_ABOUT:
        screen = static_cast<Screen>(id);
        forceWakeMs = millis() | 1;
        break;
    default:
        break;
    }
}

void uiWake() { forceWakeMs = millis() | 1; }

void uiIdentify(uint8_t seconds)
{
    identifyUntil = millis() + static_cast<uint32_t>(constrain(seconds, 1, 30)) * 1000UL;
    forceWakeMs = millis() | 1;
}
