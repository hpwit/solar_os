#include "rgb_lgfx.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "driver/gpio.h"
#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "sdkconfig.h"
#if CONFIG_PM_ENABLE
#include "esp_pm.h"
#endif
extern "C" {
#include "solar_os_board.h"
#include "solar_os_buses.h"
#include "solar_os_display.h"
}

#include <new>

#define LGFX_USE_V1
#include <LovyanGFX.hpp>
#include <lgfx/v1/platforms/esp32s3/Bus_RGB.hpp>
#include <lgfx/v1/platforms/esp32s3/Panel_RGB.hpp>

#ifndef PROGMEM
#define PROGMEM
#endif
using lgfx::GFXfont;
using lgfx::GFXglyph;
#include "rgb_lgfx_courier_new_8pt7b.h"

static const char *TAG = "rgb_lgfx";

/* Core of the panel's scan-out interrupts. Upstream SolarOS runs the USB
 * host (and its critical sections) and Wi-Fi on core 0; a board moves the
 * panel away from them with 1. */
#ifndef SOLAR_OS_BOARD_RGB_ISR_CORE
#define SOLAR_OS_BOARD_RGB_ISR_CORE 0
#endif
#define RGB_LGFX_STATUS_ICONS_MAX 12
/* 0 ignores the status band, icon and text span hints (plain terminal).
 * Upstream SolarOS sends none of them: off, and the 14 KB of icon tables
 * (internal RAM) left out. */
#ifndef RGB_LGFX_COLOUR_HINTS
#define RGB_LGFX_COLOUR_HINTS 0
#endif
#if RGB_LGFX_COLOUR_HINTS
#include "rgb_lgfx_status_icons.inc"
#else
#define SOLAR_OS_STATUS_ICON_COUNT 0
#endif
/* Every token of a VS Code style highlighted screen is a span. */
#define RGB_LGFX_TEXT_SPANS_MAX 1024
#define RGB_LGFX_TILE_ROWS_MAX ((RGB_LGFX_MAX_HEIGHT + 7) / 8)

/* A coloured text span (syntax highlighting): ink pixels inside take `color`. */
typedef struct {
    int16_t x;
    int16_t y;
    int16_t w;
    int16_t h;
    uint16_t color; /* byte-swapped RGB565 */
} text_span_t;

/* Status bar band colours (the terminal reports the band height): a
 * left-to-right gradient for the bar, one colour for its icons and text. */
#ifndef SOLAR_OS_BOARD_RGB_BOUNCE_LINES
#define SOLAR_OS_BOARD_RGB_BOUNCE_LINES 10
#endif
#ifndef SOLAR_OS_BOARD_RGB_STATUS_LEFT_RGB888
#define SOLAR_OS_BOARD_RGB_STATUS_LEFT_RGB888 0x00695CU
#endif
#ifndef SOLAR_OS_BOARD_RGB_STATUS_MID_RGB888
#define SOLAR_OS_BOARD_RGB_STATUS_MID_RGB888 SOLAR_OS_BOARD_RGB_STATUS_LEFT_RGB888
#endif
#ifndef SOLAR_OS_BOARD_RGB_STATUS_RIGHT_RGB888
#define SOLAR_OS_BOARD_RGB_STATUS_RIGHT_RGB888 0x2E7D32U
#endif
#ifndef SOLAR_OS_BOARD_RGB_STATUS_TEXT_RGB888
#define SOLAR_OS_BOARD_RGB_STATUS_TEXT_RGB888 0xFFD54FU
#endif

/* CH422G (Waveshare-style S3 7" boards): 0x24 selects the mode, 0x38 writes
 * the EXIO0..7 outputs. EXIO1 = touch reset, EXIO2 = backlight,
 * EXIO3 = LCD reset, EXIO4 = SD CS, EXIO5 = USB select. */
#define CH422G_ADDR_MODE 0x24
#define CH422G_ADDR_OUTPUT 0x38
#define CH422G_MODE_OUTPUT 0x01
#define CH422G_TOUCH_RESET_BIT 0x02

namespace {

class RgbLgfxDevice : public lgfx::LGFX_Device {
public:
    lgfx::Bus_RGB bus;
    lgfx::Panel_RGB panel;

    explicit RgbLgfxDevice(const rgb_lgfx_config_t &c)
    {
        {
            auto cfg = panel.config();
            cfg.memory_width = c.width;
            cfg.panel_width = c.width;
            cfg.memory_height = c.height;
            cfg.panel_height = c.height;
            cfg.offset_x = 0;
            cfg.offset_y = 0;
            panel.config(cfg);
        }
        {
            auto cfg = panel.config_detail();
            cfg.use_psram = 1;
            panel.config_detail(cfg);
        }
        {
            auto cfg = bus.config();
            cfg.panel = &panel;
            for (int i = 0; i < 16; i++) {
                cfg.pin_data[i] = c.data_pins[i];
            }
            cfg.pin_henable = c.pin_henable;
            cfg.pin_vsync = c.pin_vsync;
            cfg.pin_hsync = c.pin_hsync;
            cfg.pin_pclk = c.pin_pclk;
            cfg.freq_write = c.pclk_hz;
            cfg.hsync_polarity = c.hsync_polarity;
            cfg.hsync_front_porch = c.hsync_front_porch;
            cfg.hsync_pulse_width = c.hsync_pulse_width;
            cfg.hsync_back_porch = c.hsync_back_porch;
            cfg.vsync_polarity = c.vsync_polarity;
            cfg.vsync_front_porch = c.vsync_front_porch;
            cfg.vsync_pulse_width = c.vsync_pulse_width;
            cfg.vsync_back_porch = c.vsync_back_porch;
            cfg.pclk_idle_high = c.pclk_idle_high;
            bus.config(cfg);
        }
        /* Bounce buffers for every pixel size, as in the MaTouch examples'
         * tuned path: the direct PSRAM scan-out shakes under SolarOS load. */
        bus.bounce_only = true;
        /* Bounce ring: SOLAR_OS_BOARD_RGB_BOUNCE_LINES buffers (must divide
         * the panel height), all filled from the new frame in the VSYNC
         * interrupt before each frame starts (bounce_prefill). */
        bus.bounce_lines = SOLAR_OS_BOARD_RGB_BOUNCE_LINES;
        bus.bounce_prefill = true;
        panel.setBus(&bus);
        setPanel(&panel);
    }
};

/* ANSI text state, as in the keyboard5inch editor. */
struct AnsiState {
    uint16_t fg = TFT_WHITE;
    uint16_t bg = TFT_BLACK;
    bool bold = false;
    bool underline = false;
    bool rgbcolor = false;
    bool code38 = false;
    uint8_t rgb[3] = {0, 0, 0};
    uint8_t index = 0;
};

} // namespace

struct rgb_lgfx {
    RgbLgfxDevice *lcd;
    rgb_lgfx_config_t config;
    char expander_bus[24];
    u8g2_t u8g2;
    u8x8_display_info_t display_info;
    uint8_t *canvas;
    size_t canvas_size;
    uint16_t tile_width;
    uint16_t tile_height;
    uint8_t *shadow[2];
    bool shadow_valid[2];
    /* Status bar band: height reported by the terminal, height each frame
     * buffer was rendered with, and its colours (byte-swapped RGB565). */
    volatile uint16_t band_height;
    uint16_t band_rendered[2];
    uint16_t band_ink[RGB_LGFX_MAX_WIDTH];
    uint16_t band_paper;
    /* Colour status icons reported by the terminal for the band. */
    struct {
        uint8_t icon;
        uint8_t dimmed;
        int16_t x;
        int16_t width;
    } icons[RGB_LGFX_STATUS_ICONS_MAX];
    volatile uint8_t icon_count;
    /* Built by the hints during a status bar draw, applied on commit. */
    struct {
        uint8_t icon;
        uint8_t dimmed;
        int16_t x;
        int16_t width;
    } icons_pending[RGB_LGFX_STATUS_ICONS_MAX];
    uint8_t icons_pending_count;
    uint32_t icon_sig_rendered[2];
    /* Coloured text spans: built in `pending`, swapped in on commit.
     * span_sig: per tile row, a signature of the committed spans covering
     * it; span_sig_rendered: what each frame buffer was drawn with. */
    text_span_t spans[RGB_LGFX_TEXT_SPANS_MAX];
    text_span_t pending[RGB_LGFX_TEXT_SPANS_MAX];
    uint16_t span_count;
    uint16_t pending_count;
    uint32_t span_sig[RGB_LGFX_TILE_ROWS_MAX];
    uint32_t span_sig_rendered[2][RGB_LGFX_TILE_ROWS_MAX];
    /* Boot splash sun (centre, disc radius; 0 = none). */
    int16_t logo_x;
    int16_t logo_y;
    int16_t logo_r;
    /* The sun rendered once (square of side logo_side, byte-swapped RGB565
     * over the background), for the radius/background it was made for. */
    uint16_t *logo_cache;
    int16_t logo_side;
    int16_t logo_cache_r;
    uint16_t logo_cache_bg;
    /* Panel rows touched by the last text print (bit per row). */
    uint8_t text_dirty[(RGB_LGFX_MAX_HEIGHT + 7) / 8];
    uint16_t fg_swapped;
    uint16_t bg_swapped;
    SemaphoreHandle_t lock;
    volatile bool surface;
    bool power_save;
    uint8_t backlight;
    uint16_t *back_buffer;
    int text_x;
    int text_y;
    uint32_t logical_width;
    uint32_t logical_height;
    esp_err_t last_error;
    /* Single buffering (see rgb_lgfx_set_single_buffer()): the canvas is drawn
     * into the buffer on screen, rows only where they changed. A scroll window
     * (Bus_RGB::setScrollWindow) lets a scrolled text area be redrawn by its
     * new lines only: logical row y in it lives in buffer row win_top +
     * (y - win_top + win_offset) % (win_bottom - win_top). */
    bool single;
    bool surface_single;
    bool win_reset_pending;
    int16_t win_top;
    int16_t win_bottom;
    int32_t win_offset;
    bool scroll_pending;
    int16_t scroll_y0;
    int16_t scroll_y1;
    int32_t scroll_dy;
    /* per pixel row: a signature of the colour spans over it, now and as
     * last drawn (logical rows) */
    uint32_t row_sig_new[RGB_LGFX_MAX_HEIGHT];
    uint32_t row_sig_shown[RGB_LGFX_MAX_HEIGHT];
    /* per pixel row: a fingerprint of its canvas pixels, now and as last
     * drawn (comparing these is what makes a scroll cheap to check) */
    uint32_t row_hash_new[RGB_LGFX_MAX_HEIGHT];
    uint32_t row_hash_shown[RGB_LGFX_MAX_HEIGHT];
#if CONFIG_PM_ENABLE
    esp_pm_lock_handle_t pm_cpu;
    esp_pm_lock_handle_t pm_sleep;
#endif
};

static rgb_lgfx_t *s_active;

static inline uint16_t swap16(uint16_t v)
{
    return (uint16_t)((v << 8) | (v >> 8));
}

static uint16_t rgb888_to_565(uint32_t rgb)
{
    return (uint16_t)(((rgb >> 8) & 0xf800U) | ((rgb >> 5) & 0x07e0U) |
                      ((rgb >> 3) & 0x001fU));
}

static inline size_t frame_pixels(const rgb_lgfx_t *d)
{
    return (size_t)d->config.width * d->config.height;
}

static inline int back_index(const rgb_lgfx_t *d)
{
    return d->lcd->bus._frame_buffer == d->lcd->bus.frame_buffers[0] ? 0 : 1;
}

static inline uint16_t *buffer_at(const rgb_lgfx_t *d, int index)
{
    return reinterpret_cast<uint16_t *>(d->lcd->bus.frame_buffers[index]);
}

/* Swap at VSYNC; afterwards LovyanGFX draws into the new back buffer. */
static void show_locked(rgb_lgfx_t *d)
{
    if (d->lcd->bus.single_buffer) {
        /* one buffer, already on screen: nothing to swap */
        d->back_buffer = reinterpret_cast<uint16_t *>(d->lcd->bus._frame_buffer);
        return;
    }
    d->lcd->bus.show();
    d->lcd->panel.resetWriteBuffer();
    d->back_buffer = reinterpret_cast<uint16_t *>(d->lcd->bus._frame_buffer);
}

/* ---------------------------------------------------------------- expander */

static esp_err_t expander_write(rgb_lgfx_t *d, uint8_t address, uint8_t value)
{
    if (d->expander_bus[0] == '\0') {
        return ESP_ERR_NOT_SUPPORTED;
    }
    return solar_os_bus_i2c_transmit(d->expander_bus, address, &value, 1);
}

static esp_err_t expander_outputs(rgb_lgfx_t *d, bool backlight)
{
    if (d->config.backlight_pin >= 0) {
        gpio_set_level((gpio_num_t)d->config.backlight_pin, backlight != d->config.backlight_active_low);
        if (d->expander_bus[0] == '\0') {
            return ESP_OK;
        }
    }
    uint8_t value = d->config.expander_on_value;
    if (!backlight) {
        value &= (uint8_t)~d->config.backlight_bit;
    }
    return expander_write(d, CH422G_ADDR_OUTPUT, value);
}

/* Backlight on, LCD out of reset, GT911 reset with INT low (address 0x5D). */
static void expander_power_up(rgb_lgfx_t *d)
{
    if (d->config.backlight_pin >= 0) {
        const gpio_num_t bl = (gpio_num_t)d->config.backlight_pin;
        gpio_reset_pin(bl);
        gpio_set_direction(bl, GPIO_MODE_OUTPUT);
        gpio_set_level(bl, !d->config.backlight_active_low);
    }
    if (d->expander_bus[0] == '\0') {
        return;
    }
    esp_err_t err = expander_write(d, CH422G_ADDR_MODE, CH422G_MODE_OUTPUT);
    if (err == ESP_OK) {
        err = expander_write(d, CH422G_ADDR_OUTPUT,
                             (uint8_t)(d->config.expander_on_value &
                                       ~CH422G_TOUCH_RESET_BIT));
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "CH422G on %s not answering (%s); keeping its defaults",
                 d->expander_bus, esp_err_to_name(err));
        return;
    }
    vTaskDelay(pdMS_TO_TICKS(100));
    const gpio_num_t irq = (gpio_num_t)d->config.touch_int_pin;
    if (d->config.touch_int_pin >= 0) {
        gpio_reset_pin(irq);
        gpio_set_direction(irq, GPIO_MODE_OUTPUT);
        gpio_set_level(irq, 0);
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    (void)expander_outputs(d, true);
    vTaskDelay(pdMS_TO_TICKS(200));
    if (d->config.touch_int_pin >= 0) {
        gpio_set_direction(irq, GPIO_MODE_INPUT);
    }
}

/* ------------------------------------------------------------ rendering */

/* Which frame buffers hold exactly the last surface present_surface() drew
 * (its row hashes still describe them). Anything else drawing into a buffer
 * goes through set_shadow_valid() and clears it. */
static bool s_surface_known[2];

static inline void set_shadow_valid(struct rgb_lgfx *d, int index, bool valid)
{
    d->shadow_valid[index] = valid;
    s_surface_known[index] = false;
}

static void fill_buffer(uint16_t *buffer, size_t pixels, uint16_t swapped)
{
    if ((swapped >> 8) == (swapped & 0xff)) {
        memset(buffer, swapped & 0xff, pixels * 2U);
        return;
    }
    for (size_t i = 0; i < pixels; i++) {
        buffer[i] = swapped;
    }
}

/* u8g2 vertical_top_lsb canvas: byte (tile_row * row_bytes + x) holds 8
 * pixels stacked vertically, least significant bit on top. */
static uint32_t status_icon_signature(const rgb_lgfx_t *d)
{
    uint32_t h = 2166136261U ^ d->icon_count;
    for (uint8_t i = 0; i < d->icon_count && i < RGB_LGFX_STATUS_ICONS_MAX; i++) {
        const uint32_t v = (uint32_t)d->icons[i].icon | ((uint32_t)d->icons[i].dimmed << 8) |
            ((uint32_t)(uint16_t)d->icons[i].x << 16);
        h = (h ^ v) * 16777619U ^ (uint32_t)d->icons[i].width;
    }
    return h;
}

/* Paint the colour icons over one band row (y < 16): the slot is reset to
 * the bar gradient (hiding the mono icon), then the 16x16 bitmap is blended. */
static void overlay_status_icons(const rgb_lgfx_t *d, uint16_t *dst, uint32_t y)
{
    if (y >= 16U) {
        return;
    }
    const int w = d->config.width;
    for (uint8_t i = 0; i < d->icon_count && i < RGB_LGFX_STATUS_ICONS_MAX; i++) {
        const int icon = d->icons[i].icon;
        if (icon < 0 || icon >= SOLAR_OS_STATUS_ICON_COUNT) continue;
        const int slot_x = d->icons[i].x;
        const int slot_w = d->icons[i].width;
        const int ox = slot_x + (slot_w - 16) / 2;
        const int clear_from = ox < slot_x ? ox : slot_x;
        const int clear_to = ox + 16 > slot_x + slot_w ? ox + 16 : slot_x + slot_w;
        for (int x = clear_from < 0 ? 0 : clear_from; x < clear_to && x < w; x++) {
            dst[x] = d->band_ink[x];
        }
#if RGB_LGFX_COLOUR_HINTS
        const uint16_t *rgb = status_icon_rgb[icon] + y * 16U;
        const uint8_t *alpha = status_icon_alpha[icon] + y * 16U;
#else
        static const uint16_t rgb[16] = {0};
        static const uint8_t alpha[16] = {0};
#endif
        for (int c = 0; c < 16; c++) {
            const int x = ox + c;
            const uint32_t a = alpha[c];
            if (x < 0 || x >= w || a == 0U) continue;
            uint32_t r = (rgb[c] >> 11) & 0x1fU, g = (rgb[c] >> 5) & 0x3fU, b = rgb[c] & 0x1fU;
            if (d->icons[i].dimmed) {
                /* Grey, darker: an off/absent state. */
                const uint32_t lum = (r * 8U * 77U + g * 4U * 150U + b * 8U * 29U) >> 8;
                const uint32_t grey = lum * 6U / 10U;
                r = grey >> 3; g = grey >> 2; b = grey >> 3;
            }
            const uint16_t under = (uint16_t)((d->band_ink[x] << 8) | (d->band_ink[x] >> 8));
            const uint32_t ur = (under >> 11) & 0x1fU, ug = (under >> 5) & 0x3fU, ub = under & 0x1fU;
            r = (r * a + ur * (255U - a)) / 255U;
            g = (g * a + ug * (255U - a)) / 255U;
            b = (b * a + ub * (255U - a)) / 255U;
            const uint16_t out = (uint16_t)((r << 11) | (g << 5) | b);
            dst[x] = (uint16_t)((out << 8) | (out >> 8));
        }
    }
}

/* ---- boot splash sun, drawn procedurally ---- */

static inline float sun_clamp01(float v)
{
    return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
}

static inline void sun_blend(float *r, float *g, float *b, float cr, float cg, float cb, float a)
{
    *r += (cr - *r) * a;
    *g += (cg - *g) * a;
    *b += (cb - *b) * a;
}

/* Colour of the sun at offset (dx, dy) from its centre over background
 * (br, bg, bb): halo, 12 tapered rays (long/short), radial-gradient disc. */
static uint16_t sun_pixel(float dx, float dy, float rad, uint16_t background_swapped)
{
    const uint16_t bgc = (uint16_t)((background_swapped << 8) | (background_swapped >> 8));
    float r = (float)((bgc >> 11) & 0x1f) * 255.0f / 31.0f;
    float g = (float)((bgc >> 5) & 0x3f) * 255.0f / 63.0f;
    float b = (float)(bgc & 0x1f) * 255.0f / 31.0f;
    const float dist = sqrtf(dx * dx + dy * dy);
    /* halo */
    if (dist > rad * 0.9f) {
        const float t = (dist - rad) / (rad * 0.22f);
        sun_blend(&r, &g, &b, 255.0f, 170.0f, 40.0f, 0.75f * expf(-t * t));
    }
    /* rays */
    const float inner = rad * 1.02f;
    if (dist > inner && dist < rad * 1.85f) {
        const float rays = 12.0f;
        const float phase = (atan2f(dy, dx) + 3.14159265f) * rays / 6.2831853f + 0.25f;
        const float nearest = floorf(phase + 0.5f);
        const bool long_ray = ((int)nearest & 1) == 0;
        const float len = long_ray ? rad * 1.85f : rad * 1.55f;
        if (dist < len) {
            const float taper = 1.0f - (dist - inner) / (len - inner);
            const float half_width = 0.36f * taper; /* in ray periods */
            const float off = fabsf(phase - nearest);
            const float edge_px = (half_width - off) * 6.2831853f * dist / rays;
            const float cover = sun_clamp01(edge_px + 0.5f) *
                sun_clamp01((len - dist) + 0.5f);
            const float t = sun_clamp01((dist - inner) / (len - inner));
            sun_blend(&r, &g, &b, 255.0f, 193.0f - 84.0f * t, 7.0f, cover);
        }
    }
    /* disc: pale yellow centre -> amber -> deep orange rim */
    const float cover = sun_clamp01(rad + 0.5f - dist);
    if (cover > 0.0f) {
        const float t = sun_clamp01(dist / rad);
        float cr = 255.0f, cg, cb;
        if (t < 0.6f) {
            const float u = t / 0.6f;
            cg = 245.0f - 52.0f * u;
            cb = 157.0f - 150.0f * u;
        } else {
            const float u = (t - 0.6f) / 0.4f;
            cg = 193.0f - 82.0f * u;
            cb = 7.0f;
        }
        if (t > 0.94f) {
            cg = 111.0f;
            cb = 0.0f;
        }
        sun_blend(&r, &g, &b, cr, cg, cb, cover);
    }
    const uint16_t out = (uint16_t)((((uint16_t)r & 0xF8) << 8) | (((uint16_t)g & 0xFC) << 3) |
                                    ((uint16_t)b >> 3));
    return (uint16_t)((out << 8) | (out >> 8));
}

static int logo_reach(int radius)
{
    return (int)((float)radius * 1.9f) + 1;
}

/* Render the sun once into logo_cache (PSRAM); the boot splash is redrawn
 * several times and the per-pixel maths took over a second in total. */
static void logo_prepare(rgb_lgfx_t *d)
{
    if (d->logo_r <= 0 ||
        (d->logo_cache != NULL && d->logo_cache_r == d->logo_r &&
         d->logo_cache_bg == d->bg_swapped)) {
        return;
    }
    const int reach = logo_reach(d->logo_r);
    const int side = 2 * reach + 1;
    if (d->logo_cache == NULL || d->logo_side != side) {
        heap_caps_free(d->logo_cache);
        d->logo_cache = static_cast<uint16_t *>(
            heap_caps_malloc((size_t)side * side * 2U, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        d->logo_side = (int16_t)side;
        if (d->logo_cache == NULL) {
            return;
        }
    }
    for (int yy = 0; yy < side; yy++) {
        for (int xx = 0; xx < side; xx++) {
            d->logo_cache[yy * side + xx] = sun_pixel((float)(xx - reach), (float)(yy - reach),
                                                      (float)d->logo_r, d->bg_swapped);
        }
    }
    d->logo_cache_r = d->logo_r;
    d->logo_cache_bg = d->bg_swapped;
}

static void overlay_logo_row(const rgb_lgfx_t *d, uint16_t *dst, uint32_t y)
{
    if (d->logo_r <= 0 || d->logo_cache == NULL || d->logo_cache_r != d->logo_r) {
        return;
    }
    const int reach = logo_reach(d->logo_r);
    const int dy = (int)y - d->logo_y;
    if (dy < -reach || dy > reach) {
        return;
    }
    const int w = d->config.width;
    const uint16_t *src = d->logo_cache + (size_t)(dy + reach) * d->logo_side;
    for (int x = d->logo_x - reach; x <= d->logo_x + reach; x++) {
        if (x >= 0 && x < w) {
            dst[x] = src[x - (d->logo_x - reach)];
        }
    }
}

/* The buffer row that holds logical screen row y (the scroll window moves
 * the rows of its area; elsewhere, and in double buffering, row y). */
static inline uint32_t phys_row(const rgb_lgfx_t *d, uint32_t y)
{
    if (d->single && (int)y >= d->win_top && (int)y < d->win_bottom) {
        const int h = d->win_bottom - d->win_top;
        return (uint32_t)(d->win_top + ((int)y - d->win_top + d->win_offset) % h);
    }
    return y;
}

/* One pixel row of the canvas into its buffer row. */
static void render_pixel_row(rgb_lgfx_t *d, uint16_t *buffer, uint32_t y, uint16_t band)
{
    const uint16_t w = d->config.width;
    const size_t row_bytes = (size_t)d->tile_width * 8U;
    const uint8_t *src = d->canvas + (size_t)(y >> 3) * row_bytes;
    const uint8_t mask = (uint8_t)(1U << (y & 7U));
    {
        uint16_t *dst = buffer + phys_row(d, y) * w;
        if (y < band) {
            for (uint16_t x = 0; x < w; x++) {
                dst[x] = (src[x] & mask) ? d->band_paper : d->band_ink[x];
            }
            overlay_status_icons(d, dst, y);
            return;
        }
        for (uint16_t x = 0; x < w; x++) {
            /* SolarOS canvas polarity (as tft_ili9341): set = paper, clear = ink. */
            dst[x] = (src[x] & mask) ? d->bg_swapped : d->fg_swapped;
        }
        /* Coloured text spans (sorted by y): recolour their ink pixels. */
        for (uint16_t s = 0; s < d->span_count; s++) {
            const text_span_t *sp = &d->spans[s];
            if ((int)y < sp->y) break;
            if ((int)y >= sp->y + sp->h) continue;
            const int x0 = sp->x < 0 ? 0 : sp->x;
            const int x1 = sp->x + sp->w > (int)w ? (int)w : sp->x + sp->w;
            for (int x = x0; x < x1; x++) {
                if ((src[x] & mask) == 0) {
                    dst[x] = sp->color;
                }
            }
        }
        overlay_logo_row(d, dst, y);
    }
}

static void render_tile_row(rgb_lgfx_t *d, uint16_t *buffer, uint16_t tile_row,
                            uint16_t band)
{
    for (int bit = 0; bit < 8; bit++) {
        const uint32_t y = (uint32_t)tile_row * 8U + (uint32_t)bit;
        if (y >= d->config.height) {
            break;
        }
        render_pixel_row(d, buffer, y, band);
    }
}

/* Make the panel show the u8g2 canvas. Each frame buffer keeps a mono
 * shadow of the canvas it holds, so only changed tile rows are expanded. */
static esp_err_t present_single_locked(rgb_lgfx_t *d);
static esp_err_t present_canvas_impl(rgb_lgfx_t *d);
/* pixel rows the last present drew (for the timing log) */
static uint32_t s_rows_drawn;

static esp_err_t present_canvas_locked(rgb_lgfx_t *d)
{
    s_rows_drawn = 0;
    return present_canvas_impl(d);
}

static esp_err_t present_canvas_impl(rgb_lgfx_t *d)
{
    if (d->surface) {
        return ESP_OK;
    }
    if (d->single) {
        return present_single_locked(d);
    }
    const int back = back_index(d);
    const int front = back ^ 1;
    logo_prepare(d);
    const uint16_t band = d->band_height;
    const uint32_t icon_sig = band > 0 ? status_icon_signature(d) : 0U;
    if (d->shadow[front] != NULL && d->shadow_valid[front] &&
        d->band_rendered[front] == band && d->icon_sig_rendered[front] == icon_sig &&
        memcmp(d->span_sig_rendered[front], d->span_sig, sizeof(d->span_sig)) == 0 &&
        memcmp(d->shadow[front], d->canvas, d->canvas_size) == 0) {
        return ESP_OK;
    }
    const size_t row_bytes = (size_t)d->tile_width * 8U;
    uint16_t *buffer = buffer_at(d, back);
    /* Rows whose band colouring changed must be redrawn even if unchanged. */
    uint16_t band_dirty = d->band_rendered[back] != band ?
        (band > d->band_rendered[back] ? band : d->band_rendered[back]) : 0;
    if (d->icon_sig_rendered[back] != icon_sig && band > band_dirty) {
        band_dirty = band;
    }
    unsigned rendered_rows = 0;
    for (uint16_t tr = 0; tr < d->tile_height; tr++) {
        const size_t off = (size_t)tr * row_bytes;
        const bool spans_changed = tr < RGB_LGFX_TILE_ROWS_MAX &&
            d->span_sig_rendered[back][tr] != d->span_sig[tr];
        if (spans_changed && tr < RGB_LGFX_TILE_ROWS_MAX) {
            d->span_sig_rendered[back][tr] = d->span_sig[tr];
        }
        if (!spans_changed && (uint32_t)tr * 8U >= band_dirty &&
            d->shadow[back] != NULL && d->shadow_valid[back] &&
            memcmp(d->shadow[back] + off, d->canvas + off, row_bytes) == 0) {
            continue;
        }
        render_tile_row(d, buffer, tr, band);
        s_rows_drawn += 8;
        /* Large redraws (scroll, clear) write up to 768 KB of PSRAM, which
         * the bounce ISR is reading line by line: pause 1 ms every 6 tile
         * rows so it keeps its share of the bus. Typing redraws 1-2 rows. */
        if (++rendered_rows % 6U == 0U && tr + 1U < d->tile_height) {
            vTaskDelay(1);
        }
    }
    d->band_rendered[back] = band;
    d->icon_sig_rendered[back] = icon_sig;
    if (d->shadow[back] != NULL) {
        memcpy(d->shadow[back], d->canvas, d->canvas_size);
        set_shadow_valid(d, back, true);
    }
    if (d->win_reset_pending) {
        /* leaving single buffering: this redrawn buffer and the end of the
         * scroll window are applied by the same VSYNC */
        d->lcd->bus.setScrollWindow(0, 0, 0);
        d->win_reset_pending = false;
    }
    show_locked(d);
    return ESP_OK;
}

/* ---- single buffering ---- */

/* The scroll window as the driver wants it, applied at the next frame start;
 * waits for it so rows drawn afterwards land where that frame reads them. */
static void window_apply_wait(rgb_lgfx_t *d)
{
    auto &bus = d->lcd->bus;
    bus.setScrollWindow(d->win_top, d->win_bottom, (int)d->win_offset);
    for (int i = 0; i < 60 && bus.win_pending; i++) {
        vTaskDelay(1);
    }
}

/* No scroll window any more (rows back in their own buffer rows); the
 * caller redraws what was in it. */
static void window_off_wait(rgb_lgfx_t *d)
{
    if (d->win_top == d->win_bottom && d->win_offset == 0) {
        return;
    }
    d->win_top = 0;
    d->win_bottom = 0;
    d->win_offset = 0;
    window_apply_wait(d);
}

static void compute_row_sigs(rgb_lgfx_t *d, uint32_t *sig)
{
    const uint32_t h = d->config.height;
    memset(sig, 0, sizeof(uint32_t) * h);
    for (uint16_t i = 0; i < d->span_count; i++) {
        const text_span_t *sp = &d->spans[i];
        const uint32_t v = ((uint32_t)(uint16_t)sp->x << 16) ^ (uint32_t)(uint16_t)sp->w ^
            ((uint32_t)sp->color << 7);
        const int y0 = sp->y < 0 ? 0 : sp->y;
        const int y1 = sp->y + sp->h > (int)h ? (int)h : sp->y + sp->h;
        for (int y = y0; y < y1; y++) {
            sig[y] = (sig[y] ^ v) * 16777619U + 1U;
        }
    }
}

/* 8 canvas bytes (8 columns, each one bit per row of a tile row) to 8 row
 * bytes (each 8 columns of one row): an 8x8 bit transpose. */
static inline uint64_t transpose8(uint64_t x)
{
    uint64_t t;
    t = (x ^ (x >> 7)) & 0x00AA00AA00AA00AAULL;
    x = x ^ t ^ (t << 7);
    t = (x ^ (x >> 14)) & 0x0000CCCC0000CCCCULL;
    x = x ^ t ^ (t << 14);
    t = (x ^ (x >> 28)) & 0x00000000F0F0F0F0ULL;
    x = x ^ t ^ (t << 28);
    return x;
}

/* A fingerprint of each pixel row of the canvas (FNV-1a over its row-major
 * bytes), 8 rows at a time: about a millisecond for 800 x 480. */
static void compute_row_hashes(rgb_lgfx_t *d, uint32_t *hash)
{
    const int w = d->config.width;
    const int h = d->config.height;
    const size_t row_bytes = (size_t)d->tile_width * 8U;
    for (int tr = 0; tr * 8 < h; tr++) {
        uint32_t hr[8];
        for (int k = 0; k < 8; k++) {
            hr[k] = 2166136261U;
        }
        const uint8_t *src = d->canvas + (size_t)tr * row_bytes;
        for (int x = 0; x + 8 <= w; x += 8) {
            uint64_t v;
            memcpy(&v, src + x, 8);
            v = transpose8(v);
            for (int k = 0; k < 8; k++) {
                hr[k] = (hr[k] ^ (uint32_t)((v >> (8 * k)) & 0xFFU)) * 16777619U;
            }
        }
        for (int k = 0; k < 8 && tr * 8 + k < h; k++) {
            hash[tr * 8 + k] = hr[k];
        }
    }
}

/* The canvas into the buffer on screen, by pixel rows that changed. With a
 * scroll hint for the window, a row is compared with the row it came from,
 * so a scroll of one text line redraws that line (and the cursor's). */
static esp_err_t present_single_locked(rgb_lgfx_t *d)
{
    logo_prepare(d);
    const int b = back_index(d); /* in single buffering: the buffer on screen */
    uint16_t *buffer = buffer_at(d, b);
    const int h = d->config.height;
    const uint16_t band = d->band_height;
    const uint32_t icon_sig = band > 0 ? status_icon_signature(d) : 0U;
    bool full = d->shadow[b] == NULL || !d->shadow_valid[b];

    compute_row_sigs(d, d->row_sig_new);
    compute_row_hashes(d, d->row_hash_new);

    int dy = 0;
    if (d->scroll_pending) {
        d->scroll_pending = false;
        const int y0 = d->scroll_y0;
        const int y1 = d->scroll_y1;
        if (y0 >= 0 && y1 <= h && y1 - y0 > 1 && d->scroll_dy != 0) {
            const int wh = y1 - y0;
            if (y0 != d->win_top || y1 != d->win_bottom) {
                /* a new window: its rows are read through it from now on */
                d->win_top = (int16_t)y0;
                d->win_bottom = (int16_t)y1;
                d->win_offset = 0;
                full = true;
                window_apply_wait(d);
            } else if (d->scroll_dy >= wh || -d->scroll_dy >= wh) {
                full = true; /* everything in it is new */
            } else {
                dy = (int)d->scroll_dy;
                d->win_offset = ((d->win_offset + dy) % wh + wh) % wh;
                window_apply_wait(d);
            }
        }
        d->scroll_dy = 0;
    }

    uint16_t band_dirty = d->band_rendered[b] != band ?
        (band > d->band_rendered[b] ? band : d->band_rendered[b]) : 0;
    if (d->icon_sig_rendered[b] != icon_sig && band > band_dirty) {
        band_dirty = band;
    }
    unsigned rendered = 0;
    for (int y = 0; y < h; y++) {
        bool dirty = full || y < band_dirty;
        if (!dirty) {
            int oy = y;
            if (dy != 0 && y >= d->win_top && y < d->win_bottom) {
                oy = y + dy;
                if (oy < d->win_top || oy >= d->win_bottom) {
                    oy = -1; /* scrolled in: new */
                }
            }
            dirty = oy < 0 || d->row_hash_new[y] != d->row_hash_shown[oy] ||
                d->row_sig_new[y] != d->row_sig_shown[oy];
        }
        if (!dirty) {
            continue;
        }
        render_pixel_row(d, buffer, (uint32_t)y, band);
        s_rows_drawn++;
        /* keep the bounce ISR's share of the PSRAM bus on big redraws */
        if (++rendered % 48U == 0U) {
            vTaskDelay(1);
        }
    }
    d->band_rendered[b] = band;
    d->icon_sig_rendered[b] = icon_sig;
    memcpy(d->span_sig_rendered[b], d->span_sig, sizeof(d->span_sig));
    memcpy(d->row_sig_shown, d->row_sig_new, sizeof(uint32_t) * h);
    memcpy(d->row_hash_shown, d->row_hash_new, sizeof(uint32_t) * h);
    if (d->shadow[b] != NULL) {
        memcpy(d->shadow[b], d->canvas, d->canvas_size);
        set_shadow_valid(d, b, true);
    }
    return ESP_OK;
}

/* Index of the buffer on screen. */
static int display_index(const rgb_lgfx_t *d)
{
    return d->lcd->bus._frame_buffer_display == d->lcd->bus.frame_buffers[0] ? 0 : 1;
}

/* Draw into the buffer on screen (on) or into the hidden one again (off). */
static void bus_single_locked(rgb_lgfx_t *d, bool on)
{
    auto &bus = d->lcd->bus;
    const int shown = display_index(d);
    bus.single_buffer = on;
    bus._frame_buffer = bus.frame_buffers[on ? shown : shown ^ 1];
    d->lcd->panel.resetWriteBuffer();
    d->back_buffer = reinterpret_cast<uint16_t *>(bus._frame_buffer);
}

void rgb_lgfx_set_single_buffer(rgb_lgfx_t *d, bool on)
{
    if (d == NULL) {
        return;
    }
    xSemaphoreTakeRecursive(d->lock, portMAX_DELAY);
    if (on != d->single && !d->surface) {
        if (on) {
            bus_single_locked(d, true);
            d->single = true;
            d->win_top = 0;
            d->win_bottom = 0;
            d->win_offset = 0;
            d->scroll_pending = false;
            /* the colours of the rows on screen are not known per row */
            set_shadow_valid(d, back_index(d), false);
        } else {
            /* redraw the hidden buffer in full, and show it with the end of
             * the scroll window at the same VSYNC */
            d->single = false;
            d->win_reset_pending = d->win_top != d->win_bottom || d->win_offset != 0;
            d->win_top = 0;
            d->win_bottom = 0;
            d->win_offset = 0;
            d->scroll_pending = false;
            bus_single_locked(d, false);
            set_shadow_valid(d, 0, false);
            set_shadow_valid(d, 1, false);
            (void)present_canvas_locked(d);
        }
    }
    xSemaphoreGiveRecursive(d->lock);
}

bool rgb_lgfx_single_buffer(const rgb_lgfx_t *d)
{
    return d != NULL && (d->single || d->surface_single);
}

static uint16_t raster_pixel(const solar_os_display_raster_t *f,
                             uint32_t sx, uint32_t sy,
                             const uint16_t *mono_palette)
{
    const uint8_t *row = f->data + (size_t)sy * f->source_stride;
    switch (f->format) {
    case SOLAR_OS_DISPLAY_FORMAT_RGB565:
        /* Already big-endian: the frame buffer's own byte order. */
        return (uint16_t)(row[sx * 2U] | (row[sx * 2U + 1U] << 8));
    case SOLAR_OS_DISPLAY_FORMAT_INDEX8: {
        uint8_t i = row[sx];
        if (f->palette_inverted) i = (uint8_t)~i;
        return f->palette_rgb565 != NULL && i < f->palette_size ?
            swap16(f->palette_rgb565[i]) : 0;
    }
    case SOLAR_OS_DISPLAY_FORMAT_INDEX2: {
        uint8_t i = (uint8_t)((row[sx / 4U] >> ((sx % 4U) * 2U)) & 3U);
        if (f->palette_inverted) i ^= 3U;
        return f->palette_rgb565 != NULL && i < f->palette_size ?
            swap16(f->palette_rgb565[i]) : 0;
    }
    case SOLAR_OS_DISPLAY_FORMAT_MONO1:
    default: {
        uint8_t i = (uint8_t)((row[sx / 8U] >> (sx % 8U)) & 1U);
        if (f->palette_inverted) i ^= 1U;
        return mono_palette[i];
    }
    }
}

static esp_err_t present_frame_locked(rgb_lgfx_t *d,
                                      const solar_os_display_raster_t *f)
{
    if (d->surface) {
        return ESP_OK;
    }
    const uint16_t w = d->config.width;
    const uint16_t h = d->config.height;
    if (f == NULL || f->data == NULL || f->width == 0 || f->height == 0 ||
        f->source_width == 0 || f->source_height == 0 ||
        (uint32_t)f->x + f->width > w || (uint32_t)f->y + f->height > h ||
        f->data_size < (size_t)f->source_stride * f->source_height) {
        return ESP_ERR_INVALID_ARG;
    }
    uint16_t mono_palette[2] = {d->bg_swapped, d->fg_swapped};
    if (f->format == SOLAR_OS_DISPLAY_FORMAT_MONO1 &&
        f->palette_rgb565 != NULL && f->palette_size >= 2) {
        mono_palette[0] = swap16(f->palette_rgb565[0]);
        mono_palette[1] = swap16(f->palette_rgb565[1]);
    }
    if (d->single) {
        /* rows back in place before a raster is drawn on screen */
        if (d->win_top != d->win_bottom) {
            window_off_wait(d);
            set_shadow_valid(d, 0, false);
            set_shadow_valid(d, 1, false);
        }
    }
    const int back = back_index(d);
    uint16_t *buffer = buffer_at(d, back);
    const bool full = f->x == 0 && f->y == 0 && f->width == w && f->height == h;
    if (f->clear_background) {
        uint16_t background;
        if (f->format == SOLAR_OS_DISPLAY_FORMAT_RGB565) {
            background = swap16(f->background_rgb565);
        } else if (f->format == SOLAR_OS_DISPLAY_FORMAT_MONO1) {
            background = mono_palette[f->background_index & 1U];
        } else {
            background = f->palette_rgb565 != NULL &&
                    f->background_index < f->palette_size ?
                swap16(f->palette_rgb565[f->background_index]) : 0;
        }
        fill_buffer(buffer, frame_pixels(d), background);
    } else if (!full && !d->single) {
        /* Keep what is on screen around the rectangle (single buffering:
         * the buffer is the screen). */
        memcpy(buffer, buffer_at(d, back ^ 1), frame_pixels(d) * 2U);
    }
    const bool unscaled_rgb = f->format == SOLAR_OS_DISPLAY_FORMAT_RGB565 &&
        f->source_width == f->width && f->source_height == f->height;
    for (uint32_t dy = 0; dy < f->height; dy++) {
        uint16_t *dst = buffer + ((size_t)f->y + dy) * w + f->x;
        const uint32_t sy = dy * f->source_height / f->height;
        if (unscaled_rgb) {
            memcpy(dst, f->data + (size_t)sy * f->source_stride,
                   (size_t)f->width * 2U);
            continue;
        }
        for (uint32_t dx = 0; dx < f->width; dx++) {
            const uint32_t sx = dx * f->source_width / f->width;
            dst[dx] = raster_pixel(f, sx, sy, mono_palette);
        }
    }
    set_shadow_valid(d, back, false);
    show_locked(d);
    return ESP_OK;
}

/* ------------------------------------------------------------- u8x8 glue */

static uint8_t u8x8_byte_cb(u8x8_t *, uint8_t, uint8_t, void *)
{
    return 1;
}

static uint8_t u8x8_display_cb(u8x8_t *u8x8, uint8_t message,
                               uint8_t arg_int, void *arg_ptr)
{
    (void)arg_ptr;
    rgb_lgfx_t *d = s_active;
    if (d == NULL) {
        return 0;
    }
    switch (message) {
    case U8X8_MSG_DISPLAY_SETUP_MEMORY:
        u8x8_d_helper_display_setup_memory(u8x8, &d->display_info);
        return 1;
    case U8X8_MSG_DISPLAY_INIT:
        return 1;
    case U8X8_MSG_DISPLAY_SET_POWER_SAVE:
        return rgb_lgfx_set_power_save(d, arg_int != 0) == ESP_OK ? 1 : 0;
    case U8X8_MSG_DISPLAY_DRAW_TILE:
        /* The whole canvas is diffed and presented on REFRESH. */
        return 1;
    case U8X8_MSG_DISPLAY_REFRESH:
        xSemaphoreTakeRecursive(d->lock, portMAX_DELAY);
        d->last_error = present_canvas_locked(d);
        xSemaphoreGiveRecursive(d->lock);
        return d->last_error == ESP_OK ? 1 : 0;
    default:
        return 0;
    }
}

/* ------------------------------------------------------------- lifecycle */

struct init_job {
    RgbLgfxDevice *lcd;
    TaskHandle_t waiter;
    bool ok;
};

/* lcd.init() runs on core 0 so Bus_RGB's interrupts are allocated there,
 * away from core 1 where scripts draw (as in the MaTouch sketches). */
static void init_task(void *arg)
{
    init_job *job = static_cast<init_job *>(arg);
    job->ok = job->lcd->init();
    xTaskNotifyGive(job->waiter);
    vTaskDelete(NULL);
}

esp_err_t rgb_lgfx_init(const rgb_lgfx_config_t *config, rgb_lgfx_t **out)
{
    if (config == NULL || out == NULL || config->width == 0 ||
        config->height == 0 || config->width > RGB_LGFX_MAX_WIDTH ||
        config->height > RGB_LGFX_MAX_HEIGHT || (config->width % 8U) != 0 ||
        config->pin_pclk < 0) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_active != NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    rgb_lgfx_t *d = static_cast<rgb_lgfx_t *>(
        heap_caps_calloc(1, sizeof(rgb_lgfx_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    if (d == NULL) {
        return ESP_ERR_NO_MEM;
    }
    d->config = *config;
    if (config->expander_i2c_bus != NULL) {
        strlcpy(d->expander_bus, config->expander_i2c_bus, sizeof(d->expander_bus));
    }
    d->config.expander_i2c_bus = d->expander_bus;
    if (d->config.rotation == NULL) {
        d->config.rotation = U8G2_R0;
    }
    d->backlight = 100;
    d->fg_swapped = swap16(0x0000);
    d->bg_swapped = swap16(0xffff);
    {
        /* Three-stop gradient: left -> middle -> right. */
        const uint32_t stops[3] = {SOLAR_OS_BOARD_RGB_STATUS_LEFT_RGB888,
                                   SOLAR_OS_BOARD_RGB_STATUS_MID_RGB888,
                                   SOLAR_OS_BOARD_RGB_STATUS_RIGHT_RGB888};
        const uint32_t half = config->width > 2 ? config->width / 2U : 1U;
        for (uint32_t x = 0; x < config->width; x++) {
            const int seg = x < half ? 0 : 1;
            const int pos = (int)(seg == 0 ? x : x - half);
            const int span = (int)(seg == 0 ? half : (config->width - half > 1 ? config->width - half - 1 : 1));
            uint32_t c = 0;
            for (int shift = 0; shift <= 16; shift += 8) {
                const int a = (int)((stops[seg] >> shift) & 0xffU);
                const int b = (int)((stops[seg + 1] >> shift) & 0xffU);
                c |= (uint32_t)(a + (b - a) * pos / span) << shift;
            }
            d->band_ink[x] = swap16(rgb888_to_565(c));
        }
        d->band_paper = swap16(rgb888_to_565(SOLAR_OS_BOARD_RGB_STATUS_TEXT_RGB888));
    }
    d->logical_width = config->width;
    d->logical_height = config->height;
    d->lock = xSemaphoreCreateRecursiveMutex();
    if (d->lock == NULL) {
        heap_caps_free(d);
        return ESP_ERR_NO_MEM;
    }

    expander_power_up(d);

#if CONFIG_PM_ENABLE
    /* The bounce-buffer ISR needs full CPU speed and the panel clock must not
     * stop in light sleep while the panel is scanned out. */
    if (esp_pm_lock_create(ESP_PM_CPU_FREQ_MAX, 0, "rgb_lgfx", &d->pm_cpu) == ESP_OK) {
        esp_pm_lock_acquire(d->pm_cpu);
    }
    if (esp_pm_lock_create(ESP_PM_NO_LIGHT_SLEEP, 0, "rgb_lgfx", &d->pm_sleep) == ESP_OK) {
        esp_pm_lock_acquire(d->pm_sleep);
    }
#endif

    /* LovyanGFX leaves some members (Panel_FrameBufferBase::_range_mod)
     * without initializers and relies on static zero-initialization, as for a
     * global `LGFX lcd;`: construct the device in zeroed memory. */
    void *lcd_storage = heap_caps_calloc(1, sizeof(RgbLgfxDevice),
                                         MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (lcd_storage == NULL) {
        rgb_lgfx_deinit(d);
        return ESP_ERR_NO_MEM;
    }
    d->lcd = new (lcd_storage) RgbLgfxDevice(d->config);
    init_job job = {d->lcd, xTaskGetCurrentTaskHandle(), false};
    /* The panel's interrupts are allocated on the core that initialises it. */
    if (xTaskCreatePinnedToCore(init_task, "rgb_lgfx_init", 4096, &job, 5, NULL,
                                SOLAR_OS_BOARD_RGB_ISR_CORE) != pdPASS) {
        rgb_lgfx_deinit(d);
        return ESP_ERR_NO_MEM;
    }
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    if (!job.ok || d->lcd->bus.frame_buffers[0] == NULL ||
        d->lcd->bus.frame_buffers[1] == NULL) {
        ESP_LOGE(TAG, "LovyanGFX RGB init failed");
        rgb_lgfx_deinit(d);
        return ESP_FAIL;
    }
    d->lcd->setColorDepth(16);
    d->lcd->setFont(&Courier_New8pt7b);
    d->back_buffer = reinterpret_cast<uint16_t *>(d->lcd->bus._frame_buffer);

    d->tile_width = (uint16_t)(config->width / 8U);
    d->tile_height = (uint16_t)((config->height + 7U) / 8U);
    d->canvas_size = (size_t)d->tile_width * 8U * d->tile_height;
    d->canvas = static_cast<uint8_t *>(
        heap_caps_calloc(1, d->canvas_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    for (int i = 0; i < 2; i++) {
        d->shadow[i] = static_cast<uint8_t *>(
            heap_caps_calloc(1, d->canvas_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    }
    if (d->canvas == NULL) {
        rgb_lgfx_deinit(d);
        return ESP_ERR_NO_MEM;
    }

    d->display_info = {};
    d->display_info.chip_enable_level = 0;
    d->display_info.chip_disable_level = 1;
    d->display_info.tile_width = (uint8_t)d->tile_width;
    d->display_info.tile_height = (uint8_t)d->tile_height;
    d->display_info.pixel_width = config->width;
    d->display_info.pixel_height = config->height;

    s_active = d;
    u8g2_SetupDisplay(&d->u8g2, u8x8_display_cb, u8x8_dummy_cb, u8x8_byte_cb,
                      u8x8_dummy_cb);
    u8g2_SetupBuffer(&d->u8g2, d->canvas, (uint8_t)d->tile_height,
                     u8g2_ll_hvline_vertical_top_lsb, d->config.rotation);
    u8g2_InitDisplay(&d->u8g2);
    u8g2_ClearBuffer(&d->u8g2);
    u8g2_SetPowerSave(&d->u8g2, 0);

    xSemaphoreTakeRecursive(d->lock, portMAX_DELAY);
    fill_buffer(buffer_at(d, 0), frame_pixels(d), d->bg_swapped);
    fill_buffer(buffer_at(d, 1), frame_pixels(d), d->bg_swapped);
    show_locked(d);
    xSemaphoreGiveRecursive(d->lock);

    ESP_LOGI(TAG, "%ux%u RGB panel ready (LovyanGFX Bus_RGB, %lu Hz pclk)",
             config->width, config->height, (unsigned long)config->pclk_hz);
    *out = d;
    return ESP_OK;
}

void rgb_lgfx_deinit(rgb_lgfx_t *d)
{
    if (d == NULL) {
        return;
    }
    if (d->lcd != NULL) {
        d->lcd->bus.release();
        d->lcd->~RgbLgfxDevice();
        heap_caps_free(d->lcd);
        d->lcd = NULL;
    }
    (void)expander_outputs(d, false);
#if CONFIG_PM_ENABLE
    if (d->pm_cpu != NULL) {
        esp_pm_lock_release(d->pm_cpu);
        esp_pm_lock_delete(d->pm_cpu);
    }
    if (d->pm_sleep != NULL) {
        esp_pm_lock_release(d->pm_sleep);
        esp_pm_lock_delete(d->pm_sleep);
    }
#endif
    heap_caps_free(d->canvas);
    heap_caps_free(d->shadow[0]);
    heap_caps_free(d->shadow[1]);
    if (d->lock != NULL) {
        vSemaphoreDelete(d->lock);
    }
    if (s_active == d) {
        s_active = NULL;
    }
    heap_caps_free(d);
}

rgb_lgfx_t *rgb_lgfx_primary(void)
{
    return s_active;
}

u8g2_t *rgb_lgfx_get_u8g2(rgb_lgfx_t *d)
{
    return d != NULL ? &d->u8g2 : NULL;
}

uint16_t rgb_lgfx_width(const rgb_lgfx_t *d)
{
    return d != NULL ? d->config.width : 0;
}

uint16_t rgb_lgfx_height(const rgb_lgfx_t *d)
{
    return d != NULL ? d->config.height : 0;
}

esp_err_t rgb_lgfx_set_colors(rgb_lgfx_t *d, uint32_t fg, uint32_t bg)
{
    if (d == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTakeRecursive(d->lock, portMAX_DELAY);
    d->fg_swapped = swap16(rgb888_to_565(fg));
    d->bg_swapped = swap16(rgb888_to_565(bg));
    set_shadow_valid(d, 0, false);
    set_shadow_valid(d, 1, false);
    xSemaphoreGiveRecursive(d->lock);
    return ESP_OK;
}

esp_err_t rgb_lgfx_present_frame(rgb_lgfx_t *d, const solar_os_display_raster_t *frame)
{
    if (d == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    xSemaphoreTakeRecursive(d->lock, portMAX_DELAY);
    const esp_err_t err = present_frame_locked(d, frame);
    xSemaphoreGiveRecursive(d->lock);
    return err;
}

/* A SolarOS gfx surface (upstream's display.lease and gfx services): 8-bit
 * indices into an RGB565 palette, at the panel's size or rotated by 90, 180
 * or 270 degrees. Drawn whole into the back buffer, which is then shown. */
esp_err_t rgb_lgfx_present_surface(rgb_lgfx_t *d, const solar_os_display_surface_t *surface)
{
    if (d == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    const uint16_t w = d->config.width;
    const uint16_t h = d->config.height;
    if (surface == NULL || surface->data == NULL ||
        surface->format != SOLAR_OS_DISPLAY_FORMAT_INDEX8 ||
        surface->palette_rgb565 == NULL || surface->palette_size < 256U ||
        surface->rotation > SOLAR_OS_DISPLAY_ROTATION_270 ||
        surface->native_width != w || surface->native_height != h) {
        return ESP_ERR_INVALID_ARG;
    }
    const bool rotated = surface->rotation == SOLAR_OS_DISPLAY_ROTATION_90 ||
                         surface->rotation == SOLAR_OS_DISPLAY_ROTATION_270;
    if (surface->width != (rotated ? h : w) || surface->height != (rotated ? w : h) ||
        surface->stride < surface->width ||
        surface->data_size < (size_t)surface->stride * surface->height) {
        return ESP_ERR_INVALID_ARG;
    }
    uint16_t palette[256];
    uint32_t palette_hash = 2166136261U ^ surface->rotation;
    for (int i = 0; i < 256; i++) {
        palette[i] = swap16(surface->palette_rgb565[i]);
        palette_hash = (palette_hash ^ palette[i]) * 16777619U;
    }
    xSemaphoreTakeRecursive(d->lock, portMAX_DELAY);
    if (d->surface) {
        xSemaphoreGiveRecursive(d->lock);
        return ESP_OK;
    }
    /* Each frame buffer remembers a hash of every source row it shows, so
     * only the rows that changed are drawn (a typed character: a few rows,
     * not 768 KB of PSRAM written under the panel's scan-out). */
    static uint32_t *row_hash; /* [2][RGB_LGFX_MAX_HEIGHT] */
    static uint32_t buffer_palette[2];
    if (row_hash == NULL) {
        row_hash = static_cast<uint32_t *>(heap_caps_calloc(
            2U * RGB_LGFX_MAX_HEIGHT, sizeof(uint32_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        if (row_hash == NULL) {
            xSemaphoreGiveRecursive(d->lock);
            return ESP_ERR_NO_MEM;
        }
    }
    if (d->single && d->win_top != d->win_bottom) {
        window_off_wait(d);
        set_shadow_valid(d, 0, false);
        set_shadow_valid(d, 1, false);
    }
    const int back = back_index(d);
    uint16_t *buffer = buffer_at(d, back);
    /* Something else drew into this buffer since (the terminal canvas, a
     * frame, the script surface) or the palette changed: every row again. */
    const bool known = s_surface_known[back] && buffer_palette[back] == palette_hash;
    uint32_t *hashes = row_hash + (size_t)back * RGB_LGFX_MAX_HEIGHT;
    const uint8_t *data = surface->data;
    const size_t stride = surface->stride;
    bool changed = !known;
    for (uint32_t ny = 0; ny < h; ny++) {
        uint16_t *dst = buffer + (size_t)ny * w;
        if (surface->rotation == SOLAR_OS_DISPLAY_ROTATION_0) {
            const uint32_t *src32 = reinterpret_cast<const uint32_t *>(data + (size_t)ny * stride);
            uint32_t hash = 2166136261U;
            for (uint32_t i = 0; i < w / 4U; i++) {
                hash = (hash ^ src32[i]) * 16777619U;
            }
            if (known && hashes[ny] == hash) {
                continue;
            }
            hashes[ny] = hash;
            changed = true;
            const uint8_t *src = data + (size_t)ny * stride;
            for (uint32_t nx = 0; nx < w; nx++) {
                dst[nx] = palette[src[nx]];
            }
            continue;
        }
        changed = true;
        for (uint32_t nx = 0; nx < w; nx++) {
            uint32_t x, y;
            if (surface->rotation == SOLAR_OS_DISPLAY_ROTATION_90) {
                x = ny;
                y = w - 1U - nx;
            } else if (surface->rotation == SOLAR_OS_DISPLAY_ROTATION_180) {
                x = w - 1U - nx;
                y = h - 1U - ny;
            } else {
                x = h - 1U - ny;
                y = nx;
            }
            dst[nx] = palette[data[(size_t)y * stride + x]];
        }
    }
    /* Rotated surfaces are not hashed: drawn whole every time. */
    const bool hashed = surface->rotation == SOLAR_OS_DISPLAY_ROTATION_0 &&
                         (w % 4U) == 0U && (stride % 4U) == 0U;
    buffer_palette[back] = palette_hash;
    d->shadow_valid[back] = false;
    s_surface_known[back] = hashed;
    if (changed) {
        show_locked(d);
    }
    xSemaphoreGiveRecursive(d->lock);
    return ESP_OK;
}

esp_err_t rgb_lgfx_present_mono_xbm(rgb_lgfx_t *d, const uint8_t *bitmap,
                                    size_t bitmap_size, uint16_t x, uint16_t y,
                                    uint16_t width, uint16_t height,
                                    uint16_t stride, bool palette_inverted)
{
    solar_os_display_raster_t frame = {};
    frame.data = bitmap;
    frame.data_size = bitmap_size;
    frame.source_width = width;
    frame.source_height = height;
    frame.source_stride = stride;
    frame.x = x;
    frame.y = y;
    frame.width = width;
    frame.height = height;
    frame.format = SOLAR_OS_DISPLAY_FORMAT_MONO1;
    frame.palette_inverted = palette_inverted;
    return rgb_lgfx_present_frame(d, &frame);
}

esp_err_t rgb_lgfx_set_power_save(rgb_lgfx_t *d, bool enabled)
{
    if (d == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    d->power_save = enabled;
    const esp_err_t err = expander_outputs(d, !enabled && d->backlight > 0);
    return err == ESP_ERR_NOT_SUPPORTED ? ESP_OK : err;
}

esp_err_t rgb_lgfx_set_backlight(rgb_lgfx_t *d, uint8_t percent)
{
    if (d == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    /* The CH422G backlight line is on/off only. */
    d->backlight = percent > 0 ? 100 : 0;
    return expander_outputs(d, !d->power_save && d->backlight > 0);
}

uint8_t rgb_lgfx_get_backlight(const rgb_lgfx_t *d)
{
    return d != NULL ? d->backlight : 0;
}

/* --------------------------------------------------------- script surface */

esp_err_t rgb_lgfx_surface_acquire(rgb_lgfx_t *d)
{
    if (d == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    xSemaphoreTakeRecursive(d->lock, portMAX_DELAY);
    if (d->surface) {
        xSemaphoreGiveRecursive(d->lock);
        return ESP_ERR_INVALID_STATE;
    }
    if (d->single) {
        /* a script takes the screen: both buffers, no window */
        d->single = false;
        window_off_wait(d);
        bus_single_locked(d, false);
    }
    d->surface = true;
    d->surface_single = false;
    d->lcd->bus.offset = 0;
    d->lcd->bus.pixel_size = 1;
    /* Bounce buffers for scripts too: the direct PSRAM scan-out jitters
     * under SolarOS load (tried again 2026-11-29: the picture shifts left
     * and right with bouncingballs.sc and GT 32), and switching a running
     * panel from bounce to direct once froze the first show(). */
    d->logical_width = d->config.width;
    d->logical_height = d->config.height;
    /* Both frame buffers start black, as after boot in the MaTouch sketches:
     * scripts that only erase what they drew (BouncingBalls) would otherwise
     * alternate with the terminal left in the other buffer. */
    memset(d->lcd->bus.frame_buffers[0], 0, frame_pixels(d) * 2U);
    memset(d->lcd->bus.frame_buffers[1], 0, frame_pixels(d) * 2U);
    set_shadow_valid(d, 0, false);
    set_shadow_valid(d, 1, false);
    d->back_buffer = reinterpret_cast<uint16_t *>(d->lcd->bus._frame_buffer);
    d->text_x = 0;
    d->text_y = 0;
    xSemaphoreGiveRecursive(d->lock);
    return ESP_OK;
}

void rgb_lgfx_surface_release(rgb_lgfx_t *d)
{
    if (d == NULL) {
        return;
    }
    xSemaphoreTakeRecursive(d->lock, portMAX_DELAY);
    if (d->surface && d->surface_single) {
        bus_single_locked(d, false);
        d->surface_single = false;
    }
    if (d->surface) {
        fill_buffer(buffer_at(d, back_index(d)), frame_pixels(d), d->bg_swapped);
        show_locked(d);
        d->lcd->bus.offset = 0;
        d->lcd->bus.pixel_size = 1;
        fill_buffer(buffer_at(d, back_index(d)), frame_pixels(d), d->bg_swapped);
        set_shadow_valid(d, 0, false);
        set_shadow_valid(d, 1, false);
        d->surface = false;
        (void)present_canvas_locked(d);
    }
    xSemaphoreGiveRecursive(d->lock);
}

bool rgb_lgfx_surface_acquired(const rgb_lgfx_t *d)
{
    return d != NULL && d->surface;
}

uint16_t **rgb_lgfx_surface_back_buffer_slot(rgb_lgfx_t *d)
{
    return d != NULL ? &d->back_buffer : NULL;
}

void rgb_lgfx_surface_set_native_order(rgb_lgfx_t *d, bool native)
{
    if (d == NULL) {
        return;
    }
    xSemaphoreTakeRecursive(d->lock, portMAX_DELAY);
    d->lcd->bus.setNativeByteOrder(native);
    xSemaphoreGiveRecursive(d->lock);
}

void rgb_lgfx_surface_show_keep(rgb_lgfx_t *d)
{
    if (d == NULL || !d->surface) {
        return;
    }
    xSemaphoreTakeRecursive(d->lock, portMAX_DELAY);
    show_locked(d);
    if (!d->lcd->bus.single_buffer) {
        memcpy(d->back_buffer, d->lcd->bus._frame_buffer_display, frame_pixels(d) * 2U);
    }
    xSemaphoreGiveRecursive(d->lock);
}

uint32_t rgb_lgfx_surface_stride(const rgb_lgfx_t *d)
{
    return d != NULL ? d->config.width : 0;
}

void rgb_lgfx_surface_show(rgb_lgfx_t *d)
{
    if (d == NULL || !d->surface) {
        return;
    }
    show_locked(d);
}

void rgb_lgfx_surface_set_double_buffer(rgb_lgfx_t *d, bool on)
{
    if (d == NULL || !d->surface) {
        return;
    }
    xSemaphoreTakeRecursive(d->lock, portMAX_DELAY);
    if (!on && !d->surface_single) {
        /* draw on screen from now on; updateDisplay() swaps nothing */
        bus_single_locked(d, true);
        d->surface_single = true;
    } else if (on && d->surface_single) {
        /* the hidden buffer starts as the picture on screen, for scripts
         * that only redraw what moved */
        const int shown = display_index(d);
        memcpy(buffer_at(d, shown ^ 1), buffer_at(d, shown), frame_pixels(d) * 2U);
        bus_single_locked(d, false);
        d->surface_single = false;
    }
    xSemaphoreGiveRecursive(d->lock);
}

void rgb_lgfx_surface_clear(rgb_lgfx_t *d)
{
    if (d == NULL || !d->surface) {
        return;
    }
    d->lcd->bus.offset = 0;
    memset(d->back_buffer, 0, frame_pixels(d) * 2U);
    d->text_x = 0;
    d->text_y = 0;
}

void rgb_lgfx_surface_set_resolution(rgb_lgfx_t *d, int div_x, int div_y,
                                     uint32_t *logical_width,
                                     uint32_t *logical_height)
{
    if (d == NULL || !d->surface) {
        return;
    }
    /* the driver's modes only: n x n (1..5) and 3 x 1 */
    int size;
    if (div_x == div_y && div_x >= 1 && div_x <= RGB_LGFX_MAX_DIVIDER) {
        size = div_x;
    } else if (div_x == 3 && div_y == 1) {
        size = 6;
    } else {
        ESP_LOGW(TAG, "resolution %d x %d not supported", div_x, div_y);
        return;
    }
    d->text_x = 0;
    d->text_y = 0;
    rgb_lgfx_surface_clear(d);
    show_locked(d);
    rgb_lgfx_surface_clear(d);
    d->lcd->bus.offset = 0;
    d->lcd->bus.pixel_size = size;
    d->logical_width = d->config.width / (uint32_t)div_x;
    d->logical_height = d->config.height / (uint32_t)div_y;
    if (logical_width != NULL) *logical_width = d->logical_width;
    if (logical_height != NULL) *logical_height = d->logical_height;
}

void rgb_lgfx_surface_set_window(rgb_lgfx_t *d, uint32_t *logical_width,
                                 uint32_t *logical_height)
{
    if (d == NULL || !d->surface || d->config.width != 800 || d->config.height != 480) {
        return;
    }
    d->text_x = 0;
    d->text_y = 0;
    rgb_lgfx_surface_clear(d);
    show_locked(d);
    rgb_lgfx_surface_clear(d);
    d->lcd->bus.offset = 0;
    d->lcd->bus.pixel_size = 7;
    d->logical_width = 400;
    d->logical_height = 240;
    if (logical_width != NULL) *logical_width = d->logical_width;
    if (logical_height != NULL) *logical_height = d->logical_height;
}

void rgb_lgfx_surface_set_pixel_size(rgb_lgfx_t *d, int size,
                                     uint32_t *logical_width,
                                     uint32_t *logical_height)
{
    if (size < 1) size = 1;
    if (size > 8) size = 8;
    if (size == 7) {
        rgb_lgfx_surface_set_window(d, logical_width, logical_height);
    } else if (size == 6) {
        /* keyboard5inch: size 6 is 266 x 480 (horizontal stretch only). */
        rgb_lgfx_surface_set_resolution(d, 3, 1, logical_width, logical_height);
    } else {
        const int div = size > RGB_LGFX_MAX_DIVIDER ? RGB_LGFX_MAX_DIVIDER : size;
        rgb_lgfx_surface_set_resolution(d, div, div, logical_width, logical_height);
    }
}

uint16_t *rgb_lgfx_surface_scroll_slot(rgb_lgfx_t *d)
{
    return d != NULL ? &d->lcd->bus.offset : NULL;
}

void rgb_lgfx_surface_fill_triangle(rgb_lgfx_t *d, int x0, int y0, int x1, int y1,
                                    int x2, int y2, uint16_t color)
{
    if (d == NULL || !d->surface) {
        return;
    }
    d->lcd->fillTriangle(x0, y0, x1, y1, x2, y2, color);
}

void rgb_lgfx_surface_set_text_cursor(rgb_lgfx_t *d, int x, int y)
{
    if (d == NULL) {
        return;
    }
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x >= (int)d->logical_width) x = (int)d->logical_width - 1;
    if (y >= (int)d->logical_height) y = (int)d->logical_height - 1;
    d->text_x = x;
    d->text_y = y;
}

void rgb_lgfx_surface_reset_text(rgb_lgfx_t *d)
{
    if (d != NULL) {
        d->text_x = 0;
        d->text_y = 0;
    }
}

/* ---- ANSI text, ported from the keyboard5inch editor ---- */

#define RGB565(r, g, b) ((((r) & 0xF8) << 8) | (((g) & 0xFC) << 3) | ((b) >> 3))

static uint16_t ansi_color(uint8_t idx)
{
    static const uint16_t colors[] = {
        TFT_BLACK, TFT_RED, TFT_GREEN, TFT_YELLOW,
        TFT_BLUE, TFT_MAGENTA, TFT_CYAN, 0x2945,
        TFT_DARKGREY, TFT_ORANGE, TFT_GREENYELLOW, TFT_YELLOW,
        TFT_NAVY, TFT_PINK, TFT_LIGHTGREY, TFT_WHITE,
    };
    return colors[idx & 0xF];
}

static void apply_ansi_code(AnsiState &st, int code)
{
    if (st.rgbcolor && st.code38) {
        st.rgb[st.index] = (uint8_t)code;
        if (st.index == 2) {
            st.fg = RGB565(st.rgb[0], st.rgb[1], st.rgb[2]);
            st.index = 0;
        } else {
            st.index++;
        }
    } else if (code == 0) {
        st = AnsiState();
    } else if (code == 1) {
        st.bold = true;
    } else if (code == 4) {
        st.underline = true;
    } else if (code >= 30 && code <= 37) {
        st.code38 = false;
        st.rgbcolor = false;
        st.fg = ansi_color((uint8_t)(code - 30));
    } else if (code >= 40 && code <= 47) {
        st.code38 = false;
        st.rgbcolor = false;
        st.bg = ansi_color((uint8_t)(code - 40));
    } else if (code == 38) {
        st.code38 = true;
        st.rgbcolor = false;
    } else if (code == 2) {
        if (st.code38) st.rgbcolor = true;
        st.index = 0;
    }
}

static void mark_text_rows(rgb_lgfx_t *d, int y, int h)
{
    for (int r = y < 0 ? 0 : y; r < y + h && r < (int)d->config.height; r++) {
        d->text_dirty[r >> 3] |= (uint8_t)(1U << (r & 7));
    }
}

static void draw_char(rgb_lgfx_t *d, int &x, int y, char c, const AnsiState &st)
{
    lgfx::LGFX_Device &lcd = *d->lcd;
    lcd.setTextSize(st.bold ? 2 : 1);
    const char str[2] = {c, 0};
    const int charw = lcd.textWidth(str);
    if (x + charw > (int)d->logical_width) return;
    if (y + lcd.fontHeight() > (int)d->config.height) return;
    lcd.fillRect(x, y, charw, lcd.fontHeight(), st.bg);
    mark_text_rows(d, y, lcd.fontHeight());
    lcd.setTextColor(st.fg);
    lcd.setCursor(x, y);
    lcd.print(c);
    if (st.underline) {
        lcd.drawFastHLine(x, y + lcd.fontHeight() - 2, charw, st.fg);
    }
    x += charw;
}

void rgb_lgfx_surface_print_ansi(rgb_lgfx_t *d, const char *s)
{
    if (d == NULL || !d->surface || s == NULL) {
        return;
    }
    lgfx::LGFX_Device &lcd = *d->lcd;
    lgfx::Bus_RGB &bus = d->lcd->bus;
    const int stride = d->config.width;
    const int height = (int)d->logical_height;
    static constexpr int TAB_SIZE = 4;
    static constexpr int CHAR_W = 8;
    AnsiState st;
    lcd.setTextSize(1);
    while (*s) {
        if (*s == '\x1B' && s[1] == '[') {
            st.rgbcolor = false;
            st.code38 = false;
            s += 2;
            int value = 0;
            bool has_value = false;
            while (*s && *s != 'm') {
                if (*s >= '0' && *s <= '9') {
                    value = value * 10 + (*s - '0');
                    has_value = true;
                } else if (*s == ';') {
                    if (has_value) apply_ansi_code(st, value);
                    value = 0;
                    has_value = false;
                }
                s++;
            }
            if (has_value) apply_ansi_code(st, value);
            if (*s == 'm') s++;
            continue;
        }
        if (*s == '\n') {
            d->text_x = 0;
            d->text_y += lcd.fontHeight();
            s++;
            continue;
        }
        /* Past the bottom: scroll with the hardware offset and clear the
         * lines that come back at the bottom. */
        if (d->text_y + lcd.fontHeight() - 1 >= height) {
            const int lines = d->text_y + lcd.fontHeight() - height;
            const int start = bus.offset % height;
            for (int l = 0; l < lines; l++) {
                memset(d->back_buffer + (size_t)((start + l) % height) * stride, 0,
                       (size_t)stride * 2U);
                mark_text_rows(d, (start + l) % height, 1);
            }
            d->text_y -= lines;
            bus.offset = (uint16_t)((bus.offset + lines) % height);
        }
        int y = d->text_y;
        if (bus.offset > 0) {
            y = bus.offset - lcd.fontHeight();
            if (y < 0) y += height;
        }
        if (*s == '\t') {
            int spaces = TAB_SIZE - ((d->text_x / CHAR_W) % TAB_SIZE);
            while (spaces--) draw_char(d, d->text_x, y, ' ', st);
            s++;
            continue;
        }
        draw_char(d, d->text_x, y, *s++, st);
    }
}

/* Terminal status bar hint (see solar_os_display.h). */
extern "C" void solar_os_display_status_band_hint(int height)
{
    if (!RGB_LGFX_COLOUR_HINTS) return;
    rgb_lgfx_t *d = s_active;
    if (d == NULL) {
        return;
    }
    if (height < 0) height = 0;
    if (height > (int)d->config.height) height = (int)d->config.height;
    if (d->logo_r != 0 && height > 0) {
        /* The terminal is drawing: the boot splash is gone. */
        d->logo_r = 0;
        heap_caps_free(d->logo_cache);
        d->logo_cache = NULL;
        d->logo_cache_r = 0;
        set_shadow_valid(d, 0, false);
        set_shadow_valid(d, 1, false);
    }
    d->band_height = (uint16_t)height;
    d->icons_pending_count = 0; /* a new status bar draw: new icon set */
    if (height == 0) {
        d->icon_count = 0;
    }
}

extern "C" void solar_os_display_status_icons_commit(void)
{
    if (!RGB_LGFX_COLOUR_HINTS) return;
    rgb_lgfx_t *d = s_active;
    if (d == NULL) {
        return;
    }
    xSemaphoreTakeRecursive(d->lock, portMAX_DELAY);
    memcpy(d->icons, d->icons_pending, sizeof(d->icons[0]) * d->icons_pending_count);
    d->icon_count = d->icons_pending_count;
    xSemaphoreGiveRecursive(d->lock);
}

extern "C" void solar_os_display_status_icon_hint(int icon, int dimmed, int x, int width)
{
    if (!RGB_LGFX_COLOUR_HINTS) return;
    rgb_lgfx_t *d = s_active;
    if (d == NULL || icon < 0 || icon >= SOLAR_OS_STATUS_ICON_COUNT) {
        return;
    }
    const uint8_t n = d->icons_pending_count;
    if (n >= RGB_LGFX_STATUS_ICONS_MAX) {
        return;
    }
    d->icons_pending[n].icon = (uint8_t)icon;
    d->icons_pending[n].dimmed = dimmed ? 1U : 0U;
    d->icons_pending[n].x = (int16_t)x;
    d->icons_pending[n].width = (int16_t)width;
    d->icons_pending_count = (uint8_t)(n + 1U);
}

void rgb_lgfx_surface_print_ansi_now(rgb_lgfx_t *d, const char *text)
{
    if (d == NULL || !d->surface || text == NULL) {
        return;
    }
    memset(d->text_dirty, 0, sizeof(d->text_dirty));
    rgb_lgfx_surface_print_ansi(d, text);
    show_locked(d);
    if (d->lcd->bus.single_buffer) {
        return; /* drawn on screen, no other buffer to keep in step */
    }
    /* The new back buffer still holds the frame before: copy only the rows
     * this print touched (a full 768 KB copy per line starved the scan-out). */
    uint16_t *dst = buffer_at(d, back_index(d));
    const uint16_t *src = buffer_at(d, back_index(d) ^ 1);
    const size_t w = d->config.width;
    for (uint32_t r = 0; r < d->config.height; r++) {
        if (d->text_dirty[r >> 3] & (1U << (r & 7))) {
            memcpy(dst + r * w, src + r * w, w * 2U);
        }
    }
}

/* ---- coloured text spans (see solar_os_display.h) ---- */

extern "C" void solar_os_display_text_spans_begin(void)
{
    if (!RGB_LGFX_COLOUR_HINTS) return;
    rgb_lgfx_t *d = s_active;
    if (d != NULL) {
        d->pending_count = 0;
    }
}

extern "C" void solar_os_display_text_span(int x, int y, int width, int height, uint32_t rgb888)
{
    if (!RGB_LGFX_COLOUR_HINTS) return;
    rgb_lgfx_t *d = s_active;
    if (d == NULL || width <= 0 || height <= 0 || d->pending_count >= RGB_LGFX_TEXT_SPANS_MAX) {
        return;
    }
    text_span_t *sp = &d->pending[d->pending_count++];
    sp->x = (int16_t)x;
    sp->y = (int16_t)y;
    sp->w = (int16_t)width;
    sp->h = (int16_t)height;
    sp->color = swap16(rgb888_to_565(rgb888));
}

extern "C" void solar_os_display_text_spans_commit(void)
{
    if (!RGB_LGFX_COLOUR_HINTS) return;
    rgb_lgfx_t *d = s_active;
    if (d == NULL) {
        return;
    }
    xSemaphoreTakeRecursive(d->lock, portMAX_DELAY);
    memcpy(d->spans, d->pending, sizeof(text_span_t) * d->pending_count);
    d->span_count = d->pending_count;
    /* Spans arrive row by row; keep them sorted by y for the renderer. */
    for (uint16_t i = 1; i < d->span_count; i++) {
        text_span_t t = d->spans[i];
        int j = (int)i - 1;
        while (j >= 0 && d->spans[j].y > t.y) {
            d->spans[j + 1] = d->spans[j];
            j--;
        }
        d->spans[j + 1] = t;
    }
    memset(d->span_sig, 0, sizeof(d->span_sig));
    for (uint16_t i = 0; i < d->span_count; i++) {
        const text_span_t *sp = &d->spans[i];
        const uint32_t v = ((uint32_t)(uint16_t)sp->x << 16) ^ (uint32_t)(uint16_t)sp->w ^
            ((uint32_t)sp->color << 7);
        for (int tr = sp->y / 8; tr <= (sp->y + sp->h - 1) / 8; tr++) {
            if (tr >= 0 && tr < RGB_LGFX_TILE_ROWS_MAX) {
                d->span_sig[tr] = (d->span_sig[tr] ^ v) * 16777619U + 1U;
            }
        }
    }
    xSemaphoreGiveRecursive(d->lock);
}

extern "C" void solar_os_display_scroll_hint(int y0, int y1, int dy)
{
    rgb_lgfx_t *d = s_active;
    if (d == NULL || dy == 0) {
        return;
    }
    xSemaphoreTakeRecursive(d->lock, portMAX_DELAY);
    if (d->single) {
        if (d->scroll_pending && (d->scroll_y0 != y0 || d->scroll_y1 != y1)) {
            /* another area moved too: the present sees a new window and
             * redraws it */
            d->scroll_dy = 0;
        }
        d->scroll_y0 = (int16_t)y0;
        d->scroll_y1 = (int16_t)y1;
        d->scroll_dy += dy;
        d->scroll_pending = true;
    }
    xSemaphoreGiveRecursive(d->lock);
}

extern "C" void solar_os_display_set_single_buffer(bool on)
{
    rgb_lgfx_set_single_buffer(s_active, on);
}

extern "C" bool solar_os_display_text_spans_supported(void)
{
    return RGB_LGFX_COLOUR_HINTS && s_active != NULL;
}

extern "C" void solar_os_display_logo_hint(int center_x, int center_y, int radius)
{
    rgb_lgfx_t *d = s_active;
    if (!RGB_LGFX_COLOUR_HINTS || d == NULL) {
        return;
    }
    xSemaphoreTakeRecursive(d->lock, portMAX_DELAY);
    const int sun_r = radius > 0 ? (radius * 53) / 100 : 0;
    if (d->logo_x != center_x || d->logo_y != center_y || d->logo_r != sun_r) {
        d->logo_x = (int16_t)center_x;
        d->logo_y = (int16_t)center_y;
        /* The whole sun (rays reach 1.9x its disc) fits in the splash
         * disc's own area, so the "SolarOS" title below stays visible. */
        d->logo_r = (int16_t)(radius > 0 ? (radius * 53) / 100 : 0);
        /* the logo rows must be redrawn in both frame buffers */
        set_shadow_valid(d, 0, false);
        set_shadow_valid(d, 1, false);
    }
    xSemaphoreGiveRecursive(d->lock);
}
