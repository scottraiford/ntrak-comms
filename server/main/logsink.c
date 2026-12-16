#include "logsink.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <netdb.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <time.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_netif_sntp.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "board.h"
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
static QueueHandle_t capq;                      // console lines, formatted, waiting for capture_task
static vprintf_like_t console;                  // the console's own writer, still used for the serial port
static volatile uint32_t cap_dropped;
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

// ---------------------------------------------------------------- the console's lines

#define CAP_TEXT  240
#define CAP_DEPTH  32

// Any task, at any stack depth - some that log have little to spare - so this
// only formats into a buffer and queues it: no parsing, locks or sockets here.
// The console write runs first, so a line reaches the serial port whatever
// happens next.
static int capture(const char *fmt, va_list ap)
{
    static __thread bool busy;                  // a log line from inside this function
    va_list ap2;
    va_copy(ap2, ap);
    int r = console(fmt, ap);
    if (!busy) {
        busy = true;
        char *b = malloc(CAP_TEXT);
        if (b) {
            vsnprintf(b, CAP_TEXT, fmt, ap2);
            if (xQueueSend(capq, &b, 0) != pdTRUE) { free(b); cap_dropped++; }
        }
        busy = false;
    }
    va_end(ap2);
    return r;
}

// "\033[0;33mW (1234) tag: text\033[0m\n" -> severity, tag, text. Lines that are
// not one ESP_LOGx line (partial writes, hex dumps, debug levels) are skipped.
static bool parse_console(char *b, int *sev, char **tag, char **text)
{
    char *w = b;                                    // drop colour sequences, in place
    for (char *r = b; *r; r++) {
        if (*r == 0x1b && r[1] == '[') { r += 2; while (*r && *r != 'm') r++; if (!*r) break; continue; }
        *w++ = *r;
    }
    *w = 0;
    while (w > b && (w[-1] == '\n' || w[-1] == '\r' || w[-1] == ' ')) *--w = 0;
    switch (b[0]) {
    case 'E': *sev = SRV_LOG_ERR; break;
    case 'W': *sev = SRV_LOG_WARNING; break;
    case 'I': *sev = SRV_LOG_INFO; break;
    default:  return false;
    }
    if (b[1] != ' ' || b[2] != '(') return false;
    char *p = strchr(b + 3, ')');
    if (!p || p[1] != ' ') return false;
    *tag = p + 2;
    char *colon = strchr(*tag, ':');
    if (!colon || colon == *tag) return false;
    *colon = 0;
    for (char *t = *tag; *t; t++) if (*t <= ' ' || *t > '~') *t = '_';     // an RFC 5424 MSGID
    if (colon - *tag > 32) (*tag)[32] = 0;
    *text = colon + 1 + (colon[1] == ' ');
    return **text != 0;
}

static void capture_task(void *arg)
{
    (void)arg;
    static char line[300];
    uint32_t told = 0;
    for (;;) {
        char *b;
        if (xQueueReceive(capq, &b, portMAX_DELAY) != pdTRUE) continue;
        int sev;
        char *tag, *text;
        if (parse_console(b, &sev, &tag, &text) && strcmp(tag, "event")) {
            size_t n = srv_syslog_line(line, sizeof line, sev, LOGSINK_HOST, NULL, time(NULL), tag, text);
            keep(line, n, 0);
            forward(line, n);
        }
        free(b);
        uint32_t d = cap_dropped;
        if (d != told) {                            // a burst outran this task: say how much is missing
            char m[48];
            snprintf(m, sizeof m, "dropped=%lu", (unsigned long)(d - told));
            size_t n = srv_syslog_line(line, sizeof line, SRV_LOG_WARNING, LOGSINK_HOST, NULL, time(NULL), "log", m);
            keep(line, n, 0);
            forward(line, n);
            told = d;
        }
    }
}

void logsink_init(void)
{
    ring_lock = xSemaphoreCreateMutex();
#if BOARD_LOG_LINES > SRV_LOG_ENTRIES
    srv_log_entry_t *e = heap_caps_calloc(BOARD_LOG_LINES, sizeof *e, MALLOC_CAP_SPIRAM);
    if (e) srv_logring_init(&ring, e, BOARD_LOG_LINES);
    else
#endif
    {
        static srv_log_entry_t small[SRV_LOG_ENTRIES];
        srv_logring_init(&ring, small, SRV_LOG_ENTRIES);
    }
    capq = xQueueCreate(CAP_DEPTH, sizeof(char *));
    if (!capq || xTaskCreate(capture_task, "logcap", 3072, NULL, 2, NULL) != pdPASS) {
        ESP_LOGE(TAG, "no memory to copy console lines into the log");
        return;
    }
    console = esp_log_set_vprintf(capture);
}

// ---------------------------------------------------------------- stations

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
    sc.ip_event_to_renew = BOARD_ETHERNET ? IP_EVENT_ETH_GOT_IP : IP_EVENT_STA_GOT_IP;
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

uint32_t logsink_log_lines(void) { return srv_logring_cap(&ring); }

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
