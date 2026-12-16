#include "netlog.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/sockets.h"

#define RING 32768u
#define MAGIC 0x52384C47u /* "R8LG" */
#define PORT 2323
#define MAX_CLIENTS 3

typedef struct {
    uint32_t magic;
    uint32_t head; /* bytes ever written; data[i % RING] */
    uint32_t check; /* magic ^ head, so a torn header is caught */
    char data[RING];
} ring_t;

static __NOINIT_ATTR ring_t s_ring;
static char *s_prev;
static size_t s_prev_len;
static portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
static vprintf_like_t s_orig;
static const char *TAG = "netlog";

static void ring_put(const char *p, size_t n) {
    taskENTER_CRITICAL(&s_mux);
    for (size_t i = 0; i < n; i++) s_ring.data[(s_ring.head + i) % RING] = p[i];
    s_ring.head += n;
    s_ring.check = s_ring.magic ^ s_ring.head;
    taskEXIT_CRITICAL(&s_mux);
}

static int hook(const char *fmt, va_list ap) {
    char buf[256];
    va_list copy;
    va_copy(copy, ap);
    int n = vsnprintf(buf, sizeof buf, fmt, copy);
    va_end(copy);
    if (n > 0) ring_put(buf, n < (int)sizeof buf ? (size_t)n : sizeof buf - 1);
    return s_orig ? s_orig(fmt, ap) : vprintf(fmt, ap);
}

static size_t copy_out(const ring_t *r, char **out) {
    uint32_t len = r->head < RING ? r->head : RING;
    char *b = malloc(len + 1);
    if (!b) return 0;
    uint32_t start = r->head - len;
    for (uint32_t i = 0; i < len; i++) b[i] = r->data[(start + i) % RING];
    b[len] = 0;
    *out = b;
    return len;
}

void netlog_init(void) {
    if (s_ring.magic == MAGIC && s_ring.check == (MAGIC ^ s_ring.head)) {
        s_prev_len = copy_out(&s_ring, &s_prev);
    }
    s_ring.magic = MAGIC;
    s_ring.head = 0;
    s_ring.check = MAGIC;
    s_orig = esp_log_set_vprintf(hook);
    ESP_LOGI(TAG, "log ring %u bytes; previous boot's log %u bytes", RING, (unsigned)s_prev_len);
}

size_t netlog_snapshot(int prev, char **out) {
    if (prev) {
        if (!s_prev) return 0;
        char *b = malloc(s_prev_len + 1);
        if (!b) return 0;
        memcpy(b, s_prev, s_prev_len + 1);
        *out = b;
        return s_prev_len;
    }
    ring_t *tmp = heap_caps_malloc(sizeof *tmp, MALLOC_CAP_SPIRAM);
    if (!tmp) return 0;
    taskENTER_CRITICAL(&s_mux);
    memcpy(tmp, &s_ring, sizeof *tmp);
    taskEXIT_CRITICAL(&s_mux);
    size_t n = copy_out(tmp, out);
    free(tmp);
    return n;
}

/* Streams the ring to up to MAX_CLIENTS: each new client first gets the whole current boot's log. */
static void server_task(void *arg) {
    int ls = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    int one = 1;
    setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(PORT), .sin_addr.s_addr = htonl(INADDR_ANY)};
    if (bind(ls, (struct sockaddr *)&a, sizeof a) || listen(ls, 2)) {
        ESP_LOGE(TAG, "log server bind failed");
        vTaskDelete(NULL);
    }
    fcntl(ls, F_SETFL, O_NONBLOCK);
    int cs[MAX_CLIENTS];
    uint32_t pos[MAX_CLIENTS];
    for (int i = 0; i < MAX_CLIENTS; i++) cs[i] = -1;
    char chunk[512];
    for (;;) {
        int c = accept(ls, NULL, NULL);
        if (c >= 0) {
            int slot = -1;
            for (int i = 0; i < MAX_CLIENTS; i++)
                if (cs[i] < 0) { slot = i; break; }
            if (slot < 0) {
                close(c);
            } else {
                fcntl(c, F_SETFL, O_NONBLOCK);
                cs[slot] = c;
                uint32_t h = s_ring.head;
                pos[slot] = h > RING ? h - RING : 0;
            }
        }
        for (int i = 0; i < MAX_CLIENTS; i++) {
            if (cs[i] < 0) continue;
            for (;;) {
                taskENTER_CRITICAL(&s_mux);
                uint32_t h = s_ring.head;
                if (h - pos[i] > RING) pos[i] = h - RING; /* fell behind: skip ahead */
                uint32_t n = h - pos[i];
                if (n > sizeof chunk) n = sizeof chunk;
                for (uint32_t k = 0; k < n; k++) chunk[k] = s_ring.data[(pos[i] + k) % RING];
                taskEXIT_CRITICAL(&s_mux);
                if (!n) break;
                int w = send(cs[i], chunk, n, 0);
                if (w > 0) {
                    pos[i] += w;
                    if ((uint32_t)w < n) break;
                } else {
                    if (errno != EAGAIN && errno != EWOULDBLOCK) { close(cs[i]); cs[i] = -1; }
                    break;
                }
            }
        }
        vTaskDelay(pdMS_TO_TICKS(50));
    }
}

void netlog_start_server(void) {
    static bool started;
    if (started) return;
    started = true;
    xTaskCreate(server_task, "netlog", 4096, NULL, 3, NULL);
    ESP_LOGI(TAG, "live log on tcp port %d", PORT);
}
