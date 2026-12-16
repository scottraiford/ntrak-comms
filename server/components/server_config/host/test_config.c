// The server's configuration table: every row is reachable and consistent,
// the defaults are valid, and the setters and the cross-field check refuse
// what would break the server or the stations' channel paths.

#include "check.h"
#include "server_config/server_config.h"
#include <string.h>

int main(void)
{
    server_config_t c;
    server_config_defaults(&c, 44);
    CHECK(server_config_check(&c) == NULL);
    CHECK(c.max_users == 44);                                       // the default (50) clipped to the device's limit
    CHECK(!strcmp(c.lobby, "Lobby") && !strcmp(c.sub[0], "Red") && !strcmp(c.sub[3], "Purple") && !c.sub[4][0]);
    CHECK(c.lobby_hears_all == 1 && c.led == 1 && c.syslog_port == 514 && c.syslog_listen == 1 && c.antenna == 0);
    CHECK(server_config_set_int(&c, server_config_field("antenna"), 3, 44) != NULL);   // three choices only
    CHECK(c.max_bitrate_kbps == 72);
    CHECK(server_config_set_int(&c, server_config_field("max_bitrate"), 145, 44) != NULL);
    CHECK(server_config_set_int(&c, server_config_field("max_bitrate"), 7, 44) != NULL);
    CHECK(server_config_set_int(&c, server_config_field("max_bitrate"), 144, 44) == NULL && c.max_bitrate_kbps == 144);

    // ---- the table: unique keys, known groups, offsets inside the struct, NVS keys within NVS's 15 ----
    size_t nf, ng;
    const scf_field_t *f = server_config_fields(&nf);
    const scf_group_t *g = server_config_groups(&ng);
    CHECK(nf == 34 && ng == 5);                                  // 3 WiFi, 5 server, 18 channels, 6 system, 2 Tailscale
    for (size_t k = 0; k < ng; k++) CHECK(g[k].live == !strcmp(g[k].id, "channels"));   // edited on "On the air", not the form
    for (size_t i = 0; i < nf; i++) {
        CHECK(server_config_field(f[i].key) == &f[i]);
        bool group = false;
        for (size_t k = 0; k < ng; k++) group = group || !strcmp(g[k].id, f[i].group);
        CHECK(group);
        CHECK(f[i].off + f[i].size <= sizeof c);
        CHECK(strlen(f[i].ns) <= 15 && strlen(f[i].nvs_key) <= 15);
        if (f[i].type == 's') CHECK((size_t)f[i].max_len < f[i].size);
        if (f[i].type == 'h') CHECK(f[i].size == 2);
        if (f[i].type == 'b') CHECK(f[i].size == 1);
        for (size_t k = i + 1; k < nf; k++)
            CHECK(strcmp(f[i].key, f[k].key) && (strcmp(f[i].ns, f[k].ns) || strcmp(f[i].nvs_key, f[k].nvs_key)));
    }
    CHECK(server_config_field("nope") == NULL);

    // ---- boards: tagged rows only where the board has the capability ----
    {
        const unsigned xiao = SCF_CAP_WIFI | SCF_CAP_LED, p4 = SCF_CAP_TAILSCALE;
        int nx = 0, np = 0;
        for (size_t i = 0; i < nf; i++) { nx += server_config_shown(&f[i], xiao); np += server_config_shown(&f[i], p4); }
        CHECK(nx == 32 && np == 30);                             // the XIAO: no Tailscale; the P4: no WiFi or light
        CHECK(server_config_shown(server_config_field("antenna"), xiao) && !server_config_shown(server_config_field("antenna"), p4));
        CHECK(!server_config_shown(server_config_field("led"), p4) && server_config_shown(server_config_field("ts_key"), p4));
        CHECK(server_config_shown(server_config_field("root"), 0));          // untagged rows are everywhere
        int gx = 0, gp = 0;
        for (size_t k = 0; k < ng; k++) { gx += server_config_group_shown(&g[k], xiao); gp += server_config_group_shown(&g[k], p4); }
        CHECK(gx == 4 && gp == 4);                               // WiFi on the XIAO only, Tailscale on the P4 only
        CHECK(!strcmp(c.ts_name, "ntrak-server") && !c.ts_key[0]);
        const scf_field_t *tk = server_config_field("ts_key");
        CHECK(server_config_set_str(&c, tk, "tskey-auth-k123-abc") == NULL && !strcmp(c.ts_key, "tskey-auth-k123-abc"));
        CHECK(server_config_set_str(&c, tk, "") == NULL && !strcmp(c.ts_key, "tskey-auth-k123-abc"));   // empty keeps it
        CHECK(server_config_clear(&c, tk) == NULL && !c.ts_key[0]);                                      // removed on purpose
        const scf_field_t *pw = server_config_field("admin_password");
        CHECK(!c.admin_password[0] && pw && pw->kind == SCF_PASSWORD && !pw->caps && !strcmp(pw->group, "server"));   // none at first, every board
        CHECK(server_config_set_str(&c, pw, "signal box") == NULL && !strcmp(c.admin_password, "signal box"));
        CHECK(server_config_set_str(&c, pw, "") == NULL && !strcmp(c.admin_password, "signal box"));
        {
            srv_cfg_t sc;
            server_config_to_srv(&c, &sc);
            CHECK(!strcmp(sc.admin_password, "signal box"));                                          // the core gets it
        }
        CHECK(server_config_clear(&c, pw) == NULL && !c.admin_password[0]);
        CHECK(server_config_field("ch3_token")->kind == SCF_PASSWORD);                                  // tokens are secrets too
        CHECK(server_config_clear(&c, server_config_field("welcome")) != NULL && !strcmp(c.welcome, "ntrak-server"));
    }

    // ---- setters ----
    const scf_field_t *ch5 = server_config_field("ch5"), *mu = server_config_field("max_users"),
                      *psk = server_config_field("wifi_psk"), *lha = server_config_field("lobby_hears_all"),
                      *port = server_config_field("syslog_port");
    CHECK(server_config_set_str(&c, ch5, "Yard") == NULL && !strcmp(c.sub[4], "Yard"));
    CHECK(!strcmp(server_config_str(&c, ch5), "Yard"));
    CHECK(server_config_set_str(&c, ch5, "0123456789012345678901234567890123") != NULL);   // over 31 bytes
    CHECK(server_config_set_str(&c, ch5, "bad\tname") != NULL);
    CHECK(server_config_set_int(&c, mu, 44, 44) == NULL && server_config_int(&c, mu) == 44);
    CHECK(server_config_set_int(&c, mu, 45, 44) != NULL && server_config_set_int(&c, mu, 0, 44) != NULL);
    CHECK(server_config_set_int(&c, lha, 0, 44) == NULL && c.lobby_hears_all == 0);
    CHECK(server_config_set_int(&c, lha, 2, 44) != NULL);
    CHECK(server_config_set_int(&c, port, 6514, 44) == NULL && server_config_int(&c, port) == 6514);
    CHECK(server_config_set_int(&c, port, 70000, 44) != NULL);
    CHECK(server_config_set_str(&c, psk, "secret") == NULL && !strcmp(c.wifi_psk, "secret"));
    CHECK(server_config_set_str(&c, psk, "") == NULL && !strcmp(c.wifi_psk, "secret"));      // empty keeps it
    CHECK(server_config_set_str(&c, mu, "4") != NULL);                                        // not text

    // ---- across fields ----
    CHECK(server_config_check(&c) == NULL);
    strcpy(c.sub[5], "Red");
    CHECK(server_config_check(&c) != NULL);                         // a duplicate under Lobby
    strcpy(c.sub[5], "Lobby");
    CHECK(server_config_check(&c) != NULL);                         // Lobby's own name under it
    strcpy(c.sub[5], "Red/East");
    CHECK(server_config_check(&c) != NULL);                         // breaks paths
    c.sub[5][0] = 0;
    strcpy(c.root, "Red");
    CHECK(server_config_check(&c) == NULL);                         // the root is in no path
    c.lobby[0] = 0;
    CHECK(server_config_check(&c) != NULL);
    strcpy(c.lobby, "Lobby");
    strcpy(c.sub_token[4], "yard,2");
    CHECK(server_config_check(&c) != NULL);                         // stations split codes on commas
    strcpy(c.sub_token[4], "yard 2");
    CHECK(server_config_check(&c) == NULL);

    // ---- what the core gets ----
    srv_cfg_t s;
    server_config_to_srv(&c, &s);
    CHECK(!strcmp(s.sub_token[4], "yard 2") && !s.sub_token[0][0]);
    CHECK(!strcmp(s.root, "Red") && !strcmp(s.lobby, "Lobby") && !strcmp(s.sub[4], "Yard") && !s.lobby_hears_all && s.max_users == 44);
    CHECK(s.max_bandwidth == 144000);
    DONE();
}
