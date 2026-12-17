#include "audio.h"
#include "web.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "driver/i2c_master.h"
#include "driver/gpio.h"
#include "driver/i2s_std.h"
#include "board.h"
#include "es8311_codec.h"
#include "esp_codec_dev.h"
#include "esp_codec_dev_defaults.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "nvs.h"
#include "freertos/FreeRTOS.h"
#include "freertos/stream_buffer.h"
#include "freertos/task.h"

static const char *TAG = "audio";
#define RATE 16000
#define CHUNK 320            /* 10 ms */
#define PREBUFFER (10 * CHUNK) /* 100 ms before playing starts, and again after an underrun */
#define TARGET PREBUFFER       /* the level steered to, a sample at a time */
#define BAND (3 * CHUNK)       /* within 30 ms of it: no steering */
#define HIGH (40 * CHUNK)      /* past 400 ms (shouldn't happen): drop 10 ms */

static StreamBufferHandle_t s_buf;
static esp_codec_dev_handle_t s_dev;
static i2s_chan_handle_t s_tx; /* a board with no codec (BOARD_SPK_CODEC 0): samples straight to the amplifier */
static int s_vol = 70;
static volatile unsigned s_in_bytes, s_dropped, s_underruns, s_played, s_steer_drop, s_steer_dup;
static volatile int s_peak, s_peak_shown;      /* loudest sample from the radio, this second / the last */
static volatile int s_tone_hz, s_tone_left;     /* a test tone: its pitch, the 10 ms chunks still to play */
static int64_t s_peak_at;

void audio_push(const uint8_t *pcm, size_t n) {
    if (!n) return;
    s_in_bytes += n;
    const int16_t *v = (const int16_t *)pcm;
    for (size_t i = 0; i < n / 2; i++) {
        int a = v[i] < 0 ? -v[i] : v[i];
        if (a > s_peak) s_peak = a;
    }
    int64_t now = esp_timer_get_time();
    if (now - s_peak_at > 1000000) { s_peak_shown = s_peak; s_peak = 0; s_peak_at = now; }
    web_listen_push(pcm, n); /* the browser's Listen, with or without a speaker here */
    if (!s_buf) return;      /* no speaker (not started, or a board without one) */
    if (xStreamBufferSend(s_buf, pcm, n, 0) != n) s_dropped += n;
}

/* 10 ms out to the speaker: through the codec (its own volume), or straight to the amplifier scaled here */
static void __attribute__((unused)) out(int16_t *chunk) {
    if (s_dev) { esp_codec_dev_write(s_dev, chunk, CHUNK); return; }
    if (!s_tx) return;
    int g = s_vol * s_vol; /* a rough loudness curve, 0..10000 */
    for (int i = 0; i < CHUNK / 2; i++) chunk[i] = (int16_t)(chunk[i] * g / 10000);
    size_t done;
    i2s_channel_write(s_tx, chunk, CHUNK, &done, portMAX_DELAY);
}

static void __attribute__((unused)) task(void *arg) { /* unused on a board with no speaker */
    static int16_t chunk[CHUNK / 2];
    bool playing = false;
    static float ph;
    for (;;) {
        if (s_tone_left > 0) { /* the test tone, in place of the radio */
            for (int i = 0; i < CHUNK / 2; i++) {
                chunk[i] = (int16_t)(12000 * sinf(ph));
                ph += 2 * 3.14159265f * s_tone_hz / RATE;
                if (ph > 2 * 3.14159265f) ph -= 2 * 3.14159265f;
            }
            out(chunk);
            xStreamBufferReset(s_buf);
            s_tone_left--;
            continue;
        }
        size_t have = xStreamBufferBytesAvailable(s_buf);
        if (!playing && have < PREBUFFER) {
            memset(chunk, 0, sizeof chunk);
            out(chunk); /* silence keeps the I2S clock steady */
            continue;
        }
        playing = true;
        while (have > HIGH) { /* far behind (shouldn't happen): drop 10 ms */
            xStreamBufferReceive(s_buf, chunk, CHUNK, 0);
            s_dropped += CHUNK;
            have -= CHUNK;
        }
        /* the radio's crystal against ours: one sample in 160 taken extra (dropped) or one played twice, to hold
         * the queue near TARGET; never whole packets */
        int want = CHUNK / 2 + (have > TARGET + BAND ? 1 : have + BAND < TARGET ? -1 : 0);
        static int16_t in[CHUNK / 2 + 1];
        size_t got = xStreamBufferReceive(s_buf, in, want * 2, pdMS_TO_TICKS(15));
        while (got < (size_t)want * 2) { /* the rest of it, if it's on its way */
            size_t more = xStreamBufferReceive(s_buf, (uint8_t *)in + got, want * 2 - got, pdMS_TO_TICKS(15));
            if (!more) break;
            got += more;
        }
        if (got < (size_t)want * 2) {
            memset((uint8_t *)in + got, 0, sizeof in - got);
            s_underruns++;
            playing = false; /* build the cushion up again */
            memcpy(chunk, in, CHUNK);
        } else if (want > CHUNK / 2) { /* drop the middle sample */
            s_steer_drop++;
            memcpy(chunk, in, CHUNK / 2);
            memcpy((uint8_t *)chunk + CHUNK / 2, (uint8_t *)in + CHUNK / 2 + 2, CHUNK / 2);
        } else if (want < CHUNK / 2) { /* play the middle sample twice */
            s_steer_dup++;
            int m = CHUNK / 4;
            memcpy(chunk, in, m * 2 + 2);
            memcpy(chunk + m + 1, in + m, (want - m) * 2);
        } else {
            memcpy(chunk, in, CHUNK);
        }
        out(chunk);
        s_played += CHUNK;
    }
}

void audio_volume(int pct) {
    s_vol = pct < 0 ? 0 : pct > 100 ? 100 : pct;
    if (s_dev) esp_codec_dev_set_out_vol(s_dev, s_vol);
    nvs_handle_t h;
    if (nvs_open("head", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "volume", s_vol);
        nvs_commit(h);
        nvs_close(h);
    }
}

int audio_get_volume(void) { return s_vol; }

void audio_counters(audio_counters_t *c) {
    *c = (audio_counters_t){.in_bytes = s_in_bytes, .played = s_played, .dropped = s_dropped, .underruns = s_underruns,
                            .buffered = s_buf ? (unsigned)xStreamBufferBytesAvailable(s_buf) : 0,
                            .steer_drop = s_steer_drop, .steer_dup = s_steer_dup, .peak = s_peak_shown};
}

void audio_stats(char *out, size_t n) {
    snprintf(out, n, "\"audio\":{\"volume\":%d,\"in\":%u,\"played\":%u,\"dropped\":%u,\"underruns\":%u,\"buffered\":%u,"
             "\"peak\":%d,\"steer_drop\":%u,\"steer_dup\":%u}", s_vol, s_in_bytes, s_played, s_dropped, s_underruns,
             s_buf ? (unsigned)xStreamBufferBytesAvailable(s_buf) : 0, s_peak_shown, s_steer_drop, s_steer_dup);
}

void audio_start(void *i2c_bus) {
#if !BOARD_HAS_SPEAKER
    (void)i2c_bus;
    return;
#else
#if BOARD_SPK_CODEC
    if (!i2c_bus) { ESP_LOGE(TAG, "no I2C bus"); return; }
#endif
    if (i2c_bus) { /* what answers on the bus (the ES8311 should, at 0x18) */
        char found[96] = "";
        for (int a = 0x08; a < 0x78; a++)
            if (i2c_master_probe(i2c_bus, a, 20) == ESP_OK)
                snprintf(found + strlen(found), sizeof found - strlen(found), " %02X", a);
        ESP_LOGI(TAG, "I2C bus:%s", found[0] ? found : " nothing");
    }
    nvs_handle_t h;
    uint8_t v;
    if (nvs_open("head", NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_u8(h, "volume", &v) == ESP_OK) s_vol = v;
        nvs_close(h);
    }
    i2s_chan_handle_t tx;
    i2s_chan_config_t cc = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    cc.auto_clear = true;
    if (i2s_new_channel(&cc, &tx, NULL) != ESP_OK) { ESP_LOGE(TAG, "i2s channel failed"); return; }
    i2s_std_config_t sc = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(RATE),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_MONO),
        .gpio_cfg = {.mclk = BOARD_SPK_MCLK, .bclk = BOARD_SPK_BCLK, .ws = BOARD_SPK_WS, .dout = BOARD_SPK_DOUT,
                     .din = I2S_GPIO_UNUSED},
    };
#if !BOARD_SPK_CODEC
    sc.slot_cfg.slot_mask = I2S_STD_SLOT_BOTH; /* the mono samples on both: the amplifier may play either side */
#endif
    if (i2s_channel_init_std_mode(tx, &sc) != ESP_OK || i2s_channel_enable(tx) != ESP_OK) {
        ESP_LOGE(TAG, "i2s init failed");
        return;
    }
#if !BOARD_SPK_CODEC
    gpio_config_t pa = {.pin_bit_mask = 1ULL << BOARD_SPK_PA, .mode = GPIO_MODE_OUTPUT};
    gpio_config(&pa);
    gpio_set_level(BOARD_SPK_PA, BOARD_SPK_PA_ACTIVE_LOW ? 0 : 1);
    s_tx = tx;
    s_buf = xStreamBufferCreate(48 * CHUNK, 1);
    xTaskCreatePinnedToCore(task, "audio", 4096, NULL, 8, NULL, 1);
    ESP_LOGI(TAG, "I2S amplifier up: 16 kHz mono to the speaker, volume %d%%", s_vol);
    return;
#else
    audio_codec_i2s_cfg_t ic = {.port = I2S_NUM_0, .tx_handle = tx};
    const audio_codec_data_if_t *data_if = audio_codec_new_i2s_data(&ic);
    audio_codec_i2c_cfg_t cc2 = {.port = 0, .addr = ES8311_CODEC_DEFAULT_ADDR, .bus_handle = i2c_bus};
    const audio_codec_ctrl_if_t *ctrl_if = audio_codec_new_i2c_ctrl(&cc2);
    const audio_codec_gpio_if_t *gpio_if = audio_codec_new_gpio();
    es8311_codec_cfg_t ec = {.ctrl_if = ctrl_if, .gpio_if = gpio_if, .codec_mode = ESP_CODEC_DEV_WORK_MODE_DAC,
                             .pa_pin = BOARD_SPK_PA, .pa_reverted = BOARD_SPK_PA_ACTIVE_LOW, .use_mclk = true};
    const audio_codec_if_t *codec_if = es8311_codec_new(&ec);
    if (!codec_if) { ESP_LOGE(TAG, "ES8311 not answering"); return; }
    esp_codec_dev_cfg_t dc = {.dev_type = ESP_CODEC_DEV_TYPE_OUT, .codec_if = codec_if, .data_if = data_if};
    s_dev = esp_codec_dev_new(&dc);
    esp_codec_dev_sample_info_t fs = {.bits_per_sample = 16, .channel = 1, .sample_rate = RATE};
    if (!s_dev || esp_codec_dev_open(s_dev, &fs) != ESP_CODEC_DEV_OK) { ESP_LOGE(TAG, "codec open failed"); return; }
    esp_codec_dev_set_out_vol(s_dev, s_vol);
    s_buf = xStreamBufferCreate(48 * CHUNK, 1);
    xTaskCreatePinnedToCore(task, "audio", 4096, NULL, 8, NULL, 1);
    ESP_LOGI(TAG, "ES8311 up: 16 kHz mono to the speaker, volume %d%%", s_vol);
#endif /* BOARD_SPK_CODEC */
#endif
}

void audio_tone(int hz, int ms) {
    s_tone_hz = hz < 100 ? 100 : hz > 4000 ? 4000 : hz;
    s_tone_left = ms / 10;
    ESP_LOGI(TAG, "test tone %d Hz for %d ms at volume %d%%", s_tone_hz, ms, s_vol);
}
