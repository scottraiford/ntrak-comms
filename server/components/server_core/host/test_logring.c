// The page's event log: numbering, wrap-around, trimming and cleaning lines.
#include "check.h"
#include "server_core/srv_logring.h"
#include <stdio.h>
#include <string.h>

static srv_logring_t r;
static srv_log_entry_t entries[SRV_LOG_ENTRIES];

int main(void)
{
    srv_log_entry_t e;
    srv_logring_init(&r, entries, SRV_LOG_ENTRIES);
    CHECK(srv_logring_cap(&r) == SRV_LOG_ENTRIES);
    CHECK(srv_logring_first(&r) == 1 && srv_logring_next(&r) == 1);
    CHECK(!srv_logring_get(&r, 1, &e) && !srv_logring_get(&r, 0, &e));

    srv_logring_add(&r, "first\r\n", 7, 1795644333, 12, 0);
    srv_logring_add(&r, "", 0, 0, 13, 0);                           // empty: not kept
    srv_logring_add(&r, "\n", 1, 0, 13, 0);
    srv_logring_add(&r, "tab\there\x01", 9, 0, 14, 0x0a000005);
    CHECK(srv_logring_next(&r) == 3);
    CHECK(srv_logring_get(&r, 1, &e) && e.seq == 1 && !strcmp(e.text, "first") && e.time == 1795644333 && e.uptime_s == 12);
    CHECK(srv_logring_get(&r, 2, &e) && !strcmp(e.text, "tab here ") && e.from_ip == 0x0a000005);
    CHECK(!srv_logring_get(&r, 3, &e));

    char big[400];
    memset(big, 'x', sizeof big);
    srv_logring_add(&r, big, sizeof big, 0, 15, 0);
    CHECK(srv_logring_get(&r, 3, &e) && strlen(e.text) == SRV_LOG_TEXT - 1);

    // Past the capacity: the oldest go, numbering carries on.
    for (int i = 0; i < 2 * SRV_LOG_ENTRIES; i++) {
        char line[16];
        int n = snprintf(line, sizeof line, "line %d", i);
        srv_logring_add(&r, line, (size_t)n, 0, 20, 0);
    }
    uint32_t next = srv_logring_next(&r), first = srv_logring_first(&r);
    CHECK(next == 4 + 2 * SRV_LOG_ENTRIES);
    CHECK(next - first == SRV_LOG_ENTRIES);
    CHECK(!srv_logring_get(&r, first - 1, &e));
    CHECK(srv_logring_get(&r, first, &e) && e.seq == first);
    CHECK(srv_logring_get(&r, next - 1, &e) && !strcmp(e.text, "line 127"));
    int held = 0;
    for (uint32_t s = first; s < next; s++) held += srv_logring_get(&r, s, &e);
    CHECK(held == SRV_LOG_ENTRIES);

    // Another capacity: the owner's choice.
    static srv_log_entry_t three[3];
    srv_logring_t r3;
    srv_logring_init(&r3, three, 3);
    for (int i = 0; i < 5; i++) srv_logring_add(&r3, "x", 1, 0, 1, 0);
    CHECK(srv_logring_first(&r3) == 3 && srv_logring_next(&r3) == 6 && !srv_logring_get(&r3, 2, &e) && srv_logring_get(&r3, 3, &e));
    DONE();
}
