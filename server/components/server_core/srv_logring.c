#include "server_core/srv_logring.h"
#include <string.h>

void srv_logring_init(srv_logring_t *r, srv_log_entry_t *entries, uint32_t cap)
{
    memset(entries, 0, cap * sizeof *entries);
    *r = (srv_logring_t){ .e = entries, .cap = cap, .next = 1 };
}

uint32_t srv_logring_cap(const srv_logring_t *r) { return r->cap; }

void srv_logring_add(srv_logring_t *r, const char *text, size_t n, int64_t time, uint32_t uptime_s, uint32_t from_ip)
{
    while (n && (text[n - 1] == '\n' || text[n - 1] == '\r' || text[n - 1] == 0)) n--;   // syslog senders add these
    if (!n) return;
    srv_log_entry_t *e = &r->e[r->next % r->cap];
    e->seq = r->next++;
    e->time = time;
    e->uptime_s = uptime_s;
    e->from_ip = from_ip;
    if (n > SRV_LOG_TEXT - 1) n = SRV_LOG_TEXT - 1;
    for (size_t i = 0; i < n; i++) {
        unsigned char c = (unsigned char)text[i];
        e->text[i] = c < 0x20 || c == 0x7f ? ' ' : (char)c;
    }
    e->text[n] = 0;
}

uint32_t srv_logring_next(const srv_logring_t *r) { return r->next; }

uint32_t srv_logring_first(const srv_logring_t *r)
{
    return r->next > r->cap ? r->next - r->cap : 1;
}

bool srv_logring_get(const srv_logring_t *r, uint32_t seq, srv_log_entry_t *out)
{
    if (seq < srv_logring_first(r) || seq >= r->next) return false;
    const srv_log_entry_t *e = &r->e[seq % r->cap];
    if (e->seq != seq) return false;
    *out = *e;
    return true;
}
