// The server's syslog lines: RFC 5424 framing, escaping, the unset clock, events.
#include "check.h"
#include "server_core/srv_syslog.h"
#include <string.h>

int main(void)
{
    char m[128], line[256];
    size_t n = 0;
    n = srv_syslog_kv(m, sizeof m, n, "user", "Demo \"1\"");
    n = srv_syslog_kvn(m, sizeof m, n, "session", 7);
    CHECK(!strcmp(m, "user=\"Demo \\\"1\\\"\" session=7"));
    CHECK(n == strlen(m));

    // A value that does not fit is left out whole, never cut mid-escape.
    char small[16];
    size_t k = srv_syslog_kv(small, sizeof small, 0, "a", "b");
    CHECK(!strcmp(small, "a=\"b\""));
    k = srv_syslog_kv(small, sizeof small, k, "long", "0123456789");
    CHECK(k == 5 && !strcmp(small, "a=\"b\""));

    time_t t = 1795644333;                                          // 2026-11-25T22:05:33Z
    n = srv_syslog_line(line, sizeof line, SRV_LOG_NOTICE, "ntrak server", NULL, t, "boot", "version=\"x\"");
    CHECK(!strcmp(line, "<133>1 2026-11-25T22:05:33Z ntrak-server ntrak-server - boot - version=\"x\""));
    CHECK(n == strlen(line));
    srv_syslog_line(line, sizeof line, SRV_LOG_INFO, "", NULL, 1000, NULL, "m");
    CHECK(!strcmp(line, "<134>1 - - ntrak-server - - - m"));    // clock unset, no host, no msgid

    srv_event_t ev = { .kind = SRV_EVT_JOIN, .session = 3, .name = "Demo 1", .channel = "Lobby" };
    srv_syslog_event(line, sizeof line, &ev, "ntrak-server", t);
    CHECK(!strcmp(line, "<133>1 2026-11-25T22:05:33Z ntrak-server ntrak-server - join - user=\"Demo 1\" session=3 channel=\"Lobby\""));
    ev.kind = SRV_EVT_TALK_START; ev.channel = "Lobby/Red";
    srv_syslog_event(line, sizeof line, &ev, "ntrak-server", t);
    CHECK(strstr(line, "<134>1 ") == line && strstr(line, " talk - event=\"start\" user=\"Demo 1\" session=3 channel=\"Lobby/Red\""));
    ev.kind = SRV_EVT_LEAVE; ev.reason = "dropped";
    srv_syslog_event(line, sizeof line, &ev, "ntrak-server", t);
    CHECK(strstr(line, " leave - user=\"Demo 1\" session=3 channel=\"Lobby/Red\" reason=\"dropped\""));

    // Truncation keeps a terminated line.
    char tiny[24];
    n = srv_syslog_line(tiny, sizeof tiny, SRV_LOG_INFO, "h", NULL, t, "x", "a long message");
    CHECK(n == sizeof tiny - 1 && strlen(tiny) == n);
    DONE();
}
