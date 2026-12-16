#include "aes_hw.h"

#include <string.h>
#include "aes/esp_aes.h"
#include "hal/aes_hal.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "mumble_wire/aes128.h"

static const char *TAG = "aes";

// The engine's register mode, one block at a time: IDF's own ECB call sets up a
// DMA transfer per block, which costs more than the C. Callers are serialised
// by the core lock; the engine itself is shared with mbedTLS (TLS records), so
// it is claimed through IDF's lock for each packet (begin/end) or block.
static bool held;
static int  mode_now = -1;
static const aes128_t *key_now;

static void hw_begin(const aes128_t *a)
{
    esp_aes_acquire_hardware();
    held = true;
    mode_now = -1;
    key_now = NULL;
}

static void hw_end(const aes128_t *a)
{
    held = false;
    esp_aes_release_hardware();
}

static void hw_block(const aes128_t *a, int mode, const uint8_t in[16], uint8_t out[16])
{
    bool own = !held;
    if (own) hw_begin(a);
    if (mode != mode_now || a != key_now) {
        aes_hal_setkey(a->key, 16, mode);
        mode_now = mode;
        key_now = a;
    }
    aes_hal_transform_block(in, out);
    if (own) hw_end(a);
}

static void hw_encrypt(const aes128_t *a, const uint8_t in[16], uint8_t out[16]) { hw_block(a, ESP_AES_ENCRYPT, in, out); }
static void hw_decrypt(const aes128_t *a, const uint8_t in[16], uint8_t out[16]) { hw_block(a, ESP_AES_DECRYPT, in, out); }

static const aes128_backend_t backend = { hw_encrypt, hw_decrypt, hw_begin, hw_end };

bool aes_hw_start(void)
{
    // FIPS-197 C.1, then random keys and blocks both ways against the C.
    static const uint8_t k0[16] = { 0x00,0x01,0x02,0x03,0x04,0x05,0x06,0x07,0x08,0x09,0x0a,0x0b,0x0c,0x0d,0x0e,0x0f };
    static const uint8_t p0[16] = { 0x00,0x11,0x22,0x33,0x44,0x55,0x66,0x77,0x88,0x99,0xaa,0xbb,0xcc,0xdd,0xee,0xff };
    static const uint8_t c0[16] = { 0x69,0xc4,0xe0,0xd8,0x6a,0x7b,0x04,0x30,0xd8,0xcd,0xb7,0x80,0x70,0xb4,0xc5,0x5a };
    aes128_t a;
    uint8_t x[16], y[16], z[16];
    aes128_set_key(&a, k0);
    hw_encrypt(&a, p0, x);
    hw_decrypt(&a, c0, y);
    bool ok = !memcmp(x, c0, 16) && !memcmp(y, p0, 16);
    for (int i = 0; ok && i < 64; i++) {
        uint8_t k[16];
        esp_fill_random(k, sizeof k);
        esp_fill_random(x, sizeof x);
        aes128_set_key(&a, k);
        hw_begin(&a);                                   // mixed directions inside one claim, as OCB2 decrypt does
        hw_encrypt(&a, x, y);
        hw_decrypt(&a, y, z);
        hw_end(&a);
        uint8_t want[16], back[16];
        aes128_encrypt_block_c(&a, x, want);
        aes128_decrypt_block_c(&a, want, back);
        ok = !memcmp(y, want, 16) && !memcmp(z, x, 16) && !memcmp(back, x, 16);
    }
    if (!ok) {
        ESP_LOGE(TAG, "event=\"engine\" result=\"disagrees with the C\" detail=\"voice stays on the C AES\"");
        return false;
    }

    // Per block, as a packet sees it: inside one claim.
    enum { N = 2000 };
    int64_t t0 = esp_timer_get_time();
    for (int i = 0; i < N; i++) aes128_encrypt_block_c(&a, x, x);
    int64_t t1 = esp_timer_get_time();
    hw_begin(&a);
    for (int i = 0; i < N; i++) hw_encrypt(&a, x, x);
    hw_end(&a);
    int64_t t2 = esp_timer_get_time();
    aes128_use(&backend);
    ESP_LOGI(TAG, "event=\"engine\" result=\"in use\" c_ns_per_block=%u engine_ns_per_block=%u",
             (unsigned)((t1 - t0) * 1000 / N), (unsigned)((t2 - t1) * 1000 / N));
    return true;
}
