#pragma once

// The page's event log (docs/server.md, "The log"): the last `cap` syslog
// lines, the server's own and those stations send it, numbered so the page can
// ask for "everything after N". The owner supplies the entries, so a board with
// PSRAM can keep many more than SRV_LOG_ENTRIES. Platform-free and not
// thread-safe: the device glue holds a mutex around every call.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define SRV_LOG_ENTRIES 64           // the default: what a board without PSRAM keeps
#define SRV_LOG_TEXT   200          // a longer line is cut; control characters become spaces

typedef struct {
    uint32_t seq;                   // 1, 2, 3 ... ; 0: empty slot
    int64_t  time;                  // when it arrived (epoch s), 0 while the clock is unset
    uint32_t uptime_s;              // when it arrived, by the server's uptime
    uint32_t from_ip;               // the sender (host order); 0 for the server's own lines
    char     text[SRV_LOG_TEXT];
} srv_log_entry_t;

typedef struct {
    srv_log_entry_t *e;
    uint32_t cap;
    uint32_t next;                  // the seq the next line gets
} srv_logring_t;

void     srv_logring_init(srv_logring_t *r, srv_log_entry_t *entries, uint32_t cap);
uint32_t srv_logring_cap(const srv_logring_t *r);
void     srv_logring_add(srv_logring_t *r, const char *text, size_t n, int64_t time, uint32_t uptime_s, uint32_t from_ip);
uint32_t srv_logring_first(const srv_logring_t *r);     // the oldest seq still held (== next when empty)
uint32_t srv_logring_next(const srv_logring_t *r);
bool     srv_logring_get(const srv_logring_t *r, uint32_t seq, srv_log_entry_t *out);
