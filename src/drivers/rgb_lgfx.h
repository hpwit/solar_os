#pragma once

/*
 * ESP32-S3 parallel RGB panel driver built on the locally modified LovyanGFX
 * Bus_RGB/Panel_RGB (components/lovyangfx): two RGB565 frame buffers in PSRAM,
 * scanned out through internal line buffers, swapped at VSYNC by show().
 *
 * Two users share the panel:
 *  - the SolarOS display stack (u8g2 mono canvas, set_colors, present_frame);
 *  - a "script surface": a foreground program (the asm app) that draws
 *    straight into the back frame buffer and calls show(), exactly like the
 *    MaTouch sketches did with led16/show16() (asm: display/updateDisplay()). While the surface is acquired
 *    the SolarOS presents are dropped; releasing it repaints the terminal.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "solar_os_display_surface.h"
#include "u8g2.h"

#ifdef __cplusplus
extern "C" {
#endif

#define RGB_LGFX_MAX_WIDTH 800U
#define RGB_LGFX_MAX_HEIGHT 480U

typedef struct {
    uint16_t width;
    uint16_t height;
    uint32_t pclk_hz;
    int8_t data_pins[16]; /* B0..B4, G0..G5, R0..R4 */
    int8_t pin_henable;
    int8_t pin_vsync;
    int8_t pin_hsync;
    int8_t pin_pclk;
    uint8_t hsync_front_porch;
    uint8_t hsync_pulse_width;
    uint8_t hsync_back_porch;
    uint8_t vsync_front_porch;
    uint8_t vsync_pulse_width;
    uint8_t vsync_back_porch;
    bool hsync_polarity;
    bool vsync_polarity;
    bool pclk_idle_high;
    /* Optional CH422G expander (backlight, LCD/touch reset). Empty = none. */
    const char *expander_i2c_bus;
    int8_t touch_int_pin; /* GT911 INT, held low during reset to pick 0x5D */
    uint8_t expander_on_value;
    uint8_t backlight_bit;
    /* Or a GPIO for the backlight (MaTouch 5": GPIO 10, low = on); -1: none */
    int8_t backlight_pin;
    bool backlight_active_low;
    const u8g2_cb_t *rotation;
} rgb_lgfx_config_t;

typedef struct rgb_lgfx rgb_lgfx_t;

esp_err_t rgb_lgfx_init(const rgb_lgfx_config_t *config, rgb_lgfx_t **out);
void rgb_lgfx_deinit(rgb_lgfx_t *display);
u8g2_t *rgb_lgfx_get_u8g2(rgb_lgfx_t *display);
uint16_t rgb_lgfx_width(const rgb_lgfx_t *display);
uint16_t rgb_lgfx_height(const rgb_lgfx_t *display);
esp_err_t rgb_lgfx_set_colors(rgb_lgfx_t *display,
                              uint32_t foreground_rgb888,
                              uint32_t background_rgb888);
esp_err_t rgb_lgfx_present_frame(rgb_lgfx_t *display,
                                 const solar_os_display_raster_t *frame);
esp_err_t rgb_lgfx_present_surface(rgb_lgfx_t *display,
                                   const solar_os_display_surface_t *surface);
esp_err_t rgb_lgfx_present_mono_xbm(rgb_lgfx_t *display,
                                    const uint8_t *bitmap,
                                    size_t bitmap_size,
                                    uint16_t x,
                                    uint16_t y,
                                    uint16_t width,
                                    uint16_t height,
                                    uint16_t stride,
                                    bool palette_inverted);
esp_err_t rgb_lgfx_set_power_save(rgb_lgfx_t *display, bool enabled);
esp_err_t rgb_lgfx_set_backlight(rgb_lgfx_t *display, uint8_t percent);
uint8_t rgb_lgfx_get_backlight(const rgb_lgfx_t *display);

/* Single buffering for the SolarOS canvas: drawn straight into the buffer on
 * screen, only the pixel rows that changed, no swap and no wait for VSYNC.
 * With solar_os_display_scroll_hint() a scrolled area is moved by the
 * panel's scroll window and only its new lines are drawn. Off: both buffers
 * again (one full redraw). An app turns it on while it is in front (the
 * editor). */
void rgb_lgfx_set_single_buffer(rgb_lgfx_t *display, bool on);
bool rgb_lgfx_single_buffer(const rgb_lgfx_t *display);

/* The display registered as the board's primary panel, or NULL. */
rgb_lgfx_t *rgb_lgfx_primary(void);

/* ---- script surface (direct frame buffer access) ---- */
esp_err_t rgb_lgfx_surface_acquire(rgb_lgfx_t *display);
/* Restores pixel size 1 and scroll 0, then repaints the SolarOS canvas. */
void rgb_lgfx_surface_release(rgb_lgfx_t *display);
bool rgb_lgfx_surface_acquired(const rgb_lgfx_t *display);
/* Address of the back-buffer pointer; it changes at every show(). */
uint16_t **rgb_lgfx_surface_back_buffer_slot(rgb_lgfx_t *display);
/* Native (little-endian) RGB565 in the frame buffers while on, instead of
 * LovyanGFX's byte-swapped pixels: only the data pins' routing changes.
 * For a surface user writing native pixels; off again before releasing. */
void rgb_lgfx_surface_set_native_order(rgb_lgfx_t *display, bool native);
/* show(), then the new back buffer starts as a copy of what is now on
 * screen: a program that only redraws what changed keeps one frame. */
void rgb_lgfx_surface_show_keep(rgb_lgfx_t *display);
/* Physical row stride in pixels (the panel width). */
uint32_t rgb_lgfx_surface_stride(const rgb_lgfx_t *display);
/* Swap buffers at the next VSYNC; blocks until the swap happened. With double
 * buffering off, nothing to swap: returns at once. */
void rgb_lgfx_surface_show(rgb_lgfx_t *display);
/* A script's choice (setDoubleBuffer()): off draws straight on screen
 * (display, the text, the triangles), on (the default) draws into the hidden
 * buffer, which starts as a copy of the screen. Back on when released. */
void rgb_lgfx_surface_set_double_buffer(rgb_lgfx_t *display, bool on);
/* Largest divider of setResolution(): 800 / 5 = 160, 480 / 5 = 96. */
#define RGB_LGFX_MAX_DIVIDER 5
/* Logical resolution panel width / div_x by panel height / div_y: every
 * logical pixel is shown as div_x x div_y panel pixels. Only the driver's
 * modes: n x n (n 1..RGB_LGFX_MAX_DIVIDER) and 3 x 1; anything else is
 * refused (a warning, nothing changes). Clears both buffers and resets the
 * scroll. Rows keep the full panel stride. */
void rgb_lgfx_surface_set_resolution(rgb_lgfx_t *display, int div_x, int div_y,
                                     uint32_t *logical_width,
                                     uint32_t *logical_height);
/* A 400 x 240 window in the middle of the 800 x 480 panel, each pixel shown
 * once, black around it: the line interrupt reads 400 pixels of the 240 rows
 * and nothing else. The script draws at the top left of the frame buffer. */
void rgb_lgfx_surface_set_window(rgb_lgfx_t *display, uint32_t *logical_width,
                                 uint32_t *logical_height);
/* Each logical pixel shown as size x size panel pixels (1..5); 7 is the
 * 400 x 240 window (set_window()); 6 is 3 x 1
 * (keyboard5inch's 266 x 480). Same as set_resolution(size, size). */
void rgb_lgfx_surface_set_pixel_size(rgb_lgfx_t *display, int size,
                                     uint32_t *logical_width,
                                     uint32_t *logical_height);
/* Hardware vertical scroll offset in lines (Bus_RGB::offset). */
uint16_t *rgb_lgfx_surface_scroll_slot(rgb_lgfx_t *display);
void rgb_lgfx_surface_clear(rgb_lgfx_t *display);
/* LovyanGFX drawing into the back buffer (swapped RGB565 colours). */
void rgb_lgfx_surface_fill_triangle(rgb_lgfx_t *display,
                                    int x0, int y0, int x1, int y1,
                                    int x2, int y2, uint16_t color);
/* Prints text with ANSI SGR colours (30-37, 40-47, 38;2;r;g;b, bold,
 * underline), scrolling the panel with the hardware offset like the
 * keyboard5inch editor did. */
void rgb_lgfx_surface_print_ansi(rgb_lgfx_t *display, const char *text);
/* Console form for scripts that do not drive updateDisplay(): prints, shows the
 * result at once and keeps both frame buffers holding the same text. */
void rgb_lgfx_surface_print_ansi_now(rgb_lgfx_t *display, const char *text);
void rgb_lgfx_surface_reset_text(rgb_lgfx_t *display);
/* Where the next printed text goes, in logical pixels (top-left of the
 * character), without touching the frame buffer. */
void rgb_lgfx_surface_set_text_cursor(rgb_lgfx_t *display, int x, int y);

#ifdef __cplusplus
}
#endif
