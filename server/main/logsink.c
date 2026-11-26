#include "logsink.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <netdb.h>
#include <time.h>
#include "esp_log.h"
#include "esp_netif_sntp.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "server_core/srv_syslog.h"

static const char *TAG = "logsink";

#define LINE_MAX_LEN 300
#define QUEUE_DEPTH    8
#define RESOLVE_EVERY_MS (10 * 60 * 1000)

typedef struct { uint16_t n; char s[LINE_MAX_LEN]; } line_t;

static QueueHandle_t q;
static char host[64], ntp[64];
static uint16_t port;
static volatile bool synced_flag;
static bool sntp_started;

static void on_sync(struct timeval *tv) { (void)tv; synced_flag = true; }   // lwIP's task: just a flag

static void sender_task(void *arg)
{
    (void)arg;
    int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    struct sockaddr_storage to;
    socklen_t tolen = 0;
    TickType_t resolved_at = 0;
    static line_t l;
    for (;;) {
        if (xQueueReceive(q, &l, portMAX_DELAY) != pdTRUE) continue;
        TickType_t now = xTaskGetTickCount();
        if (!tolen || now - resolved_at > pdMS_TO_TICKS(RESOLVE_EVERY_MS)) {
            struct addrinfo hints = { .ai_family = AF_INET, .ai_socktype = SOCK_DGRAM }, *res = NULL;
            char ps[8];
            snprintf(ps, sizeof ps, "%u", port);
            if (getaddrinfo(host, ps, &hints, &res) == 0 && res) {
                memcpy(&to, res->ai_addr, res->ai_addrlen);
                tolen = res->ai_addrlen;
                resolved_at = now;
            } else if (!tolen) {
                ESP_LOGW(TAG, "cannot resolve syslog host '%s'; line dropped", host);
            }
            if (res) freeaddrinfo(res);
        }
        if (tolen && fd >= 0) sendto(fd, l.s, l.n, 0, (struct sockaddr *)&to, tolen);
    }
}

void logsink_start(const server_config_t *c)
{
    setenv("TZ", c->timezone[0] ? c->timezone : "UTC0", 1);
    tzset();
    snprintf(ntp, sizeof ntp, "%s", c->ntp_server[0] ? c->ntp_server : "pool.ntp.org");
    // DHCP's server (option 42) takes slot 0 when offered; the configured one sits in slot 1,
    // and also in slot 0 until DHCP overwrites it.
    esp_sntp_config_t sc = ESP_NETIF_SNTP_DEFAULT_CONFIG_MULTIPLE(2, ESP_SNTP_SERVER_LIST(ntp, ntp));
    sc.start = false;
    sc.smooth_sync = true;
    sc.server_from_dhcp = true;
    sc.renew_servers_after_new_IP = true;
    sc.index_of_first_server = 1;
    sc.ip_event_to_renew = IP_EVENT_STA_GOT_IP;
    sc.sync_cb = on_sync;
    esp_netif_sntp_init(&sc);

    snprintf(host, sizeof host, "%s", c->syslog_host);
    port = c->syslog_port ? c->syslog_port : 514;
    if (!host[0]) return;
    q = xQueueCreate(QUEUE_DEPTH, sizeof(line_t));
    if (!q || xTaskCreate(sender_task, "syslog", 3072, NULL, 1, NULL) != pdPASS) {
        ESP_LOGE(TAG, "no memory for syslog");
        q = NULL;
        return;
    }
    ESP_LOGI(TAG, "syslog to %s:%u", host, port);
}

void logsink_net_up(void)
{
    if (sntp_started) return;
    sntp_started = true;
    esp_netif_sntp_start();
}

static void enqueue(line_t *l)
{
    if (q && l->n && xQueueSend(q, l, 0) != pdTRUE) ESP_LOGD(TAG, "syslog queue full; line dropped");
}

void logsink_event(const srv_event_t *ev)
{
    if (!q) return;
    static line_t l;                                 // the core's lock serialises callers
    l.n = (uint16_t)srv_syslog_event(l.s, sizeof l.s, ev, LOGSINK_HOST, time(NULL));
    enqueue(&l);
}

void logsink_line(int severity, const char *msgid, const char *msg)
{
    if (!q) return;
    line_t *l = malloc(sizeof *l);                   // any task: not the shared buffer
    if (!l) return;
    l->n = (uint16_t)srv_syslog_line(l->s, sizeof l->s, severity, LOGSINK_HOST, NULL, time(NULL), msgid, msg);
    enqueue(l);
    free(l);
}

bool logsink_clock(char *buf, size_t cap)
{
    time_t t = time(NULL);
    if (t < 1577836800) return false;                // before 2020: never set
    struct tm tm;
    localtime_r(&t, &tm);
    strftime(buf, cap, "%Y-%m-%d %H:%M:%S %Z", &tm);
    return true;
}

bool logsink_time_synced(void)
{
    if (!synced_flag) return false;
    synced_flag = false;
    return true;
}
