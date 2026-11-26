#include "voice.h"
#include "control.h"

#include <errno.h>
#include <string.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "voice";
static int ufd = -1;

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
        srv_udp(control_core(), &a, buf, (size_t)n);
        core_unlock();
    }
}

int voice_send(const srv_addr_t *to, const void *buf, size_t len)
{
    struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(to->port), .sin_addr.s_addr = htonl(to->ip) };
    return sendto(ufd, buf, len, 0, (struct sockaddr *)&a, sizeof a) < 0 ? -1 : 0;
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
