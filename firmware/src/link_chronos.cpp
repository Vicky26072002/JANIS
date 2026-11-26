// Android backend: the Chronos app over BLE (ChronosESP32 library).
#ifdef LINK_CHRONOS

#include "phone_link.h"
#include "config.h"
#include "state.h"
#include <ChronosESP32.h>

namespace
{
    ChronosESP32 watch(DEVICE_NAME);

    // ---- callbacks run in the BLE task: copy data into AppState, nothing else ----

    void onConnection(bool connected)
    {
        stateLock();
        AppState &s = stateRaw();
        s.connected = connected;
        if (!connected)
        {
            s.navActive = false;
            s.callActive = false;
            s.musicPlaying = false;
        }
        stateUnlock();
    }

    void onNotification(Notification n)
    {
        stateLock();
        AppState &s = stateRaw();
        for (int i = MSG_HISTORY - 1; i > 0; i--)
            s.messages[i] = s.messages[i - 1];
        Message &m = s.messages[0];
        copyAscii(m.app, sizeof(m.app), n.app);
        copyAscii(m.title, sizeof(m.title), n.title);
        copyAscii(m.text, sizeof(m.text), n.message);
        copyAscii(m.time, sizeof(m.time), n.time);
        if (s.messageCount < MSG_HISTORY)
            s.messageCount++;
        s.lastMessageMs = millis() | 1; // never 0, which means "none yet"
        stateUnlock();
    }

    void onRinger(String caller, bool ringing)
    {
        stateLock();
        AppState &s = stateRaw();
        s.callActive = ringing;
        if (ringing)
            copyAscii(s.caller, sizeof(s.caller), caller);
        stateUnlock();
    }

    void onConfig(Config config, uint32_t a, uint32_t b)
    {
        stateLock();
        AppState &s = stateRaw();
        switch (config)
        {
        case CF_NAV_DATA:
        {
            const Navigation &nav = watch.getNavigation();
            s.navActive = nav.active;
            s.navIsRoute = nav.isNavigation;
            copyAscii(s.navNext, sizeof(s.navNext), nav.title);
            copyAscii(s.navRoad, sizeof(s.navRoad), nav.directions);
            copyAscii(s.navEta, sizeof(s.navEta), nav.eta);
            copyAscii(s.navDuration, sizeof(s.navDuration), nav.duration);
            copyAscii(s.navDistance, sizeof(s.navDistance), nav.distance);
            if (!nav.active)
                s.navHasIcon = false;
            break;
        }
        case CF_NAV_ICON:
            // The icon arrives in three 96-byte parts; a == 2 is the last one.
            if (a == 2)
            {
                memcpy(s.navIcon, watch.getNavigation().icon, NAV_ICON_BYTES);
                s.navHasIcon = true;
            }
            break;
        case CF_PBAT:
            s.phoneCharging = a == 1;
            s.phoneBattery = static_cast<int>(b);
            break;
        case CF_MUSIC:
        {
            const MusicInfo &mi = watch.getMusicInfo();
            s.musicPlaying = mi.state == 1;
            copyAscii(s.musicTitle, sizeof(s.musicTitle), mi.title);
            copyAscii(s.musicArtist, sizeof(s.musicArtist), mi.artist);
            break;
        }
        default:
            break;
        }
        stateUnlock();
    }
}

void linkBegin()
{
    watch.setConnectionCallback(onConnection);
    watch.setNotificationCallback(onNotification);
    watch.setRingerCallback(onRinger);
    watch.setConfigurationCallback(onConfig);
    watch.begin();
    watch.set24Hour(true);
}

void linkLoop() { watch.loop(); }

void linkMedia(MediaCmd cmd)
{
    if (!watch.isConnected())
        return;
    switch (cmd)
    {
    case MediaCmd::PlayPause:
        watch.musicControl(MUSIC_TOGGLE);
        break;
    case MediaCmd::Next:
        watch.musicControl(MUSIC_NEXT);
        break;
    case MediaCmd::Previous:
        watch.musicControl(MUSIC_PREVIOUS);
        break;
    case MediaCmd::VolumeUp:
        watch.musicControl(VOLUME_UP);
        break;
    case MediaCmd::VolumeDown:
        watch.musicControl(VOLUME_DOWN);
        break;
    }
}

void linkCall(CallAction) {} // Chronos cannot answer or decline
bool linkCanControlCall() { return false; }
bool linkTimeValid() { return watch.getYear() >= 2024; }
String linkTime(const char *fmt) { return watch.getTime(fmt); }
String linkAddress() { return watch.getAddress(); }
void linkReportBattery(int percent, bool charging) { watch.setBattery(percent, charging); }
const char *linkName() { return "Android"; }

#endif // LINK_CHRONOS
