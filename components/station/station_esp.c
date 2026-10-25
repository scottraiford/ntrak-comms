// Device glue around station_core: the queues and ring buffers, NVS, WiFi,
// the Mumble client on the esp-tls transport, and the one task that owns all
// of it. The architecture's separate "mumble task" collapsed into this one:
// the client is single-owner and its poll() is bounded, so a second task
// would only add locking.

#include "station/station.h"
#include "station/station_core.h"
#include "station_nvs.h"
#include "station_transport_esp.h"
#include "station_udp_esp.h"
#include "mumble/mumble.h"
#include "audio/audio.h"

#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/ringbuf.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include <stdio.h>
#include <string.h>

static const char *TAG = "station";

#define TX_RING_PACKETS 8
#define RX_RING_PACKETS 16
#define WIFI_ASSOC_ATTEMPTS 3

typedef struct {
    enum { PLAT_WIFI_UP, PLAT_WIFI_DOWN, PLAT_SCAN_DONE } kind;
    char ip[16];
    bool failed;
} plat_evt_t;

static contracts_t        *contracts;
static station_core_t     *core;
static mumble_client_t    *client;
static mumble_transport_t *transport;
static mumble_udp_t       *udp;
static bool                client_up, mic_open;
static QueueHandle_t       plat_q;
static station_scan_entry_t *scan_buf;
static int                 scan_n;
static int                 wifi_attempts;
static bool                wifi_had_ip;

static uint32_t now_ms(void *ctx) { (void)ctx; return (uint32_t)(esp_timer_get_time() / 1000); }
static uint32_t mumble_now_ms(void) { return now_ms(NULL); }

// ---------------------------------------------------------------- WiFi

static void post_plat(const plat_evt_t *ev)
{
    if (xQueueSend(plat_q, ev, 0) != pdTRUE) ESP_LOGW(TAG, "platform event dropped");
}

static void on_wifi_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg; (void)base;
    if (id == WIFI_EVENT_STA_DISCONNECTED) {
        if (!wifi_had_ip && wifi_attempts < WIFI_ASSOC_ATTEMPTS) {
            wifi_attempts++;
            esp_wifi_connect();
            return;
        }
        plat_evt_t ev = { .kind = PLAT_WIFI_DOWN, .failed = !wifi_had_ip };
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

// ---------------------------------------------------------------- Mumble events (on the station task)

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

static void on_mumble_event(void *user, const mumble_event_t *ev)
{
    (void)user;
    switch (ev->kind) {
    case MUMBLE_EVT_STATE:
        if (ev->state.state == MUMBLE_READY) station_core_on_server_connected(core);
        else if (ev->state.state == MUMBLE_DISCONNECTED) { client_up = false; station_core_on_server_lost(core, ev->state.error); }
        break;
    case MUMBLE_EVT_SELF_CHANNEL:
        station_core_on_self_channel(core, mumble_channel_name(client, ev->self_channel.channel));
        break;
    case MUMBLE_EVT_PERMISSION_DENIED:
        station_core_on_join_denied(core);
        break;
    case MUMBLE_EVT_UDP:
        ESP_LOGI(TAG, "voice path: %s", ev->udp.up ? "UDP" : "TCP tunnel");
        break;
    case MUMBLE_EVT_CODEC:
        if (!ev->codec.opus) ESP_LOGW(TAG, "server did not select Opus; voice unavailable");
        break;
    case MUMBLE_EVT_VOICE: {
        audio_packet_t pkt = { .session = ev->voice.session, .sequence = (uint16_t)ev->voice.sequence,
                               .len = (uint16_t)(ev->voice.len < AUDIO_MAX_ENCODED_BYTES ? ev->voice.len : AUDIO_MAX_ENCODED_BYTES),
                               .last = ev->voice.last };
        memcpy(pkt.data, ev->voice.data, pkt.len);
        if (xRingbufferSend(contracts->rx_ring, &pkt, sizeof pkt, 0) != pdTRUE) ESP_LOGD(TAG, "rx ring full");
        station_core_on_talker(core, ev->voice.last ? NULL : mumble_user_name(client, ev->voice.session));
        break;
    }
    default:
        break;
    }
}

// ---------------------------------------------------------------- core ops

static void op_wifi_connect(void *ctx, const char *ssid, const char *psk)
{
    (void)ctx;
    wifi_config_t wc = { 0 };
    strncpy((char *)wc.sta.ssid, ssid, sizeof wc.sta.ssid - 1);
    strncpy((char *)wc.sta.password, psk, sizeof wc.sta.password - 1);
    wc.sta.threshold.authmode = psk[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    wifi_attempts = 0;
    wifi_had_ip = false;
    esp_wifi_disconnect();
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wc));
    esp_wifi_connect();
}

static void op_wifi_scan(void *ctx) { (void)ctx; esp_wifi_scan_start(NULL, false); }

static void op_server_connect(void *ctx, const station_config_t *cfg)
{
    (void)ctx;
    if (client) { mumble_client_destroy(client); client = NULL; }    // the configuration may have changed
    mumble_config_t mc = {
        .host = cfg->host, .port = cfg->port, .username = cfg->name,
        .cert_sha256_hex = cfg->cert_fp[0] ? cfg->cert_fp : NULL,
        .os = "esp32s3", .os_version = "ntrak-comms",
        .now_ms = mumble_now_ms,
        .on_event = on_mumble_event, .log = on_mumble_log, .log_level = 2,
    };
    int r = mumble_client_create(&client, &mc, transport, udp);      // ~13 KB: lands in PSRAM
    if (r != MUMBLE_OK) { ESP_LOGE(TAG, "mumble client create: %d", r); station_core_on_server_lost(core, r); return; }
    r = mumble_client_connect(client);
    if (r != MUMBLE_OK) { station_core_on_server_lost(core, r); return; }
    client_up = true;
}

static void op_server_disconnect(void *ctx)
{
    (void)ctx;
    if (client) mumble_client_disconnect(client);
    client_up = false;
}

static void op_server_join(void *ctx, const char *channel)
{
    (void)ctx;
    int id = client ? mumble_find_channel(client, channel) : -1;
    if (id < 0 || mumble_join_channel(client, (uint32_t)id) != MUMBLE_OK) station_core_on_join_denied(core);
}

static void op_resolve_channels(void *ctx, const station_config_t *cfg)
{
    (void)ctx;
    bool avail[STATION_BUTTONS];
    for (int i = 0; i < STATION_BUTTONS; i++)
        avail[i] = client && cfg->buttons[i].channel[0] && mumble_find_channel(client, cfg->buttons[i].channel) >= 0;
    station_core_on_channels(core, avail);
}

static void op_mic_enable(void *ctx, bool on) { (void)ctx; mic_open = on; audio_set_mic_muted(!on); }

static void apply_audio_settings(const station_config_t *cfg)
{
    audio_set_volume(cfg->volume);
    audio_set_sidetone_db(cfg->sidetone_db);
    audio_set_bitrate(cfg->bitrate);
}

static void op_config_save(void *ctx, const station_config_t *cfg) { (void)ctx; station_nvs_save(cfg); apply_audio_settings(cfg); }

static void op_publish(void *ctx, const station_evt_t *ev, const station_snapshot_t *snap)
{
    (void)ctx;
    xSemaphoreTake(contracts->snapshot_mutex, portMAX_DELAY);
    memcpy(contracts->snapshot, snap, sizeof *snap);
    xSemaphoreGive(contracts->snapshot_mutex);
    if (xQueueSend(contracts->evt_q, ev, 0) != pdTRUE) ESP_LOGW(TAG, "event queue full, dropped %d", ev->kind);
}

static const station_ops_t ops = {
    .now_ms = now_ms, .wifi_connect = op_wifi_connect, .wifi_scan = op_wifi_scan,
    .server_connect = op_server_connect, .server_disconnect = op_server_disconnect,
    .server_join = op_server_join, .resolve_channels = op_resolve_channels,
    .mic_enable = op_mic_enable, .config_save = op_config_save, .publish = op_publish,
};

// ---------------------------------------------------------------- the task

// Encoded capture from `audio` goes to the server only while the mic is open.
static void bridge_tx(void)
{
    size_t sz;
    audio_packet_t *pkt;
    while ((pkt = xRingbufferReceive(contracts->tx_ring, &sz, 0)) != NULL) {
        if (mic_open && client_up && station_core_snapshot(core)->state == STATION_STATE_READY)
            mumble_send_voice(client, pkt->data, pkt->len, pkt->sequence, pkt->last);
        vRingbufferReturnItem(contracts->tx_ring, pkt);
    }
}

static void station_task(void *arg)
{
    (void)arg;
    station_cmd_t cmd;
    plat_evt_t pe;
    for (;;) {
        while (xQueueReceive(contracts->cmd_q, &cmd, 0) == pdTRUE) station_core_command(core, &cmd);
        while (xQueueReceive(plat_q, &pe, 0) == pdTRUE) {
            switch (pe.kind) {
            case PLAT_WIFI_UP:   station_core_on_wifi_up(core, pe.ip); break;
            case PLAT_WIFI_DOWN: client_up = false; station_core_on_wifi_down(core, pe.failed); break;
            case PLAT_SCAN_DONE: station_core_on_scan(core, scan_buf, scan_n); break;
            }
        }
        if (client_up) mumble_client_poll(client, 20);
        else vTaskDelay(pdMS_TO_TICKS(20));
        bridge_tx();
        station_core_tick(core);
    }
}

// ---------------------------------------------------------------- entry points

esp_err_t station_init(contracts_t *c)
{
    contracts = c;
    c->cmd_q = xQueueCreate(8, sizeof(station_cmd_t));
    c->evt_q = xQueueCreate(16, sizeof(station_evt_t));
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
    apply_audio_settings(&cfg);

    esp_err_t err = wifi_init();
    if (err != ESP_OK) return err;
    transport = station_transport_esp_new();
    udp = station_udp_esp_new();
    if (!transport || !udp) return ESP_ERR_NO_MEM;

    core = station_core_create(&ops, &cfg);      // starts the boot flow: WiFi during the splash
    return core ? ESP_OK : ESP_ERR_NO_MEM;
}

esp_err_t station_start(void)
{
    if (!core) return ESP_ERR_INVALID_STATE;
    BaseType_t ok = xTaskCreatePinnedToCore(station_task, "station", STATION_TASK_STACK, NULL,
                                            STATION_TASK_PRIORITY, NULL, STATION_TASK_CORE);
    return ok == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}
