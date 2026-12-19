/* Is there newer panel firmware? With the network up, the panel reads its board's manifest on the web loader
 * (https://touch.ferritefw.dev/firmware/manifest-BOARD_KEY.json, what tools/release.py writes and the Pages deploy
 * copies from the latest release) a minute after starting, then every 6 hours (10 minutes after a failure), and
 * compares its "version" with its own. Settings and /status say when one is out. Nothing is downloaded or
 * installed: updating stays the web loader's or the panel's web page's job.
 *
 * Only release builds compare (a version like 0.1.0-beta.4); a development build (a date, 20261216.082414) still
 * reads the latest version, to show it, but never calls it newer. */
#include "fwcheck.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "board.h"
#include "cJSON.h"
#include "esp_app_desc.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "fwcheck";
#define URL_BASE "https://touch.ferritefw.dev/firmware/manifest-"

static char s_latest[32];   /* the web loader's version, "" until read */
static volatile bool s_newer;

const char *fwcheck_latest(void) { return s_latest; }
bool fwcheck_newer(void) { return s_newer; }

/* a release version: digits.digits.digits, then optionally -prerelease */
static bool is_release(const char *v) {
    int dots = 0;
    for (const char *p = v; *p && *p != '-'; p++) {
        if (*p == '.') dots++;
        else if (!isdigit((unsigned char)*p)) return false;
    }
    return dots == 2 && isdigit((unsigned char)v[0]);
}

/* semver precedence (semver.org 11): the numbers, then a release above any prerelease of it, then the prerelease's
 * dot parts (numbers numerically, below words; words by ASCII; more parts higher when all before are equal) */
static int cmp_part(const char *a, size_t na, const char *b, size_t nb) {
    bool da = na > 0, db = nb > 0;
    for (size_t i = 0; i < na; i++) da = da && isdigit((unsigned char)a[i]);
    for (size_t i = 0; i < nb; i++) db = db && isdigit((unsigned char)b[i]);
    if (da && db) {
        unsigned long x = strtoul(a, NULL, 10), y = strtoul(b, NULL, 10);
        return x < y ? -1 : x > y;
    }
    if (da != db) return da ? -1 : 1;
    int c = strncmp(a, b, na < nb ? na : nb);
    if (c) return c < 0 ? -1 : 1;
    return na < nb ? -1 : na > nb;
}

static int semver_cmp(const char *a, const char *b) {
    for (int i = 0; i < 3; i++) {
        unsigned long x = strtoul(a, (char **)&a, 10), y = strtoul(b, (char **)&b, 10);
        if (x != y) return x < y ? -1 : 1;
        if (*a == '.') a++;
        if (*b == '.') b++;
    }
    bool pa = *a == '-', pb = *b == '-';
    if (!pa || !pb) return pa == pb ? 0 : pa ? -1 : 1;
    a++, b++;
    while (*a || *b) {
        if (!*a) return -1;
        if (!*b) return 1;
        size_t na = strcspn(a, "."), nb = strcspn(b, ".");
        int c = cmp_part(a, na, b, nb);
        if (c) return c;
        a += na + (a[na] == '.');
        b += nb + (b[nb] == '.');
    }
    return 0;
}

static bool fetch(void) {
    char url[96];
    snprintf(url, sizeof url, URL_BASE "%s.json", BOARD_KEY);
    esp_http_client_config_t cfg = {.url = url, .crt_bundle_attach = esp_crt_bundle_attach, .timeout_ms = 10000,
                                    .buffer_size = 1024};
    esp_http_client_handle_t h = esp_http_client_init(&cfg);
    if (!h) return false;
    bool ok = false;
    char body[1024];
    int n = 0;
    if (esp_http_client_open(h, 0) == ESP_OK) {
        esp_http_client_fetch_headers(h);
        int st = esp_http_client_get_status_code(h);
        if (st == 200) {
            int r;
            while (n < (int)sizeof body - 1 && (r = esp_http_client_read(h, body + n, sizeof body - 1 - n)) > 0) n += r;
            body[n] = 0;
            cJSON *j = cJSON_Parse(body);
            const cJSON *v = j ? cJSON_GetObjectItem(j, "version") : NULL;
            if (cJSON_IsString(v) && is_release(v->valuestring) && strlen(v->valuestring) < sizeof s_latest) {
                strlcpy(s_latest, v->valuestring, sizeof s_latest);
                const char *mine = esp_app_get_description()->version;
                s_newer = is_release(mine) && semver_cmp(mine, s_latest) < 0;
                ESP_LOGI(TAG, "latest release %s, this %s%s", s_latest, mine, s_newer ? ": an update is out" : "");
                ok = true;
            } else ESP_LOGW(TAG, "%s: no version in the manifest", url);
            cJSON_Delete(j);
        } else ESP_LOGW(TAG, "%s: HTTP %d", url, st);
    } else ESP_LOGW(TAG, "%s: can't connect", url);
    esp_http_client_cleanup(h);
    return ok;
}

static void task(void *arg) {
    vTaskDelay(pdMS_TO_TICKS(60000)); /* after start-up's own traffic */
    for (;;) {
        bool ok = fetch();
        vTaskDelay(pdMS_TO_TICKS(ok ? 6 * 3600 * 1000 : 10 * 60 * 1000));
    }
}

void fwcheck_start(void) {
    if (!BOARD_KEY[0]) return;
    xTaskCreate(task, "fwcheck", 8192, NULL, 2, NULL);
}
