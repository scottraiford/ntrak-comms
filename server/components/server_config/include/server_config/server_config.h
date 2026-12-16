#pragma once

// The server's configuration, described once (docs/server.md, "Milestone 3"):
// every field's key, label, group, kind, limits, help and NVS location is a row
// in server_config.c. The web page renders from it, the device loads and saves
// NVS from it, tools/server_provision.py writes the same namespaces and keys,
// and test_config checks it. A new setting is a struct member and a row.
// Platform-free; changes take effect when the server restarts.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "server_core/server.h"

typedef enum { SCF_TEXT, SCF_PASSWORD, SCF_NUMBER, SCF_SSID, SCF_CHOICE } scf_kind_t;

// What a board has, for the rows that only make sense on some boards.
#define SCF_CAP_WIFI       0x01      // a WiFi radio: network, password, antenna
#define SCF_CAP_LED        0x02      // a status light
#define SCF_CAP_TAILSCALE  0x04      // a Tailscale client

typedef struct {
    const char *key, *label, *group, *help;
    scf_kind_t  kind;
    int         min, max;            // NUMBER; CHOICE is 0 .. n_choices - 1
    int         max_len;             // TEXT, PASSWORD, SSID: bytes
    const char *const *choices;
    int         n_choices;
    const char *ns, *nvs_key;        // where NVS keeps it
    char        type;                // 's' string, 'h' uint16, 'b' uint8
    size_t      off, size;           // in server_config_t
    unsigned    caps;                // SCF_CAP_* the row needs; 0 everywhere
} scf_field_t;

typedef struct {
    const char *id, *title;
    bool        live;                // edited while running elsewhere on the page, not on the settings form;
                                     // still defaults, NVS and server.csv through the table
} scf_group_t;

typedef struct {
    char     wifi_ssid[33];
    char     wifi_psk[64];
    uint8_t  antenna;                // 0 automatic, 1 built-in, 2 external (U.FL)
    char     welcome[SRV_WELCOME_MAX];
    uint16_t max_users;
    uint16_t max_bitrate_kbps;       // per user, packet overhead included: ServerSync's max_bandwidth / 1000
    uint8_t  lobby_hears_all;        // 0 off, 1 on
    char     root[SRV_NAME_MAX];
    char     lobby[SRV_NAME_MAX];
    char     sub[SRV_SUBCHANNELS_MAX][SRV_NAME_MAX];
    char     sub_token[SRV_SUBCHANNELS_MAX][SRV_TOKEN_MAX];   // each channel's access token; empty: open to all
    char     ntp_server[64];
    char     timezone[48];           // POSIX TZ
    char     syslog_host[64];        // empty: no syslog
    uint16_t syslog_port;
    uint8_t  syslog_listen;          // 0 off, 1 on: accept stations' syslog on UDP 514
    uint8_t  led;                    // 0 off, 1 on
    char     ts_key[128];            // Tailscale auth key; empty: sign in from the page
    char     ts_name[64];            // the device's name on the tailnet
    char     admin_password[SRV_PASSWORD_MAX];   // the page's changes need it; Mumble clients presenting it are admin; empty: none
} server_config_t;

void server_config_defaults(server_config_t *c, uint16_t max_users_limit);

const scf_group_t *server_config_groups(size_t *n);
const scf_field_t *server_config_fields(size_t *n);
const scf_field_t *server_config_field(const char *key);

// Whether a board with capabilities `caps` has this row; a group is shown when
// any of its rows is.
bool server_config_shown(const scf_field_t *f, unsigned caps);
bool server_config_group_shown(const scf_group_t *g, unsigned caps);

// Values, through the table. Strings are NUL-terminated within the field.
const char *server_config_str(const server_config_t *c, const scf_field_t *f);
int         server_config_int(const server_config_t *c, const scf_field_t *f);

// Setters check the one value: NULL when it was taken, else why not.
// max_users_limit bounds max_users (the device's connection limit).
const char *server_config_set_str(server_config_t *c, const scf_field_t *f, const char *v);
const char *server_config_set_int(server_config_t *c, const scf_field_t *f, long v, uint16_t max_users_limit);
// An empty string keeps a password (the page never sees it); this removes one.
const char *server_config_clear(server_config_t *c, const scf_field_t *f);

// Across fields: channel names present, unique and free of '/'. NULL if fine.
const char *server_config_check(const server_config_t *c);

// What the core is built from.
void server_config_to_srv(const server_config_t *c, srv_cfg_t *out);
