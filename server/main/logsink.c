#include "logsink.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <netdb.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <time.h>
#include "esp_log.h"
#include "esp_netif_sntp.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "net.h"
#include "server_core/srv_syslog.h"

static const char *TAG = "logsink";

#define LINE_MAX_LEN     480        // RFC 5424's floor for what a receiver must accept over UDP
#define QUEUE_DEPTH        8
#define RESOLVE_EVERY_MS (10 * 60 * 1000)

typedef struct { uint16_t n; char s[LINE_MAX_LEN]; } line_t;

static QueueHandle_t q;                         // lines to forward; NULL without a syslog host
static SemaphoreHandle_t ring_lock;
static srv_logring_t ring;
static int fd = -1;                             // bound to 514 when listening; else any port
static char host[64], ntp[64];
static uint16_t port;
static volatile bool synced_flag;
static bool sntp_started;

static void on_sync(struct timeval *tv) { (void)tv; synced_flag = true; }   // lwIP's task: just a flag

static void keep(const char *s, size_t n, uint32_t from_ip)
{
    time_t t = time(NULL);
    xSemaphoreTake(ring_lock, portMAX_DELAY);
    srv_logring_add(&ring, s, n, t >= 1577836800 ? (int64_t)t : 0, (uint32_t)(esp_timer_get_time() / 1000000), from_ip);
    xSemaphoreGive(ring_lock);
}

static void forward(const char *s, size_t n)
{
    if (!q || !n) return;
    line_t *l = malloc(sizeof *l);              // any task, any stack
    if (!l) return;
    if (n > sizeof l->s) n = sizeof l->s;
    memcpy(l->s, s, n);
    l->n = (uint16_t)n;
    if (xQueueSend(q, l, 0) != pdTRUE) ESP_LOGD(TAG, "syslog queue full; line dropped");
    free(l);
}

static void sender_task(void *arg)
{
    (void)arg;
    struct sockaddr_in to = { 0 };
    TickType_t resolved_at = 0;
    bool have = false;
    static line_t l;
    for (;;) {
        if (xQueueReceive(q, &l, portMAX_DELAY) != pdTRUE) continue;
        TickType_t now = xTaskGetTickCount();
        if (!have || now - resolved_at > pdMS_TO_TICKS(RESOLVE_EVERY_MS)) {
            struct addrinfo hints = { .ai_family = AF_INET, .ai_socktype = SOCK_DGRAM }, *res = NULL;
            char ps[8];
            snprintf(ps, sizeof ps, "%u", port);
            if (getaddrinfo(host, ps, &hints, &res) == 0 && res) {
                memcpy(&to, res->ai_addr, sizeof to);
                have = true;
                resolved_at = now;
            } else if (!have) {
                ESP_LOGW(TAG, "cannot resolve syslog host '%s'; line dropped", host);
            }
            if (res) freeaddrinfo(res);
        }
        if (!have) continue;
        char me[16];
        snprintf(me, sizeof me, "%s", net_ip());
        if (me[0] && to.sin_addr.s_addr == inet_addr(me) && to.sin_port == htons(LOGSINK_PORT)) continue;   // not to ourselves
        sendto(fd, l.s, l.n, 0, (struct sockaddr *)&to, sizeof to);
    }
}

// Stations' lines, as they arrive: into the log, and on to the syslog host.
static void receiver_task(void *arg)
{
    (void)arg;
    static char b[LINE_MAX_LEN + 1];
    for (;;) {
        struct sockaddr_in from;
        socklen_t fl = sizeof from;
        int n = recvfrom(fd, b, LINE_MAX_LEN, 0, (struct sockaddr *)&from, &fl);
        if (n <= 0) { vTaskDelay(pdMS_TO_TICKS(100)); continue; }
        keep(b, (size_t)n, ntohl(from.sin_addr.s_addr));
        forward(b, (size_t)n);
    }
}

void logsink_start(const server_config_t *c)
{
    ring_lock = xSemaphoreCreateMutex();
    srv_logring_init(&ring);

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
    if (!c->syslog_listen && !host[0]) return;               // neither receiving nor sending: no socket

    fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (fd < 0) { ESP_LOGE(TAG, "no socket for syslog"); return; }
    if (c->syslog_listen) {
        struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(LOGSINK_PORT), .sin_addr.s_addr = htonl(INADDR_ANY) };
        if (bind(fd, (struct sockaddr *)&a, sizeof a) == 0 &&
            xTaskCreate(receiver_task, "syslog-rx", 3072, NULL, 1, NULL) == pdPASS)
            ESP_LOGI(TAG, "accepting stations' syslog on UDP %d", LOGSINK_PORT);
        else ESP_LOGE(TAG, "cannot receive syslog on %d: errno %d", LOGSINK_PORT, errno);
    }
    if (!host[0]) return;
    q = xQueueCreate(QUEUE_DEPTH, sizeof(line_t));
    if (!q || xTaskCreate(sender_task, "syslog", 3072, NULL, 1, NULL) != pdPASS) {
        ESP_LOGE(TAG, "no memory for the syslog sender");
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

void logsink_event(const srv_event_t *ev)
{
    static char line[300];                           // the core's lock serialises callers
    size_t n = srv_syslog_event(line, sizeof line, ev, LOGSINK_HOST, time(NULL));
    keep(line, n, 0);
    forward(line, n);
}

void logsink_line(int severity, const char *msgid, const char *msg)
{
    char *line = malloc(300);                        // any task: not the shared buffer
    if (!line) return;
    size_t n = srv_syslog_line(line, 300, severity, LOGSINK_HOST, NULL, time(NULL), msgid, msg);
    keep(line, n, 0);
    forward(line, n);
    free(line);
}

void logsink_log_range(uint32_t *first, uint32_t *next)
{
    xSemaphoreTake(ring_lock, portMAX_DELAY);
    *first = srv_logring_first(&ring);
    *next = srv_logring_next(&ring);
    xSemaphoreGive(ring_lock);
}

bool logsink_log_get(uint32_t seq, srv_log_entry_t *out)
{
    xSemaphoreTake(ring_lock, portMAX_DELAY);
    bool ok = srv_logring_get(&ring, seq, out);
    xSemaphoreGive(ring_lock);
    return ok;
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
