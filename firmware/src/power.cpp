#include "power.h"
#include "settings.h"
#include "config.h"
#include "display.h"
#include "logger.h"
#include <Wire.h>
#include <driver/rtc_io.h>
#include <esp_sleep.h>

namespace
{
    int percent = -1;
    uint32_t lastSampleMs = 0;

#if BATTERY_SOURCE == 1
    // Open-circuit LiPo voltage (mV) to state of charge. Under load the cell
    // sags, so this reads a little low while the radio is busy.
    int lipoPercent(int mv)
    {
        static const int16_t curve[][2] = {
            {4150, 100}, {4050, 90}, {3950, 80}, {3870, 70}, {3800, 60}, {3750, 50},
            {3710, 40},  {3680, 30}, {3640, 20}, {3580, 10}, {3450, 5},  {3300, 0}};
        const int n = sizeof(curve) / sizeof(curve[0]);
        if (mv >= curve[0][0])
            return 100;
        for (int i = 1; i < n; i++)
        {
            if (mv >= curve[i][0])
            {
                const long span = curve[i - 1][0] - curve[i][0];
                const long frac = mv - curve[i][0];
                return curve[i][1] + (curve[i - 1][1] - curve[i][1]) * frac / span;
            }
        }
        return 0;
    }
#endif

    int readBattery()
    {
#if BATTERY_SOURCE == 1
        long sum = 0;
        for (int i = 0; i < 8; i++)
            sum += analogReadMilliVolts(PIN_BAT_ADC);
        const int mv = static_cast<int>((sum / 8) * BAT_DIVIDER);
        return lipoPercent(mv);
#elif BATTERY_SOURCE == 2
        // MAX17048: register 0x04 (SOC), high byte is whole percent.
        Wire.beginTransmission(0x36);
        Wire.write(0x04);
        if (Wire.endTransmission(false) != 0)
            return -1;
        if (Wire.requestFrom(0x36, 2) != 2)
            return -1;
        const int hi = Wire.read();
        Wire.read();
        return constrain(hi, 0, 100);
#else
        return -1;
#endif
    }
}

void powerBegin()
{
    if (PIN_LED >= 0)
    {
        pinMode(PIN_LED, OUTPUT);
        digitalWrite(PIN_LED, LOW);
    }
    if (PIN_CHG_STATUS >= 0)
        pinMode(PIN_CHG_STATUS, INPUT_PULLUP);
    if (PIN_LCD_PWR >= 0)
    {
        pinMode(PIN_LCD_PWR, OUTPUT);
        digitalWrite(PIN_LCD_PWR, LOW); // P-FET on
    }
#if BATTERY_SOURCE == 1
    analogSetPinAttenuation(PIN_BAT_ADC, ADC_11db);
#elif BATTERY_SOURCE == 2
    Wire.begin(PIN_I2C_SDA, PIN_I2C_SCL);
#endif
    percent = readBattery();
    lastSampleMs = millis();
}

void powerPoll()
{
    if (millis() - lastSampleMs < 10000)
        return;
    lastSampleMs = millis();
    const int p = readBattery();
    if (p < 0 || percent < 0)
        percent = p;
    else
        percent = (percent * 3 + p + 2) / 4; // light smoothing against load sag
}

int batteryPercent() { return percent; }

bool batteryCharging()
{
    return PIN_CHG_STATUS >= 0 && digitalRead(PIN_CHG_STATUS) == LOW;
}

void ledSet(bool on)
{
    if (PIN_LED >= 0)
        digitalWrite(PIN_LED, on ? HIGH : LOW);
}

void enterDeepSleep()
{
    settingsFlush();
    LOGI("POWER", "entering deep sleep (battery %d%%)", percent);
    loggerMarkCleanShutdown();
    ledSet(false);
    lcd.setBrightness(0);
    lcd.sleep();
    if (PIN_LCD_PWR >= 0)
    {
        digitalWrite(PIN_LCD_PWR, HIGH); // P-FET off
        gpio_hold_en(static_cast<gpio_num_t>(PIN_LCD_PWR));
    }

    // Wait for every button to be released so we do not wake immediately.
    const int pins[] = {PIN_BTN_UP, PIN_BTN_DOWN, PIN_BTN_LEFT, PIN_BTN_RIGHT,
                        PIN_BTN_OK};
    bool anyDown = true;
    while (anyDown)
    {
        anyDown = false;
        for (int p : pins)
            anyDown |= digitalRead(p) == LOW;
        delay(20);
    }

    // Keep the RTC pull-up alive on the wake pin during deep sleep.
    const gpio_num_t wake = static_cast<gpio_num_t>(PIN_BTN_OK);
    rtc_gpio_init(wake);
    rtc_gpio_set_direction(wake, RTC_GPIO_MODE_INPUT_ONLY);
    rtc_gpio_pullup_en(wake);
    rtc_gpio_pulldown_dis(wake);
    esp_sleep_pd_config(ESP_PD_DOMAIN_RTC_PERIPH, ESP_PD_OPTION_ON);
    esp_sleep_enable_ext1_wakeup(1ULL << PIN_BTN_OK, ESP_EXT1_WAKEUP_ANY_LOW);
    esp_deep_sleep_start();
}
