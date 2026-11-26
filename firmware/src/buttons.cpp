#include "buttons.h"
#include "settings.h"
#include "config.h"

namespace
{
    const int8_t PINS[BTN_COUNT] = {PIN_BTN_UP, PIN_BTN_DOWN, PIN_BTN_LEFT, PIN_BTN_RIGHT,
                                    PIN_BTN_OK};
    constexpr uint32_t DEBOUNCE_MS = 25;
    constexpr int QUEUE_SIZE = 16;

    struct BtnState
    {
        bool stable = false;      // debounced: true = pressed
        bool lastRaw = false;
        uint32_t rawChangedMs = 0;
        uint32_t downMs = 0;
        uint32_t lastRepeatMs = 0;
        bool longFired = false;
    };

    BtnState st[BTN_COUNT];
    ButtonEvent queue[QUEUE_SIZE];
    int qHead = 0, qTail = 0;
    uint32_t lastActivity = 0;

    void push(Button b, ButtonAction a)
    {
        int next = (qHead + 1) % QUEUE_SIZE;
        if (next == qTail)
            return; // queue full: drop the event rather than block
        queue[qHead] = {b, a};
        qHead = next;
    }

    bool repeats(Button b) { return b == BTN_UP || b == BTN_DOWN; }
}

void buttonsBegin()
{
    for (int i = 0; i < BTN_COUNT; i++)
        pinMode(PINS[i], INPUT_PULLUP);
    lastActivity = millis();
}

void buttonsPoll()
{
    const uint32_t now = millis();
    for (int i = 0; i < BTN_COUNT; i++)
    {
        BtnState &s = st[i];
        const Button b = static_cast<Button>(i);
        const bool raw = digitalRead(PINS[i]) == LOW;

        if (raw != s.lastRaw)
        {
            s.lastRaw = raw;
            s.rawChangedMs = now;
        }

        if (raw != s.stable && now - s.rawChangedMs >= DEBOUNCE_MS)
        {
            s.stable = raw;
            lastActivity = now;
            if (raw)
            {
                s.downMs = now;
                s.lastRepeatMs = now;
                s.longFired = false;
                push(b, ACT_DOWN);
            }
            else if (!s.longFired && !repeats(b))
            {
                push(b, ACT_SHORT);
            }
        }

        if (s.stable)
        {
            if (repeats(b))
            {
                const uint32_t wait = (s.lastRepeatMs == s.downMs) ? REPEAT_DELAY_MS : REPEAT_RATE_MS;
                if (now - s.lastRepeatMs >= wait)
                {
                    s.lastRepeatMs = now;
                    lastActivity = now;
                    push(b, ACT_REPEAT);
                }
            }
            else if (!s.longFired && now - s.downMs >= settings().longPressMs)
            {
                s.longFired = true;
                push(b, ACT_LONG);
            }
        }
    }
}

bool buttonsNext(ButtonEvent &ev)
{
    if (qTail == qHead)
        return false;
    ev = queue[qTail];
    qTail = (qTail + 1) % QUEUE_SIZE;
    return true;
}

bool buttonHeld(Button b) { return st[b].stable; }

uint32_t buttonsLastActivityMs() { return lastActivity; }
