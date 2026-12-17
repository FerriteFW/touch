/* TEST (Dec 16, 2026): a Ferrite radio over Bluetooth LE through the C6 (esp_hosted's HCI over SDIO, NimBLE here).
 * Only in the ble-test build (boards/ble-test.defaults); nothing in a release.
 *
 * The radio's BT513 module: service FFE0, characteristic FFE1 (notify; write without response), 20-byte writes
 * 25 ms apart (ferrite console webbluetooth.ts). No FF31 speed unlock: the module's resting 9600.
 *
 * This is the transport only: radio.c runs Ferrite's link over it as over the RM-08's USB (its checks, keys, tuning).
 * Scanning starts by itself when no radio is saved; the first connect is asked for (POST /ble/connect?addr=..), and
 * once it works the radio is saved and connected to again by itself. */
#include "ble.h"
#include <stdio.h>
#include "sdkconfig.h"

#if CONFIG_BT_NIMBLE_ENABLED
#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "radio.h"
#include "esp_hosted_bt_host_stack.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/util/util.h"

static const char *TAG = "ble";

#define SVC_UUID 0xFFE0
#define CHR_UUID 0xFFE1
#define MAX_DEV 12

typedef struct {
    ble_addr_t addr;
    char name[24];
    int8_t rssi;
    bool ffe0;
} dev_t;

static char s_stack[64] = "not started";
static volatile bool s_synced, s_scanning;
static uint8_t s_own_type;
static dev_t s_dev[MAX_DEV];
static int s_ndev;
static unsigned s_seen;

static volatile int s_conn_state; /* 0 idle, 1 connecting, 2 discovering, 3 ready (radio.c runs the link) */
static char s_conn_why[64] = "";
static uint16_t s_conn = BLE_HS_CONN_HANDLE_NONE;
static ble_addr_t s_peer;
static uint16_t s_svc_end, s_val, s_cccd;

static volatile unsigned s_bytes_in, s_bytes_out, s_write_err;
static ble_addr_t s_saved; /* the radio to come back to (NVS "head"/"ble_addr"): type then 6 bytes */
static bool s_have_saved;
static int64_t s_retry_at;
static int gap_cb(struct ble_gap_event *ev, void *arg);

static void save_peer(const ble_addr_t *a, bool keep) {
    s_have_saved = keep;
    if (keep) s_saved = *a;
    nvs_handle_t h;
    if (nvs_open("head", NVS_READWRITE, &h) != ESP_OK) return;
    if (keep) {
        uint8_t v[7] = {a->type};
        memcpy(v + 1, a->val, 6);
        nvs_set_blob(h, "ble_addr", v, 7);
    } else nvs_erase_key(h, "ble_addr");
    nvs_commit(h);
    nvs_close(h);
}

/* the link's bytes out (radio.c's console_send): 20 bytes a write, 25 ms apart, as Ferrite Console paces them */
bool ble_link_write(const uint8_t *b, size_t n) {
    for (size_t i = 0; i < n; i += 20) {
        if (s_conn_state < 3) return false;
        size_t k = n - i < 20 ? n - i : 20;
        int rc = ble_gattc_write_no_rsp_flat(s_conn, s_val, b + i, k);
        for (int t = 0; rc == BLE_HS_ENOMEM && t < 10; t++) { /* out of buffers for a moment */
            vTaskDelay(pdMS_TO_TICKS(10));
            rc = ble_gattc_write_no_rsp_flat(s_conn, s_val, b + i, k);
        }
        if (rc) { s_write_err++; ESP_LOGW(TAG, "write: %d", rc); return false; }
        s_bytes_out += k;
        vTaskDelay(pdMS_TO_TICKS(25));
    }
    return true;
}

bool ble_link_ready(void) { return s_conn_state >= 3; }

/* ---- GATT: FFE0, FFE1, its CCCD, notifications on ---- */
static void fail(const char *why) {
    snprintf(s_conn_why, sizeof s_conn_why, "%s", why);
    ESP_LOGW(TAG, "%s", why);
    if (s_conn != BLE_HS_CONN_HANDLE_NONE) ble_gap_terminate(s_conn, BLE_ERR_REM_USER_CONN_TERM);
}

static int on_cccd(uint16_t c, const struct ble_gatt_error *e, struct ble_gatt_attr *a, void *arg) {
    if (e->status) { fail("notifications: write refused"); return 0; }
    s_conn_state = 3;
    snprintf(s_conn_why, sizeof s_conn_why, "notifications on");
    save_peer(&s_peer, true); /* found and working: connected to again by itself */
    ESP_LOGI(TAG, "FFE1 ready (value %u, CCCD %u)", s_val, s_cccd);
    return 0;
}

static int on_dsc(uint16_t c, const struct ble_gatt_error *e, uint16_t chr, const struct ble_gatt_dsc *d, void *arg) {
    if (e->status == 0) {
        if (ble_uuid_cmp(&d->uuid.u, BLE_UUID16_DECLARE(BLE_GATT_DSC_CLT_CFG_UUID16)) == 0) s_cccd = d->handle;
        return 0;
    }
    if (e->status != BLE_HS_EDONE) { fail("descriptor discovery failed"); return 0; }
    if (!s_cccd) s_cccd = s_val + 1; /* the usual place */
    static const uint8_t on[2] = {1, 0};
    if (ble_gattc_write_flat(s_conn, s_cccd, on, 2, on_cccd, NULL)) fail("notifications: write failed");
    return 0;
}

static int on_chr(uint16_t c, const struct ble_gatt_error *e, const struct ble_gatt_chr *ch, void *arg) {
    if (e->status == 0) { s_val = ch->val_handle; return 0; }
    if (e->status != BLE_HS_EDONE || !s_val) { fail("no FFE1 characteristic"); return 0; }
    if (ble_gattc_disc_all_dscs(s_conn, s_val, s_svc_end, on_dsc, NULL)) fail("descriptor discovery failed");
    return 0;
}

static int on_svc(uint16_t c, const struct ble_gatt_error *e, const struct ble_gatt_svc *svc, void *arg) {
    static uint16_t start;
    if (e->status == 0) { start = svc->start_handle; s_svc_end = svc->end_handle; return 0; }
    if (e->status != BLE_HS_EDONE || !start) { fail("no FFE0 service"); return 0; }
    if (ble_gattc_disc_chrs_by_uuid(s_conn, start, s_svc_end, BLE_UUID16_DECLARE(CHR_UUID), on_chr, NULL))
        fail("characteristic discovery failed");
    start = 0;
    return 0;
}

/* ---- GAP ---- */
static void scan(void) {
    struct ble_gap_disc_params p = {.passive = 0, .filter_duplicates = 1, .itvl = 0x60, .window = 0x30};
    s_ndev = 0;
    s_seen = 0;
    int rc = ble_gap_disc(s_own_type, 15000, &p, gap_cb, NULL);
    s_scanning = rc == 0;
    if (rc) ESP_LOGW(TAG, "scan: %d", rc);
    else ESP_LOGI(TAG, "scanning 15 s");
}

static void dev_seen(const struct ble_gap_disc_desc *d) {
    struct ble_hs_adv_fields f;
    if (ble_hs_adv_parse_fields(&f, d->data, d->length_data)) return;
    bool ffe0 = false;
    for (int i = 0; i < f.num_uuids16; i++)
        if (ble_uuid_u16(&f.uuids16[i].u) == SVC_UUID) ffe0 = true;
    int i;
    for (i = 0; i < s_ndev; i++)
        if (!ble_addr_cmp(&s_dev[i].addr, &d->addr)) break;
    if (i == s_ndev) {
        s_seen++;
        if (!ffe0 && !f.name_len) return; /* only named devices, and every FFE0 one */
        if (s_ndev == MAX_DEV) return;
        s_ndev++;
        memset(&s_dev[i], 0, sizeof s_dev[i]);
        s_dev[i].addr = d->addr;
    }
    s_dev[i].rssi = d->rssi;
    if (ffe0) s_dev[i].ffe0 = true;
    if (f.name_len) {
        int k = f.name_len < (int)sizeof s_dev[i].name - 1 ? f.name_len : (int)sizeof s_dev[i].name - 1;
        for (int j = 0; j < k; j++) /* kept JSON-safe */
            s_dev[i].name[j] = f.name[j] >= 32 && f.name[j] < 127 && f.name[j] != '"' && f.name[j] != '\\' ? f.name[j] : '?';
        s_dev[i].name[k] = 0;
    }
    if (ffe0 && i == s_ndev - 1)
        ESP_LOGI(TAG, "FFE0 device %02X:%02X:%02X:%02X:%02X:%02X \"%s\" %d dBm", d->addr.val[5], d->addr.val[4],
                 d->addr.val[3], d->addr.val[2], d->addr.val[1], d->addr.val[0], s_dev[i].name, d->rssi);
}

static int gap_cb(struct ble_gap_event *ev, void *arg) {
    switch (ev->type) {
    case BLE_GAP_EVENT_DISC: dev_seen(&ev->disc); return 0;
    case BLE_GAP_EVENT_DISC_COMPLETE: s_scanning = false; ESP_LOGI(TAG, "scan done: %u seen", s_seen); return 0;
    case BLE_GAP_EVENT_CONNECT:
        if (ev->connect.status) {
            s_conn_state = 0;
            snprintf(s_conn_why, sizeof s_conn_why, "connect failed (%d)", ev->connect.status);
            s_retry_at = esp_timer_get_time() + 5000000;
            ESP_LOGW(TAG, "%s", s_conn_why);
            return 0;
        }
        s_conn = ev->connect.conn_handle;
        s_conn_state = 2;
        s_val = s_cccd = 0;
        snprintf(s_conn_why, sizeof s_conn_why, "connected, discovering");
        ESP_LOGI(TAG, "connected (handle %u)", s_conn);
        if (ble_gattc_disc_svc_by_uuid(s_conn, BLE_UUID16_DECLARE(SVC_UUID), on_svc, NULL))
            fail("service discovery failed");
        return 0;
    case BLE_GAP_EVENT_DISCONNECT:
        ESP_LOGI(TAG, "disconnected (reason 0x%03X)", ev->disconnect.reason);
        snprintf(s_conn_why, sizeof s_conn_why, "disconnected (0x%03X)", ev->disconnect.reason);
        s_conn = BLE_HS_CONN_HANDLE_NONE;
        s_conn_state = 0;
        s_retry_at = esp_timer_get_time() + 3000000;
        return 0;
    case BLE_GAP_EVENT_NOTIFY_RX: {
        uint8_t b[256];
        uint16_t n = OS_MBUF_PKTLEN(ev->notify_rx.om);
        if (n > sizeof b) n = sizeof b;
        if (os_mbuf_copydata(ev->notify_rx.om, 0, n, b) == 0) { s_bytes_in += n; radio_ble_rx(b, n); }
        return 0;
    }
    case BLE_GAP_EVENT_MTU: ESP_LOGI(TAG, "MTU %u", ev->mtu.value); return 0;
    default: return 0;
    }
}

/* ---- back to the saved radio: tried every few seconds while idle (a connect waits 10 s for it to show up) ---- */
static int do_connect(const ble_addr_t *a) {
    if (s_scanning) { ble_gap_disc_cancel(); s_scanning = false; }
    s_peer = *a;
    s_conn_state = 1;
    snprintf(s_conn_why, sizeof s_conn_why, "connecting");
    int rc = ble_gap_connect(s_own_type, a, 10000, NULL, gap_cb, NULL);
    if (rc) {
        s_conn_state = 0;
        snprintf(s_conn_why, sizeof s_conn_why, "connect: %d", rc);
        s_retry_at = esp_timer_get_time() + 5000000;
    }
    return rc;
}

static void keeper_task(void *arg) {
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(500));
        if (!s_synced || !s_have_saved || s_conn_state || s_scanning || esp_timer_get_time() < s_retry_at) continue;
        do_connect(&s_saved);
    }
}

static void on_sync(void) {
    int rc = ble_hs_util_ensure_addr(0);
    if (!rc) rc = ble_hs_id_infer_auto(0, &s_own_type);
    if (rc) { snprintf(s_stack, sizeof s_stack, "address: %d", rc); return; }
    uint8_t a[6] = {0};
    ble_hs_id_copy_addr(s_own_type, a, NULL);
    snprintf(s_stack, sizeof s_stack, "up, address %02X:%02X:%02X:%02X:%02X:%02X", a[5], a[4], a[3], a[2], a[1], a[0]);
    ESP_LOGI(TAG, "NimBLE %s", s_stack);
    s_synced = true;
    if (!s_have_saved) scan(); /* else the keeper connects to the saved radio */
}

static void on_reset(int reason) {
    s_synced = false;
    snprintf(s_stack, sizeof s_stack, "reset (%d)", reason);
    ESP_LOGW(TAG, "NimBLE reset: %d", reason);
}

static void host_task(void *arg) {
    nimble_port_run();
    nimble_port_freertos_deinit();
}

static void start_task(void *arg) {
    esp_hosted_bt_host_stack_cfg_t cfg = ESP_HOSTED_BT_HOST_STACK_CONFIG_DEFAULT();
    esp_err_t e = esp_hosted_bt_host_stack_setup(&cfg);
    if (e != ESP_OK) {
        snprintf(s_stack, sizeof s_stack, "C6 Bluetooth didn't start: %s", esp_err_to_name(e));
        ESP_LOGE(TAG, "%s", s_stack);
        vTaskDelete(NULL);
        return;
    }
    e = nimble_port_init();
    if (e != ESP_OK) {
        snprintf(s_stack, sizeof s_stack, "nimble_port_init: %s", esp_err_to_name(e));
        ESP_LOGE(TAG, "%s", s_stack);
        vTaskDelete(NULL);
        return;
    }
    snprintf(s_stack, sizeof s_stack, "starting");
    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.reset_cb = on_reset;
    nimble_port_freertos_init(host_task);
    xTaskCreate(keeper_task, "ble_keep", 3072, NULL, 4, NULL);
    vTaskDelete(NULL);
}

void ble_start(void) {
    static bool started;
    if (started) return;
    started = true;
    nvs_handle_t h;
    uint8_t v[7];
    size_t n = sizeof v;
    if (nvs_open("head", NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_blob(h, "ble_addr", v, &n) == ESP_OK && n == 7) {
            s_saved.type = v[0];
            memcpy(s_saved.val, v + 1, 6);
            s_have_saved = true;
        }
        nvs_close(h);
    }
    ESP_LOGW(TAG, "TEST build: Bluetooth LE to a Ferrite radio through the C6");
    xTaskCreate(start_task, "ble_start", 6144, NULL, 4, NULL);
}

static int parse_addr(const char *s, ble_addr_t *a) {
    unsigned v[6];
    if (sscanf(s, "%x:%x:%x:%x:%x:%x", &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) != 6) return -1;
    for (int i = 0; i < 6; i++) a->val[5 - i] = v[i];
    return 0;
}

const char *ble_connect(const char *addr) {
    if (!s_synced) return "Bluetooth isn't up";
    if (s_conn_state) return "already connected or connecting";
    ble_addr_t a = {0};
    if (parse_addr(addr, &a)) return "addr: XX:XX:XX:XX:XX:XX";
    a.type = BLE_ADDR_PUBLIC;
    for (int i = 0; i < s_ndev; i++)
        if (!memcmp(s_dev[i].addr.val, a.val, 6)) a.type = s_dev[i].addr.type;
    s_retry_at = 0;
    return do_connect(&a) ? s_conn_why : NULL;
}

void ble_disconnect(bool forget) {
    if (forget) save_peer(NULL, false);
    else s_retry_at = esp_timer_get_time() + 60000000; /* a minute's quiet before the keeper tries again */
    if (s_conn != BLE_HS_CONN_HANDLE_NONE) ble_gap_terminate(s_conn, BLE_ERR_REM_USER_CONN_TERM);
}

const char *ble_scan(void) {
    if (!s_synced) return "Bluetooth isn't up";
    if (s_conn_state) return "connected: disconnect first";
    if (s_scanning) return NULL;
    scan();
    return NULL;
}

int ble_status_json(char *o, size_t n) {
    static const char *STATES[] = {"idle", "connecting", "discovering", "ready"};
    char saved[18] = "";
    if (s_have_saved)
        snprintf(saved, sizeof saved, "%02X:%02X:%02X:%02X:%02X:%02X", s_saved.val[5], s_saved.val[4], s_saved.val[3],
                 s_saved.val[2], s_saved.val[1], s_saved.val[0]);
    int w = snprintf(o, n, "{\"stack\":\"%s\",\"scanning\":%s,\"seen\":%u,\"devices\":[", s_stack,
                     s_scanning ? "true" : "false", s_seen);
    for (int i = 0; i < s_ndev && w < (int)n; i++) {
        const dev_t *d = &s_dev[i];
        w += snprintf(o + w, n - w, "%s{\"addr\":\"%02X:%02X:%02X:%02X:%02X:%02X\",\"name\":\"%s\",\"rssi\":%d,\"ffe0\":%s}",
                      i ? "," : "", d->addr.val[5], d->addr.val[4], d->addr.val[3], d->addr.val[2], d->addr.val[1],
                      d->addr.val[0], d->name, d->rssi, d->ffe0 ? "true" : "false");
    }
    if (w < (int)n)
        w += snprintf(o + w, n - w,
                      "],\"conn\":\"%s\",\"why\":\"%s\",\"saved\":\"%s\",\"bytes_in\":%u,\"bytes_out\":%u,"
                      "\"write_errors\":%u",
                      STATES[s_conn_state], s_conn_why, saved, s_bytes_in, s_bytes_out, s_write_err);
    if (w < (int)n) w += snprintf(o + w, n - w, "}\n");
    return w < (int)n ? w : (int)n - 1;
}

#else
void ble_start(void) {}
const char *ble_connect(const char *addr) { return "not in this build"; }
void ble_disconnect(bool forget) {}
bool ble_link_ready(void) { return false; }
bool ble_link_write(const uint8_t *b, size_t n) { return false; }
const char *ble_scan(void) { return "not in this build"; }
int ble_status_json(char *o, size_t n) { return snprintf(o, n, "{\"stack\":\"not in this build\"}\n"); }
#endif
