// Device glue around station_core: the queues and ring buffers, NVS, WiFi,
// the Mumble client on the esp-tls transport, and the one task that owns all
// of it. The architecture's separate "mumble task" collapsed into this one:
// the client is single-owner and its poll() is bounded, so a second task
// would only add locking.

#include "station/station.h"
#include "station/station_core.h"
#include "station/station_bridge.h"
#include "station/station_discover.h"
#include "station_nvs.h"
#include "station_web_esp.h"
#include "bsp/bsp.h"
#include "contracts/station_schema.h"
#include "station_syslog.h"
#include "station_log.h"
#include "esp_netif_sntp.h"
#include "esp_vfs_eventfd.h"
#include <unistd.h>
#include "lwip/sockets.h"
#include "lwip/netdb.h"
#include <time.h>
#include <stdatomic.h>
#include <fcntl.h>
#include "esp_ota_ops.h"
#include "esp_app_desc.h"
#include "esp_system.h"
#include "station_transport_esp.h"
#include "station_udp_esp.h"
#include "audio/audio.h"

#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "freertos/ringbuf.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include <stdio.h>
#include <string.h>

static const char *TAG = "station";

// Rollback: a freshly updated image boots PENDING_VERIFY and has this long to
// reach the server before the station restarts into the previous image.
#define ROLLBACK_GRACE_MS (5 * 60 * 1000)
static bool update_mode, rollback_pending;
static char station_name[32];
static uint32_t now_ms(void *ctx);        // defined with the ops below
static contracts_t *contracts;
static bool wifi_up_once, time_synced;
static int tx_wake_fd = -1;               // audio -> station: a packet is queued
static void tx_wake(void) { uint64_t one = 1; if (tx_wake_fd >= 0) write(tx_wake_fd, &one, sizeof one); }
static _Atomic bool time_sync_pending;
static char ntp_name[64];                 // SNTP keeps the pointer
static station_config_t *prev_cfg;        // PSRAM: for the config-change log line

// ---------------------------------------------------------------- syslog: UDP, resolved lazily, never blocking the station

static int syslog_fd = -1;
static struct sockaddr_in syslog_addr;
static uint32_t syslog_retry_at;
static char syslog_host[64]; static uint16_t syslog_port;

static void syslog_close(void)
{
    if (syslog_fd >= 0) close(syslog_fd);
    syslog_fd = -1;
}

static bool syslog_ready(void)
{
    if (!syslog_host[0] || !wifi_up_once) return false;
    if (syslog_fd >= 0) return true;
    uint32_t t = now_ms(NULL);
    if (syslog_retry_at && (int32_t)(t - syslog_retry_at) < 0) return false;
    syslog_retry_at = t + 60000;                                  // a failed lookup is retried a minute later
    struct addrinfo hints = { .ai_family = AF_INET, .ai_socktype = SOCK_DGRAM }, *res = NULL;
    if (getaddrinfo(syslog_host, NULL, &hints, &res) != 0 || !res) { ESP_LOGW(TAG, "syslog host %s not found", syslog_host); return false; }
    syslog_addr = *(struct sockaddr_in *)res->ai_addr;
    syslog_addr.sin_port = htons(syslog_port);
    freeaddrinfo(res);
    syslog_fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (syslog_fd < 0) return false;
    int fl = fcntl(syslog_fd, F_GETFL, 0);
    fcntl(syslog_fd, F_SETFL, fl | O_NONBLOCK);
    return true;
}

// The destination as the configuration and the server's address make it now; a change closes
// the socket so the next line resolves the new one.
static void syslog_target(const station_config_t *cfg, const char *server_addr)
{
    char h[64];
    uint16_t p = 0;
    if (!station_syslog_dest(cfg, server_addr, h, sizeof h, &p)) h[0] = 0;
    if (!strcmp(h, syslog_host) && p == syslog_port) return;
    syslog_close();
    syslog_retry_at = 0;
    snprintf(syslog_host, sizeof syslog_host, "%s", h);
    syslog_port = p;
}

static void syslog_send(const char *line, size_t len)
{
    if (len && syslog_ready()) sendto(syslog_fd, line, len, 0, (struct sockaddr *)&syslog_addr, sizeof syslog_addr);
}

static station_syslog_ctx_t syslog_ctx(void)
{
    return (station_syslog_ctx_t){ .app = "ntrak-comms", .now = time_synced ? time(NULL) : 0 };
}

void station_log_event(int severity, const char *msgid, const char *msg)
{
    char line[512];
    station_syslog_ctx_t ctx = syslog_ctx();
    xSemaphoreTake(contracts->snapshot_mutex, portMAX_DELAY);
    size_t n = station_syslog_line(line, sizeof line, contracts->snapshot, &ctx, severity, msgid, msg);
    syslog_target(&contracts->snapshot->config, contracts->snapshot->server_addr);
    xSemaphoreGive(contracts->snapshot_mutex);
    syslog_send(line, n);
}

// ---------------------------------------------------------------- the clock: TZ from the configuration, time from SNTP

static void apply_timezone(const char *tz)
{
    setenv("TZ", tz[0] ? tz : "UTC0", 1);
    tzset();
}

static void on_time_sync(struct timeval *tv) { (void)tv; time_sync_pending = true; }   // lwIP's task: hand it to ours

// DHCP's server (option 42) takes slot 0 when offered; the configured one sits in slot 1,
// and also in slot 0 until DHCP overwrites it.
static void sntp_setup(const char *server)
{
    snprintf(ntp_name, sizeof ntp_name, "%s", server[0] ? server : "pool.ntp.org");
    esp_sntp_config_t c = ESP_NETIF_SNTP_DEFAULT_CONFIG_MULTIPLE(2, ESP_SNTP_SERVER_LIST(ntp_name, ntp_name));
    c.start = false;
    c.smooth_sync = true;
    c.server_from_dhcp = true;
    c.renew_servers_after_new_IP = true;
    c.index_of_first_server = 1;
    c.ip_event_to_renew = IP_EVENT_STA_GOT_IP;
    c.sync_cb = on_time_sync;
    esp_netif_sntp_init(&c);
}


#define TX_RING_PACKETS 8
#define RX_RING_PACKETS 16
#define WIFI_ASSOC_ATTEMPTS 3

typedef struct {
    enum { PLAT_WIFI_UP, PLAT_WIFI_DOWN, PLAT_SCAN_DONE } kind;
    char ip[16];
    bool failed;
    const char *reason;        // a string literal, or NULL
} plat_evt_t;

// The driver's reason code, in words a user can act on.
static const char *wifi_reason_text(uint8_t reason)
{
    switch (reason) {
    case WIFI_REASON_NO_AP_FOUND:            return "network not found";
    case WIFI_REASON_AUTH_FAIL:
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_AUTH_EXPIRE:            return "wrong password";
    case WIFI_REASON_ASSOC_TOOMANY:          return "network full";
    case WIFI_REASON_BEACON_TIMEOUT:         return "signal lost";
    case WIFI_REASON_ASSOC_LEAVE:            return NULL;      // we left
    default:                                 return "connection lost";
    }
}

static contracts_t        *contracts;
static station_core_t     *core;
static station_bridge_t   *bridge;
static mumble_transport_t *transport;
static mumble_udp_t       *udp;
static bool                mic_open;
static QueueHandle_t       plat_q;
static station_scan_entry_t *scan_buf;
static int                 scan_n;
static int                 wifi_attempts;
static bool                wifi_had_ip;
static volatile bool       wifi_expect_disconnect;   // we asked for it, to switch networks

static uint32_t now_ms(void *ctx) { (void)ctx; return (uint32_t)(esp_timer_get_time() / 1000); }
static void *psram_zalloc(size_t n) { return heap_caps_calloc(1, n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT); }

// ---------------------------------------------------------------- WiFi

static void post_plat(const plat_evt_t *ev)
{
    if (xQueueSend(plat_q, ev, 0) != pdTRUE) ESP_LOGW(TAG, "platform event dropped");
}

static void on_wifi_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg; (void)base;
    if (id == WIFI_EVENT_STA_DISCONNECTED) {
        if (wifi_expect_disconnect) {                 // our own disconnect: now connect with the new config
            wifi_expect_disconnect = false;
            esp_wifi_connect();
            return;
        }
        wifi_event_sta_disconnected_t *d = data;
        if (!wifi_had_ip && wifi_attempts < WIFI_ASSOC_ATTEMPTS) {
            wifi_attempts++;
            esp_wifi_connect();
            return;
        }
        plat_evt_t ev = { .kind = PLAT_WIFI_DOWN, .failed = !wifi_had_ip, .reason = wifi_reason_text(d ? d->reason : 0) };
        post_plat(&ev);
    } else if (id == WIFI_EVENT_SCAN_DONE) {
        uint16_t n = STATION_SCAN_MAX;
        wifi_ap_record_t *recs = heap_caps_calloc(STATION_SCAN_MAX, sizeof *recs, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (recs && esp_wifi_scan_get_ap_records(&n, recs) == ESP_OK) {
            scan_n = 0;
            for (int i = 0; i < n && scan_n < STATION_SCAN_MAX; i++) {
                if (!recs[i].ssid[0]) continue;
                bool dup = false;
                for (int k = 0; k < scan_n; k++) if (!strcmp(scan_buf[k].ssid, (const char *)recs[i].ssid)) dup = true;
                if (dup) continue;
                strncpy(scan_buf[scan_n].ssid, (const char *)recs[i].ssid, sizeof scan_buf[scan_n].ssid - 1);
                scan_buf[scan_n].secure = recs[i].authmode != WIFI_AUTH_OPEN;
                scan_buf[scan_n].rssi = recs[i].rssi;
                scan_n++;
            }
        } else {
            esp_wifi_clear_ap_list();
        }
        free(recs);
        plat_evt_t ev = { .kind = PLAT_SCAN_DONE };
        post_plat(&ev);
    }
}

static void on_ip_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg; (void)base;
    if (id != IP_EVENT_STA_GOT_IP) return;
    wifi_had_ip = true;
    ip_event_got_ip_t *e = data;
    plat_evt_t ev = { .kind = PLAT_WIFI_UP };
    snprintf(ev.ip, sizeof ev.ip, IPSTR, IP2STR(&e->ip_info.ip));
    post_plat(&ev);
}

static esp_err_t wifi_init(void)
{
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();
    wifi_init_config_t wic = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&wic));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_wifi_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_ip_event, NULL));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));     // modem sleep adds 100 ms+ of jitter
    return esp_wifi_start();
}

// ---------------------------------------------------------------- Mumble (through the bridge)

static void on_mumble_log(void *user, int level, const char *msg)
{
    (void)user;
    switch (level) {
    case 0: ESP_LOGE("mumble", "%s", msg); break;
    case 1: ESP_LOGW("mumble", "%s", msg); break;
    case 2: ESP_LOGI("mumble", "%s", msg); break;
    default: ESP_LOGD("mumble", "%s", msg); break;
    }
}

static void voice_rx(void *ctx, const audio_packet_t *pkt)
{
    (void)ctx;
    if (xRingbufferSend(contracts->rx_ring, pkt, sizeof *pkt, 0) != pdTRUE) ESP_LOGD(TAG, "rx ring full");
}

static uint32_t bridge_now_ms(void) { return now_ms(NULL); }

// ---------------------------------------------------------------- core ops

static void op_wifi_connect(void *ctx, const char *ssid, const char *psk)
{
    (void)ctx;
    wifi_config_t wc = { 0 };
    strncpy((char *)wc.sta.ssid, ssid, sizeof wc.sta.ssid - 1);
    strncpy((char *)wc.sta.password, psk, sizeof wc.sta.password - 1);
    wc.sta.threshold.authmode = psk[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    // Every channel, then the strongest access point with this name. The driver's default joins
    // the first one it hears, which on a mesh can be a far node at -80 dBm while a near one is at
    // -45. Costs a full scan (~1-2 s) before each association; nothing once connected.
    wc.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
    wc.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;
    wifi_attempts = 0;
    wifi_had_ip = false;
    // A rejected configuration (a WPA2 password under 8 characters, for one)
    // is a WiFi failure for the core to show, never a reason to abort.
    esp_err_t err = esp_wifi_set_config(WIFI_IF_STA, &wc);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "WiFi configuration rejected: %s", esp_err_to_name(err));
        plat_evt_t ev = { .kind = PLAT_WIFI_DOWN, .failed = true,
                          .reason = err == ESP_ERR_WIFI_PASSWORD ? "password too short" : "configuration rejected" };
        post_plat(&ev);
        return;
    }
    wifi_ap_record_t ap;
    if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {   // associated: the connect follows our disconnect event
        wifi_expect_disconnect = true;
        esp_wifi_disconnect();
    } else if ((err = esp_wifi_connect()) != ESP_OK) {
        ESP_LOGW(TAG, "WiFi connect: %s", esp_err_to_name(err));
        plat_evt_t ev = { .kind = PLAT_WIFI_DOWN, .failed = true, .reason = "could not start connecting" };
        post_plat(&ev);
    }
}

static void op_wifi_scan(void *ctx) { (void)ctx; esp_wifi_scan_start(NULL, false); }

// The mic, and the Module Audio's LEDs in the transmitting button's colour while it is open.
static void op_mic_enable(void *ctx, bool on)
{
    (void)ctx;
    mic_open = on;
    audio_set_mic_muted(!on);
    const station_snapshot_t *s = station_core_snapshot(core);
    uint32_t rgb = 0;
    if (on && s->config.led_brightness > 0 && s->joined >= 0 && s->joined < STATION_BUTTONS)
        rgb = station_palette[s->config.buttons[s->joined].color % STATION_PALETTE_N];
    bsp_module_leds(rgb);
}
static void op_set_bitrate(void *ctx, uint32_t b) { (void)ctx; audio_set_bitrate(b); ESP_LOGI(TAG, "encoder bitrate %u bps", (unsigned)b); }

static void apply_audio_settings(const station_config_t *cfg)
{
    audio_set_sidetone_db(cfg->sidetone_db);
    audio_set_echo_cancel(cfg->echo_cancel != 0);
    audio_set_gate(cfg->gate != 0, cfg->gate_level_dbfs, cfg->gate_attack_ms, cfg->gate_hold_ms, cfg->gate_release_ms);
}

static void op_config_save(void *ctx, const station_config_t *cfg)
{
    (void)ctx;
    station_nvs_save(cfg);
    apply_audio_settings(cfg);
    if (prev_cfg) {
        char line[512];
        station_syslog_ctx_t sc = syslog_ctx();
        xSemaphoreTake(contracts->snapshot_mutex, portMAX_DELAY);
        size_t n = station_syslog_config(line, sizeof line, prev_cfg, cfg, contracts->snapshot, &sc);
        syslog_target(cfg, contracts->snapshot->server_addr);
        xSemaphoreGive(contracts->snapshot_mutex);
        if (strcmp(prev_cfg->timezone, cfg->timezone)) apply_timezone(cfg->timezone);
        if (prev_cfg->led_brightness != cfg->led_brightness) bsp_module_led_brightness(cfg->led_brightness);
        if (strcmp(prev_cfg->ntp_server, cfg->ntp_server)) { esp_netif_sntp_deinit(); sntp_setup(cfg->ntp_server); if (wifi_up_once) esp_netif_sntp_start(); }
        *prev_cfg = *cfg;
        syslog_send(line, n);                                    // after the new destination applies
    }
}

static void op_publish(void *ctx, const station_evt_t *ev, const station_snapshot_t *snap)
{
    (void)ctx;
    xSemaphoreTake(contracts->snapshot_mutex, portMAX_DELAY);
    memcpy(contracts->snapshot, snap, sizeof *snap);
    contracts->snapshot->mem_internal_free = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    contracts->snapshot->mem_psram_free = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    snprintf(contracts->snapshot->version, sizeof contracts->snapshot->version, "%s", esp_app_get_description()->version);
    xSemaphoreGive(contracts->snapshot_mutex);
    if (ev->kind == STATION_EVT_CHANNEL_LIST) station_nvs_save_channels(snap->channels, snap->channel_count);   // for remote configuration
    {
        char line[512];
        station_syslog_ctx_t sc = syslog_ctx();
        syslog_target(&snap->config, snap->server_addr);          // "the server" follows it as it is found
        syslog_send(line, station_syslog_event(line, sizeof line, ev, snap, &sc));
    }
    if (xQueueSend(contracts->evt_q, ev, 0) != pdTRUE) ESP_LOGW(TAG, "event queue full, dropped %d", ev->kind);
}

static void op_update_mode(void *ctx, bool on)
{
    (void)ctx;
    esp_err_t err = station_nvs_set_update_flag(on);
    ESP_LOGW(TAG, "restarting %s remote configuration (%s)", on ? "into" : "out of", esp_err_to_name(err));
    station_log_event(SYSLOG_NOTICE, "remote_config", on ? "event=\"enter\"" : "event=\"leave\"");
    vTaskDelay(pdMS_TO_TICKS(300));                  // let the log and the last UI event out
    esp_restart();
}

static void op_ota_serve(void *ctx) { (void)ctx; station_web_start(contracts, station_name); }

// First ServerSync of this boot: a pending image has proven itself.
static void op_app_healthy(void *ctx)
{
    (void)ctx;
    if (!rollback_pending) return;
    rollback_pending = false;
    ESP_LOGW(TAG, "image confirmed: %s", esp_err_to_name(esp_ota_mark_app_valid_cancel_rollback()));
    station_log_event(SYSLOG_NOTICE, "rollback", "event=\"confirmed\"");
}

static void op_set_volume(void *ctx, uint8_t v) { (void)ctx; audio_set_volume(v); }

static station_ops_t ops = {
    .now_ms = now_ms, .wifi_connect = op_wifi_connect, .wifi_scan = op_wifi_scan,
    .server_connect = station_bridge_server_connect, .server_disconnect = station_bridge_server_disconnect,
    .server_join = station_bridge_server_join, .resolve_channels = station_bridge_resolve_channels,
        .server_tokens = station_bridge_server_tokens,
    .mic_enable = op_mic_enable, .set_bitrate = op_set_bitrate, .config_save = op_config_save, .publish = op_publish,
    .alloc = psram_zalloc,
    .update_mode = op_update_mode, .ota_serve = op_ota_serve, .app_healthy = op_app_healthy,
    .set_volume = op_set_volume, .server_discover = station_discover,
};

// ---------------------------------------------------------------- the task

// Encoded capture from `audio` goes to the server only while the mic is open.
static void bridge_tx(void)
{
    size_t sz;
    audio_packet_t *pkt;
    while ((pkt = xRingbufferReceive(contracts->tx_ring, &sz, 0)) != NULL) {
        station_bridge_send_voice(bridge, pkt);
        vRingbufferReturnItem(contracts->tx_ring, pkt);
    }
}

static void station_task(void *arg)
{
    (void)arg;
    station_cmd_t cmd;
    plat_evt_t pe;
    uint32_t last_status = 0;
    for (;;) {
        while (xQueueReceive(contracts->cmd_q, &cmd, 0) == pdTRUE) station_core_command(core, &cmd);
        while (xQueueReceive(plat_q, &pe, 0) == pdTRUE) {
            switch (pe.kind) {
            case PLAT_WIFI_UP:
                station_core_on_wifi_up(core, pe.ip);
                if (!wifi_up_once) {
                    wifi_up_once = true;
                    esp_netif_sntp_start();
                    char msg[200]; size_t n = 0;
                    n = station_syslog_kv(msg, sizeof msg, n, "version", esp_app_get_description()->version);
                    n = station_syslog_kvn(msg, sizeof msg, n, "reset", (long)esp_reset_reason());
                    n = station_syslog_kv(msg, sizeof msg, n, "mode", update_mode ? "remote_config" : "normal");
                    n = station_syslog_kvn(msg, sizeof msg, n, "pending_verify", rollback_pending);
                    (void)n;
                    station_log_event(SYSLOG_NOTICE, "boot", msg);
                }
                {                                        // which access point, as the server logs its own join
                    wifi_ap_record_t ap;
                    if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
                        char bssid[18], msg[120]; size_t n = 0;
                        snprintf(bssid, sizeof bssid, MACSTR, MAC2STR(ap.bssid));
                        ESP_LOGI(TAG, "joined %s on channel %u at %d dBm", bssid, ap.primary, ap.rssi);
                        n = station_syslog_kv(msg, sizeof msg, n, "event", "joined");
                        n = station_syslog_kv(msg, sizeof msg, n, "ap", bssid);
                        n = station_syslog_kvn(msg, sizeof msg, n, "channel", ap.primary);
                        n = station_syslog_kvn(msg, sizeof msg, n, "dbm", ap.rssi);
                        (void)n;
                        station_log_event(SYSLOG_INFO, "wifi", msg);
                    }
                }
                break;
            case PLAT_WIFI_DOWN: station_core_on_wifi_down(core, pe.failed, pe.reason); break;
            case PLAT_SCAN_DONE: station_core_on_scan(core, scan_buf, scan_n); break;
            }
        }
        if (bridge) {
            if (!station_bridge_poll(bridge, 20)) vTaskDelay(pdMS_TO_TICKS(20));
            bridge_tx();
        } else vTaskDelay(pdMS_TO_TICKS(20));            // update mode: no client to poll
        station_core_tick(core);
        uint32_t t = now_ms(NULL);
        if (atomic_exchange(&time_sync_pending, false)) {
            bool first = !time_synced;
            time_synced = true;
            if (first) { ESP_LOGI(TAG, "clock set by SNTP"); station_log_event(SYSLOG_INFO, "time", "event=\"synced\""); station_core_publish_status(core); }
        }
        if (rollback_pending && t > ROLLBACK_GRACE_MS) {
            ESP_LOGE(TAG, "no server sync in %d s on a pending image: restarting to roll back", ROLLBACK_GRACE_MS / 1000);
            esp_restart();
        }
        if (t - last_status >= 5000) { last_status = t; station_core_publish_status(core); }   // memory figures for the UI
    }
}

// ---------------------------------------------------------------- entry points

esp_err_t station_init(contracts_t *c)
{
    contracts = c;
    // 64 deep: a remote-configuration save is 25 commands in one burst, a pane's
    // Save up to eight, on top of whatever is queued. Storage in PSRAM; task-level only.
    c->cmd_q = xQueueCreateWithCaps(64, sizeof(station_cmd_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    c->evt_q = xQueueCreateWithCaps(32, sizeof(station_evt_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    c->tx_ring = xRingbufferCreateWithCaps(TX_RING_PACKETS * (sizeof(audio_packet_t) + 8), RINGBUF_TYPE_NOSPLIT, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    c->rx_ring = xRingbufferCreateWithCaps(RX_RING_PACKETS * (sizeof(audio_packet_t) + 8), RINGBUF_TYPE_NOSPLIT, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    c->snapshot = heap_caps_calloc(1, sizeof *c->snapshot, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    c->snapshot_mutex = xSemaphoreCreateMutex();
    plat_q = xQueueCreate(8, sizeof(plat_evt_t));
    scan_buf = heap_caps_calloc(STATION_SCAN_MAX, sizeof *scan_buf, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!c->cmd_q || !c->evt_q || !c->tx_ring || !c->rx_ring || !c->snapshot || !c->snapshot_mutex || !plat_q || !scan_buf)
        return ESP_ERR_NO_MEM;

    ESP_ERROR_CHECK(station_nvs_init());
    station_config_t cfg;
    station_nvs_load(&cfg);
    ESP_LOGI(TAG, "station \"%s\", server %s:%u, wifi \"%s\"", cfg.name, cfg.host, cfg.port, cfg.wifi_ssid);
    snprintf(station_name, sizeof station_name, "%s", cfg.name);
    apply_audio_settings(&cfg);
    apply_timezone(cfg.timezone);
    bsp_module_led_brightness(cfg.led_brightness);
    syslog_target(&cfg, NULL);
    prev_cfg = heap_caps_malloc(sizeof *prev_cfg, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (prev_cfg) *prev_cfg = cfg;

    update_mode = station_nvs_update_flag();
    if (update_mode) ESP_LOGW(TAG, "remote configuration: audio and the Mumble client stay off this boot");
    esp_ota_img_states_t st;
    if (esp_ota_get_state_partition(esp_ota_get_running_partition(), &st) == ESP_OK && st == ESP_OTA_IMG_PENDING_VERIFY) {
        rollback_pending = true;
        ESP_LOGW(TAG, "first boot of this image: it must reach the server within %d s or roll back", ROLLBACK_GRACE_MS / 1000);
    }

    esp_err_t err = wifi_init();
    if (err != ESP_OK) return err;
    sntp_setup(cfg.ntp_server);
    // The core is created first (it calls no server op until WiFi is up), then the
    // bridge that the server ops reach through ops.ctx. In update mode there is
    // no bridge: the core never calls a server op, and the client's memory is
    // what the update page runs in.
    if (!update_mode) {
        transport = station_transport_esp_new();
        udp = station_udp_esp_new();
        if (!transport || !udp) return ESP_ERR_NO_MEM;
        station_bridge_io_t io = { .voice_rx = voice_rx, .now_ms = bridge_now_ms, .log = on_mumble_log, .log_level = 2, .alloc = psram_zalloc };
        bridge = station_bridge_create(NULL, transport, udp, &io);
        if (!bridge) return ESP_ERR_NO_MEM;
        esp_vfs_eventfd_config_t ec = ESP_VFS_EVENTD_CONFIG_DEFAULT();
        if (esp_vfs_eventfd_register(&ec) == ESP_OK) tx_wake_fd = eventfd(0, 0);
        station_transport_esp_watch(transport, tx_wake_fd, udp);   // the network wait ends on a queued packet or a datagram
        c->tx_wake = tx_wake_fd >= 0 ? tx_wake : NULL;
        ops.ctx = bridge;
    }
    core = station_core_create(&ops, &cfg);      // starts the boot flow: WiFi during the splash
    if (!core) return ESP_ERR_NO_MEM;
    station_core_set_update_mode(core, update_mode, 80);
    if (bridge) station_bridge_set_core(bridge, core);
    if (update_mode) {                              // the channel list as last seen, for the page and the touch UI
        station_channel_t *cached = heap_caps_calloc(STATION_CHANNELS_MAX, sizeof *cached, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        int n = cached ? station_nvs_load_channels(cached, STATION_CHANNELS_MAX) : 0;
        if (n) station_core_on_channel_list(core, cached, n);
        free(cached);
    }
    return ESP_OK;
}

bool station_update_mode(void) { return update_mode; }

esp_err_t station_start(void)
{
    if (!core) return ESP_ERR_INVALID_STATE;
    BaseType_t ok = xTaskCreatePinnedToCore(station_task, "station", STATION_TASK_STACK, NULL,
                                            STATION_TASK_PRIORITY, NULL, STATION_TASK_CORE);
    return ok == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}
