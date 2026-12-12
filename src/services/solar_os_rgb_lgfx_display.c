#include "solar_os_rgb_lgfx_display.h"

#include <errno.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "rgb_lgfx.h"
#include "solar_os_board_display.h"
#include "solar_os_config.h"
#include "solar_os_display.h"

/* Defaults: MaTouch / ESP32-S3 7" 800x480 wiring (Matouch7.h). A board
 * manifest overrides any of them from [defines]. */
#ifndef SOLAR_OS_BOARD_DISPLAY_WIDTH
#define SOLAR_OS_BOARD_DISPLAY_WIDTH 800
#endif
#ifndef SOLAR_OS_BOARD_DISPLAY_HEIGHT
#define SOLAR_OS_BOARD_DISPLAY_HEIGHT 480
#endif
#ifndef SOLAR_OS_BOARD_RGB_PCLK_HZ
#define SOLAR_OS_BOARD_RGB_PCLK_HZ 20000000
#endif
#ifndef SOLAR_OS_BOARD_RGB_DATA_PINS
/* B0..B4, G0..G5, R0..R4 */
#define SOLAR_OS_BOARD_RGB_DATA_PINS 14, 38, 18, 17, 10, 39, 0, 45, 48, 47, 21, 1, 2, 42, 41, 40
#endif
#ifndef SOLAR_OS_BOARD_RGB_PIN_HENABLE
#define SOLAR_OS_BOARD_RGB_PIN_HENABLE 5
#endif
#ifndef SOLAR_OS_BOARD_RGB_PIN_VSYNC
#define SOLAR_OS_BOARD_RGB_PIN_VSYNC 3
#endif
#ifndef SOLAR_OS_BOARD_RGB_PIN_HSYNC
#define SOLAR_OS_BOARD_RGB_PIN_HSYNC 46
#endif
#ifndef SOLAR_OS_BOARD_RGB_PIN_PCLK
#define SOLAR_OS_BOARD_RGB_PIN_PCLK 7
#endif
#ifndef SOLAR_OS_BOARD_RGB_HSYNC_TIMING
/* front porch, pulse width, back porch */
#define SOLAR_OS_BOARD_RGB_HSYNC_TIMING 8, 4, 8
#endif
#ifndef SOLAR_OS_BOARD_RGB_VSYNC_TIMING
#define SOLAR_OS_BOARD_RGB_VSYNC_TIMING 8, 4, 8
#endif
#ifndef SOLAR_OS_BOARD_RGB_PCLK_IDLE_HIGH
#define SOLAR_OS_BOARD_RGB_PCLK_IDLE_HIGH 1
#endif
#ifndef SOLAR_OS_BOARD_RGB_BACKLIGHT_PIN
#define SOLAR_OS_BOARD_RGB_BACKLIGHT_PIN -1 /* the expander's, if any */
#endif
#ifndef SOLAR_OS_BOARD_RGB_BACKLIGHT_ACTIVE_LOW
#define SOLAR_OS_BOARD_RGB_BACKLIGHT_ACTIVE_LOW 0
#endif
#ifndef SOLAR_OS_BOARD_RGB_EXPANDER_ON_VALUE
/* CH422G EXIO1 touch reset, EXIO2 backlight, EXIO3 LCD reset, EXIO5 USB
 * select high; EXIO4 (SD CS) low. */
#define SOLAR_OS_BOARD_RGB_EXPANDER_ON_VALUE 0x2E
#endif
#ifndef SOLAR_OS_BOARD_RGB_TOUCH_INT_PIN
/* GT911 INT, held low while the expander resets the touch controller. */
#define SOLAR_OS_BOARD_RGB_TOUCH_INT_PIN -1
#endif
#ifndef SOLAR_OS_BOARD_RGB_EXPANDER_BACKLIGHT_BIT
#define SOLAR_OS_BOARD_RGB_EXPANDER_BACKLIGHT_BIT 0x04
#endif

typedef struct {
    bool active;
    bool primary;
    char name[SOLAR_OS_EXPANSION_DEVICE_NAME_MAX];
    char i2c_bus[SOLAR_OS_EXPANSION_TARGET_MAX];
    rgb_lgfx_t *driver;
    solar_os_board_display_t display;
} rgb_device_t;

static rgb_device_t *device;

static rgb_lgfx_t *drv(const solar_os_board_display_t *display)
{
    return display != NULL ? (rgb_lgfx_t *)display->driver : NULL;
}

static esp_err_t set_power_save(solar_os_board_display_t *display, bool enabled)
{
    return rgb_lgfx_set_power_save(drv(display), enabled);
}

static bool brightness_supported(const solar_os_board_display_t *display)
{
    return display != NULL && device != NULL && device->i2c_bus[0] != '\0';
}

static esp_err_t get_brightness(const solar_os_board_display_t *display, uint8_t *percent)
{
    if (display == NULL || percent == NULL) return ESP_ERR_INVALID_ARG;
    *percent = rgb_lgfx_get_backlight(drv(display));
    return ESP_OK;
}

static esp_err_t set_brightness(solar_os_board_display_t *display, uint8_t percent)
{
    return rgb_lgfx_set_backlight(drv(display), percent);
}

static esp_err_t set_colors(solar_os_board_display_t *display, uint32_t fg, uint32_t bg)
{
    return rgb_lgfx_set_colors(drv(display), fg, bg);
}

static esp_err_t present_mono(solar_os_board_display_t *display,
                              const uint8_t *bitmap, size_t bitmap_size,
                              uint16_t x, uint16_t y, uint16_t width,
                              uint16_t height, uint16_t stride, bool inverted)
{
    return rgb_lgfx_present_mono_xbm(drv(display), bitmap, bitmap_size, x, y,
                                     width, height, stride, inverted);
}

static esp_err_t present_frame(solar_os_board_display_t *display,
                               const solar_os_display_raster_t *frame)
{
    return rgb_lgfx_present_frame(drv(display), frame);
}

static esp_err_t target_present_frame(void *context, const solar_os_display_raster_t *frame)
{
    return rgb_lgfx_present_frame((rgb_lgfx_t *)context, frame);
}

static esp_err_t present_surface(solar_os_board_display_t *display,
                                 const solar_os_display_surface_t *surface)
{
    return rgb_lgfx_present_surface(drv(display), surface);
}

static esp_err_t target_present_surface(void *context, const solar_os_display_surface_t *surface)
{
    return rgb_lgfx_present_surface((rgb_lgfx_t *)context, surface);
}

static const solar_os_board_display_ops_t display_ops = {
    .set_power_save = set_power_save,
    .brightness_supported = brightness_supported,
    .get_brightness = get_brightness,
    .set_brightness = set_brightness,
    .set_colors = set_colors,
    .present_mono_xbm = present_mono,
    .present_frame = present_frame,
    .present_surface = present_surface,
};

#define RGB_FRAME_FORMATS (SOLAR_OS_DISPLAY_FORMAT_MONO1_BIT | \
                           SOLAR_OS_DISPLAY_FORMAT_INDEX2_BIT | \
                           SOLAR_OS_DISPLAY_FORMAT_INDEX8_BIT | \
                           SOLAR_OS_DISPLAY_FORMAT_RGB565_BIT)

static esp_err_t attach(const char *name,
                        const solar_os_expansion_binding_t *bindings,
                        size_t binding_count)
{
    static const int8_t data_pins[16] = {SOLAR_OS_BOARD_RGB_DATA_PINS};
    static const uint8_t hsync[3] = {SOLAR_OS_BOARD_RGB_HSYNC_TIMING};
    static const uint8_t vsync[3] = {SOLAR_OS_BOARD_RGB_VSYNC_TIMING};
    if (device != NULL || name == NULL || name[0] == '\0') {
        return ESP_ERR_INVALID_STATE;
    }
    char i2c_bus[SOLAR_OS_EXPANSION_TARGET_MAX] = {0};
    for (size_t i = 0; i < binding_count; i++) {
        const solar_os_expansion_binding_t *b = &bindings[i];
        if (b->kind == SOLAR_OS_EXPANSION_BINDING_I2C_BUS && i2c_bus[0] == '\0') {
            strlcpy(i2c_bus, b->target, sizeof(i2c_bus));
        } else {
            return ESP_ERR_INVALID_ARG;
        }
    }

    rgb_lgfx_config_t config = {
        .width = SOLAR_OS_BOARD_DISPLAY_WIDTH,
        .height = SOLAR_OS_BOARD_DISPLAY_HEIGHT,
        .pclk_hz = SOLAR_OS_BOARD_RGB_PCLK_HZ,
        .pin_henable = SOLAR_OS_BOARD_RGB_PIN_HENABLE,
        .pin_vsync = SOLAR_OS_BOARD_RGB_PIN_VSYNC,
        .pin_hsync = SOLAR_OS_BOARD_RGB_PIN_HSYNC,
        .pin_pclk = SOLAR_OS_BOARD_RGB_PIN_PCLK,
        .hsync_front_porch = hsync[0],
        .hsync_pulse_width = hsync[1],
        .hsync_back_porch = hsync[2],
        .vsync_front_porch = vsync[0],
        .vsync_pulse_width = vsync[1],
        .vsync_back_porch = vsync[2],
        .pclk_idle_high = SOLAR_OS_BOARD_RGB_PCLK_IDLE_HIGH,
        .expander_i2c_bus = i2c_bus,
        .touch_int_pin = SOLAR_OS_BOARD_RGB_TOUCH_INT_PIN,
        .expander_on_value = SOLAR_OS_BOARD_RGB_EXPANDER_ON_VALUE,
        .backlight_bit = SOLAR_OS_BOARD_RGB_EXPANDER_BACKLIGHT_BIT,
        .backlight_pin = SOLAR_OS_BOARD_RGB_BACKLIGHT_PIN,
        .backlight_active_low = SOLAR_OS_BOARD_RGB_BACKLIGHT_ACTIVE_LOW,
        .rotation = U8G2_R0,
    };
    memcpy(config.data_pins, data_pins, sizeof(config.data_pins));

    device = heap_caps_calloc(1, sizeof(*device), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (device == NULL) {
        return ESP_ERR_NO_MEM;
    }
    strlcpy(device->i2c_bus, i2c_bus, sizeof(device->i2c_bus));
    esp_err_t ret = rgb_lgfx_init(&config, &device->driver);
    if (ret != ESP_OK) {
        heap_caps_free(device);
        device = NULL;
        return ret;
    }
    strlcpy(device->name, name, sizeof(device->name));
    u8g2_t *const u8g2 = rgb_lgfx_get_u8g2(device->driver);
    device->display = (solar_os_board_display_t) {
        .ops = &display_ops,
        .driver = device->driver,
        .driver_name = "rgb-lgfx",
        .u8g2 = u8g2,
        .controller = "RGB565 (LovyanGFX Bus_RGB)",
        .width = rgb_lgfx_width(device->driver),
        .height = rgb_lgfx_height(device->driver),
        .frame_formats = RGB_FRAME_FORMATS,
        .surface_formats = SOLAR_OS_DISPLAY_FORMAT_INDEX8_BIT,
        .preferred_stream_fps = 30,
        .max_stream_pixels_per_second = 800U * 480U * 30U,
        .ready = true,
    };
    device->primary = solar_os_display_target_is_board_primary(name);
    if (device->primary) {
        ret = solar_os_board_display_register_primary(&device->display);
    } else {
        solar_os_display_target_t target = {0};
        strlcpy(target.name, name, sizeof(target.name));
        strlcpy(target.source, "expansion", sizeof(target.source));
        strlcpy(target.driver, "rgb-lgfx", sizeof(target.driver));
        strlcpy(target.controller, "RGB565", sizeof(target.controller));
        strlcpy(target.role, "aux", sizeof(target.role));
        target.width = device->display.width;
        target.height = device->display.height;
        target.ready = true;
        target.frame_formats = RGB_FRAME_FORMATS;
        target.surface_formats = SOLAR_OS_DISPLAY_FORMAT_INDEX8_BIT;
        target.surface_context = device->driver;
        target.preferred_stream_fps = 30;
        target.max_stream_pixels_per_second = device->display.max_stream_pixels_per_second;
        target.u8g2 = u8g2;
        target.frame_context = device->driver;
        target.present_frame = target_present_frame;
        target.present_surface = target_present_surface;
        ret = solar_os_display_register_target(&target);
    }
    if (ret != ESP_OK) {
        rgb_lgfx_deinit(device->driver);
        heap_caps_free(device);
        device = NULL;
        return ret;
    }
    device->active = true;
    return ESP_OK;
}

static esp_err_t detach(const char *name)
{
    if (device == NULL || !device->active || name == NULL ||
        strcmp(name, device->name) != 0) {
        return ESP_ERR_NOT_FOUND;
    }
    const esp_err_t ret = device->primary ?
        solar_os_board_display_unregister_primary(&device->display) :
        solar_os_display_unregister_target(name);
    if (ret != ESP_OK) {
        return ret;
    }
    rgb_lgfx_deinit(device->driver);
    heap_caps_free(device);
    device = NULL;
    return ESP_OK;
}

/* ---- PROPOSED native service "framebuffer" (solaros-livescript
 * docs/host-hooks.md): a native program draws straight into the panel's
 * back buffer, as the MaTouch sketches and solarOSmatouch's asm did. While it
 * holds the panel, SolarOS's own presents are dropped (the program also holds
 * a display lease that keeps the terminal from drawing); release() repaints
 * the terminal. Pixels are native RGB565: the panel's data pins are routed
 * for them while the program holds it. */
typedef struct {
    uint32_t abi_version, struct_size;
    int (*acquire)(uint32_t *width, uint32_t *height, uint32_t *stride);
    uint16_t *(*back)(void);
    void (*show)(int keep);
    void (*release)(void);
    int (*set_pixel_size)(uint32_t size, uint32_t *width, uint32_t *height);
    int (*set_swapped)(int swapped);
} framebuffer_api_v1_t;

static bool fb_held;

static rgb_lgfx_t *fb_driver(void)
{
    return device != NULL && device->primary ? device->driver : NULL;
}

static int fb_acquire(uint32_t *width, uint32_t *height, uint32_t *stride)
{
    rgb_lgfx_t *d = fb_driver();
    if (d == NULL) return ENODEV;
    if (fb_held || rgb_lgfx_surface_acquire(d) != ESP_OK) return EBUSY;
    rgb_lgfx_surface_set_native_order(d, true);
    fb_held = true;
    if (width) *width = rgb_lgfx_width(d);
    if (height) *height = rgb_lgfx_height(d);
    if (stride) *stride = rgb_lgfx_surface_stride(d);
    return 0;
}

static uint16_t *fb_back(void)
{
    rgb_lgfx_t *d = fb_driver();
    return d != NULL && fb_held ? *rgb_lgfx_surface_back_buffer_slot(d) : NULL;
}

static void fb_show(int keep)
{
    rgb_lgfx_t *d = fb_driver();
    if (d == NULL || !fb_held) return;
    if (keep) rgb_lgfx_surface_show_keep(d);
    else rgb_lgfx_surface_show(d);
}

static void fb_release(void)
{
    rgb_lgfx_t *d = fb_driver();
    if (d == NULL || !fb_held) return;
    rgb_lgfx_surface_set_native_order(d, false);
    rgb_lgfx_surface_release(d);
    fb_held = false;
}

/* Each pixel of the buffer shown as size x size pixels of the panel (1..5):
 * the picture is the panel's size / size, rows still `stride` apart. Both
 * buffers are cleared. */
static int fb_set_pixel_size(uint32_t size, uint32_t *width, uint32_t *height)
{
    rgb_lgfx_t *d = fb_driver();
    if (d == NULL || !fb_held) return ENODEV;
    if (size < 1 || size > 5) return EINVAL;
    uint32_t w = 0, h = 0;
    rgb_lgfx_surface_set_pixel_size(d, (int)size, &w, &h);
    if (width) *width = w;
    if (height) *height = h;
    return 0;
}

/* Pixels with their two bytes swapped (1), as LovyanGFX keeps them and the
 * programs written for this panel's sketches draw them, or native RGB565
 * (0, the default after acquire()): only the data pins' routing changes. */
static int fb_set_swapped(int swapped)
{
    rgb_lgfx_t *d = fb_driver();
    if (d == NULL || !fb_held) return ENODEV;
    rgb_lgfx_surface_set_native_order(d, swapped == 0);
    return 0;
}

static const framebuffer_api_v1_t framebuffer_api = {
    1U, sizeof(framebuffer_api), fb_acquire, fb_back, fb_show, fb_release, fb_set_pixel_size,
    fb_set_swapped,
};

/* Looked up by solar_os_system_api.c's native_get_service() (weak there). */
const void *solar_os_native_framebuffer_service(uint32_t abi_version, uint32_t minimum_struct_size)
{
    return abi_version == 1U && minimum_struct_size <= sizeof(framebuffer_api) &&
           fb_driver() != NULL ? &framebuffer_api : NULL;
}

static const solar_os_expansion_binding_spec_t binding_specs[] = {
    {.key = "i2c", .value_hint = "bus", .kind = SOLAR_OS_EXPANSION_BINDING_I2C_BUS, .required = false},
};

const solar_os_expansion_driver_t solar_os_rgb_lgfx_expansion_driver = {
    .name = "rgb-lgfx",
    .category = SOLAR_OS_EXPANSION_CATEGORY_DISPLAY,
    .summary = "ESP32-S3 parallel RGB panel (LovyanGFX Bus_RGB)",
    .required_capabilities = SOLAR_OS_BOARD_CAP_GFX,
    .early = true,
    .binding_specs = binding_specs,
    .binding_spec_count = sizeof(binding_specs) / sizeof(binding_specs[0]),
    .attach = attach,
    .detach = detach,
};
