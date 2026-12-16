#include "touch.h"

#include <stdio.h>
#include <string.h>

#include "display.h"
#include "driver/i2c_master.h"
#include "esp_lcd_panel_io.h"
#include "esp_lcd_touch_gt911.h"
#include "esp_log.h"

static const char *TAG = "touch";
static esp_lcd_touch_handle_t s_tp;
static i2c_master_bus_handle_t s_bus;

void *touch_i2c_bus(void) { return s_bus; }

void touch_start(void) {
#if !BOARD_HAS_TOUCH
    (void)TAG;
    return;
#else
    i2c_master_bus_config_t bc = {.i2c_port = -1, .sda_io_num = BOARD_TOUCH_SDA, .scl_io_num = BOARD_TOUCH_SCL, .clk_source = I2C_CLK_SRC_DEFAULT,
                                  .glitch_ignore_cnt = 7, .flags.enable_internal_pullup = false};
    i2c_master_bus_handle_t bus;
    if (i2c_new_master_bus(&bc, &bus) != ESP_OK) { ESP_LOGE(TAG, "i2c bus failed"); return; }
    s_bus = bus;
    /* No reset or INT from the driver: its reset sequence leaves the chip unreadable when it reads the config. The chip
     * comes up on its own at 0x5D (found there by a bus scan). */
    esp_lcd_touch_config_t tc = {.x_max = DISP_W, .y_max = DISP_H, .rst_gpio_num = GPIO_NUM_NC, .int_gpio_num = GPIO_NUM_NC};
    const uint8_t addrs[] = {ESP_LCD_TOUCH_IO_I2C_GT911_ADDRESS, ESP_LCD_TOUCH_IO_I2C_GT911_ADDRESS_BACKUP};
    for (int a = 0; a < 2 && !s_tp; a++) {
        esp_lcd_panel_io_handle_t io;
        esp_lcd_panel_io_i2c_config_t ioc = ESP_LCD_TOUCH_IO_I2C_GT911_CONFIG();
        ioc.dev_addr = addrs[a];
        if (esp_lcd_new_panel_io_i2c(bus, &ioc, &io) != ESP_OK) continue;
        if (esp_lcd_touch_new_i2c_gt911(io, &tc, &s_tp) != ESP_OK) {
            s_tp = NULL;
            esp_lcd_panel_io_del(io);
        } else {
            ESP_LOGI(TAG, "GT911 at 0x%02X", addrs[a]);
        }
    }
    if (!s_tp) {
        char found[96] = "";
        for (int a = 0x08; a < 0x78; a++)
            if (i2c_master_probe(bus, a, 50) == ESP_OK) snprintf(found + strlen(found), sizeof found - strlen(found), " %02X", a);
        ESP_LOGE(TAG, "GT911 not found; on the bus:%s", found[0] ? found : " nothing");
        return;
    }
    ESP_LOGI(TAG, "GT911 up");
#endif
}

bool touch_read(int *x, int *y) {
    if (!s_tp || esp_lcd_touch_read_data(s_tp) != ESP_OK) return false;
    esp_lcd_touch_point_data_t p[1];
    uint8_t n = 0;
    if (esp_lcd_touch_get_data(s_tp, p, &n, 1) != ESP_OK || n == 0) return false;
#if BOARD_TOUCH_TURNED /* the panel is mounted upside down and the touch reports unturned: its axes run the other way */
    *x = DISP_W - 1 - p[0].x;
    *y = DISP_H - 1 - p[0].y;
#else
    *x = p[0].x;
    *y = p[0].y;
#endif
    return true;
}
