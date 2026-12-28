#include "display.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "buttons.h"

#include <string.h>

#include "driver/gpio.h"
#include "driver/ledc.h"
#include "esp_attr.h"
#include "esp_cache.h"
#include "esp_heap_caps.h"
#include "esp_lcd_mipi_dsi.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_panel_ops.h"
#include "esp_ldo_regulator.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "display";

static uint16_t *s_fb;
extern uint16_t *g_fb; /* draw.c draws here: the screen, or the back buffer */
extern const uint8_t icons_start[] asm("_binary_icons_bin_start");
static esp_lcd_panel_handle_t s_panel;
static volatile uint32_t s_frames;
static int s_bl = -1;

#if BOARD_HAS_DISPLAY
static bool IRAM_ATTR on_refresh(esp_lcd_panel_handle_t p, esp_lcd_dpi_panel_event_data_t *e, void *ctx) {
    s_frames++;
    return false;
}
#endif

uint32_t display_frames(void) { return s_frames; }
int display_backlight_get(void) { return s_bl; }
/* row y as the user sees it, into out (DISP_W pixels) */
void display_read_row(int y, uint16_t *out) {
    if (!s_fb || y < 0 || y >= DISP_H) return;
    const uint16_t *r = s_fb + FB_Y(y) * DISP_W;
    for (int x = 0; x < DISP_W; x++) out[x] = r[FB_X(x)];
}

extern const uint8_t layout_start[] asm("_binary_layout_rle_start");
extern const uint8_t layout_end[] asm("_binary_layout_rle_end");
extern const uint8_t layout_down_start[] asm("_binary_layout_down_rle_start");
extern const uint8_t layout_mic_start[] asm("_binary_layout_mic_rle_start");
extern const uint8_t layout_mic_end[] asm("_binary_layout_mic_rle_end");
extern const uint8_t layout_mic_down_start[] asm("_binary_layout_mic_down_rle_start");
extern const uint8_t layout_mic_down_end[] asm("_binary_layout_mic_down_rle_end");
extern const uint8_t layout_down_end[] asm("_binary_layout_down_rle_end");
static SemaphoreHandle_t s_lock;
void display_lock(void) { if (s_lock) xSemaphoreTakeRecursive(s_lock, portMAX_DELAY); }
void display_unlock(void) { if (s_lock) xSemaphoreGiveRecursive(s_lock); }
static uint16_t *s_layouts[2][2]; /* the buttons screens (face, mic), up and pressed, in frame-buffer order */
static int s_set;                  /* which is shown */
#define s_layout s_layouts[s_set]
extern const uint8_t splash_start[] asm("_binary_splash_rle_start");
extern const uint8_t splash_end[] asm("_binary_splash_rle_end");

#if BOARD_HAS_DISPLAY && BOARD_LCD_EK79007
/* EK79007 (Waveshare 7B), as Espressif's esp_lcd_ek79007 2.0.2: the lane count, the vendor registers, sleep out */
static const uint8_t k_init[] = {
    0xB2, 1, 0x10, /* 2 lanes */
    0x80, 1, 0x8B, 0x81, 1, 0x78, 0x82, 1, 0x84, 0x83, 1, 0x88, 0x84, 1, 0xA8, 0x85, 1, 0xE3, 0x86, 1, 0x88,
};
#elif BOARD_HAS_DISPLAY
/* JD9165 vendor table for the 2026 "New Panel" (V2), as espcontrol's guition-esp32-p4-jc1060p470-v2 profile,
 * which took it from Guition's esp_lcd_jd9165.c. {cmd, len, data...}. */
static const uint8_t k_init[] = {
    0x30, 1, 0x00, 0xF7, 4, 0x49, 0x61, 0x02, 0x00, 0x30, 1, 0x01, 0x04, 1, 0x0C, 0x05, 1, 0x08, 0x0B, 1, 0x11,
    0x20, 1, 0x04, 0x1F, 1, 0x05, 0x23, 1, 0x38, 0x28, 1, 0x18, 0x29, 1, 0x29, 0x2A, 1, 0x01, 0x2B, 1, 0x29,
    0x2C, 1, 0x01, 0x30, 1, 0x02, 0x00, 1, 0x05, 0x01, 1, 0x22, 0x02, 1, 0x08, 0x03, 1, 0x12, 0x04, 1, 0x16,
    0x05, 1, 0x64, 0x06, 1, 0x00, 0x07, 1, 0x00, 0x08, 1, 0x78, 0x09, 1, 0x00, 0x0A, 1, 0x04,
    0x0B, 11, 0x16, 0x17, 0x0B, 0x0D, 0x0D, 0x0D, 0x11, 0x10, 0x07, 0x07, 0x09,
    0x0C, 11, 0x09, 0x1E, 0x1E, 0x1C, 0x1C, 0x0D, 0x0D, 0x0D, 0x0D, 0x0D, 0x0D,
    0x0D, 11, 0x0A, 0x05, 0x0B, 0x0D, 0x0D, 0x0D, 0x11, 0x10, 0x06, 0x06, 0x08,
    0x0E, 11, 0x08, 0x1F, 0x1F, 0x1D, 0x1D, 0x0D, 0x0D, 0x0D, 0x0D, 0x0D, 0x0D,
    0x0F, 11, 0x0A, 0x05, 0x0D, 0x0B, 0x0D, 0x0D, 0x11, 0x10, 0x1D, 0x1D, 0x1F,
    0x10, 11, 0x1F, 0x08, 0x08, 0x06, 0x06, 0x0D, 0x0D, 0x0D, 0x0D, 0x0D, 0x0D,
    0x11, 11, 0x16, 0x17, 0x0D, 0x0B, 0x0D, 0x0D, 0x11, 0x10, 0x1C, 0x1C, 0x1E,
    0x12, 11, 0x1E, 0x09, 0x09, 0x07, 0x07, 0x0D, 0x0D, 0x0D, 0x0D, 0x0D, 0x0D,
    0x13, 4, 0x00, 0x00, 0x00, 0x00, 0x14, 4, 0x00, 0x00, 0x41, 0x41, 0x15, 4, 0x00, 0x00, 0x00, 0x00,
    0x17, 1, 0x00, 0x18, 1, 0x85, 0x19, 2, 0x06, 0x09, 0x1A, 2, 0x05, 0x08, 0x1B, 2, 0x0A, 0x04,
    0x26, 1, 0x00, 0x27, 1, 0x00, 0x30, 1, 0x06,
    0x12, 14, 0x3F, 0x25, 0x27, 0x35, 0x1D, 0x1B, 0x1B, 0x1A, 0x18, 0x0A, 0x2A, 0x21, 0x19, 0x30,
    0x13, 14, 0x3F, 0x26, 0x27, 0x35, 0x1E, 0x1C, 0x1C, 0x1A, 0x18, 0x0B, 0x2A, 0x21, 0x19, 0x30,
    0x30, 1, 0x0A, 0x02, 1, 0x4F, 0x0B, 1, 0x40, 0x30, 1, 0x0D, 0x0D, 1, 0x04, 0x10, 1, 0x05, 0x11, 1, 0x0C,
    0x12, 1, 0x05, 0x13, 1, 0x0C, 0x30, 1, 0x00,
};

#endif

#if BOARD_HAS_DISPLAY
static void tx(esp_lcd_panel_io_handle_t io, int cmd, const uint8_t *d, int n) {
    esp_err_t e = esp_lcd_panel_io_tx_param(io, cmd, d, n);
    if (e != ESP_OK) ESP_LOGE(TAG, "cmd 0x%02X failed: %s", cmd, esp_err_to_name(e));
}
#endif

static int s_bl_cap = 100; /* night / idle dimming (drive.c): at most this, without changing the user's level */
static void bl_apply(void) {
    if (!s_panel) return; /* no screen (or not up yet): nothing to dim */
    int percent = s_bl < s_bl_cap ? s_bl : s_bl_cap;
    if (s_bl > 0 && percent < 1) percent = 1;
    /* 100% = 1024 on a 10-bit timer: the output stays high, no PWM at all */
    ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, percent == 100 ? 1024 : percent * 1023 / 100);
    ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0);
}
void display_backlight(int percent) {
    if (percent < 0) percent = 0;
    if (percent > 100) percent = 100;
    s_bl = percent;
    bl_apply();
}
void display_backlight_cap(int percent) {
    if (percent < 1) percent = 1;
    if (percent > 100) percent = 100;
    if (percent == s_bl_cap) return;
    s_bl_cap = percent;
    bl_apply();
}

void display_start(void) {
    s_lock = xSemaphoreCreateRecursiveMutex();
#if !BOARD_HAS_DISPLAY
    ESP_LOGI(TAG, "board %s: no screen", BOARD_NAME);
    return;
#else
    /* backlight off until the panel is set up (an uninitialised JD9165 shows a bright lavender field) */
    ledc_timer_config_t lt = {.speed_mode = LEDC_LOW_SPEED_MODE, .duty_resolution = LEDC_TIMER_10_BIT,
                              .timer_num = LEDC_TIMER_0, .freq_hz = 1000, .clk_cfg = LEDC_AUTO_CLK};
    ledc_timer_config(&lt);
    ledc_channel_config_t lc = {.gpio_num = BOARD_LCD_BL, .speed_mode = LEDC_LOW_SPEED_MODE, .channel = LEDC_CHANNEL_0,
                                .timer_sel = LEDC_TIMER_0, .duty = 0,
                                .flags.output_invert = BOARD_LCD_BL_ACTIVE_LOW};
    ledc_channel_config(&lc);

    esp_ldo_channel_handle_t ldo;
    esp_ldo_channel_config_t ldoc = {.chan_id = BOARD_LCD_LDO_CHAN, .voltage_mv = BOARD_LCD_LDO_MV};
    ESP_ERROR_CHECK(esp_ldo_acquire_channel(&ldoc, &ldo));
#if BOARD_LDO2_CHAN
    esp_ldo_channel_handle_t ldo2; /* the board's IO domain (CrowPanel: LDO4, as Elecrow's own code) */
    esp_ldo_channel_config_t ldoc2 = {.chan_id = BOARD_LDO2_CHAN, .voltage_mv = BOARD_LDO2_MV};
    if (esp_ldo_acquire_channel(&ldoc2, &ldo2) != ESP_OK) ESP_LOGW(TAG, "LDO%d didn't start", BOARD_LDO2_CHAN);
#endif

    esp_lcd_dsi_bus_handle_t bus;
    esp_lcd_dsi_bus_config_t bc = {.bus_id = 0, .num_data_lanes = BOARD_LCD_LANES, .phy_clk_src = 0 /* IDF's default for the chip: PLL_F20M before v3, XTAL from v3 (the legacy macro aborts on v3) */,
                                   .lane_bit_rate_mbps = BOARD_LCD_LANE_MBPS};
    ESP_ERROR_CHECK(esp_lcd_new_dsi_bus(&bc, &bus));
    esp_lcd_panel_io_handle_t io;
    esp_lcd_dbi_io_config_t dc = {.virtual_channel = 0, .lcd_cmd_bits = 8, .lcd_param_bits = 8};
    ESP_ERROR_CHECK(esp_lcd_new_panel_io_dbi(bus, &dc, &io));

    /* Same order as ESPHome's mipi_dsi (what espcontrol runs on this panel): video first, then the panel's table. */
    esp_lcd_dpi_panel_config_t pc = {
        .virtual_channel = 0,
        /* The driver divides by a whole number: the default 240 MHz source / 52 gives 60 MHz (70 fps), 15% over
         * the panel's 52 MHz, and the picture flickers. 160 MHz / 3 = 53.3 MHz, about 62 fps. */
        .dpi_clk_src = MIPI_DSI_DPI_CLK_SRC_PLL_F160M,
        .dpi_clock_freq_mhz = BOARD_LCD_DPI_MHZ,
        .pixel_format = LCD_COLOR_PIXEL_FORMAT_RGB565,
        .num_fbs = 1,
        .video_timing = {.h_size = DISP_W, .v_size = DISP_H, .hsync_pulse_width = BOARD_LCD_HSYNC_PULSE,
                         .hsync_back_porch = BOARD_LCD_HSYNC_BACK, .hsync_front_porch = BOARD_LCD_HSYNC_FRONT,
                         .vsync_pulse_width = BOARD_LCD_VSYNC_PULSE, .vsync_back_porch = BOARD_LCD_VSYNC_BACK,
                         .vsync_front_porch = BOARD_LCD_VSYNC_FRONT},
        .flags.use_dma2d = true,
    };
    ESP_ERROR_CHECK(esp_lcd_new_panel_dpi(bus, &pc, &s_panel));

#if BOARD_LCD_RST >= 0 /* none on the CrowPanel: the panel comes out of reset with its power */
    gpio_config_t g = {.pin_bit_mask = 1ULL << BOARD_LCD_RST, .mode = GPIO_MODE_OUTPUT};
    gpio_config(&g);
    gpio_set_level(BOARD_LCD_RST, 1);
    vTaskDelay(pdMS_TO_TICKS(5));
    gpio_set_level(BOARD_LCD_RST, 0);
    vTaskDelay(pdMS_TO_TICKS(5));
    gpio_set_level(BOARD_LCD_RST, 1);
#endif
    esp_lcd_dpi_panel_event_callbacks_t cbs = {.on_refresh_done = on_refresh};
    esp_lcd_dpi_panel_register_event_callbacks(s_panel, &cbs, NULL);
    ESP_ERROR_CHECK(esp_lcd_panel_init(s_panel));
    vTaskDelay(pdMS_TO_TICKS(120)); /* load-bearing: the JD9165 ignores the table sooner after reset */

    for (size_t i = 0; i < sizeof k_init;) {
        tx(io, k_init[i], &k_init[i + 2], k_init[i + 1]);
        i += 2 + k_init[i + 1];
    }
    tx(io, 0x11, NULL, 0); /* sleep out (the vendor timing: 120 ms before display on) */
    vTaskDelay(pdMS_TO_TICKS(120));
#if !BOARD_LCD_EK79007 /* the EK79007 is on after sleep out, as its driver leaves it */
    tx(io, 0x3A, (const uint8_t[]){0x55}, 1); /* 16 bit */
    tx(io, 0x36, (const uint8_t[]){0x00}, 1);
    tx(io, 0x20, NULL, 0);                    /* no inversion */
    tx(io, 0x11, NULL, 0);
    vTaskDelay(pdMS_TO_TICKS(10));
    tx(io, 0x29, NULL, 0); /* display on */
#endif

    void *fb;
    ESP_ERROR_CHECK(esp_lcd_dpi_panel_get_frame_buffer(s_panel, 1, &fb));
    s_fb = fb;
    g_fb = fb;
    ESP_LOGI(TAG, "panel up (%s): %dx%d, frame buffer %p", BOARD_NAME, DISP_W, DISP_H, s_fb);
#endif
}

extern uint16_t *g_fb;
static uint16_t *s_back; /* the back buffer: drawing goes here between display_offscreen_begin/end */
static void sync_rows(int y0, int y1);
void draw_sync(int y0, int y1) {
    if (g_fb == s_fb) sync_rows(y0, y1);
}

void display_offscreen_begin(void) {
    if (!s_fb) return; /* no screen: drawing stays a no-op */
    if (!s_back) s_back = heap_caps_malloc(DISP_W * DISP_H * 2, MALLOC_CAP_SPIRAM);
    if (s_back) g_fb = s_back;
}

/* the area (as the user sees it) from the back buffer to the screen */
void display_offscreen_end(int x, int y, int w, int h) {
    if (g_fb != s_back || !s_back) return;
    g_fb = s_fb;
    int fx = FB_RX(x, w), fy = FB_RY(y, h);
    for (int r = 0; r < h; r++) memcpy(s_fb + (fy + r) * DISP_W + fx, s_back + (fy + r) * DISP_W + fx, w * 2);
    sync_rows(fy, fy + h - 1);
}

static void sync_rows(int y0, int y1) { /* panel rows y0..y1 inclusive, in frame-buffer coordinates */
    esp_cache_msync(s_fb + y0 * DISP_W, (y1 - y0 + 1) * DISP_W * 2,
                    ESP_CACHE_MSYNC_FLAG_DIR_C2M | ESP_CACHE_MSYNC_FLAG_UNALIGNED);
}

/* the RLE images (tools/mklayout.py) are in the turned frame buffer's order, as the Guition shows them: reversed
 * (the same picture turned 180) on a board drawn unturned */
static void unrle(const uint8_t *p, const uint8_t *end, uint16_t *dst) {
    size_t i = 0, n = DISP_W * DISP_H;
    for (; p + 4 <= end && i < n; p += 4) {
        uint16_t cnt = p[0] | p[1] << 8, c = p[2] | p[3] << 8;
        for (uint16_t k = 0; k < cnt && i < n; k++, i++) dst[BOARD_ROTATE_180 ? i : n - 1 - i] = c;
    }
}

static bool layout_ready(void) {
    if (s_layouts[1][1]) return true;
    for (int k = 0; k < 2; k++)
        for (int d = 0; d < 2; d++) {
            s_layouts[k][d] = heap_caps_malloc(DISP_W * DISP_H * 2, MALLOC_CAP_SPIRAM);
            if (!s_layouts[k][d]) return false;
        }
    unrle(layout_start, layout_end, s_layouts[0][0]);
    unrle(layout_down_start, layout_down_end, s_layouts[0][1]);
    unrle(layout_mic_start, layout_mic_end, s_layouts[1][0]);
    unrle(layout_mic_down_start, layout_mic_down_end, s_layouts[1][1]);
    return true;
}

void display_layout_set(int set) { s_set = set ? 1 : 0; }

void display_layout(void) {
    if (!s_fb || !layout_ready()) return;
    memcpy(s_fb, s_layout[0], DISP_W * DISP_H * 2);
    sync_rows(0, DISP_H - 1);
}

void display_layout_rect(int x, int y, int w, int h, bool down) {
    if (!s_fb || !layout_ready()) return;
    const uint16_t *src = s_layout[down ? 1 : 0];
    int fx = FB_RX(x, w), fy = FB_RY(y, h);
    for (int r = 0; r < h; r++) memcpy(s_fb + (fy + r) * DISP_W + fx, src + (fy + r) * DISP_W + fx, w * 2);
    sync_rows(fy, fy + h - 1);
}

void display_splash(void) {
    if (!s_fb) return;
    size_t i = 0, n = DISP_W * DISP_H;
    for (const uint8_t *p = splash_start; p + 4 <= splash_end && i < n; p += 4) {
        uint16_t cnt = p[0] | p[1] << 8, c = p[2] | p[3] << 8;
        for (uint16_t k = 0; k < cnt && i < n; k++, i++) s_fb[BOARD_ROTATE_180 ? i : n - 1 - i] = c; /* as unrle() */
    }
    sync_rows(0, DISP_H - 1);
    display_backlight(80);
}



void display_icon_at(int which, int x, int y) {
    const uint16_t *px = (const uint16_t *)(icons_start + which * ICON_W * ICON_H * 2);
    display_blit_scaled(px, ICON_W, 0, 0, ICON_W, ICON_H, x, y, 1);
}

void display_icon(int which) { display_icon_at(which, ICON_X, ICON_Y); }


