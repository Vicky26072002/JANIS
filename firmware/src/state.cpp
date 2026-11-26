#include "state.h"
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

namespace
{
    AppState state;
    SemaphoreHandle_t mutex = nullptr;
}

void stateBegin() { mutex = xSemaphoreCreateMutex(); }
void stateLock() { xSemaphoreTake(mutex, portMAX_DELAY); }
void stateUnlock() { xSemaphoreGive(mutex); }
AppState &stateRaw() { return state; }

void stateSnapshot(AppState &out)
{
    stateLock();
    out = state;
    stateUnlock();
}

void copyAscii(char *dst, size_t dstSize, const String &src)
{
    if (dstSize == 0)
        return;
    size_t o = 0;
    const size_t n = src.length();
    auto put = [&](const char *t) {
        while (*t && o + 1 < dstSize)
            dst[o++] = *t++;
    };

    for (size_t i = 0; i < n;)
    {
        const uint8_t c = static_cast<uint8_t>(src[i]);
        if (c == '\n' || c == '\r' || c == '\t')
        {
            put(" ");
            i++;
        }
        else if (c >= 0x20 && c < 0x7F)
        {
            const char t[2] = {static_cast<char>(c), '\0'};
            put(t);
            i++;
        }
        else if (c < 0x20 || c == 0x7F)
        {
            i++; // control code
        }
        else
        {
            // Decode one UTF-8 character; the built-in fonts only have ASCII,
            // so map the punctuation that phones use constantly and show '?' otherwise.
            int len = 1;
            uint32_t cp = 0xFFFD;
            if ((c & 0xE0) == 0xC0)
                len = 2, cp = c & 0x1F;
            else if ((c & 0xF0) == 0xE0)
                len = 3, cp = c & 0x0F;
            else if ((c & 0xF8) == 0xF0)
                len = 4, cp = c & 0x07;
            if (len > 1 && i + len <= n)
            {
                for (int k = 1; k < len; k++)
                    cp = (cp << 6) | (static_cast<uint8_t>(src[i + k]) & 0x3F);
            }
            else
            {
                len = 1;
            }
            i += len;

            switch (cp)
            {
            case 0x00A0:
                put(" ");
                break;
            case 0x2018:
            case 0x2019:
                put("'");
                break;
            case 0x201C:
            case 0x201D:
                put("\"");
                break;
            case 0x2013:
            case 0x2014:
                put("-");
                break;
            case 0x2022:
                put("*");
                break;
            case 0x2026:
                put("...");
                break;
            default:
                put("?");
                break;
            }
        }
        if (o + 1 >= dstSize)
            break;
    }
    dst[o] = '\0';
}
