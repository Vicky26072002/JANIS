// =============================================================================
//  AVJ_JANIS - hardware and behaviour configuration
//  Everything board-specific lives here. Change pins here, nowhere else.
// =============================================================================
#pragma once

#define DEVICE_NAME "JANIS" // BLE name shown in the Chronos app
#define DEVICE_TAGLINE "Journey Assistance and Navigation Interface"
#define FIRMWARE_VERSION "0.3"

// ---- Display ---------------------------------------------------------------
// 0 = ST7735 1.44" 128x128      1 = ST7789 240x280 (UI is scaled up to fit)
#define DISPLAY_TYPE 0

#define PIN_LCD_SCK 12
#define PIN_LCD_MOSI 11
#define PIN_LCD_CS 10
#define PIN_LCD_DC 13
#define PIN_LCD_RST 14
#define PIN_LCD_BL 38  // backlight PWM (drive through a transistor on a custom PCB)
#define PIN_LCD_PWR -1 // P-FET gate for LCD supply, active LOW. -1 = not fitted

// ST7735 1.44" modules differ. If the picture is shifted by a pixel or two,
// tune the offsets; if red and blue are swapped, flip LCD_BGR; if colours are
// negative, flip LCD_INVERT.
#define LCD_OFFSET_X 2
#define LCD_OFFSET_Y 1
#define LCD_BGR true
#define LCD_INVERT false
#define LCD_ROTATION 2 // 0..3, quarter turns (2 = 180 deg, display mounted upside down)
#define LCD_SPI_HZ 27000000

// ---- Buttons (active LOW, internal pull-ups, all RTC-capable GPIOs) --------
#define PIN_BTN_UP 4
#define PIN_BTN_DOWN 5
#define PIN_BTN_LEFT 6
#define PIN_BTN_RIGHT 7
#define PIN_BTN_OK 17 // centre of the D-pad; also wakes the device from deep sleep
// Five switches in a D-pad layout. Back and Menu are long presses (see the README).

// ---- Alert LED -------------------------------------------------------------
#define PIN_LED 40 // active HIGH. -1 = not fitted

// ---- Battery ---------------------------------------------------------------
// 0 = none (shows "--")
// 1 = ADC through a 1:2 divider (two equal resistors, e.g. 100k + 100k)
// 2 = MAX17048 fuel gauge on I2C
#define BATTERY_SOURCE 0
#define PIN_BAT_ADC 1
#define BAT_DIVIDER 2.0f
#define PIN_I2C_SDA 8
#define PIN_I2C_SCL 9
#define PIN_CHG_STATUS -1 // charger STAT pin, LOW while charging. -1 = not fitted

// ---- Behaviour -------------------------------------------------------------
#define DEFAULT_BRIGHTNESS 200   // 0..255
#define DIM_AFTER_MS 20000       // idle time before dimming (not while navigating)
#define SCREEN_OFF_AFTER_MS 60000 // idle time before backlight off
#define BANNER_MS 5000           // how long a message banner stays
#define TURN_ALERT_M 150         // LED + highlight when next turn is closer than this
#define LONG_PRESS_MS 800
#define REPEAT_DELAY_MS 450
#define REPEAT_RATE_MS 180
