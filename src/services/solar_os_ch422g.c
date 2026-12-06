#include "solar_os_ch422g.h"

#include <string.h>

#include "esp_check.h"
#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "solar_os_buses.h"

/* CH422G, the I2C output expander of ESP32-S3 RGB-panel boards (MaTouch and
 * Waveshare 7"): no registers, a command is one byte written to its own
 * address. 0x24 sets the mode (0x01: IO0..7 are outputs), 0x38 writes the
 * eight outputs. Early, so that what its lines power (panel and touch reset,
 * backlight, the USB port selection) is set before those devices attach.
 *
 * Bindings: i2c (bus), output (the eight lines), and optionally reset_pulse:
 * lines held low first, then released with the others (the reset of a touch
 * controller). With touch_int, the GPIO of a GT911's INT line, that line is
 * held low through the reset, which makes the GT911 answer at 0x5D, then
 * released (an input) before the touch driver attaches and takes it: it is
 * a parameter, not a GPIO binding, because the two uses never overlap. */

#define CH422G_ADDR_MODE 0x24
#define CH422G_ADDR_OUTPUT 0x38
#define CH422G_MODE_OUTPUT 0x01

static const char *TAG = "ch422g";

typedef struct {
    bool active;
    char name[SOLAR_OS_EXPANSION_DEVICE_NAME_MAX];
    char i2c_bus[SOLAR_OS_EXPANSION_TARGET_MAX];
    uint8_t output;
} ch422g_device_t;

static ch422g_device_t device;

static esp_err_t command(const char *bus, uint8_t address, uint8_t value)
{
    return solar_os_bus_i2c_transmit(bus, address, &value, 1);
}

static esp_err_t attach(const char *name, const solar_os_expansion_binding_t *bindings, size_t count)
{
    if (device.active || name == NULL || name[0] == '\0')
        return ESP_ERR_INVALID_STATE;
    char bus[SOLAR_OS_EXPANSION_TARGET_MAX] = {0};
    int output = -1, pulse = 0, touch_int = -1;
    for (size_t i = 0; bindings != NULL && i < count; i++) {
        const solar_os_expansion_binding_t *b = &bindings[i];
        if (b->kind == SOLAR_OS_EXPANSION_BINDING_I2C_BUS && bus[0] == '\0')
            strlcpy(bus, b->target, sizeof(bus));
        else if (b->kind == SOLAR_OS_EXPANSION_BINDING_PARAMETER && strcmp(b->role, "output") == 0)
            output = b->value;
        else if (b->kind == SOLAR_OS_EXPANSION_BINDING_PARAMETER && strcmp(b->role, "reset_pulse") == 0)
            pulse = b->value;
        else if (b->kind == SOLAR_OS_EXPANSION_BINDING_PARAMETER && strcmp(b->role, "touch_int") == 0)
            touch_int = b->value;
        else
            return ESP_ERR_INVALID_ARG;
    }
    if (bus[0] == '\0' || output < 0 || output > 0xFF || pulse < 0 || pulse > 0xFF || (touch_int >= 0 && !GPIO_IS_VALID_OUTPUT_GPIO(touch_int)) ||
        !solar_os_expansion_find_i2c_bus(bus, NULL, NULL))
        return ESP_ERR_INVALID_ARG;

    ESP_RETURN_ON_ERROR(command(bus, CH422G_ADDR_MODE, CH422G_MODE_OUTPUT), TAG, "CH422G not found on %s", bus);
    if (pulse != 0) {
        ESP_RETURN_ON_ERROR(command(bus, CH422G_ADDR_OUTPUT, (uint8_t)(output & ~pulse)), TAG, "output");
        vTaskDelay(pdMS_TO_TICKS(100));
        if (touch_int >= 0) {
            gpio_reset_pin((gpio_num_t)touch_int);
            gpio_set_direction((gpio_num_t)touch_int, GPIO_MODE_OUTPUT);
            gpio_set_level((gpio_num_t)touch_int, 0);
            vTaskDelay(pdMS_TO_TICKS(100));
        }
    }
    ESP_RETURN_ON_ERROR(command(bus, CH422G_ADDR_OUTPUT, (uint8_t)output), TAG, "output");
    if (pulse != 0) {
        vTaskDelay(pdMS_TO_TICKS(200)); /* what was reset starts */
        if (touch_int >= 0)
            gpio_set_direction((gpio_num_t)touch_int, GPIO_MODE_INPUT);
    }
    memset(&device, 0, sizeof(device));
    strlcpy(device.name, name, sizeof(device.name));
    strlcpy(device.i2c_bus, bus, sizeof(device.i2c_bus));
    device.output = (uint8_t)output;
    device.active = true;
    return ESP_OK;
}

static esp_err_t detach(const char *name)
{
    if (!device.active || name == NULL || strcmp(name, device.name) != 0)
        return ESP_ERR_NOT_FOUND;
    memset(&device, 0, sizeof(device)); /* the lines keep their levels */
    return ESP_OK;
}

static const solar_os_expansion_binding_spec_t bindings[] = {
    {.key = "i2c", .value_hint = "bus", .kind = SOLAR_OS_EXPANSION_BINDING_I2C_BUS, .required = true},
    {.key = "output", .value_hint = "0..255", .kind = SOLAR_OS_EXPANSION_BINDING_PARAMETER, .role = "output",
     .required = true, .has_value_range = true, .min_value = 0, .max_value = 255},
    {.key = "reset_pulse", .value_hint = "0..255", .kind = SOLAR_OS_EXPANSION_BINDING_PARAMETER, .role = "reset_pulse",
     .has_value_range = true, .min_value = 0, .max_value = 255},
    {.key = "touch_int", .value_hint = "gpio", .kind = SOLAR_OS_EXPANSION_BINDING_PARAMETER, .role = "touch_int",
     .has_value_range = true, .min_value = 0, .max_value = 48},
};

const solar_os_expansion_driver_t solar_os_ch422g_expansion_driver = {
    .name = "ch422g",
    .category = SOLAR_OS_EXPANSION_CATEGORY_UTILITY,
    .summary = "CH422G I2C output expander",
    .required_capabilities = SOLAR_OS_BOARD_CAP_EXPANSION_I2C,
    .early = true,
    .binding_specs = bindings,
    .binding_spec_count = sizeof(bindings) / sizeof(bindings[0]),
    .attach = attach,
    .detach = detach,
};
