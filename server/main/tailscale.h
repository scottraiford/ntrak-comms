#pragma once

#include <stdbool.h>
#include "server_config/server_config.h"

// The Tailscale client, for boards that have one (docs/server.md, "Tailscale"):
// MicroLink, joined once the network is up. The tailnet address is an ordinary
// lwIP interface, so the Mumble port, voice and the page answer on it with no
// change. With an auth key it joins by itself; without one, the page shows the
// login link Tailscale hands out.

#define TS_URL_MAX 256

typedef struct {
    const char *state;          // "waiting for the network", "connecting", "on the tailnet", ...
    bool on;                    // on the tailnet
    bool needs_login;           // `login` holds the link to open
    bool refused;               // the key expired or was revoked, or the device awaits approval
    char name[64];              // the device's name on the tailnet
    char address[16];           // while on the tailnet
    char login[TS_URL_MAX];
} ts_status_t;

void ts_start(const server_config_t *c);   // once the network is up; later calls do nothing
void ts_tick(void);                         // once a second: logs changes, follows a new LAN address
void ts_status(ts_status_t *out);

// Leaves the tailnet for good: on the next tick the client stops, its keys are
// erased (microlink_factory_reset) and it starts again as a new device with no
// auth key, so Tailscale hands out a fresh sign-in link - for this tailnet or
// another. The old tailnet keeps an offline entry until it is removed there.
// Returns at once; ts_status says "leaving the tailnet" until it is done.
void ts_forget(void);
