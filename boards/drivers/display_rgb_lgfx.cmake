set(SOLAR_OS_BOARD_DISPLAY_DRIVER "rgb_lgfx")
# The panel's frame buffers live outside SolarOS's managed PSRAM region:
# 1.5 MiB kept there instead of 512 KiB.
list(APPEND SOLAR_OS_BOARD_COMPILE_DEFINITIONS SOLAR_OS_PSRAM_GENERAL_RESERVE_BYTES=1572864)
list(APPEND SOLAR_OS_BOARD_REQUIRED_PACKAGES driver_display_rgb_lgfx)
