#include "mcp.h"
#include "access.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "buttons.h"
#include "cJSON.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "health.h"
#include "radio.h"
#include "sdkconfig.h"

static const char *TAG = "mcp";

static const char *TOOLS =
    "[{\"name\":\"get_status\",\"description\":\"The RM-08 radio's state as the remote head sees it: each slot's "
    "frequency, mode, channel name and signal, the active slot, transmit and dry-TX flags, battery, GPS, plus the "
    "head's link and any health alerts.\",\"inputSchema\":{\"type\":\"object\",\"properties\":{}}},"
    "{\"name\":\"get_screen\",\"description\":\"The radio's screen (320x240) as a PNG image.\","
    "\"inputSchema\":{\"type\":\"object\",\"properties\":{}}},"
    "{\"name\":\"press_key\",\"description\":\"Press a key on the radio. Front panel keys: DASH, BAND, PUSH (the knob's "
    "push), MENU, EXIT. Hand-mic keys (prefix mic:): mic:P1, mic:P2, mic:V/M, mic:A/B, mic:MENU, mic:UP, mic:DOWN, "
    "mic:EXIT, mic:0 to mic:9, mic:*, mic:#. long=true holds it for a long press.\",\"inputSchema\":{\"type\":"
    "\"object\",\"properties\":{\"key\":{\"type\":\"string\"},\"long\":{\"type\":\"boolean\"}},\"required\":[\"key\"]}},"
    "{\"name\":\"turn_knob\",\"description\":\"Turn the radio's knob: positive steps clockwise, -20 to 20.\","
    "\"inputSchema\":{\"type\":\"object\",\"properties\":{\"steps\":{\"type\":\"integer\"}},\"required\":[\"steps\"]}},"
    "{\"name\":\"tune\",\"description\":\"Put a slot (A, B or C; default the active one) on its VFO at a frequency in "
    "Hz and/or set its mode (FM, NFM, AM), optionally making it the active slot. Receive only: nothing here "
    "transmits.\",\"inputSchema\":{\"type\":\"object\",\"properties\":{\"frequency_hz\":{\"type\":\"integer\"},"
    "\"slot\":{\"type\":\"string\",\"enum\":[\"A\",\"B\",\"C\"]},\"mode\":{\"type\":\"string\",\"enum\":[\"FM\",\"NFM\","
    "\"AM\"]},\"make_active\":{\"type\":\"boolean\"}}}}]";

static const char *MODES[] = {"FM", "NFM", "AM", "?", "?", "?", "WFM", "NAM"};

static cJSON *text_result(const char *t, bool err) {
    cJSON *r = cJSON_CreateObject(), *c = cJSON_AddArrayToObject(r, "content"), *i = cJSON_CreateObject();
    cJSON_AddStringToObject(i, "type", "text");
    cJSON_AddStringToObject(i, "text", t);
    cJSON_AddItemToArray(c, i);
    if (err) cJSON_AddBoolToObject(r, "isError", true);
    return r;
}

static cJSON *status(void) {
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "link", radio_status());
    cJSON_AddBoolToObject(o, "connected", radio_connected());
    hc_state_t st;
    if (radio_state(&st)) {
        cJSON_AddStringToObject(o, "active_slot", st.active == 1 ? "B" : st.active == 2 ? "C" : "A");
        cJSON_AddBoolToObject(o, "transmitting", st.flags & HC_TX);
        cJSON_AddBoolToObject(o, "dry_tx", st.flags & HC_DRY);
        cJSON_AddBoolToObject(o, "keys_locked", st.flags & HC_LOCKED);
        cJSON_AddNumberToObject(o, "battery_percent", st.battery_pct);
        cJSON_AddNumberToObject(o, "battery_mv", st.battery_mv);
        cJSON_AddNumberToObject(o, "gps", st.gps);
        cJSON_AddNumberToObject(o, "satellites", st.sats);
        cJSON *a = cJSON_AddArrayToObject(o, "slots");
        for (int i = 0; i < 3; i++) {
            const hc_slot_t *q = &st.slots[i];
            cJSON *s = cJSON_CreateObject();
            char n[2] = {(char)('A' + i), 0};
            cJSON_AddStringToObject(s, "slot", n);
            cJSON_AddNumberToObject(s, "frequency_hz", q->hz);
            cJSON_AddStringToObject(s, "mode", MODES[q->mode & 7]);
            cJSON_AddStringToObject(s, "name", q->name);
            if (q->channel) cJSON_AddNumberToObject(s, "channel", q->channel);
            cJSON_AddBoolToObject(s, "on_channel", q->flags & HC_ON_CHANNEL);
            cJSON_AddBoolToObject(s, "scanning", q->flags & HC_SCANNING);
            cJSON_AddBoolToObject(s, "squelch_open", q->flags & HC_OPEN);
            cJSON_AddBoolToObject(s, "muted", q->flags & HC_MUTED);
            if (q->has_signal) cJSON_AddNumberToObject(s, "signal_dbm", q->dbm);
            cJSON_AddItemToArray(a, s);
        }
    } else cJSON_AddStringToObject(o, "state", "no state record from the radio yet");
    radio_stats_t rs;
    radio_stats(&rs);
    cJSON_AddStringToObject(o, "screen_link", rs.mirror == MIRROR_BULK ? "bulk" : rs.mirror == MIRROR_HID ? "hid" : "off");
    char al[320];
    health_json(al, sizeof al);
    char wrap[340];
    snprintf(wrap, sizeof wrap, "{%s}", al);
    cJSON *aj = cJSON_Parse(wrap);
    if (aj) cJSON_AddItemToObject(o, "alerts", cJSON_DetachItemFromObject(aj, "alerts")), cJSON_Delete(aj);
    return o;
}

static int key_code(const char *k) {
    bool mic = !strncasecmp(k, "mic:", 4);
    const char *n = mic ? k + 4 : k;
    const button_t *t = mic ? MIC_BUTTONS : BUTTONS;
    size_t cnt = mic ? N_MIC_BUTTONS : sizeof BUTTONS / sizeof BUTTONS[0];
    for (size_t i = 0; i < cnt; i++)
        if (!t[i].knob && !strcasecmp(t[i].name, n)) return t[i].code;
    return -1;
}

/* ---- the screen as a PNG: RGB8, filter 0, stored (uncompressed) deflate ---- */
static uint32_t crc_table[256];
static uint32_t crc32_update(uint32_t c, const uint8_t *p, size_t n) {
    if (!crc_table[1])
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t v = i;
            for (int k = 0; k < 8; k++) v = v & 1 ? 0xEDB88320 ^ (v >> 1) : v >> 1;
            crc_table[i] = v;
        }
    for (size_t i = 0; i < n; i++) c = crc_table[(c ^ p[i]) & 255] ^ (c >> 8);
    return c;
}
static void be32(uint8_t *p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }

static uint8_t *png(size_t *len) {
    int w, h;
    const uint16_t *px = radio_mirror(&w, &h);
    if (!px) return NULL;
    size_t raw = (size_t)h * (1 + w * 3), blocks = (raw + 65534) / 65535;
    size_t zlen = 2 + raw + blocks * 5 + 4, total = 8 + 25 + 12 + zlen + 12;
    uint8_t *o = heap_caps_malloc(total, MALLOC_CAP_SPIRAM);
    uint8_t *r = heap_caps_malloc(raw, MALLOC_CAP_SPIRAM);
    if (!o || !r) { free(o); free(r); return NULL; }
    for (int y = 0; y < h; y++) {
        uint8_t *d = r + y * (1 + w * 3);
        *d++ = 0;
        for (int x = 0; x < w; x++) {
            uint16_t c = px[y * w + x];
            *d++ = (c >> 11) * 255 / 31;
            *d++ = ((c >> 5) & 63) * 255 / 63;
            *d++ = (c & 31) * 255 / 31;
        }
    }
    uint8_t *p = o;
    memcpy(p, "\x89PNG\r\n\x1a\n", 8);
    p += 8;
    be32(p, 13); memcpy(p + 4, "IHDR", 4); be32(p + 8, w); be32(p + 12, h);
    p[16] = 8; p[17] = 2; p[18] = 0; p[19] = 0; p[20] = 0;
    be32(p + 21, crc32_update(0xFFFFFFFF, p + 4, 17) ^ 0xFFFFFFFF);
    p += 25;
    be32(p, zlen); memcpy(p + 4, "IDAT", 4);
    uint8_t *z = p + 8, *q = z;
    *q++ = 0x78; *q++ = 0x01;
    uint32_t a = 1, b = 0;
    for (size_t off = 0; off < raw;) {
        size_t n = raw - off > 65535 ? 65535 : raw - off;
        *q++ = off + n == raw;
        *q++ = n; *q++ = n >> 8; *q++ = ~n; *q++ = (~n) >> 8;
        memcpy(q, r + off, n);
        for (size_t i = 0; i < n; i++) { a = (a + r[off + i]) % 65521; b = (b + a) % 65521; }
        q += n;
        off += n;
    }
    be32(q, b << 16 | a);
    q += 4;
    be32(q, crc32_update(0xFFFFFFFF, p + 4, 4 + zlen) ^ 0xFFFFFFFF);
    p = q + 4;
    be32(p, 0); memcpy(p + 4, "IEND", 4); be32(p + 8, crc32_update(0xFFFFFFFF, p + 4, 4) ^ 0xFFFFFFFF);
    p += 12;
    free(r);
    *len = p - o;
    return o;
}

static void send_b64(httpd_req_t *r, const uint8_t *d, size_t n) {
    static const char T[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    char out[1024];
    size_t o = 0;
    for (size_t i = 0; i < n; i += 3) {
        uint32_t v = d[i] << 16 | (i + 1 < n ? d[i + 1] << 8 : 0) | (i + 2 < n ? d[i + 2] : 0);
        out[o++] = T[v >> 18 & 63];
        out[o++] = T[v >> 12 & 63];
        out[o++] = i + 1 < n ? T[v >> 6 & 63] : '=';
        out[o++] = i + 2 < n ? T[v & 63] : '=';
        if (o > sizeof out - 4) { httpd_resp_send_chunk(r, out, o); o = 0; }
    }
    if (o) httpd_resp_send_chunk(r, out, o);
}

static esp_err_t reply(httpd_req_t *r, cJSON *id, cJSON *result, int code, const char *msg) {
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "jsonrpc", "2.0");
    cJSON_AddItemToObject(o, "id", id ? cJSON_Duplicate(id, true) : cJSON_CreateNull());
    if (result) cJSON_AddItemToObject(o, "result", result);
    else {
        cJSON *e = cJSON_AddObjectToObject(o, "error");
        cJSON_AddNumberToObject(e, "code", code);
        cJSON_AddStringToObject(e, "message", msg);
    }
    char *s = cJSON_PrintUnformatted(o);
    httpd_resp_set_type(r, "application/json");
    httpd_resp_sendstr(r, s ? s : "{}");
    cJSON_free(s);
    cJSON_Delete(o);
    return ESP_OK;
}

static esp_err_t call(httpd_req_t *r, cJSON *id, cJSON *params) {
    const char *name = cJSON_GetStringValue(cJSON_GetObjectItem(params, "name"));
    cJSON *args = cJSON_GetObjectItem(params, "arguments");
    if (!name) return reply(r, id, NULL, -32602, "name required");
    ESP_LOGI(TAG, "tool %s", name);
    if (!strcmp(name, "get_status")) {
        cJSON *s = status();
        char *t = cJSON_Print(s);
        cJSON_Delete(s);
        cJSON *res = text_result(t ? t : "{}", false);
        cJSON_free(t);
        return reply(r, id, res, 0, NULL);
    }
    if (!strcmp(name, "get_screen")) {
        size_t n;
        uint8_t *p = png(&n);
        if (!p) return reply(r, id, text_result("no screen from the radio", true), 0, NULL);
        char *idj = id ? cJSON_PrintUnformatted(id) : NULL;
        char head[96];
        snprintf(head, sizeof head, "{\"jsonrpc\":\"2.0\",\"id\":%s,\"result\":{\"content\":[{\"type\":\"image\","
                 "\"mimeType\":\"image/png\",\"data\":\"", idj ? idj : "null");
        cJSON_free(idj);
        httpd_resp_set_type(r, "application/json");
        httpd_resp_send_chunk(r, head, strlen(head));
        send_b64(r, p, n);
        httpd_resp_sendstr_chunk(r, "\"}]}}");
        httpd_resp_send_chunk(r, NULL, 0);
        free(p);
        return ESP_OK;
    }
    if (!radio_connected()) return reply(r, id, text_result("no radio connected (or Console has it)", true), 0, NULL);
    if (!strcmp(name, "press_key")) {
        const char *k = cJSON_GetStringValue(cJSON_GetObjectItem(args, "key"));
        int code = k ? key_code(k) : -1;
        if (code < 0) return reply(r, id, text_result("unknown key", true), 0, NULL);
        radio_key(code, cJSON_IsTrue(cJSON_GetObjectItem(args, "long")));
        return reply(r, id, text_result("pressed", false), 0, NULL);
    }
    if (!strcmp(name, "turn_knob")) {
        cJSON *s = cJSON_GetObjectItem(args, "steps");
        int n = cJSON_IsNumber(s) ? s->valueint : 0;
        if (!n || n < -20 || n > 20) return reply(r, id, text_result("steps: -20 to 20, not 0", true), 0, NULL);
        radio_knob(n);
        return reply(r, id, text_result("turned", false), 0, NULL);
    }
    if (!strcmp(name, "tune")) {
        cJSON *f = cJSON_GetObjectItem(args, "frequency_hz");
        const char *sl = cJSON_GetStringValue(cJSON_GetObjectItem(args, "slot"));
        const char *md = cJSON_GetStringValue(cJSON_GetObjectItem(args, "mode"));
        hc_state_t st;
        int slot = sl ? (sl[0] | 32) - 'a' : (radio_state(&st) ? st.active : 0);
        int mode = !md ? -1 : !strcasecmp(md, "FM") ? 0 : !strcasecmp(md, "NFM") ? 1 : !strcasecmp(md, "AM") ? 2 : -2;
        double hz = cJSON_IsNumber(f) ? f->valuedouble : 0;
        if (slot < 0 || slot > 2 || mode == -2 || (f && (hz < 1e6 || hz > 1.3e9)))
            return reply(r, id, text_result("slot A-C, mode FM/NFM/AM, frequency 1 MHz to 1.3 GHz", true), 0, NULL);
        bool ok = radio_tune(slot, (uint32_t)hz, mode, cJSON_IsTrue(cJSON_GetObjectItem(args, "make_active")));
        return reply(r, id, text_result(ok ? "tuned (check get_status in a moment)" : "couldn't queue it", !ok), 0,
                     NULL);
    }
    return reply(r, id, NULL, -32602, "unknown tool");
}

/* the panel's access code: X-Token, or "Authorization: Bearer <code>" (MCP clients' usual header) */
static bool mcp_authorised(httpd_req_t *r) {
    char t[96] = "";
    if (httpd_req_get_hdr_value_str(r, "X-Token", t, sizeof t) != ESP_OK) {
        char a[112] = "";
        if (httpd_req_get_hdr_value_str(r, "Authorization", a, sizeof a) == ESP_OK && !strncasecmp(a, "Bearer ", 7))
            strlcpy(t, a + 7, sizeof t);
    }
    return access_ok(t);
}

static esp_err_t h_mcp(httpd_req_t *r) {
    if (!mcp_authorised(r)) {
        httpd_resp_set_status(r, "401 Unauthorized");
        httpd_resp_set_hdr(r, "WWW-Authenticate", "Bearer");
        httpd_resp_sendstr(r, "the panel's access code is needed (Settings, Connect on the panel)\n");
        return ESP_OK;
    }
    if (r->content_len <= 0 || r->content_len > 4096) { httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "body"); return ESP_OK; }
    char *b = malloc(r->content_len + 1);
    int got = 0;
    while (got < r->content_len) {
        int n = httpd_req_recv(r, b + got, r->content_len - got);
        if (n <= 0) { free(b); return ESP_FAIL; }
        got += n;
    }
    b[got] = 0;
    cJSON *q = cJSON_Parse(b);
    free(b);
    if (!q) return reply(r, NULL, NULL, -32700, "parse error");
    cJSON *id = cJSON_GetObjectItem(q, "id");
    const char *m = cJSON_GetStringValue(cJSON_GetObjectItem(q, "method"));
    cJSON *params = cJSON_GetObjectItem(q, "params");
    esp_err_t e = ESP_OK;
    if (!m) e = reply(r, id, NULL, -32600, "method required");
    else if (!id) { /* a notification: nothing to answer */
        httpd_resp_set_status(r, "202 Accepted");
        httpd_resp_send(r, NULL, 0);
    } else if (!strcmp(m, "initialize")) {
        cJSON *res = cJSON_CreateObject();
        const char *pv = cJSON_GetStringValue(cJSON_GetObjectItem(params, "protocolVersion"));
        cJSON_AddStringToObject(res, "protocolVersion", pv ? pv : "2025-03-26");
        cJSON_AddObjectToObject(cJSON_AddObjectToObject(res, "capabilities"), "tools");
        cJSON *si = cJSON_AddObjectToObject(res, "serverInfo");
        cJSON_AddStringToObject(si, "name", "ferrite-rc");
        cJSON_AddStringToObject(si, "version", esp_app_get_description()->version);
        cJSON_AddStringToObject(res, "instructions", "Ferrite Touch: the remote head of an RM-08 radio. Read with "
                                "get_status and get_screen; press_key, turn_knob and tune change the radio.");
        e = reply(r, id, res, 0, NULL);
    } else if (!strcmp(m, "ping")) e = reply(r, id, cJSON_CreateObject(), 0, NULL);
    else if (!strcmp(m, "tools/list")) {
        cJSON *res = cJSON_CreateObject();
        cJSON_AddItemToObject(res, "tools", cJSON_Parse(TOOLS));
        e = reply(r, id, res, 0, NULL);
    } else if (!strcmp(m, "tools/call")) e = call(r, id, params);
    else e = reply(r, id, NULL, -32601, "method not found");
    cJSON_Delete(q);
    return e;
}

static esp_err_t h_mcp_get(httpd_req_t *r) { /* no server-sent stream */
    httpd_resp_set_status(r, "405 Method Not Allowed");
    httpd_resp_send(r, NULL, 0);
    return ESP_OK;
}

void mcp_register(httpd_handle_t s) {
    httpd_uri_t p = {.uri = "/mcp", .method = HTTP_POST, .handler = h_mcp};
    httpd_uri_t g = {.uri = "/mcp", .method = HTTP_GET, .handler = h_mcp_get};
    httpd_register_uri_handler(s, &p);
    httpd_register_uri_handler(s, &g);
}
