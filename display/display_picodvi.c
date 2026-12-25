#include "pico/stdlib.h"
#include "pico/multicore.h"
#include "hardware/clocks.h"
#include "hardware/vreg.h"
#include "hardware/pio.h"
#include "hardware/irq.h"
#include "dvi.h"
#include "dvi_serialiser.h"
#include "dvi_timing.h"
#include "common_dvi_pin_configs.h"
#include "tmds_encode.h"
#include <string.h>
#include <stdlib.h>

#include "display_backend.h"

static struct dvi_inst dvi0;
static uint8_t *framebuffer = NULL;
static uint16_t fb_width = 0;
static uint16_t fb_height = 0;
static uint16_t fb_stride = 0;
static volatile uint32_t vsync_count = 0;

static uint32_t scanline_buf[640 / sizeof(uint32_t)];
static uint32_t black_line[640 / sizeof(uint32_t)];

static inline void __not_in_flash_func(encode_and_push_scanline)(const uint32_t *scanbuf) {
    uint32_t *tmdsbuf = NULL;
    queue_remove_blocking_u32(&dvi0.q_tmds_free, &tmdsbuf);

    uint pixwidth = dvi0.timing->h_active_pixels; // 640
    uint words_per_channel = pixwidth / DVI_SYMBOLS_PER_WORD;
    uint src_pixels = (fb_width > 320) ? pixwidth : (pixwidth / 2);

    tmds_encode_data_channel_8bpp(scanbuf, tmdsbuf + 0 * words_per_channel, src_pixels, DVI_8BPP_BLUE_MSB,  DVI_8BPP_BLUE_LSB);
    tmds_encode_data_channel_8bpp(scanbuf, tmdsbuf + 1 * words_per_channel, src_pixels, DVI_8BPP_GREEN_MSB, DVI_8BPP_GREEN_LSB);
    tmds_encode_data_channel_8bpp(scanbuf, tmdsbuf + 2 * words_per_channel, src_pixels, DVI_8BPP_RED_MSB,   DVI_8BPP_RED_LSB);

    queue_add_blocking_u32(&dvi0.q_tmds_valid, &tmdsbuf);
}

static void __not_in_flash_func(dvi_core1_main)(void) {
    dvi_register_irqs_this_core(&dvi0, DMA_IRQ_0);
    irq_set_priority(DMA_IRQ_0, 0x00);

    memset(scanline_buf, 0, sizeof(scanline_buf));
    memset(black_line, 0, sizeof(black_line));

    encode_and_push_scanline(black_line);
    encode_and_push_scanline(black_line);
    dvi_start(&dvi0);

    // Ajustado a 100 para dejar la ventana azul centrada (120px negro arriba y 120px negro abajo)
    uint32_t line_idx = 100;

    while (true) {
        uint16_t w = fb_width;
        uint16_t h = fb_height;
        uint16_t stride = fb_stride;

        uint offset_y = (h <= 240) ? 108 : 0;
        uint max_w = (w > 320) ? 640 : 320;
        uint offset_x = (w < max_w) ? ((max_w - w) / 2) : 0;
        uint copy_w = (w < max_w) ? w : max_w;

        for (uint i = 0; i < 480; ++i) {
            uint y = line_idx % 480;
            line_idx++;

            if (framebuffer && y >= offset_y && y < (offset_y + h)) {
                uint src_y = y - offset_y;
                const uint8_t *src = &framebuffer[src_y * stride];
                memcpy(((uint8_t*)scanline_buf) + offset_x, src, copy_w);
                encode_and_push_scanline(scanline_buf);
            } else {
                encode_and_push_scanline(black_line);
            }
        }
        vsync_count++;
    }
}

void display_backend_init(uint16_t width, uint16_t height) {
    static bool dvi_started = false;

    if (!dvi_started) {
        vreg_set_voltage(VREG_VOLTAGE_1_15);
        sleep_ms(10);
        set_sys_clock_khz(dvi_timing_640x480p_60hz.bit_clk_khz, true);
    }

    if (!framebuffer) {
        size_t max_fb_size = 640 * 240;
        framebuffer = (uint8_t*)aligned_alloc(4, max_fb_size);
        if (framebuffer) memset(framebuffer, 0x00, max_fb_size);
    }
    if (!framebuffer) return;

    fb_width = width;
    fb_height = height;
    fb_stride = (width <= 320) ? 320 : 640;

    if (!dvi_started) {
        pio_set_gpio_base(DVI_DEFAULT_PIO_INST, 16);
        dvi0.timing = &dvi_timing_640x480p_60hz;
        dvi0.ser_cfg = DVI_DEFAULT_SERIAL_CONFIG;
        dvi_init(&dvi0, next_striped_spin_lock_num(), next_striped_spin_lock_num());
        multicore_launch_core1(dvi_core1_main);
        dvi_started = true;
    }
}

uint8_t* display_backend_get_framebuffer(void) { return framebuffer; }
uint16_t display_backend_get_width(void) { return fb_width; }
uint16_t display_backend_get_height(void) { return fb_height; }
uint16_t display_backend_get_stride(void) { return fb_stride; }

void display_backend_vsync(void) {
    uint32_t start = vsync_count;
    absolute_time_t timeout = make_timeout_time_ms(17);
    while (vsync_count == start && !time_reached(timeout)) {
        tight_loop_contents();
    }
}


