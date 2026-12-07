# LovyanGFX 1.2.7 with the local ESP32-S3 Bus_RGB modifications
# (bounce-buffer / double frame buffer driver, esp32 core 3.3.x port).
#
# Only the pieces the SolarOS RGB panel driver uses are compiled: the
# LGFX_Device core, the frame-buffer panel classes, the ESP32 common layer and
# the ESP32-S3 RGB bus/panel. The large IPA/efont glyph tables are not vendored.
# The RGB bus exists only on the ESP32-S3; elsewhere this is an empty component
# so the other SolarOS boards are not affected.
if(NOT IDF_TARGET STREQUAL "esp32s3")
    idf_component_register()
    return()
endif()

set(LGFX_SRC "${CMAKE_CURRENT_LIST_DIR}/src")

file(GLOB LGFX_SRCS
    "${LGFX_SRC}/lgfx/utility/*.c"
    "${LGFX_SRC}/lgfx/v1/*.cpp"
    "${LGFX_SRC}/lgfx/v1/misc/*.cpp"
)
list(APPEND LGFX_SRCS
    "${LGFX_SRC}/lgfx/v1/panel/Panel_Device.cpp"
    "${LGFX_SRC}/lgfx/v1/panel/Panel_FrameBufferBase.cpp"
    "${LGFX_SRC}/lgfx/v1/platforms/esp32/common.cpp"
)
list(APPEND LGFX_SRCS
    "${LGFX_SRC}/lgfx/v1/platforms/esp32s3/Bus_RGB.cpp"
    "${LGFX_SRC}/lgfx/v1/platforms/esp32s3/Panel_RGB.cpp"
)

idf_component_register(
    SRCS ${LGFX_SRCS}
    INCLUDE_DIRS "src"
    REQUIRES esp_lcd esp_driver_gpio esp_driver_i2c esp_driver_spi esp_driver_ledc
             esp_timer esp_pm efuse nvs_flash esp_mm hal soc esp_hw_support
)

target_compile_options(${COMPONENT_LIB} PRIVATE
    -Wno-error
    -Wno-unused-variable
    -Wno-unused-function
    -Wno-maybe-uninitialized
    -Wno-missing-field-initializers
)
