/*----------------------------------------------------------------------------/
  Lovyan GFX - Graphics library for embedded devices.

Original Source:
 https://github.com/lovyan03/LovyanGFX/

Licence:
 [FreeBSD](https://github.com/lovyan03/LovyanGFX/blob/master/license.txt)

Author:
 [lovyan03](https://twitter.com/lovyan03)

Contributors:
 [ciniml](https://github.com/ciniml)
 [mongonta0716](https://github.com/mongonta0716)
 [tobozo](https://github.com/tobozo)
/----------------------------------------------------------------------------*/
#pragma once

#if __has_include (<esp_lcd_panel_rgb.h>)
#include <esp_lcd_panel_io.h>
#include <esp_lcd_panel_rgb.h>
#include <esp_lcd_panel_vendor.h>
#include <esp_lcd_panel_ops.h>
#include <esp_lcd_panel_interface.h>


#include <esp_private/gdma.h>
#include <hal/dma_types.h>

#include "../../Bus.hpp"
#include "../../panel/Panel_FrameBufferBase.hpp"
#include "../common.hpp"

struct lcd_cam_dev_t;
struct esp_rgb_panel_t;

namespace lgfx
{
 inline namespace v1
 {
//----------------------------------------------------------------------------

  class Bus_RGB : public IBus
  {
  public:
    struct config_t
    {
      Panel_FrameBufferBase* panel = nullptr;

      // LCD_CAM peripheral number. No need to change (only 0 for ESP32-S3.)
      int8_t port = 0;

      // pixel clock
      uint32_t freq_write = 16000000;

      int8_t pin_pclk = -1;
      int8_t pin_vsync = -1;
      int8_t pin_hsync = -1;
      int8_t pin_henable = -1;
      union
      {
        int8_t pin_data[16];
        struct
        {
          int8_t pin_d0;
          int8_t pin_d1;
          int8_t pin_d2;
          int8_t pin_d3;
          int8_t pin_d4;
          int8_t pin_d5;
          int8_t pin_d6;
          int8_t pin_d7;
          int8_t pin_d8;
          int8_t pin_d9;
          int8_t pin_d10;
          int8_t pin_d11;
          int8_t pin_d12;
          int8_t pin_d13;
          int8_t pin_d14;
          int8_t pin_d15;
        };
      };

      int8_t hsync_pulse_width = 0;
      int8_t hsync_back_porch = 0;
      int8_t hsync_front_porch = 0;
      int8_t vsync_pulse_width = 0;
      int8_t vsync_back_porch = 0;
      int8_t vsync_front_porch = 0;
      bool hsync_polarity = 0;
      bool vsync_polarity = 0;
      bool pclk_active_neg = 1;
      bool de_idle_high = 0;
      bool pclk_idle_high = 0;
    };

    const config_t& config(void) const { return _cfg; }
    void config(const config_t& config);

    bus_type_t busType(void) const override { return bus_type_t::bus_unknown; }

    bool init(void) override;
    void release(void) override;

    void beginTransaction(void) override {}
    void endTransaction(void) override {}
    void wait(void) override {}
    bool busy(void) const override { return false; }

    void flush(void) override {}
    bool writeCommand(uint32_t data, uint_fast8_t bit_length) override { return true; }
    void writeData(uint32_t data, uint_fast8_t bit_length) override {}
    void writeDataRepeat(uint32_t data, uint_fast8_t bit_length, uint32_t count) override {}
    void writePixels(pixelcopy_t* param, uint32_t length) override {}
    void writeBytes(const uint8_t* data, uint32_t length, bool dc, bool use_dma) override {}

    void initDMA(void) override {}
    void addDMAQueue(const uint8_t* data, uint32_t length) override {}
    void execDMAQueue(void) override {}
    uint8_t* getDMABuffer(uint32_t length) override;

    void beginRead(void) override {}
    void endRead(void) override {}
    uint32_t readData(uint_fast8_t bit_length) override { return 0; }
    bool readBytes(uint8_t* dst, uint32_t length, bool use_dma) override { return false; }
    void readPixels(void* dst, pixelcopy_t* param, uint32_t length) override {}
 uint8_t *_frame_buffer = nullptr;
uint8_t * _frame_buffer_display=nullptr;
 uint8_t *frame_buffers[2];
 void display();
 void show();
 // SolarOS: route the 16 data lines so that a native (little-endian) RGB565
 // pixel reaches the panel as is, instead of LovyanGFX's byte-swapped one.
 // Only the GPIO matrix changes: free, at any time.
 void setNativeByteOrder(bool native);
 bool switchbuffer=false;
 bool  copy_buffer_done=false;
 bool  copy_buffer=false;
 int pixel_size;
 // SolarOS: the pixel_size the bounce ring was last used with
 int ring_pixel_size = 0;
 // SolarOS: one screen line in CPU cycles, and the last line interrupt's time
 uint32_t _line_cycles = 1;
 uint32_t _eof_time = 0;
 bool _eof_seen = false;
 // SolarOS: never use the direct PSRAM scan-out (pixel_size 1 included);
 // every line goes through the internal bounce buffers.
 bool bounce_only = false;
 // SolarOS: number of bounce line buffers (refill distance); must divide 480.
 int bounce_lines = 8;
 // SolarOS: when true (bounce mode), show() swaps at VSYNC and the VSYNC
 // interrupt fills the whole bounce ring with lines 0..N-1 of the frame about
 // to start before the DMA restarts (as I2SClocklessLedDriver pre-fills its
 // DMA buffers): the top of every frame is right even if a refill came late.
 bool bounce_prefill = false;
 uint16_t offset;
 // SolarOS: a vertical scroll window for pixel_size 1 (bounce mode), e.g. the
 // text area of an editor: screen lines win_top..win_bottom-1 show frame
 // buffer rows win_top + (line - win_top + win_offset) % (win_bottom - win_top),
 // the lines outside it are not moved. Scrolling the window by n lines is
 // then win_offset += n and drawing the n new lines, not redrawing it all.
 // setScrollWindow() queues the values; the VSYNC interrupt applies them at
 // the start of the next frame (win_pending is true until then).
 // bottom <= top: no window.
 void setScrollWindow(int top, int bottom, int offset)
 {
   win_pend_top = top;
   win_pend_bottom = bottom;
   win_pend_offset = offset;
   win_pending = true;
 }
 volatile int win_top = 0;
 volatile int win_bottom = 0;
 volatile int win_offset = 0;
 volatile bool win_pending = false;
 volatile int win_pend_top = 0;
 volatile int win_pend_bottom = 0;
 volatile int win_pend_offset = 0;
 // SolarOS: single buffering: getDMABuffer() (where LovyanGFX draws) returns
 // the buffer on screen instead of the hidden one; the caller does not call
 // show() then (nothing to swap).
 bool single_buffer = false;
  private:
    config_t _cfg;
    uint32_t time;
    uint32_t tt=0;
    uint32_t count=0;
    int NB_DMA_BUFFERS;
    int current_buffer;
    int __width;
    volatile SemaphoreHandle_t Show_sem = NULL;
    dma_descriptor_t _dmadesc_restart,_dmadesc_restart2;
    dma_descriptor_t* _dmadesc = nullptr;
    // pixel_size 1: the DMA reads the frame buffers in PSRAM directly, one descriptor chain per buffer
    // (480 lines). The last line of a frame links to _junction, which loads the first pixels of the
    // next frame into the LCD FIFO, then the DMA stalls on _blank until the VSYNC restart.
    dma_descriptor_t* _fbdesc[2] = { nullptr, nullptr };
    dma_descriptor_t _junction, _blank;
    uint8_t* _blank_buf = nullptr;
    volatile int _junction_target = 0;  // frame buffer _junction points to
    volatile int _junction_done = -1;   // frame buffer _junction loaded at the end of the last frame
    int _direct_offset = 0;
    bool _direct = false;
    int _skip_bytes = 0;
    size_t _fb_len = 0;
    void setJunction(int fb, int offset);
    uint8_t current_frame_buffer_display;
    
    esp_lcd_i80_bus_handle_t _i80_bus = nullptr;
    int32_t _dma_ch;

    esp_lcd_panel_handle_t _panel_handle = nullptr;

   
    intr_handle_t _intr_handle;
    // intr_handle_t _intr_handle;
    static void lcd_default_isr_handler(void *args);
      static void gdma_isr_handler(void *arg);
      static void fillBuffer(uint16_t *dest,uint16_t *from,uint8_t pixel_size);
      // copies screen line `line` (pixel_size, offset applied) into a bounce buffer
      static void fillLine(Bus_RGB *me, uint16_t *dest, int line);
      // static void wait();
    
  };

//----------------------------------------------------------------------------
 }
}
static volatile int truc;

#endif