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
#define ETS_GDMA_INTR_SOURCE ETS_DMA_OUT_CH0_INTR_SOURCE
#if defined(ESP_PLATFORM)
#include <sdkconfig.h>
#if defined(CONFIG_IDF_TARGET_ESP32S3)
#if __has_include(<esp_lcd_panel_rgb.h>)
#include "Bus_RGB.hpp"

#include <esp_lcd_panel_rgb.h>
#include <esp_cpu.h>
#include <esp_rom_sys.h>
#include <esp_pm.h>
#include <esp_cache.h>
#include <esp_log.h>
#include <esp_rom_gpio.h>
#include <rom/gpio.h>
#include <hal/gdma_ll.h>
#include <hal/gpio_ll.h>
#include <hal/gpio_hal.h>
#include <hal/lcd_ll.h>
#include <hal/lcd_hal.h>
#include <soc/lcd_periph.h>
#include <soc/lcd_cam_reg.h>
#include <soc/lcd_cam_struct.h>
#include <soc/gdma_channel.h>
#include <soc/gdma_reg.h>
#include <soc/gdma_struct.h>
#include "hal/gdma_ll.h"
#include "soc/gdma_struct.h"
#include "soc/gdma_reg.h"

#if __has_include(<esp_private/periph_ctrl.h>)
#include <esp_private/periph_ctrl.h>
#else
#include <driver/periph_ctrl.h>
#endif
#define INIT_START 0
namespace lgfx
{
  inline namespace v1
  {
    //----------------------------------------------------------------------------

    static __attribute__((always_inline)) inline volatile uint32_t *reg(uint32_t addr) { return (volatile uint32_t *)ETS_UNCACHED_ADDR(addr); }

    static lcd_cam_dev_t *getDev(int port)
    {
      return &LCD_CAM;
    }

    void Bus_RGB::config(const config_t &cfg)
    {
      _cfg = cfg;
    }
 void Bus_RGB::setNativeByteOrder(bool native)
 {
#if SOC_LCDCAM_RGB_LCD_SUPPORTED
   auto sigs = &lcd_periph_rgb_signals.panels[_cfg.port];
#else
   auto sigs = &lcd_periph_signals.panels[_cfg.port];
#endif
   // pin_data[] is B0..B4, G0..G5, R0..R4 of a native pixel: bit i on data
   // signal i; LovyanGFX's order has the two bytes exchanged (i ^ 8).
   for (size_t i = 0; i < 16; i++)
     esp_rom_gpio_connect_out_signal(_cfg.pin_data[i], sigs->data_sigs[native ? i : (i ^ 8)], false, false);
 }

 void Bus_RGB::show()
 {
  // the DMA reads the frame buffer from PSRAM, not through the cache.
  // SolarOS bounce_only: only the CPU reads it (line copy in the ISR, through
  // the same cache), so the 768 KB write-back per frame is skipped.
  if (!bounce_only)
    esp_cache_msync(_frame_buffer, _fb_len, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
   switchbuffer=true;
   if (_direct)
   {
     // the frame being sent ends on the new buffer, the VSYNC interrupt switches to it
     setJunction((current_frame_buffer_display + 1) % 2, _direct_offset);
   }
  // xSemaphoreGive(Show_sem);
xSemaphoreTake(Show_sem, portMAX_DELAY);
//copy
//memcpy(_frame_buffer,_frame_buffer_display,800*480*2);
  // _frame_buffer=frame_buffers[(current_frame_buffer_display+1)%2];
   //wait
 }
    IRAM_ATTR void Bus_RGB::setJunction(int fb, int offset)
    {
      _junction.buffer = frame_buffers[fb] + offset * __width * 2;
      _junction_target = fb;
    }

    void Bus_RGB::display()
    {
      return;
      /*
      lcd_misc.lcd_afifo_reset = true;
       lcd_user.lcd_update = 1;
        lcd_user.lcd_reset = 1;
         lcd_user.lcd_update = 1;
        lcd_user.lcd_start = 1;
        */
         if (Show_sem == NULL)
        {
            Show_sem = xSemaphoreCreateBinary();
        }
        switchbuffer=false;
      // esp_rom_printf("start %d\n", truc);
      LCD_CAM.lcd_user.lcd_reset = 1;
      LCD_CAM.lcd_misc.lcd_afifo_reset = true;
      // LCD_CAM.lcd_user.lcd_reset = 1;
      //  GDMA.channel[_dma_ch].out.conf0.out_rst = 1;
      // GDMA.channel[_dma_ch].out.conf0.out_rst = 0;
      // LCD_CAM.lcd_user.lcd_done = 0;
      GDMA.channel[_dma_ch].out.link.addr = (uintptr_t)&(_dmadesc_restart);
      GDMA.channel[_dma_ch].out.link.start = 1;
      // LCD_CAM.lcd_misc.lcd_afifo_reset = 1;
      // LCD_CAM.lcd_dma_conf.lcd_dma_tx_done=0;
      // LCD_CAM.lcd_user.lcd_always_out_en = 0;
      LCD_CAM.lcd_user.lcd_update = 1;
      LCD_CAM.lcd_user.lcd_start = 1;
    }

    // Screen line `line` into a bounce buffer: pixel_size 1..5 shows each
    // pixel n x n, 6 is 3 x 1, 7 a 400 x 240 window in the middle. Kept as plain per-size loops: it runs in the
    // DMA interrupt for every line, so it must stay short.
    IRAM_ATTR void Bus_RGB::fillLine(Bus_RGB *me, uint16_t *dest, int line)
    {
        switch (me->pixel_size)
        {
        case 1: // 800*480
        {
          // SolarOS: lines inside the scroll window read their row through it
          int row = line;
          if (line >= me->win_top && line < me->win_bottom)
          {
            row = me->win_top + (line - me->win_top + me->win_offset) % (me->win_bottom - me->win_top);
          }
          uint16_t *from = (uint16_t *)&me->_frame_buffer_display[((row+me->offset) % 480) * me->__width*2]; //1600

         memcpy(dest, from, me->__width * 2); //800*2

        
        }
        break;
        case 2: // 400*240
        {
          uint16_t *from = (uint16_t *)&me->_frame_buffer_display[(((line+me->offset*2) % 480) >> 1) *  me->__width*2]; //800

          for (int i = 0; i <  me->__width/2; i++)
          {
            for (int j = 0; j < 2; j++)
            {
              *dest = *from;
              dest++;

              
            }
            from++;
          }
        }
        break;
        case 3: // 266*160
        {
          //dest = dest + 1;
          uint16_t *from = (uint16_t *)&me->_frame_buffer_display[(int)(((line+me->offset*3) % 480) / 3) * 1600]; //532

          for (int i = 0; i < me->__width/3  ; i++)
          {
            for (int j = 0; j < 3; j++)
            {
              *dest = *from;
              dest++;

              
            }
            from++;
          }
        }
        break;
        case 4: // 200*120;
        {
          uint16_t *from = (uint16_t *)&me->_frame_buffer_display[(((line+me->offset*4) % 480) >> 2) *  me->__width*2]; //400

          for (int i = 0; i <  me->__width/4; i++)
          {
            for (int j = 0; j < 4; j++)
            {
              *dest = *from;
              dest++;

              
            }
            from++;
          }
          
        }
        break;
        case 5: // 160*96;
        {
          uint16_t *from = (uint16_t *)&me->_frame_buffer_display[(((line+me->offset*5) % 480) /5) *  me->__width*2]; //320

          for (int i = 0; i <  me->__width/5; i++)
          {
            for (int j = 0; j < 5; j++)
            {
              *dest = *from;
              dest++;

              
            }
            from++;
          }
          
        }
        break;
        case 6: // 160*96;
        {
          uint16_t *from = (uint16_t *)&me->_frame_buffer_display[((line+me->offset)%480) *  me->__width*2]; //320

          for (int i = 0; i <  me->__width/3; i++)
          {
            for (int j = 0; j < 3; j++)
            {
              *dest = *from;
              dest++;

              
            }
            from++;
          }
          
        }
        break;
        case 7: // 400*240 in the middle of the panel, each pixel once
        {
          // the 200 pixels on each side stay black: the ring is cleared when
          // the mode starts (VSYNC), and only the middle is written after that
          uint16_t *mid = dest + 200;
          const int row = line - 120;
          if (row < 0 || row >= 240)
          {
            memset(mid, 0, 800); // above or below the window: no PSRAM read
          }
          else
          {
            memcpy(mid, &me->_frame_buffer_display[((row + me->offset) % 240) * me->__width * 2], 800);
          }
        }
        break;
        default:
        {
          uint16_t *from = (uint16_t *)&me->_frame_buffer_display[((line+me->offset) % 480) *  me->__width*2];

          memcpy(dest, from,  me->__width*2);
        }
          break;
        }
    }

    IRAM_ATTR void Bus_RGB::lcd_default_isr_handler(void *args)
    {
      Bus_RGB *me = (Bus_RGB *)args;
      auto dev = getDev(me->config().port);
       portBASE_TYPE HPTaskAwoken = 0;
      //esp_rom_printf("fps %d\n",240000000/(ESP.getCycleCount()-me->time));
      
      uint32_t intr_status = dev->lc_dma_int_st.val & 0x03;
      dev->lc_dma_int_clr.val = intr_status;
      if (intr_status & LCD_LL_EVENT_VSYNC_END)
      {
       // esp_rom_printf("Hello %d\n",truc);
         me->count=me->count+1;
     // me->tt=me->tt+(ESP.getCycleCount()-me->time);
     // me->time=ESP.getCycleCount();
      if(me->count%100==0)
      {
      //esp_rom_printf("fps %d\n",(240000000)/((ESP.getCycleCount()-me->time)/100));
 
      //me->time=ESP.getCycleCount();
      }
        // the frame buffer swap is done in gdma_isr_handler, when the line buffers start prefetching line 0
       GDMA.channel[me->_dma_ch].out.conf0.out_rst = 1;
        GDMA.channel[me->_dma_ch].out.conf0.out_rst = 0;

        me->_direct = (me->pixel_size == 1) && !me->bounce_only;
        if (me->_direct)
        {
          int h = 480;
          // the LCD FIFO holds the first pixels of the frame the junction pointed to: show that one
          if (me->_junction_done >= 0 && me->_junction_done != me->current_frame_buffer_display)
          {
            me->current_frame_buffer_display = me->_junction_done;
            me->_frame_buffer_display = me->frame_buffers[me->current_frame_buffer_display];
            me->_frame_buffer = me->frame_buffers[(me->current_frame_buffer_display + 1) % 2];
            if (me->switchbuffer)
            {
              me->switchbuffer = false;
              xSemaphoreGiveFromISR(me->Show_sem, &HPTaskAwoken);
            }
          }
          me->_junction_done = -1;
          int offset = me->offset % h;
          if (offset != me->_direct_offset)
          {
            for (int b = 0; b < 2; b++)
            {
              me->_fbdesc[b][(me->_direct_offset + h - 1) % h].next = &me->_fbdesc[b][me->_direct_offset];
              me->_fbdesc[b][(offset + h - 1) % h].next = &me->_junction;
            }
            me->_direct_offset = offset;
          }
          int d = me->current_frame_buffer_display;
          // a show() waiting for this frame ends it on the other buffer
          me->setJunction(me->switchbuffer ? (d + 1) % 2 : d, offset);
          dma_descriptor_t *first = &me->_fbdesc[d][offset];
          me->_dmadesc_restart2 = *first;
          me->_dmadesc_restart2.buffer = first->buffer + me->_skip_bytes;
          me->_dmadesc_restart2.dw0.length -= me->_skip_bytes;
          me->_dmadesc_restart2.dw0.size -= me->_skip_bytes;
          GDMA.channel[me->_dma_ch].out.link.addr = (uintptr_t)&(me->_dmadesc_restart2);
        }
        else
        {
          if (me->pixel_size != me->ring_pixel_size)
          {
            if (me->pixel_size == 7)
              memset(me->_dmadesc[0].buffer, 0, me->__width * 2 * me->NB_DMA_BUFFERS);
            me->ring_pixel_size = me->pixel_size;
          }
          if (me->win_pending)
          {
            // SolarOS: a new scroll window, from this frame on
            me->win_top = me->win_pend_top;
            me->win_bottom = me->win_pend_bottom;
            me->win_offset = me->win_pend_offset;
            me->win_pending = false;
          }
          if (me->bounce_prefill)
          {
            // frame boundary: swap now, then fill the first two line buffers; the
            // DMA restarts on them at once (a restart later than the vertical back
            // porch shifts the picture) and the rest of the ring is filled after it
            if (me->switchbuffer)
            {
              me->current_frame_buffer_display = (me->current_frame_buffer_display + 1) % 2;
              me->_frame_buffer_display = me->frame_buffers[me->current_frame_buffer_display];
              me->_frame_buffer = me->frame_buffers[(me->current_frame_buffer_display + 1) % 2];
              me->switchbuffer = false;
              xSemaphoreGiveFromISR(me->Show_sem, &HPTaskAwoken);
            }
            for (int b = 0; b < 2; b++)
            {
              fillLine(me, (uint16_t *)me->_dmadesc[b].buffer, b);
            }
          }
          GDMA.channel[me->_dma_ch].out.link.addr = (uintptr_t)&(me->_dmadesc_restart);
        }
       GDMA.channel[me->_dma_ch].out.link.start = 1;
       if (!me->_direct && me->bounce_prefill)
       {
         for (int b = 2; b < me->NB_DMA_BUFFERS; b++)
         {
           fillLine(me, (uint16_t *)me->_dmadesc[b].buffer, b);
         }
       }
       //  esp_rom_printf("Hello %d %d\n",truc, me->current_buffer);
        truc = INIT_START;
        me->current_buffer = INIT_START;
        me->_eof_seen = false;
        
        // bool need_yield = false;
        // call user registered callback
        // if (rgb_panel->on_vsync) {
        //     if (rgb_panel->on_vsync(&rgb_panel->base, NULL, rgb_panel->user_ctx)) {
        //         need_yield = true;azqsedaqwxzrru909çàçà`polazie
        //     }
        // }

        // check whether to update the PCLK frequency, it should be safe to update the PCLK frequency in the VSYNC interrupt
        // lcd_rgb_panel_try_update_pclk(rgb_panel);

        // if (need_yield) {
        //     portYIELD_FROM_ISR();
        // }

   
             if (HPTaskAwoken == pdTRUE)
                portYIELD_FROM_ISR();
      }
    }

    static void _gpio_pin_sig(uint32_t pin, uint32_t sig)
    {
      esp_rom_gpio_pad_select_gpio(pin);
      gpio_set_direction((gpio_num_t)pin, GPIO_MODE_OUTPUT);
      esp_rom_gpio_connect_out_signal(pin, sig, false, false);
    }
    /*
  IRAM_ATTR void fillBuffer(uint16_t *data,uint16_t *displaybuffer,uint8_t offset,uint8_t dup)
  {
    memset(displaybuffer,0, offset*2);
    displaybuffer+=offset;

  } */
    bool Bus_RGB::init(void)
    {
      // ここでは ESP-IDFのLCDドライバに初期化部分だけ任せる
      // 本来なら esp_lcd_rgb_panel_config_t を使ってRGBバスを作成するところだが、
      // フレームバッファの確保やイベントハンドラは自前で処理したいので、敢えて i80バスを作成する。
      /*
          esp_lcd_rgb_panel_config_t _panel_config;

          memset(&_panel_config, 0, sizeof(_panel_config));
          _panel_config.clk_src = LCD_CLK_SRC_PLL160M;
          _panel_config.timings.pclk_hz = _cfg.freq_write;
          _panel_config.timings.h_res = 1;//_cfg.panel->width();
          _panel_config.timings.v_res = 1;//_cfg.panel->height();

          _panel_config.data_width = 16;
          // _panel_config->data_width = _cfg.panel->getWriteDepth() & color_depth_t::bit_mask; // RGB565 in parallel mode, thus 16bit in width

          _panel_config.sram_trans_align = 8;
          _panel_config.psram_trans_align = 64;
          _panel_config.hsync_gpio_num = _cfg.pin_hsync;
          _panel_config.vsync_gpio_num = _cfg.pin_vsync;
          _panel_config.de_gpio_num = _cfg.pin_henable;
          _panel_config.pclk_gpio_num = _cfg.pin_pclk;
          _panel_config.disp_gpio_num = GPIO_NUM_NC;

          for (int i = 0; i < 16; ++ i) {
            _panel_config.data_gpio_nums[i] = _cfg.pin_data[i];
          }
          _panel_config.flags.fb_in_psram = 1;             // allocate frame buffer in PSRAM

          ESP_ERROR_CHECK(esp_lcd_new_rgb_panel(&_panel_config, &_panel_handle));
      /*/
      // dummy settings.
      esp_lcd_i80_bus_config_t bus_config;
      memset(&bus_config, 0, sizeof(esp_lcd_i80_bus_config_t));
      // bus_config.dc_gpio_num = GPIO_NUM_NC;
      bus_config.dc_gpio_num = _cfg.pin_vsync;
      bus_config.wr_gpio_num = _cfg.pin_pclk;
      bus_config.clk_src = lcd_clock_source_t::LCD_CLK_SRC_PLL160M;
      for (int i = 0; i < 16; ++i)
      {
        bus_config.data_gpio_nums[i ^ 8] = _cfg.pin_data[i];
      }
      bus_config.bus_width = 16;
      bus_config.max_transfer_bytes = 4092;

      // SolarOS: register our level-3 LCD_CAM interrupt (disabled) before the
      // i80 bus does. esp_lcd_new_i80_bus() allocates the same shared source
      // with LOWMED, which then joins this level-3 interrupt instead of taking
      // a level-1 one (a shared source can only be shared at a single level).
      _intr_handle = nullptr;
      {
#if SOC_LCDCAM_RGB_LCD_SUPPORTED
        auto early_sigs = &lcd_periph_rgb_signals.panels[_cfg.port];
#else
        auto early_sigs = &lcd_periph_signals.panels[_cfg.port];
#endif
        if (ESP_OK != esp_intr_alloc_intrstatus(early_sigs->irq_id,
                        ESP_INTR_FLAG_INTRDISABLED | ESP_INTR_FLAG_SHARED | ESP_INTR_FLAG_LEVEL3,
                        (uint32_t)&getDev(_cfg.port)->lc_dma_int_st,
                        LCD_LL_EVENT_VSYNC_END, lcd_default_isr_handler, this, &_intr_handle))
        {
          _intr_handle = nullptr;
        }
      }
      if (ESP_OK != esp_lcd_new_i80_bus(&bus_config, &_i80_bus))
      {
        return false;
      }
      uint8_t pixel_bytes = (_cfg.panel->getWriteDepth() & bit_mask) >> 3;
      // printf("pixel bytpe%d\n",pixel_bytes);
      auto dev = getDev(_cfg.port);

      {
        static constexpr const uint8_t rgb332sig_tbl[] = {1, 0, 1, 0, 1, 2, 3, 4, 2, 3, 4, 5, 6, 5, 6, 7};
        static constexpr const uint8_t rgb565sig_tbl[] = {8, 9, 10, 11, 12, 13, 14, 15, 0, 1, 2, 3, 4, 5, 6, 7};
        auto tbl = (pixel_bytes == 2) ? rgb565sig_tbl : rgb332sig_tbl;
#if SOC_LCDCAM_RGB_LCD_SUPPORTED
        auto sigs = &lcd_periph_rgb_signals.panels[_cfg.port];
#else
        auto sigs = &lcd_periph_signals.panels[_cfg.port];
#endif
        for (size_t i = 0; i < 16; i++)
        {
          _gpio_pin_sig(_cfg.pin_data[i], sigs->data_sigs[tbl[i]]);
        }
        _gpio_pin_sig(_cfg.pin_henable, sigs->de_sig);
        _gpio_pin_sig(_cfg.pin_hsync, sigs->hsync_sig);
        _gpio_pin_sig(_cfg.pin_vsync, sigs->vsync_sig);
        _gpio_pin_sig(_cfg.pin_pclk, sigs->pclk_sig);
      }

      // periph_module_enable(lcd_periph_signals.panels[_cfg.port].module);
      _dma_ch = search_dma_out_ch(SOC_GDMA_TRIG_PERIPH_LCD0);
      if (_dma_ch < 0)
      {
        esp_lcd_del_i80_bus(_i80_bus);
        ESP_LOGE("Bus_RGB", "DMA channel not found...");
        return false;
      }
             if (Show_sem == NULL)
        {
            Show_sem = xSemaphoreCreateBinary();
        }
        switchbuffer=false;
        copy_buffer=false;
        copy_buffer_done=false;
      GDMA.channel[_dma_ch].out.peri_sel.sel = SOC_GDMA_TRIG_PERIPH_LCD0;

      typeof(GDMA.channel[0].out.conf0) conf0;
      conf0.val = 0;
      conf0.out_eof_mode = 1;
      conf0.outdscr_burst_en = 1;
      conf0.out_data_burst_en = 1;
      GDMA.channel[_dma_ch].out.conf0.val = conf0.val;

      typeof(GDMA.channel[0].out.conf1) conf1;
      conf1.val = 0;
      conf1.out_ext_mem_bk_size = GDMA_LL_EXT_MEM_BK_SIZE_64B;
      GDMA.channel[_dma_ch].out.conf1.val = conf1.val;
        __width=_cfg.panel->width();
        // printf("wxidth:%d %d\n",__width,_cfg.panel->width());
      size_t fb_len = (_cfg.panel->width() * pixel_bytes) * _cfg.panel->height();
      // printf("we sier %ld\n", fb_len);
      _fb_len = fb_len;
      // SolarOS keeps most of PSRAM in its own arena, which serves plain
      // (<= 16-byte aligned) PSRAM allocations: over-allocate and align the
      // frame buffers to the 64-byte GDMA external-memory block by hand.
      for (int b = 0; b < 2; b++)
      {
        auto raw = (uint8_t *)heap_caps_malloc(fb_len + 64, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (raw == nullptr) { return false; }
        auto data = (uint8_t *)(((uintptr_t)raw + 63) & ~(uintptr_t)63);
        memset(data, 0, fb_len);
        frame_buffers[b] = data;
      }
      _frame_buffer = frame_buffers[0];
      esp_cache_msync(frame_buffers[0], fb_len, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
      esp_cache_msync(frame_buffers[1], fb_len, ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
     
      current_frame_buffer_display=1;
      _frame_buffer_display=frame_buffers[1];
      //_frame_buffer=_frame_buffer_display;
      // printf("we sier %ld. address %x %x\n", fb_len, data,data+fb_len);
      // static constexpr size_t MAX_DMA_LEN = (4096-64);
      // size_t dmadesc_size = (fb_len - 1) / MAX_DMA_LEN + 1;
      static size_t MAX_DMA_LEN = (_cfg.panel->width() * pixel_bytes);
      // static  size_t MAX_DMA_LEN=2;
      size_t dmadesc_size = (fb_len - 1) / MAX_DMA_LEN + 1;
      // printf("nb buffers %d width:%d \n", dmadesc_size, _cfg.panel->width());
      // line buffers in internal RAM; must divide the panel height (480)
      NB_DMA_BUFFERS = (bounce_lines > 0 && 480 % bounce_lines == 0) ? bounce_lines : 8;
      // data = (uint8_t*)heap_alloc_psram(_cfg.panel->width() * pixel_bytes*NB_DMA_BUFFERS);
      auto data = (uint8_t *)heap_caps_malloc(_cfg.panel->width() * pixel_bytes * NB_DMA_BUFFERS, MALLOC_CAP_DMA);
// printf("data %x\n",data);
      auto dmadesc = (dma_descriptor_t *)heap_caps_malloc(sizeof(dma_descriptor_t) * NB_DMA_BUFFERS, MALLOC_CAP_DMA);
      _dmadesc = dmadesc;

      size_t len = fb_len;
      int ohh = 0;
      // while (len > MAX_DMA_LEN)
      for (int i = 0; i < NB_DMA_BUFFERS - 1; i++)
      {
        len -= MAX_DMA_LEN;
        dmadesc->buffer = (uint8_t *)data;
        // if (ohh%5==4)
        data += MAX_DMA_LEN;
        ohh++;
        *(uint32_t *)dmadesc = MAX_DMA_LEN | MAX_DMA_LEN << 12 | 0xC0000000;
        dmadesc->next = dmadesc + 1;
        dmadesc++;
      }
      *(uint32_t *)dmadesc = MAX_DMA_LEN | MAX_DMA_LEN << 12 | 0xC0000000;
      dmadesc->buffer = (uint8_t *)data;
      dmadesc->next = _dmadesc;
      GDMA.channel[_dma_ch].out.link.addr = (uint32_t)_dmadesc; //(uintptr_t)&(_dmadesc);
      GDMA.channel[_dma_ch].out.link.start = 1;
      pixel_size = 1;
      current_buffer = INIT_START;
      truc = INIT_START;
      // printf("dma_cha %d\n", _dma_ch);
      //////////////////////////////////////////////

      memcpy(&_dmadesc_restart, _dmadesc, sizeof(_dmadesc_restart));
      int skip_bytes = (GDMA_LL_L2FIFO_BASE_SIZE + 1) * pixel_bytes;

      // printf("skip buyre:%d\n", skip_bytes);
      auto p = (uint8_t *)(_dmadesc_restart.buffer);
     //skip_bytes=0;
      _dmadesc_restart.buffer = &p[skip_bytes];
      _dmadesc_restart.dw0.length -= skip_bytes;
      _dmadesc_restart.dw0.size -= skip_bytes;
      _skip_bytes = skip_bytes;

      // direct PSRAM chains, no EOF interrupt on the lines
      {
        size_t line_len = _cfg.panel->width() * pixel_bytes;
        int h = _cfg.panel->height();
        // bounce_only never scans out directly: the chains (2 x 5.6 KB of
        // internal DMA memory) are not needed.
        for (int b = 0; b < 2 && !bounce_only; b++)
        {
          _fbdesc[b] = (dma_descriptor_t *)heap_caps_malloc(sizeof(dma_descriptor_t) * h, MALLOC_CAP_DMA);
          for (int i = 0; i < h; i++)
          {
            *(uint32_t *)&_fbdesc[b][i] = line_len | line_len << 12 | 0x80000000;
            _fbdesc[b][i].buffer = frame_buffers[b] + i * line_len;
            _fbdesc[b][i].next = &_fbdesc[b][(i + 1) % h];
          }
          _fbdesc[b][h - 1].next = &_junction;
        }
        _blank_buf = (uint8_t *)heap_caps_calloc(1, 64, MALLOC_CAP_DMA);
        *(uint32_t *)&_blank = 64 | 64 << 12 | 0x80000000;
        _blank.buffer = _blank_buf;
        _blank.next = &_blank;
        // the junction is the only descriptor with an EOF: one interrupt per frame
        *(uint32_t *)&_junction = skip_bytes | skip_bytes << 12 | 0xC0000000;
        _junction.next = &_blank;
        _direct_offset = 0;
        setJunction(current_frame_buffer_display, 0);
      }

      uint32_t hsw = _cfg.hsync_pulse_width;
      uint32_t hbp = _cfg.hsync_back_porch;
      uint32_t active_width = _cfg.panel->width();
      uint32_t hfp = _cfg.hsync_front_porch;
      _line_cycles = (uint32_t)((uint64_t)(hsw + hbp + active_width + hfp) * esp_rom_get_cpu_ticks_per_us() * 1000000ULL / _cfg.freq_write);

      uint32_t vsw = _cfg.vsync_pulse_width;
      uint32_t vbp = _cfg.vsync_back_porch;
      uint32_t vfp = _cfg.vsync_front_porch;
      uint32_t active_height = _cfg.panel->height();

      uint32_t div_a, div_b, div_n, clkcnt;
      calcClockDiv(&div_a, &div_b, &div_n, &clkcnt, 240 * 1000 * 1000, std::min<uint32_t>(_cfg.freq_write, 40000000u));
      typeof(dev->lcd_clock) lcd_clock;
      lcd_clock.lcd_clkcnt_n = std::max<uint32_t>(1u, clkcnt - 1);
      lcd_clock.lcd_clk_equ_sysclk = (clkcnt == 1);
      lcd_clock.lcd_ck_idle_edge = false;
      lcd_clock.lcd_ck_out_edge = _cfg.pclk_idle_high;
      lcd_clock.lcd_clkm_div_num = div_n;
      lcd_clock.lcd_clkm_div_b = div_b;
      lcd_clock.lcd_clkm_div_a = div_a;
      lcd_clock.lcd_clk_sel = 2; // clock_select: 1=XTAL CLOCK / 2=240MHz / 3=160MHz
      lcd_clock.clk_en = true;
      dev->lcd_clock.val = lcd_clock.val;

      typeof(dev->lcd_user) lcd_user;
      lcd_user.val = 0;
      // lcd_user.lcd_dout_cyclelen = 0;
      lcd_user.lcd_always_out_en = true;
      // lcd_user.lcd_8bits_order = false;
      // lcd_user.lcd_update = false;
      // lcd_user.lcd_bit_order = false;
      // lcd_user.lcd_byte_order = false;
      lcd_user.lcd_2byte_en = pixel_bytes > 1; // RGB565 or RGB332
      lcd_user.lcd_dout = 1;
      // lcd_user.lcd_dummy = 0;
      // lcd_user.lcd_cmd = 0;
      lcd_user.lcd_update = 1;
      lcd_user.lcd_reset = 1; // self clear
      // lcd_user.lcd_reset = 0;
      lcd_user.lcd_dummy_cyclelen = 3;
      // lcd_user.lcd_cmd_2_cycle_en = 0;
      dev->lcd_user.val = lcd_user.val;

      typeof(dev->lcd_misc) lcd_misc;
      lcd_misc.val = 0;
      lcd_misc.lcd_afifo_reset = true;
      lcd_misc.lcd_next_frame_en = true;
      lcd_misc.lcd_bk_en = true;
      // lcd_misc.lcd_vfk_cyclelen = 0;
      // lcd_misc.lcd_vbk_cyclelen = 0;
      dev->lcd_misc.val = lcd_misc.val;

      typeof(dev->lcd_ctrl) lcd_ctrl;
      lcd_ctrl.lcd_hb_front = hbp + hsw - 1;
      lcd_ctrl.lcd_va_height = active_height - 1;
      lcd_ctrl.lcd_vt_height = vsw + vbp + active_height + vfp - 1;
      lcd_ctrl.lcd_rgb_mode_en = true;
      dev->lcd_ctrl.val = lcd_ctrl.val;

      typeof(dev->lcd_ctrl1) lcd_ctrl1;
      lcd_ctrl1.lcd_vb_front = vbp + vsw - 1;
      lcd_ctrl1.lcd_ha_width = active_width - 1;
      lcd_ctrl1.lcd_ht_width = hsw + hbp + active_width + hfp - 1;
      dev->lcd_ctrl1.val = lcd_ctrl1.val;

      typeof(dev->lcd_ctrl2) lcd_ctrl2;
      lcd_ctrl2.val = 0;
      lcd_ctrl2.lcd_vsync_width = vsw - 1;
      lcd_ctrl2.lcd_vsync_idle_pol = _cfg.vsync_polarity;
      lcd_ctrl2.lcd_hs_blank_en = true;
      lcd_ctrl2.lcd_hsync_width = hsw - 1;
      lcd_ctrl2.lcd_hsync_idle_pol = _cfg.hsync_polarity;
      // lcd_ctrl2.lcd_hsync_position = 0;
      lcd_ctrl2.lcd_de_idle_pol = _cfg.de_idle_high;
      dev->lcd_ctrl2.val = lcd_ctrl2.val;

      dev->lc_dma_int_ena.val = 1;

      int isr_flags = ESP_INTR_FLAG_INTRDISABLED | ESP_INTR_FLAG_SHARED | ESP_INTR_FLAG_LEVEL3;

#if SOC_LCDCAM_RGB_LCD_SUPPORTED
      auto sigs = &lcd_periph_rgb_signals.panels[_cfg.port];
#else
      auto sigs = &lcd_periph_signals.panels[_cfg.port];
#endif

      int isr_level = ESP_INTR_FLAG_LEVEL3;
      if (_intr_handle == nullptr && ESP_OK != esp_intr_alloc_intrstatus(sigs->irq_id, isr_flags,
                                (uint32_t)&dev->lc_dma_int_st,
                                LCD_LL_EVENT_VSYNC_END, lcd_default_isr_handler, this, &_intr_handle))
      {
        // SolarOS: Wi-Fi/BT/drivers can hold the level-3 inputs; level 2 still
        // preempts the level-1 handlers that cause the jitter.
        isr_level = ESP_INTR_FLAG_LEVEL2;
        if (ESP_OK != esp_intr_alloc_intrstatus(sigs->irq_id, (isr_flags & ~ESP_INTR_FLAG_LEVEL3) | ESP_INTR_FLAG_LEVEL2,
                                (uint32_t)&dev->lc_dma_int_st,
                                LCD_LL_EVENT_VSYNC_END, lcd_default_isr_handler, this, &_intr_handle))
        {
          ESP_LOGW("Bus_RGB", "no level 3 or 2 interrupt free, using default priority");
          isr_level = 0;
          esp_intr_alloc_intrstatus(sigs->irq_id, isr_flags & ~ESP_INTR_FLAG_LEVEL3,
                                  (uint32_t)&dev->lc_dma_int_st,
                                  LCD_LL_EVENT_VSYNC_END, lcd_default_isr_handler, this, &_intr_handle);
        }
        else
        {
          ESP_LOGW("Bus_RGB", "no level 3 interrupt free, using level 2");
        }
      }
      esp_intr_enable(_intr_handle);

      gdma_dev_t *gdma = &GDMA; // pointer to hardware

      // Clear any pending interrupts
      gdma_ll_tx_clear_interrupt_status(gdma, _dma_ch, GDMA_LL_EVENT_TX_EOF);

      // Enable the TX EOF interrupt
      gdma_ll_tx_enable_interrupt(gdma, _dma_ch, GDMA_LL_EVENT_TX_EOF, true);

      // Allocate and attach the ISR
      // same level as the VSYNC interrupt so they never preempt each other
      ESP_ERROR_CHECK(esp_intr_alloc(ETS_DMA_OUT_CH0_INTR_SOURCE + _dma_ch, isr_level, gdma_isr_handler, this, NULL));

      // chanege YBA
      dev->lcd_user.lcd_update = 1;
      dev->lcd_user.lcd_start = 1;

      return true;
    }

    IRAM_ATTR void Bus_RGB::gdma_isr_handler(void *arg)
    {
      // gdma_dev_t *gdma = (gdma_dev_t *)arg;
      // esp_rom_printf("Hello %d\n",truc);
      Bus_RGB *me = (Bus_RGB *)arg;
      uint32_t status = gdma_ll_tx_get_interrupt_status(&GDMA, me->_dma_ch, true);
      // Check and clear the interrupt
      if (status & GDMA_LL_EVENT_TX_EOF)
      {
       // if(truc==479 || truc==0 ||truc ==480)
         //  esp_rom_printf("in low isr %d %d\n",truc, me->current_buffer);
        gdma_ll_tx_clear_interrupt_status(&GDMA, me->_dma_ch, GDMA_LL_EVENT_TX_EOF);
        if (me->_direct)
        {
          me->_junction_done = me->_junction_target;
          return;
        }
        // fillBuffer((uint16_t*)me->_dmadesc[me->current_buffer].buffer,(uint16_t*)&me->_frame_buffer[((truc%480))*800*2],me->pixel_size);
        // a late interrupt can cover several EOFs (they coalesce into one status bit):
        // ask the DMA which line buffer it finished last and refill every buffer up to it,
        // otherwise truc falls behind the scan and stale lines show at the top of the next frame
        dma_descriptor_t *done = (dma_descriptor_t *)gdma_ll_tx_get_eof_desc_addr(&GDMA, me->_dma_ch);
        int done_buffer = (done == &me->_dmadesc_restart) ? 0 : (int)(done - me->_dmadesc);
        int nb_lines = 1;
        if (done_buffer >= 0 && done_buffer < me->NB_DMA_BUFFERS)
          nb_lines = (done_buffer - me->current_buffer + me->NB_DMA_BUFFERS) % me->NB_DMA_BUFFERS + 1;
        // SolarOS: that count is modulo the ring. "A whole ring" also comes from an
        // interrupt with nothing new (its line was refilled by the one before), and
        // a delay longer than the ring comes out short: the time since the last
        // interrupt tells how many rings to add or remove. Not for the frame's first
        // one (the DMA starts during the vertical blanking).
        const uint32_t eof_time = esp_cpu_get_cycle_count();
        if (me->_eof_seen)
        {
          const int expected = (int)((eof_time - me->_eof_time + me->_line_cycles / 2) / me->_line_cycles);
          const int diff = expected - nb_lines;
          const int half = me->NB_DMA_BUFFERS / 2;
          const int laps = diff >= 0 ? (diff + half) / me->NB_DMA_BUFFERS : -((half - diff) / me->NB_DMA_BUFFERS);
          nb_lines += laps * me->NB_DMA_BUFFERS;
        }
        me->_eof_time = eof_time;
        me->_eof_seen = true;
        // lines already sent whose buffer is about to be refilled again: not copied
        if (nb_lines > me->NB_DMA_BUFFERS && me->bounce_prefill)
        {
          const int skip = nb_lines - me->NB_DMA_BUFFERS;
          truc = (truc + skip) % 480;
          me->current_buffer = (me->current_buffer + skip) % me->NB_DMA_BUFFERS;
          nb_lines = me->NB_DMA_BUFFERS;
        }
        for (int n = 0; n < nb_lines; n++)
        {
        // truc = screen line just sent, its line buffer is free again: refill it with
        // the line NB_DMA_BUFFERS ahead, so a late interrupt has NB_DMA_BUFFERS-1 lines of slack
        int line = (truc + me->NB_DMA_BUFFERS) % 480;
        if (line == 0 && me->switchbuffer && !me->bounce_prefill)
        {
          // all lines left in this frame are already in the line buffers, so the old frame buffer is free
          me->current_frame_buffer_display = (me->current_frame_buffer_display + 1) % 2;
          me->_frame_buffer_display = me->frame_buffers[me->current_frame_buffer_display];
          me->_frame_buffer = me->frame_buffers[(me->current_frame_buffer_display + 1) % 2];
          me->switchbuffer = false;
          portBASE_TYPE HPTaskAwoken = 0;
          xSemaphoreGiveFromISR(me->Show_sem, &HPTaskAwoken);
        }
        fillLine(me, (uint16_t *)me->_dmadesc[me->current_buffer].buffer, line);
        // Handle TX EOF event
        // esp_rom_printf("Hello %d\n",truc);
        
         if(me->copy_buffer)
         {
          me->copy_buffer_done=true;
         // memcpy(&me->_frame_buffer[((truc+me->offset) % 480) *  me->__width*2],&me->_frame_buffer_display[((truc+me->offset) % 480) *  me->__width*2],me->__width*2);
         }
         truc=(truc+1)%480;
         //if (truc ==0)
         //esp_rom_printf("form d %d\n",truc);
                   me->current_buffer = (me->current_buffer + 1) % me->NB_DMA_BUFFERS;
        }
         portYIELD_FROM_ISR();
      }
    }
    /*
    IRAM void Bus_RGB::wait()
    {
      while(truc)
      {
        portYIELD_FROM_ISR();
      }
    }
*/
      IRAM_ATTR void Bus_RGB::fillBuffer(uint16_t *dest, uint16_t *from, uint8_t pixel_size)
      {
        for (int i = 0; i < 800; i++)
        {
          // for(int j=0;j<pixel_size;j++)
          //{
          *dest = *from;
          dest++;
          //}
          from++;
        }
      }
      uint8_t *Bus_RGB::getDMABuffer(uint32_t length)
      {
       // return _frame_buffer;
       if (single_buffer)
         return frame_buffers[current_frame_buffer_display];
       return frame_buffers[(current_frame_buffer_display+1)%2];
        // return _rgb_panel->fb;
      }

      void Bus_RGB::release(void)
      {
        if (_intr_handle)
        {
          esp_intr_free(_intr_handle);
        }
        if (_i80_bus)
        {
          esp_lcd_del_i80_bus(_i80_bus);
        }
        if (_dmadesc)
        {
          heap_caps_free(_dmadesc);
          _dmadesc = nullptr;
        }
        for (int b = 0; b < 2; b++)
        {
          if (_fbdesc[b])
          {
            heap_caps_free(_fbdesc[b]);
            _fbdesc[b] = nullptr;
          }
        }
        if (_blank_buf)
        {
          heap_caps_free(_blank_buf);
          _blank_buf = nullptr;
        }
      }

      //----------------------------------------------------------------------------
    }
  }

#endif
#endif
#endif
