/* The access code: see access.h. A new install makes one (8 characters, no 0/O or 1/I) and requires it. A panel
 * that was set up before the code existed (its NVS already holds the head's settings) keeps working as it did, with
 * the code made but not required, until it is turned on in Settings. A code built in (CONFIG_RM08HEAD_OTA_TOKEN,
 * developer builds) is accepted too. */
#include "access.h"

#include <string.h>

#include "esp_log.h"
#include "esp_random.h"
#include "nvs.h"
#include "sdkconfig.h"

static const char *TAG = "access";
static char s_code[16];
static bool s_required = true;

static void save(void) {
    nvs_handle_t h;
    if (nvs_open("access", NVS_READWRITE, &h) != ESP_OK) return;
    nvs_set_str(h, "code", s_code);
    nvs_set_u8(h, "required", s_required);
    nvs_commit(h);
    nvs_close(h);
}

static bool had_settings(void) { /* an install from before the code: the head's own settings are there */
    nvs_handle_t h;
    if (nvs_open("head", NVS_READONLY, &h) != ESP_OK) return false;
    nvs_iterator_t it = NULL;
    bool any = nvs_entry_find_in_handle(h, NVS_TYPE_ANY, &it) == ESP_OK;
    nvs_release_iterator(it);
    nvs_close(h);
    return any;
}

void access_init(void) {
    nvs_handle_t h;
    size_t n = sizeof s_code;
    bool have = false;
    if (nvs_open("access", NVS_READONLY, &h) == ESP_OK) {
        uint8_t r = 1;
        have = nvs_get_str(h, "code", s_code, &n) == ESP_OK && strlen(s_code) == 9;
        nvs_get_u8(h, "required", &r);
        s_required = r;
        nvs_close(h);
    }
    if (have) return;
    static const char A[] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
    for (int i = 0; i < 9; i++) s_code[i] = i == 4 ? '-' : A[esp_random() % 32];
    s_code[9] = 0;
    s_required = !had_settings();
    save();
    ESP_LOGI(TAG, "new access code made (%s)", s_required ? "required" : "not required: an earlier install");
}

const char *access_code(void) { return s_code; }
bool access_required(void) { return s_required; }
void access_set_required(bool on) {
    s_required = on;
    save();
}

static bool same(const char *a, const char *b) { /* the same time whatever matches */
    size_t la = strlen(a), lb = strlen(b);
    unsigned d = la != lb;
    for (size_t i = 0; i < lb; i++) d |= (unsigned char)(i < la ? a[i] : 0) ^ (unsigned char)b[i];
    return !d;
}

bool access_ok(const char *given) {
    if (!s_required) return true;
    if (!given || !given[0]) return false;
    if (CONFIG_RM08HEAD_OTA_TOKEN[0] && same(given, CONFIG_RM08HEAD_OTA_TOKEN)) return true;
    /* typed by hand: either case, with or without the dash */
    char g[16];
    size_t k = 0;
    for (const char *p = given; *p && k < sizeof g - 1; p++) {
        char c = *p >= 'a' && *p <= 'z' ? *p - 32 : *p;
        if (c == '-' || c == ' ') continue;
        if (k == 4) g[k++] = '-';
        g[k++] = c;
    }
    g[k] = 0;
    return same(g, s_code);
}
