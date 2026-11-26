// Display driver setup (LovyanGFX). One off-screen 128x128 canvas is drawn each
// frame and pushed in a single transfer, so the screen never flickers.
#pragma once

#define LGFX_USE_V1
#include <LovyanGFX.hpp>
#include "config.h"

constexpr int UI_W = 128; // logical UI size; the canvas is always this big
constexpr int UI_H = 128;

class LGFX : public lgfx::LGFX_Device
{
#if DISPLAY_TYPE == 1
    lgfx::Panel_ST7789 _panel;
#else
    lgfx::Panel_ST7735S _panel;
#endif
    lgfx::Bus_SPI _bus;
    lgfx::Light_PWM _light;

public:
    LGFX()
    {
        {
            auto cfg = _bus.config();
            cfg.spi_host = SPI2_HOST;
            cfg.spi_mode = 0;
            cfg.freq_write = LCD_SPI_HZ;
            cfg.freq_read = 8000000;
            cfg.spi_3wire = false;
            cfg.use_lock = true;
            cfg.dma_channel = SPI_DMA_CH_AUTO;
            cfg.pin_sclk = PIN_LCD_SCK;
            cfg.pin_mosi = PIN_LCD_MOSI;
            cfg.pin_miso = -1;
            cfg.pin_dc = PIN_LCD_DC;
            _bus.config(cfg);
            _panel.setBus(&_bus);
        }
        {
            auto cfg = _panel.config();
            cfg.pin_cs = PIN_LCD_CS;
            cfg.pin_rst = PIN_LCD_RST;
            cfg.pin_busy = -1;
#if DISPLAY_TYPE == 1
            cfg.panel_width = 240;
            cfg.panel_height = 280;
            cfg.memory_width = 240;
            cfg.memory_height = 320;
            cfg.offset_x = 0;
            cfg.offset_y = 20;
            cfg.invert = true;
            cfg.rgb_order = false;
#else
            cfg.panel_width = 128;
            cfg.panel_height = 128;
            cfg.memory_width = 132;
            cfg.memory_height = 132;
            cfg.offset_x = LCD_OFFSET_X;
            cfg.offset_y = LCD_OFFSET_Y;
            cfg.invert = LCD_INVERT;
            cfg.rgb_order = !LCD_BGR;
#endif
            cfg.offset_rotation = 0;
            cfg.readable = false;
            cfg.bus_shared = false;
            _panel.config(cfg);
        }
        {
            auto cfg = _light.config();
            cfg.pin_bl = PIN_LCD_BL;
            cfg.invert = false;
            cfg.freq = 12000;
            cfg.pwm_channel = 7;
            _light.config(cfg);
            _panel.setLight(&_light);
        }
        setPanel(&_panel);
    }
};

extern LGFX lcd;
extern LGFX_Sprite canvas;

void displayBegin();
void displayPush(); // send the canvas to the panel (scaled if the panel is larger)
