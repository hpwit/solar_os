# Vendored LovyanGFX

Source: the locally modified LovyanGFX 1.2.7 (`~/Documents/Arduino/libraries/LovyanGFX`),
with its custom ESP32-S3 `Bus_RGB` (double frame buffer in PSRAM, bounce line buffers,
VSYNC swap in `show()`, `pixel_size` scaling, hardware `offset` scroll) and `Panel_RGB`
(`resetWriteBuffer()`).

Not vendored: the IPA and efont glyph tables (`src/lgfx/Fonts/IPA/*.c`, `src/lgfx/Fonts/efont/*.c`).

Changes needed to build under plain ESP-IDF 5.5 (no Arduino core, no FreeRTOS
backward-compatibility names):

- `Bus_RGB.hpp`: `xSemaphoreHandle` -> `SemaphoreHandle_t`.
- `Panel_RGB.cpp`: include `<esp_log.h>` (it uses `ESP_LOGE`).
- `Bus_RGB.cpp`: the two frame buffers are allocated with `heap_caps_malloc(len + 64)`
  and aligned to 64 bytes by hand, with a NULL check. SolarOS keeps most of PSRAM in its
  own arena, which serves PSRAM requests aligned to at most 16 bytes; the original
  `heap_caps_aligned_alloc(64, 768000)` came back NULL and the `memset` crashed.
- `Bus_RGB.cpp`: the level-3 LCD_CAM (VSYNC) interrupt is allocated before
  `esp_lcd_new_i80_bus()`. ESP-IDF's i80 driver allocates the same shared source with
  `LOWMED`; allocated first, it took a level-1 line under SolarOS and Bus_RGB could then
  only share it at level 1 (jitter). If level 3 is unavailable, level 2 is tried before
  the default priority.
- `Bus_RGB.hpp/.cpp`: public `bool bounce_only` (default false = unchanged behaviour).
  When true, the VSYNC ISR never switches to the direct PSRAM scan-out, so pixel size 1
  also goes through the bounce line buffers. SolarOS sets it: the direct path shook.
- `Bus_RGB.hpp/.cpp`: public `int bounce_lines` (default 8 = unchanged) sets the number of
  bounce line buffers (refill distance). SolarOS keeps 8: 16 left refills pending across
  the VSYNC restart (occasional glitches).
- `Bus_RGB.cpp`: `show()` skips the full frame-buffer cache write-back when `bounce_only`
  is set (only the CPU reads the frame buffer then, as noted in the keyboard5inch sketch).
- `Bus_RGB.hpp/.cpp`: public `bool bounce_prefill` (default false = unchanged). When true
  (bounce mode), `show()` swaps at VSYNC and the VSYNC interrupt fills every bounce line
  buffer with lines 0..N-1 of the frame about to start before restarting the DMA, as
  I2SClocklessLedDriver pre-fills its DMA buffers. The per-line copy is factored into
  `fillLine()`, used by both interrupts. SolarOS uses it with `bounce_lines` = 10.
- `Bus_RGB`: `fillLine()` keeps only the original per-size loops,
  `pixel_size` 1..5 (each pixel n x n) and 6 (3 x 1): it runs in the DMA
  interrupt for every line, so it stays as short as it was. (A version with
  25 resolutions through `pixel_div_x` / `pixel_div_y` made the panel
  flicker and was removed.) SolarOS's `setResolution()` offers these six.
- `Bus_RGB`: `pixel_size` 7 is a 400 x 240 window in the middle of the panel,
  each pixel once, black around it (`setResolution(W400x240)`): 800 bytes of
  PSRAM a line on 240 lines, none on the others.
- `Bus_RGB`: with `bounce_prefill`, the VSYNC interrupt fills two lines,
  restarts the DMA, then fills the rest of the ring (filling it all first
  restarted it up to 700 us late under PSRAM load: the picture shifted).
- `Bus_RGB`: the line interrupt's count of lines sent is no longer modulo the
  ring (time since the last interrupt): no more 10-line jumps.
- `Bus_RGB`: a vertical scroll window for `pixel_size` 1 in bounce mode
  (`setScrollWindow(top, bottom, offset)`, `win_*`): screen lines `top` to
  `bottom - 1` read frame buffer row `top + (line - top + offset) %
  (bottom - top)`, the other lines are not moved, so a text area scrolls by
  changing `offset` and drawing only the new lines while a header and a
  footer stay put. The values are queued and applied by the VSYNC interrupt
  at the start of a frame (`win_pending` until then). No window (the
  default) is the line copy as before plus two compares.
