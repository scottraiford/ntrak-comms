#include "tailscale.h"

#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "microlink.h"
#include "net.h"
#include "server_core/srv_syslog.h"

static const char *TAG = "tailscale";

static microlink_t *ml;
static char key[sizeof ((server_config_t *)0)->ts_key], name[sizeof ((server_config_t *)0)->ts_name];
static char lan_ip[16];
static int last_state = -1;
// `ml` is used from the main loop (ts_tick) and the page (ts_status); replacing
// it (ts_forget) can wait up to CONFIG_ML_STOP_TIMEOUT_MS for MicroLink's tasks,
// so readers never wait for the lock: they report "leaving the tailnet" instead.
static SemaphoreHandle_t mu;
static StaticSemaphore_t mu_buf;
static volatile bool forget_asked;

// MicroLink sets the WiFi transmit power when asked to (wifi_tx_power_dbm, left 0
// here), but links the call either way; a board with no radio has nothing to set.
#if !BOARD_WIFI
esp_err_t esp_wifi_set_max_tx_power(int8_t power)
{
    (void)power;
    return ESP_ERR_NOT_SUPPORTED;
}
#endif

static const char *state_text(microlink_state_t st)
{
    switch (st) {
    case ML_STATE_IDLE:         return "starting";
    case ML_STATE_WIFI_WAIT:    return "waiting for the network";
    case ML_STATE_CONNECTING:   return "connecting";
    case ML_STATE_REGISTERING:  return "registering";
    case ML_STATE_CONNECTED:    return "on the tailnet";
    case ML_STATE_RECONNECTING: return "reconnecting";
    case ML_STATE_ERROR:        return "trouble reaching Tailscale, retrying";
    case ML_STATE_AUTH_FAILED:  return "not accepted";
    case ML_STATE_NEEDS_LOGIN:  return "waiting for sign-in";
    default:                    return "starting";
    }
}

static void start(void)                 // with `key` and `name`; under the lock
{
    microlink_config_t cfg = {
        .auth_key = key,                // empty: Tailscale hands out a login link
        .device_name = name,
        .enable_derp = true, .enable_stun = true, .enable_disco = true,
        .max_peers = 16,
    };
    ml = microlink_init(&cfg);
    if (!ml) { ESP_LOGE(TAG, "could not start (memory?)"); return; }
    esp_err_t err = microlink_start(ml);
    ESP_LOGI(TAG, "event=\"start\" name=\"%s\" auth=\"%s\" result=\"%s\"", name,
             key[0] ? "key" : "sign-in link", esp_err_to_name(err));
}

void ts_start(const server_config_t *c)
{
    if (mu) return;
    mu = xSemaphoreCreateMutexStatic(&mu_buf);
    snprintf(key, sizeof key, "%s", c->ts_key);
    snprintf(name, sizeof name, "%s", c->ts_name[0] ? c->ts_name : NET_HOSTNAME);
    snprintf(lan_ip, sizeof lan_ip, "%s", net_ip());
    xSemaphoreTake(mu, portMAX_DELAY);
    start();
    xSemaphoreGive(mu);
}

void ts_forget(void) { forget_asked = true; }

static void forget(void)                // the main loop's tick; under the lock
{
    ESP_LOGW(TAG, "event=\"leaving\" detail=\"keys erased; it joins again as a new device\"");
    microlink_destroy(ml);              // waits for its tasks; parks the instance if one is still blocked
    ml = NULL;
    esp_err_t err = microlink_factory_reset();
    key[0] = 0;                         // the page removed the auth key too: a sign-in link, not the old tailnet
    last_state = -1;
    if (err != ESP_OK) ESP_LOGE(TAG, "event=\"reset_failed\" reason=\"%s\"", esp_err_to_name(err));
    start();
}

static void tick(void);
static void status(ts_status_t *out);

void ts_tick(void)
{
    if (!mu) return;
    xSemaphoreTake(mu, portMAX_DELAY);
    if (forget_asked) { forget_asked = false; forget(); }
    if (ml) tick();
    xSemaphoreGive(mu);
}

static void tick(void)
{
    // A new LAN address (DHCP moved us, or the cable came back): keep the session,
    // move its sockets.
    const char *now = net_ip();
    if (now[0] && strcmp(now, lan_ip)) {
        ESP_LOGI(TAG, "event=\"rebind\" lan=\"%s\" result=\"%s\"", now, esp_err_to_name(microlink_rebind(ml)));
        snprintf(lan_ip, sizeof lan_ip, "%s", now);
    }
    microlink_state_t st = microlink_get_state(ml);
    if ((int)st == last_state) return;
    last_state = (int)st;
    char m[128], addr[16] = "";
    size_t k = srv_syslog_kv(m, sizeof m, 0, "state", state_text(st));
    if (st == ML_STATE_CONNECTED) {
        microlink_ip_to_str(microlink_get_vpn_ip(ml), addr);
        k = srv_syslog_kv(m, sizeof m, k, "address", addr);
    }
    // The sign-in link is not logged: whoever follows it joins the server to their
    // tailnet, and the log is readable without the admin password.
    if (st == ML_STATE_AUTH_FAILED) ESP_LOGW(TAG, "%s", m);        // and so to the log (logsink.h)
    else ESP_LOGI(TAG, "%s", m);
}

void ts_status(ts_status_t *out)
{
    memset(out, 0, sizeof *out);
    snprintf(out->name, sizeof out->name, "%s", name[0] ? name : NET_HOSTNAME);
    if (!mu) { out->state = "waiting for the network"; return; }
    if (forget_asked || xSemaphoreTake(mu, 0) != pdTRUE) { out->state = "leaving the tailnet"; return; }
    status(out);
    xSemaphoreGive(mu);
}

static void status(ts_status_t *out)
{
    if (!ml) { out->state = "starting"; return; }
    microlink_state_t st = microlink_get_state(ml);
    out->state = state_text(st);
    out->on = st == ML_STATE_CONNECTED;
    out->refused = st == ML_STATE_AUTH_FAILED;
    if (out->on) microlink_ip_to_str(microlink_get_vpn_ip(ml), out->address);
    if (st == ML_STATE_NEEDS_LOGIN && microlink_get_auth_url(ml, out->login, sizeof out->login) == ESP_OK)
        out->needs_login = out->login[0] != 0;
}
