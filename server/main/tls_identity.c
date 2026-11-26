#include "tls_identity.h"

#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "esp_random.h"
#include "mbedtls/ecp.h"
#include "mbedtls/sha256.h"
#include "mbedtls/x509_crt.h"
#include "nvs.h"

static const char *TAG = "identity";
#define CN "CN=ntrak-server"
#define DER_MAX 800

int tls_identity_rng(void *ctx, unsigned char *out, size_t len)
{
    (void)ctx;
    esp_fill_random(out, len);
    return 0;
}

// mbedTLS writes DER at the end of the buffer and returns its length.
static int to_front(uint8_t *buf, size_t cap, int len)
{
    if (len <= 0) return len;
    memmove(buf, buf + cap - len, (size_t)len);
    return len;
}

static int generate(uint8_t *key_der, size_t *key_len, uint8_t *crt_der, size_t *crt_len)
{
    mbedtls_pk_context pk;
    mbedtls_x509write_cert w;
    mbedtls_pk_init(&pk);
    mbedtls_x509write_crt_init(&w);
    uint8_t serial[8];
    esp_fill_random(serial, sizeof serial);
    serial[0] &= 0x7F;                                  // a positive INTEGER

    int r = mbedtls_pk_setup(&pk, mbedtls_pk_info_from_type(MBEDTLS_PK_ECKEY));
    if (!r) r = mbedtls_ecp_gen_key(MBEDTLS_ECP_DP_SECP256R1, mbedtls_pk_ec(pk), tls_identity_rng, NULL);
    if (!r) {
        mbedtls_x509write_crt_set_version(&w, MBEDTLS_X509_CRT_VERSION_3);
        mbedtls_x509write_crt_set_md_alg(&w, MBEDTLS_MD_SHA256);
        mbedtls_x509write_crt_set_subject_key(&w, &pk);
        mbedtls_x509write_crt_set_issuer_key(&w, &pk);
        r = mbedtls_x509write_crt_set_subject_name(&w, CN);
    }
    if (!r) r = mbedtls_x509write_crt_set_issuer_name(&w, CN);
    if (!r) r = mbedtls_x509write_crt_set_serial_raw(&w, serial, sizeof serial);
    if (!r) r = mbedtls_x509write_crt_set_validity(&w, "20250101000000", "20491231235959");
    if (!r) {
        int n = to_front(key_der, DER_MAX, mbedtls_pk_write_key_der(&pk, key_der, DER_MAX));
        if (n < 0) r = n; else *key_len = (size_t)n;
    }
    if (!r) {
        int n = to_front(crt_der, DER_MAX, mbedtls_x509write_crt_der(&w, crt_der, DER_MAX, tls_identity_rng, NULL));
        if (n < 0) r = n; else *crt_len = (size_t)n;
    }
    mbedtls_x509write_crt_free(&w);
    mbedtls_pk_free(&pk);
    return r;
}

esp_err_t tls_identity_load(tls_identity_t *id)
{
    static uint8_t key_der[DER_MAX], crt_der[DER_MAX];
    size_t key_len = sizeof key_der, crt_len = sizeof crt_der;
    nvs_handle_t h;
    if (nvs_open("tls", NVS_READWRITE, &h) != ESP_OK) return ESP_FAIL;
    if (nvs_get_blob(h, "key", key_der, &key_len) != ESP_OK || nvs_get_blob(h, "crt", crt_der, &crt_len) != ESP_OK) {
        ESP_LOGI(TAG, "no identity yet: making an ECDSA P-256 key and certificate");
        int r = generate(key_der, &key_len, crt_der, &crt_len);
        if (r) { ESP_LOGE(TAG, "generate: -0x%04x", -r); nvs_close(h); return ESP_FAIL; }
        if (nvs_set_blob(h, "key", key_der, key_len) != ESP_OK || nvs_set_blob(h, "crt", crt_der, crt_len) != ESP_OK ||
            nvs_commit(h) != ESP_OK) {
            ESP_LOGE(TAG, "could not store the identity");
            nvs_close(h);
            return ESP_FAIL;
        }
    }
    nvs_close(h);

    mbedtls_x509_crt_init(&id->crt);
    mbedtls_pk_init(&id->key);
    int r = mbedtls_x509_crt_parse_der(&id->crt, crt_der, crt_len);
    if (!r) r = mbedtls_pk_parse_key(&id->key, key_der, key_len, NULL, 0, tls_identity_rng, NULL);
    if (r) { ESP_LOGE(TAG, "parse: -0x%04x", -r); return ESP_FAIL; }
    mbedtls_sha256(crt_der, crt_len, id->sha256, 0);
    for (int i = 0; i < 32; i++) snprintf(id->sha256_hex + 2 * i, 3, "%02x", id->sha256[i]);
    ESP_LOGI(TAG, "certificate SHA-256 %s", id->sha256_hex);
    memset(key_der, 0, sizeof key_der);
    return ESP_OK;
}
