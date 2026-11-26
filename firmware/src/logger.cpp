#include "logger.h"
#include "config.h"
// FS.h first: LittleFS.h includes it, but PlatformIO's dependency scanner needs to see it here.
#include <FS.h>
#include <LittleFS.h>
#include <Preferences.h>
#include <esp_log.h>
#include <esp_system.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>
#include <stdarg.h>
#include <time.h>

namespace
{
    constexpr size_t TEXT_MAX = 256;
    constexpr size_t PENDING_MAX = 4096;
    constexpr uint8_t QUEUE_DEPTH = 48;
    constexpr const char *LOG_FILE = "/log.txt";
    constexpr const char *LOG_OLD = "/log.old.txt";

    struct Item
    {
        uint8_t level;
        uint32_t ms;
        time_t wall;
        char text[TEXT_MAX];
    };

    QueueHandle_t queue = nullptr;
    volatile uint32_t dropped = 0;
    volatile uint32_t flushWanted = 0;
    volatile uint32_t flushDone = 0;
    volatile bool statusRequested = false;

    bool fsOk = false;
    uint8_t fsFailures = 0;
    char pending[PENDING_MAX];
    size_t pendingLen = 0;
    uint32_t lastFlushMs = 0;
    uint32_t fileLines = 0;     // lines in the current log file
    uint32_t oldLines = 0;      // lines in the previous log file
    volatile bool clearRequested = false;
    bool prevSessionClean = true;
    uint32_t serialSkipped = 0; // lines not shown on serial because its buffer was full (still saved)

    esp_reset_reason_t resetReason = ESP_RST_UNKNOWN;
    char cmd[24];
    size_t cmdLen = 0;

    const char *reasonText(esp_reset_reason_t r)
    {
        switch (r)
        {
        case ESP_RST_POWERON: return "power-on";
        case ESP_RST_EXT: return "external reset pin";
        case ESP_RST_SW: return "software restart";
        case ESP_RST_PANIC: return "PANIC (crash)";
        case ESP_RST_INT_WDT: return "interrupt watchdog";
        case ESP_RST_TASK_WDT: return "task watchdog";
        case ESP_RST_WDT: return "other watchdog";
        case ESP_RST_DEEPSLEEP: return "wake from deep sleep";
        case ESP_RST_BROWNOUT: return "BROWNOUT (supply dipped)";
        case ESP_RST_SDIO: return "SDIO";
        default: return "unknown";
        }
    }

    bool reasonIsAbnormal(esp_reset_reason_t r)
    {
        return r == ESP_RST_PANIC || r == ESP_RST_INT_WDT || r == ESP_RST_TASK_WDT || r == ESP_RST_WDT ||
               r == ESP_RST_BROWNOUT;
    }

    // ---- flash storage (logger task only) -------------------------------------

    // Two files are kept: the current one and the previous one. When the current file reaches
    // half of LOG_MAX_LINES the previous file is deleted and the current one becomes the previous,
    // so between LOG_MAX_LINES/2 and LOG_MAX_LINES of the newest lines are always available.
    void rotateIfNeeded(size_t size)
    {
        if (fileLines < LOG_MAX_LINES / 2 && size < LOG_FILE_MAX_BYTES)
            return;
        LittleFS.remove(LOG_OLD);
        LittleFS.rename(LOG_FILE, LOG_OLD);
        oldLines = fileLines;
        fileLines = 0;
    }

    uint32_t countLines(const char *path)
    {
        File f = LittleFS.open(path, "r");
        if (!f)
            return 0;
        uint32_t n = 0;
        uint8_t buf[128];
        int got;
        while ((got = f.read(buf, sizeof(buf))) > 0)
            for (int i = 0; i < got; i++)
                n += buf[i] == '\n';
        return n;
    }

    void writePending()
    {
        lastFlushMs = millis();
        if (pendingLen == 0)
            return;
        if (!fsOk)
        {
            pendingLen = 0;
            return;
        }
        File f = LittleFS.open(LOG_FILE, FILE_APPEND);
        if (!f)
        {
            if (++fsFailures >= 3)
            {
                fsOk = false;
                Serial.println("LOGGER: log storage unavailable, saving disabled until reboot");
            }
            pendingLen = 0;
            return;
        }
        fsFailures = 0;
        f.write(reinterpret_cast<const uint8_t *>(pending), pendingLen);
        for (size_t i = 0; i < pendingLen; i++)
            fileLines += pending[i] == '\n';
        const size_t size = f.size();
        f.close();
        pendingLen = 0;
        rotateIfNeeded(size);
    }

    void formatLine(const Item &it, char *out, size_t n, size_t &len)
    {
        char when[24];
        if (it.wall > 1700000000)
        {
            struct tm tm;
            localtime_r(&it.wall, &tm);
            strftime(when, sizeof(when), "%Y-%m-%d %H:%M:%S", &tm);
        }
        else
        {
            strlcpy(when, "-------------------", sizeof(when)); // clock not set yet
        }
        const int w = snprintf(out, n, "%s %6lu.%03lu %c %s\n", when, static_cast<unsigned long>(it.ms / 1000),
                               static_cast<unsigned long>(it.ms % 1000), "DIWE"[it.level & 3], it.text);
        len = w < 0 ? 0 : (static_cast<size_t>(w) >= n ? n - 1 : static_cast<size_t>(w));
    }

    void handleItem(const Item &it)
    {
        char line[TEXT_MAX + 48];
        size_t len;
        formatLine(it, line, sizeof(line), len);
        // Only write a line if it fits completely; a half-written line would corrupt the next one.
        if (serialSkipped && Serial.availableForWrite() > 120)
        {
            Serial.printf("(%u line(s) not shown here, the serial buffer was full; see 'log')\n",
                          static_cast<unsigned>(serialSkipped));
            serialSkipped = 0;
        }
        if (Serial.availableForWrite() >= static_cast<int>(len))
            Serial.write(reinterpret_cast<const uint8_t *>(line), len);
        else
            serialSkipped++;

        if (it.level < static_cast<uint8_t>(LogLevel::Info))
            return; // debug lines are never saved
        if (pendingLen + len > PENDING_MAX)
            writePending();
        memcpy(pending + pendingLen, line, len);
        pendingLen += len;
        if (it.level >= static_cast<uint8_t>(LogLevel::Warn))
            writePending(); // do not lose the lines leading up to a fault
    }

    // ---- serial commands ------------------------------------------------------

    void dumpFile(const char *path)
    {
        File f = LittleFS.open(path, "r");
        if (!f)
            return;
        Serial.printf("--- %s (%u bytes) ---\n", path, static_cast<unsigned>(f.size()));
        uint8_t buf[128];
        int n;
        while ((n = f.read(buf, sizeof(buf))) > 0)
            Serial.write(buf, n);
        f.close();
    }

    void runCommand(const char *c)
    {
        if (strcmp(c, "log") == 0)
        {
            writePending();
            Serial.setTxTimeoutMs(1500); // wait for the host while dumping, so nothing is dropped
            Serial.println("=== saved log begin ===");
            dumpFile(LOG_OLD);
            dumpFile(LOG_FILE);
            Serial.println("=== saved log end ===");
            Serial.setTxTimeoutMs(0);
        }
        else if (strcmp(c, "logclear") == 0)
        {
            pendingLen = 0;
            LittleFS.remove(LOG_OLD);
            LittleFS.remove(LOG_FILE);
            fileLines = 0;
            oldLines = 0;
            Serial.println("saved log deleted");
            logWrite(LogLevel::Info, "LOG", "saved log cleared from the serial console");
        }
        else if (strcmp(c, "status") == 0)
        {
            statusRequested = true;
        }
        else if (strcmp(c, "reboot") == 0)
        {
            logWrite(LogLevel::Info, "LOG", "reboot requested from the serial console");
            Preferences p;
            p.begin("log", false);
            p.putBool("clean", true);
            p.end();
            vTaskDelay(pdMS_TO_TICKS(150)); // let the line above reach the queue's consumer path
            Item it;
            while (xQueueReceive(queue, &it, 0) == pdTRUE)
                handleItem(it);
            writePending();
            ESP.restart();
        }
        else if (strcmp(c, "help") == 0 || c[0] != '\0')
        {
            Serial.println("commands: help | log | logclear | status | reboot");
        }
    }

    void pollSerial()
    {
        while (Serial.available())
        {
            const int c = Serial.read();
            if (c == '\n' || c == '\r')
            {
                if (cmdLen)
                {
                    cmd[cmdLen] = '\0';
                    cmdLen = 0;
                    runCommand(cmd);
                }
            }
            else if (cmdLen < sizeof(cmd) - 1)
            {
                cmd[cmdLen++] = static_cast<char>(c);
            }
        }
    }

    // ---- task -----------------------------------------------------------------

    void logTask(void *)
    {
        Item it;
        for (;;)
        {
            if (xQueueReceive(queue, &it, pdMS_TO_TICKS(100)) == pdTRUE)
            {
                do
                {
                    handleItem(it);
                } while (xQueueReceive(queue, &it, 0) == pdTRUE);
            }

            if (dropped)
            {
                const uint32_t d = dropped;
                dropped = 0;
                Item w{};
                w.level = static_cast<uint8_t>(LogLevel::Warn);
                w.ms = millis();
                w.wall = time(nullptr);
                snprintf(w.text, TEXT_MAX, "LOG: %u log lines were dropped (queue full)", static_cast<unsigned>(d));
                handleItem(w);
            }

            pollSerial();

            if (clearRequested)
            {
                // requested by the companion app; done here so it never races with a write
                clearRequested = false;
                pendingLen = 0;
                LittleFS.remove(LOG_OLD);
                LittleFS.remove(LOG_FILE);
                fileLines = 0;
                oldLines = 0;
                logWrite(LogLevel::Info, "LOG", "saved log cleared from the companion app");
            }

            if (flushWanted != flushDone || (pendingLen && millis() - lastFlushMs >= LOG_FLUSH_MS))
            {
                const uint32_t target = flushWanted;
                writePending();
                flushDone = target;
            }
        }
    }

    // Capture log_e()/ESP_LOGx output from the Arduino core and ESP-IDF components.
    int espLogHook(const char *fmt, va_list args)
    {
        char buf[200];
        const int n = vsnprintf(buf, sizeof(buf), fmt, args);
        if (n <= 0)
            return n;
        size_t len = strnlen(buf, sizeof(buf));
        while (len && (buf[len - 1] == '\n' || buf[len - 1] == '\r'))
            buf[--len] = '\0';
        if (!len)
            return n;
        LogLevel lv = LogLevel::Info;
        if (strstr(buf, "[E]") || strstr(buf, "E ("))
            lv = LogLevel::Error;
        else if (strstr(buf, "[W]") || strstr(buf, "W ("))
            lv = LogLevel::Warn;
        logWrite(lv, "SYS", "%s", buf);
        return n;
    }
}

void logWrite(LogLevel level, const char *tag, const char *fmt, ...)
{
    Item it;
    it.level = static_cast<uint8_t>(level);
    it.ms = millis();
    it.wall = time(nullptr);
    int o = snprintf(it.text, TEXT_MAX, "%s: ", tag);
    if (o < 0)
        o = 0;
    if (o >= static_cast<int>(TEXT_MAX))
        o = TEXT_MAX - 1;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(it.text + o, TEXT_MAX - o, fmt, ap);
    va_end(ap);
    for (char *p = it.text; *p; ++p)
        if (*p == '\n' || *p == '\r')
            *p = ' ';

    if (!queue)
    {
        Serial.println(it.text); // before loggerBegin()
        return;
    }
    if (xQueueSend(queue, &it, 0) != pdTRUE)
        dropped = dropped + 1;
}

void loggerBegin()
{
    if (queue)
        return;

    Serial.setTxTimeoutMs(0); // never stall on a missing USB host; flash logging must not depend on it
    fsOk = LittleFS.begin(true);
    if (fsOk)
    {
        fileLines = countLines(LOG_FILE);
        oldLines = countLines(LOG_OLD);
    }

    Preferences p;
    p.begin("log", false);
    const uint32_t bootNo = p.getUInt("boots", 0) + 1;
    p.putUInt("boots", bootNo);
    const bool wasClean = p.getBool("clean", true);
    p.putBool("clean", false); // set true again only on a deliberate sleep or restart
    p.end();
    prevSessionClean = wasClean;

    resetReason = esp_reset_reason();
    queue = xQueueCreate(QUEUE_DEPTH, sizeof(Item));
    xTaskCreate(logTask, "janis_log", 6144, nullptr, 1, nullptr);
    esp_log_set_vprintf(espLogHook);

    logWrite(reasonIsAbnormal(resetReason) ? LogLevel::Warn : LogLevel::Info, "BOOT",
             "==== boot #%u, reset reason: %s ====", static_cast<unsigned>(bootNo), reasonText(resetReason));
    logWrite(LogLevel::Info, "BOOT", "firmware %s, built %s %s", FIRMWARE_VERSION, __DATE__, __TIME__);
    if (!wasClean)
        logWrite(LogLevel::Warn, "BOOT",
                 "previous session did not end cleanly (crash, reset or power lost while running)");
    logWrite(LogLevel::Info, "BOOT", "heap free %u, PSRAM free %u, log storage %s (%u of %u bytes used)",
             static_cast<unsigned>(ESP.getFreeHeap()), static_cast<unsigned>(ESP.getFreePsram()),
             fsOk ? "ok" : "UNAVAILABLE", static_cast<unsigned>(fsOk ? LittleFS.usedBytes() : 0),
             static_cast<unsigned>(fsOk ? LittleFS.totalBytes() : 0));
    if (!fsOk)
        logWrite(LogLevel::Error, "LOG", "LittleFS mount failed; logs will not be saved");
}

void loggerFlush()
{
    if (!queue)
        return;
    flushWanted = flushWanted + 1;
    const uint32_t want = flushWanted;
    const uint32_t start = millis();
    while (static_cast<int32_t>(flushDone - want) < 0 && millis() - start < 1500)
        delay(5);
}

void loggerMarkCleanShutdown()
{
    Preferences p;
    p.begin("log", false);
    p.putBool("clean", true);
    p.end();
    loggerFlush();
}

bool loggerTakeStatusRequest()
{
    if (!statusRequested)
        return false;
    statusRequested = false;
    return true;
}

void loggerStorageInfo(size_t &used, size_t &total)
{
    used = fsOk ? LittleFS.usedBytes() : 0;
    total = fsOk ? LittleFS.totalBytes() : 0;
}

const char *loggerResetReasonText() { return reasonText(resetReason); }

void loggerClear() { clearRequested = true; }
uint32_t loggerLineCount() { return fileLines + oldLines; }
uint8_t loggerResetReasonCode() { return static_cast<uint8_t>(resetReason); }
bool loggerPreviousWasClean() { return prevSessionClean; }
const char *loggerFilePath(int index) { return index == 0 ? LOG_OLD : LOG_FILE; }
