#include "tls_identity.h"

#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "esp_random.h"
#include "mbedtls/ecp.h"
#include "mbedtls/oid.h"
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

// A self-signed certificate for `pk`, DER at the front of crt_der.
static int make_cert(mbedtls_pk_context *pk, uint8_t *crt_der, size_t *crt_len)
{
    mbedtls_x509write_cert w;
    mbedtls_x509write_crt_init(&w);
    uint8_t serial[8];
    esp_fill_random(serial, sizeof serial);
    serial[0] &= 0x7F;                                  // a positive INTEGER
    // A leaf for a TLS server. Any extension at all keeps mbedTLS from writing an
    // empty extensions field (tls_identity.h).
    static const mbedtls_asn1_sequence server_auth = {
        .buf = { .tag = MBEDTLS_ASN1_OID, .len = MBEDTLS_OID_SIZE(MBEDTLS_OID_SERVER_AUTH),
                 .p = (unsigned char *)MBEDTLS_OID_SERVER_AUTH },
    };
    mbedtls_x509write_crt_set_version(&w, MBEDTLS_X509_CRT_VERSION_3);
    mbedtls_x509write_crt_set_md_alg(&w, MBEDTLS_MD_SHA256);
    mbedtls_x509write_crt_set_subject_key(&w, pk);
    mbedtls_x509write_crt_set_issuer_key(&w, pk);
    int r = mbedtls_x509write_crt_set_subject_name(&w, CN);
    if (!r) r = mbedtls_x509write_crt_set_issuer_name(&w, CN);
    if (!r) r = mbedtls_x509write_crt_set_serial_raw(&w, serial, sizeof serial);
    if (!r) r = mbedtls_x509write_crt_set_validity(&w, "20250101000000", "20491231235959");
    if (!r) r = mbedtls_x509write_crt_set_basic_constraints(&w, 0, -1);
    if (!r) r = mbedtls_x509write_crt_set_key_usage(&w, MBEDTLS_X509_KU_DIGITAL_SIGNATURE);
    if (!r) r = mbedtls_x509write_crt_set_ext_key_usage(&w, &server_auth);
    if (!r) {
        int n = to_front(crt_der, DER_MAX, mbedtls_x509write_crt_der(&w, crt_der, DER_MAX, tls_identity_rng, NULL));
        if (n < 0) r = n; else *crt_len = (size_t)n;
    }
    mbedtls_x509write_crt_free(&w);
    return r;
}

static int generate(uint8_t *key_der, size_t *key_len, uint8_t *crt_der, size_t *crt_len)
{
    mbedtls_pk_context pk;
    mbedtls_pk_init(&pk);
    int r = mbedtls_pk_setup(&pk, mbedtls_pk_info_from_type(MBEDTLS_PK_ECKEY));
    if (!r) r = mbedtls_ecp_gen_key(MBEDTLS_ECP_DP_SECP256R1, mbedtls_pk_ec(pk), tls_identity_rng, NULL);
    if (!r) {
        int n = to_front(key_der, DER_MAX, mbedtls_pk_write_key_der(&pk, key_der, DER_MAX));
        if (n < 0) r = n; else *key_len = (size_t)n;
    }
    if (!r) r = make_cert(&pk, crt_der, crt_len);
    mbedtls_pk_free(&pk);
    return r;
}

static void hex(const uint8_t *der, size_t len, uint8_t sha[32], char out[65])
{
    mbedtls_sha256(der, len, sha, 0);
    for (int i = 0; i < 32; i++) snprintf(out + 2 * i, 3, "%02x", sha[i]);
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
    hex(crt_der, crt_len, id->sha256, id->sha256_hex);
    // Extensions come last in the signed part: an empty field ends it with
    // [3] { SEQUENCE {} }.
    const mbedtls_x509_buf *tbs = &id->crt.tbs;
    id->flawed = tbs->len >= 4 && !memcmp(tbs->p + tbs->len - 4, "\xa3\x02\x30\x00", 4);
    ESP_LOGI(TAG, "certificate SHA-256 %s", id->sha256_hex);
    if (id->flawed) ESP_LOGW(TAG, "event=\"flawed_certificate\" detail=\"empty extensions field: iPhones cannot connect "
                                  "until the page makes a new certificate\"");
    memset(key_der, 0, sizeof key_der);
    return ESP_OK;
}

esp_err_t tls_identity_reissue(const tls_identity_t *id, char next_hex[65])
{
    static uint8_t crt_der[DER_MAX];
    size_t crt_len = 0;
    int r = make_cert((mbedtls_pk_context *)&id->key, crt_der, &crt_len);
    if (r) { ESP_LOGE(TAG, "event=\"reissue\" error=\"-0x%04x\"", -r); return ESP_FAIL; }
    nvs_handle_t h;
    esp_err_t err = nvs_open("tls", NVS_READWRITE, &h);
    if (err == ESP_OK) {
        err = nvs_set_blob(h, "crt", crt_der, crt_len);
        if (err == ESP_OK) err = nvs_commit(h);
        nvs_close(h);
    }
    if (err != ESP_OK) { ESP_LOGE(TAG, "event=\"reissue\" result=\"%s\"", esp_err_to_name(err)); return err; }
    uint8_t sha[32];
    hex(crt_der, crt_len, sha, next_hex);
    ESP_LOGW(TAG, "event=\"reissued\" next=\"%s\" detail=\"in use after the restart; stations must pin it anew\"", next_hex);
    return ESP_OK;
}
