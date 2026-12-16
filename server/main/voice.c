#include "voice.h"
#include "control.h"

#include <errno.h>
#include <string.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "voice";
static int ufd = -1;

// Load, logged every 5 s while the voice task is at least 20 % busy or a send
// failed: packets in and out, failures, and where the task's time goes (all of
// it under the core lock).
static struct { uint32_t in, out, err, err_mem; int64_t core_us, send_us, since; } ld;

static void load_report(int64_t now)
{
    int64_t span = now - ld.since;
    if (span < 5000000) return;
    unsigned busy = (unsigned)(ld.core_us * 100 / span);
    if (ld.err || busy >= 20) {                       // quiet while the load is light
        char m[200];
        snprintf(m, sizeof m, "event=\"load\" in=%u out=%u per_s=%u errors=%u no_memory=%u busy_pct=%u send_us=%u other_us=%u",
                 (unsigned)ld.in, (unsigned)ld.out, (unsigned)(ld.out * 1000000LL / span), (unsigned)ld.err, (unsigned)ld.err_mem,
                 busy, ld.out ? (unsigned)(ld.send_us / ld.out) : 0,
                 ld.out ? (unsigned)((ld.core_us - ld.send_us) / ld.out) : 0);
        ESP_LOGI(TAG, "%s", m);
    }
    memset(&ld, 0, sizeof ld);
    ld.since = now;
}

static void voice_task(void *arg)
{
    (void)arg;
    static uint8_t buf[1500];
    for (;;) {
        struct sockaddr_in from;
        socklen_t fl = sizeof from;
        int n = recvfrom(ufd, buf, sizeof buf, 0, (struct sockaddr *)&from, &fl);
        if (n <= 0) { if (n < 0) vTaskDelay(pdMS_TO_TICKS(10)); continue; }
        srv_addr_t a = { .ip = ntohl(from.sin_addr.s_addr), .port = ntohs(from.sin_port) };
        core_lock();
        int64_t t0 = esp_timer_get_time();
        srv_udp(control_core(), &a, buf, (size_t)n);
        int64_t t1 = esp_timer_get_time();
        ld.in++;
        ld.core_us += t1 - t0;
        load_report(t1);
        core_unlock();
    }
}

int voice_send(const srv_addr_t *to, const void *buf, size_t len)
{
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(to->port), .sin_addr.s_addr = htonl(to->ip) };
    int64_t t0 = esp_timer_get_time();
    int r = sendto(ufd, buf, len, 0, (struct sockaddr *)&a, sizeof a);
    ld.send_us += esp_timer_get_time() - t0;
    ld.out++;
    if (r < 0) { ld.err++; if (errno == ENOMEM) ld.err_mem++; }
    return r < 0 ? -1 : 0;
}

esp_err_t voice_start(uint16_t port)
{
    ufd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(port), .sin_addr.s_addr = htonl(INADDR_ANY) };
    if (ufd < 0 || bind(ufd, (struct sockaddr *)&a, sizeof a)) {
        ESP_LOGE(TAG, "cannot bind UDP %u: errno %d", port, errno);
        return ESP_FAIL;
    }
    return xTaskCreate(voice_task, "voice", VOICE_TASK_STACK, NULL, VOICE_TASK_PRIO, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}
