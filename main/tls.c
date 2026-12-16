#include "tls.h"

#include <stdio.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "mbedtls/ecp.h"
#include "mbedtls/pk.h"
#include "mbedtls/x509_crt.h"
#include "nvs.h"
#include "sdkconfig.h"

static const char *TAG = "tls";
static char *s_cert, *s_key;

static int rng(void *p, unsigned char *b, size_t n) {
    esp_fill_random(b, n);
    return 0;
}

static bool load(void) {
    nvs_handle_t h;
    if (nvs_open("tls", NVS_READONLY, &h) != ESP_OK) return false;
    size_t cl = 0, kl = 0;
    bool ok = nvs_get_str(h, "cert", NULL, &cl) == ESP_OK && nvs_get_str(h, "key", NULL, &kl) == ESP_OK;
    if (ok) {
        s_cert = malloc(cl);
        s_key = malloc(kl);
        ok = s_cert && s_key && nvs_get_str(h, "cert", s_cert, &cl) == ESP_OK && nvs_get_str(h, "key", s_key, &kl) == ESP_OK;
    }
    nvs_close(h);
    return ok;
}

static bool make(void) {
    ESP_LOGI(TAG, "making the panel's https certificate");
    mbedtls_pk_context key;
    mbedtls_x509write_cert crt;
    mbedtls_pk_init(&key);
    mbedtls_x509write_crt_init(&crt);
    bool ok = false;
    char *cbuf = calloc(1, 2048), *kbuf = calloc(1, 512);
    if (!cbuf || !kbuf) goto out;
    if (mbedtls_pk_setup(&key, mbedtls_pk_info_from_type(MBEDTLS_PK_ECKEY)) ||
        mbedtls_ecp_gen_key(MBEDTLS_ECP_DP_SECP256R1, mbedtls_pk_ec(key), rng, NULL))
        goto out;
    char name[96];
    snprintf(name, sizeof name, "CN=%s.local,O=Ferrite Touch", CONFIG_RM08HEAD_HOSTNAME);
    unsigned char serial[16];
    esp_fill_random(serial, sizeof serial);
    serial[0] &= 0x7F;
    char dns[64];
    snprintf(dns, sizeof dns, "%s.local", CONFIG_RM08HEAD_HOSTNAME);
    mbedtls_x509_san_list san = {.node = {.type = MBEDTLS_X509_SAN_DNS_NAME,
                                          .san.unstructured_name = {.p = (unsigned char *)dns, .len = strlen(dns)}}};
    mbedtls_x509write_crt_set_version(&crt, MBEDTLS_X509_CRT_VERSION_3);
    mbedtls_x509write_crt_set_md_alg(&crt, MBEDTLS_MD_SHA256);
    mbedtls_x509write_crt_set_subject_key(&crt, &key);
    mbedtls_x509write_crt_set_issuer_key(&crt, &key);
    if (mbedtls_x509write_crt_set_subject_name(&crt, name) || mbedtls_x509write_crt_set_issuer_name(&crt, name) ||
        mbedtls_x509write_crt_set_serial_raw(&crt, serial, sizeof serial) ||
        mbedtls_x509write_crt_set_validity(&crt, "20260101000000", "20451231235959") ||
        mbedtls_x509write_crt_set_basic_constraints(&crt, 0, -1) ||
        mbedtls_x509write_crt_set_subject_alternative_name(&crt, &san))
        goto out;
    if (mbedtls_x509write_crt_pem(&crt, (unsigned char *)cbuf, 2048, rng, NULL) ||
        mbedtls_pk_write_key_pem(&key, (unsigned char *)kbuf, 512))
        goto out;
    nvs_handle_t h;
    if (nvs_open("tls", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_str(h, "cert", cbuf);
        nvs_set_str(h, "key", kbuf);
        nvs_commit(h);
        nvs_close(h);
    }
    s_cert = cbuf;
    s_key = kbuf;
    cbuf = kbuf = NULL;
    ok = true;
out:
    if (!ok) ESP_LOGE(TAG, "couldn't make a certificate");
    free(cbuf);
    free(kbuf);
    mbedtls_x509write_crt_free(&crt);
    mbedtls_pk_free(&key);
    return ok;
}

bool tls_identity(const char **cert_pem, const char **key_pem) {
    if (!s_cert && !load() && !make()) return false;
    *cert_pem = s_cert;
    *key_pem = s_key;
    return true;
}
