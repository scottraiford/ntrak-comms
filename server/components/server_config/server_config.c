#include "server_config/server_config.h"

#include <stdio.h>
#include <string.h>

#define F(member) offsetof(server_config_t, member), sizeof(((server_config_t *)0)->member)

static const char *const off_on[] = { "Off", "On" };
static const char *const antennas[] = { "Automatic", "Built-in", "External" };   // net.h NET_ANT_*

static const scf_group_t groups[] = {
    { "wifi",     "WiFi", false },
    { "server",   "Server", false },
    { "channels", "Channels", true },   // the "On the air" card: add, rename, remove (server/main/web.c)
    { "system",   "System", false },
    { "tailscale", "Tailscale", false },
};

#define CH(n) { "ch" #n, "Channel " #n, "channels", n == 1 ? "Under Lobby: a station's button names it Lobby/<name>. Empty leaves it out." : NULL, \
                SCF_TEXT, 0, 0, SRV_NAME_MAX - 1, NULL, 0, "chans", "c" #n, 's', F(sub[n - 1]), 0 }

#define TOKEN(n) { "ch" #n "_token", "Channel " #n " access token", "channels", NULL, \
                  SCF_PASSWORD, 0, 0, SRV_TOKEN_MAX - 1, NULL, 0, "chans", "t" #n, 's', F(sub_token[n - 1]), 0 }   /* a secret: never in /api/config */

static const scf_field_t fields[] = {
    { "wifi_ssid", "Network", "wifi", "Without one, the server opens its own network, ntrak-server-XXXX, with this page at 192.168.4.1.",
      SCF_SSID, 0, 0, 32, NULL, 0, "wifi", "ssid", 's', F(wifi_ssid), SCF_CAP_WIFI },
    { "wifi_psk", "Password", "wifi", NULL,
      SCF_PASSWORD, 0, 0, 63, NULL, 0, "wifi", "psk", 's', F(wifi_psk), SCF_CAP_WIFI },
    { "antenna", "Antenna", "wifi", "Automatic uses the external antenna only when it is clearly stronger.",
      SCF_CHOICE, 0, 2, 0, antennas, 3, "wifi", "ant", 'b', F(antenna), SCF_CAP_WIFI },

    { "welcome", "Welcome text", "server", "Shown to desktop Mumble clients when they connect.",
      SCF_TEXT, 0, 0, SRV_WELCOME_MAX - 1, NULL, 0, "server", "welcome", 's', F(welcome), 0 },
    { "admin_password", "Admin password", "server", "Needed to make changes on this page. Mumble clients that give it as the server password are marked admin. Forgot it? For ten minutes after a reset, the page needs none.",
      SCF_PASSWORD, 0, 0, SRV_PASSWORD_MAX - 1, NULL, 0, "server", "admin_pw", 's', F(admin_password), 0 },
    { "max_users", "Maximum users", "server", "Stations and desktop clients together.",
      SCF_NUMBER, 1, 0, 0, NULL, 0, "server", "max_users", 'h', F(max_users), 0 },
    { "max_bitrate", "Maximum bitrate", "server", "Per user, in kbps, including about 20 kbps of packet overhead.",
      SCF_NUMBER, 8, 144, 0, NULL, 0, "server", "max_kbps", 'h', F(max_bitrate_kbps), 0 },
    { "lobby_hears_all", "Lobby hears all channels", "server", "Everyone in Lobby also hears the channels under it.",
      SCF_CHOICE, 0, 1, 0, off_on, 2, "server", "lobby_all", 'b', F(lobby_hears_all), 0 },

    { "root", "Server name", "channels", "The root channel. Stations' channel paths do not include it.",
      SCF_TEXT, 0, 0, SRV_NAME_MAX - 1, NULL, 0, "chans", "root", 's', F(root), 0 },
    { "lobby", "Lobby", "channels", "Where users arrive; the channels below sit under it.",
      SCF_TEXT, 0, 0, SRV_NAME_MAX - 1, NULL, 0, "chans", "lobby", 's', F(lobby), 0 },
    CH(1), CH(2), CH(3), CH(4), CH(5), CH(6), CH(7), CH(8),
    TOKEN(1), TOKEN(2), TOKEN(3), TOKEN(4), TOKEN(5), TOKEN(6), TOKEN(7), TOKEN(8),

    { "ntp_server", "Time server", "system", "Used when the network does not name one.",
      SCF_TEXT, 0, 0, 63, NULL, 0, "system", "ntp", 's', F(ntp_server), 0 },
    { "timezone", "Time zone", "system", "POSIX format, e.g. EST5EDT,M3.2.0,M11.1.0",
      SCF_TEXT, 0, 0, 47, NULL, 0, "system", "tz", 's', F(timezone), 0 },
    { "syslog_host", "Syslog host", "system", "Where to send the log over UDP; empty for none.",
      SCF_TEXT, 0, 0, 63, NULL, 0, "system", "syslog", 's', F(syslog_host), 0 },
    { "syslog_port", "Syslog port", "system", NULL,
      SCF_NUMBER, 1, 65535, 0, NULL, 0, "system", "syslog_port", 'h', F(syslog_port), 0 },
    { "syslog_listen", "Accept syslog from stations", "system", "Stations' syslog (UDP 514) shows in this page's log and goes on to the syslog host.",
      SCF_CHOICE, 0, 1, 0, off_on, 2, "system", "syslog_rx", 'b', F(syslog_listen), 0 },
    { "led", "Status light", "system", "Breathes while running, glows while someone talks, blinks without WiFi.",
      SCF_CHOICE, 0, 1, 0, off_on, 2, "system", "led", 'b', F(led), SCF_CAP_LED },

    { "ts_key", "Auth key", "tailscale", "From the Tailscale admin console (Settings, Keys). Turn off key expiry for this device there.",
      SCF_PASSWORD, 0, 0, 127, NULL, 0, "tailscale", "key", 's', F(ts_key), SCF_CAP_TAILSCALE },
    { "ts_name", "Device name", "tailscale", "How the server appears on the tailnet.",
      SCF_TEXT, 0, 0, 63, NULL, 0, "tailscale", "name", 's', F(ts_name), SCF_CAP_TAILSCALE },
};

_Static_assert(SRV_SUBCHANNELS_MAX == 8, "the channel rows above are CH(1)..CH(8)");

const scf_group_t *server_config_groups(size_t *n) { *n = sizeof groups / sizeof groups[0]; return groups; }
const scf_field_t *server_config_fields(size_t *n) { *n = sizeof fields / sizeof fields[0]; return fields; }

bool server_config_shown(const scf_field_t *f, unsigned caps) { return !f->caps || (f->caps & caps); }

bool server_config_group_shown(const scf_group_t *g, unsigned caps)
{
    for (size_t i = 0; i < sizeof fields / sizeof fields[0]; i++)
        if (!strcmp(fields[i].group, g->id) && server_config_shown(&fields[i], caps)) return true;
    return false;
}

const scf_field_t *server_config_field(const char *key)
{
    for (size_t i = 0; i < sizeof fields / sizeof fields[0]; i++) if (!strcmp(fields[i].key, key)) return &fields[i];
    return NULL;
}

void server_config_defaults(server_config_t *c, uint16_t max_users_limit)
{
    srv_cfg_t d;
    srv_cfg_defaults(&d);
    memset(c, 0, sizeof *c);
    snprintf(c->welcome, sizeof c->welcome, "%s", "ntrak-server");
    c->max_users = d.max_users < max_users_limit ? d.max_users : max_users_limit;
    c->lobby_hears_all = d.lobby_hears_all;
    c->max_bitrate_kbps = (uint16_t)(d.max_bandwidth / 1000);
    snprintf(c->root, sizeof c->root, "%s", d.root);
    snprintf(c->lobby, sizeof c->lobby, "%s", d.lobby);
    for (int i = 0; i < SRV_SUBCHANNELS_MAX; i++) snprintf(c->sub[i], sizeof c->sub[i], "%s", d.sub[i]);
    snprintf(c->ntp_server, sizeof c->ntp_server, "%s", "pool.ntp.org");
    snprintf(c->timezone, sizeof c->timezone, "%s", "EST5EDT,M3.2.0,M11.1.0");
    c->syslog_port = 514;
    c->syslog_listen = 1;
    c->led = 1;
    snprintf(c->ts_name, sizeof c->ts_name, "%s", "ntrak-server");
}

const char *server_config_str(const server_config_t *c, const scf_field_t *f)
{
    return f->type == 's' ? (const char *)c + f->off : NULL;
}

int server_config_int(const server_config_t *c, const scf_field_t *f)
{
    const uint8_t *p = (const uint8_t *)c + f->off;
    if (f->type == 'h') { uint16_t v; memcpy(&v, p, sizeof v); return v; }
    if (f->type == 'b') return *p;
    return 0;
}

static bool printable(const char *s)
{
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) if (*p < 0x20 || *p == 0x7f) return false;
    return true;
}

const char *server_config_set_str(server_config_t *c, const scf_field_t *f, const char *v)
{
    if (f->type != 's') return "not a text setting";
    if (strlen(v) > (size_t)f->max_len) return "too long";
    if (!printable(v)) return "control characters are not allowed";
    if (f->kind == SCF_PASSWORD && !v[0]) return NULL;          // empty keeps the current password
    snprintf((char *)c + f->off, f->size, "%s", v);
    return NULL;
}

const char *server_config_clear(server_config_t *c, const scf_field_t *f)
{
    if (f->kind != SCF_PASSWORD) return "only a password can be removed";
    memset((char *)c + f->off, 0, f->size);
    return NULL;
}

const char *server_config_set_int(server_config_t *c, const scf_field_t *f, long v, uint16_t max_users_limit)
{
    long lo = f->min, hi = f->max;
    if (f->kind == SCF_CHOICE) { lo = 0; hi = f->n_choices - 1; }
    if (!strcmp(f->key, "max_users")) hi = max_users_limit;
    if (v < lo || v > hi) return "out of range";
    uint8_t *p = (uint8_t *)c + f->off;
    if (f->type == 'h') { uint16_t x = (uint16_t)v; memcpy(p, &x, sizeof x); }
    else if (f->type == 'b') *p = (uint8_t)v;
    else return "not a number setting";
    return NULL;
}

const char *server_config_check(const server_config_t *c)
{
    if (!c->root[0]) return "Server name: needed";
    if (!c->lobby[0]) return "Lobby: needed";
    const char *names[2 + SRV_SUBCHANNELS_MAX];
    int n = 0;
    names[n++] = c->root;
    names[n++] = c->lobby;
    for (int i = 0; i < SRV_SUBCHANNELS_MAX; i++) if (c->sub[i][0]) names[n++] = c->sub[i];
    for (int i = 0; i < n; i++)
        if (strchr(names[i], '/')) return "Channel names cannot contain '/': stations use it in paths";
    for (int i = 0; i < SRV_SUBCHANNELS_MAX; i++)
        if (strchr(c->sub_token[i], ',')) return "An access token cannot contain ',': lists of them are written with commas";
    for (int i = 2; i < n; i++) {                       // the root's name is in no path, so it may repeat
        if (!strcmp(names[i], c->lobby)) return "A channel under Lobby has Lobby's name";
        for (int k = i + 1; k < n; k++)
            if (!strcmp(names[i], names[k])) return "Two channels under Lobby have the same name";
    }
    return NULL;
}

void server_config_to_srv(const server_config_t *c, srv_cfg_t *out)
{
    srv_cfg_defaults(out);
    snprintf(out->root, sizeof out->root, "%s", c->root);
    snprintf(out->lobby, sizeof out->lobby, "%s", c->lobby);
    for (int i = 0; i < SRV_SUBCHANNELS_MAX; i++) {
        snprintf(out->sub[i], sizeof out->sub[i], "%s", c->sub[i]);
        snprintf(out->sub_token[i], sizeof out->sub_token[i], "%s", c->sub_token[i]);
    }
    out->lobby_hears_all = c->lobby_hears_all != 0;
    out->max_users = c->max_users;
    out->max_bandwidth = (uint32_t)c->max_bitrate_kbps * 1000;
    snprintf(out->welcome, sizeof out->welcome, "%s", c->welcome);
    snprintf(out->admin_password, sizeof out->admin_password, "%s", c->admin_password);
}
