#include "contracts/station_schema.h"

static const station_group_t groups[] = {
    { "wifi",     "WiFi configuration" },
    { "channels", "Channel configuration" },
    { "audio",    "Audio configuration" },
    { "system",   "System configuration" },
};

static const station_schema_t schema[] = {
    { STATION_FIELD_WIFI_SSID,      "wifi_ssid", "SSID",         "wifi",     STATION_KIND_SSID,     false, 0, 0,          32, NULL },
    { STATION_FIELD_WIFI_PSK,       "wifi_psk",  "Password",     "wifi",     STATION_KIND_PASSWORD, false, 0, 0,          63, "Empty for an open network" },
    { STATION_FIELD_BUTTON_LABEL,   "label",     "Label",        "channels", STATION_KIND_TEXT,     true,  0, 0,          15, "Wraps by character on the button" },
    { STATION_FIELD_BUTTON_CHANNEL, "channel",   "Channel",      "channels", STATION_KIND_CHANNEL,  true,  0, 0,          63, "A path from the root (Lobby/Red), or a bare name found anywhere" },
    { STATION_FIELD_BUTTON_COLOR,   "color",     "Color",        "channels", STATION_KIND_PALETTE,  true,  0, STATION_PALETTE_N - 1, 0, NULL },
    { STATION_FIELD_NAME,           "name",      "Station name", "audio",    STATION_KIND_TEXT,     false, 0, 0,          31, "The Mumble user name" },
    { STATION_FIELD_HOST,           "host",      "Server",       "audio",    STATION_KIND_TEXT,     false, 0, 0,          63, NULL },
    { STATION_FIELD_PORT,           "port",      "Port",         "audio",    STATION_KIND_NUMBER,   false, 1, 65535,      0, "Mumble's default is 64738" },
    { STATION_FIELD_CERT_FP,        "cert_fp",   "Certificate",  "audio",    STATION_KIND_TEXT,     false, 0, 0,          64, "SHA-256 of the server's certificate, hex; empty accepts any" },
    { STATION_FIELD_BITRATE,        "bitrate",   "Bitrate",      "audio",    STATION_KIND_NUMBER,   false, 6000, 128000,  0, "bits per second; the server's limit caps it" },
    { STATION_FIELD_INITIAL_VOLUME, "initial_volume", "Initial volume", "audio", STATION_KIND_NUMBER, false, 0, 100, 0, "The earpiece volume at each boot; the PTT screen's drag changes it until the next" },
    { STATION_FIELD_SIDETONE,       "sidetone_db", "Sidetone",     "audio",    STATION_KIND_DB,       false, -60, 0,        0, "Your own voice in the earpiece while transmitting; -60 is off" },
    { STATION_FIELD_NTP_SERVER,     "ntp_server",  "NTP server",   "system",   STATION_KIND_TEXT,     false, 0, 0,          63, "Tried after the one DHCP offers, if any" },
    { STATION_FIELD_TIMEZONE,       "timezone",    "Time zone",    "system",   STATION_KIND_TEXT,     false, 0, 0,          47, "POSIX TZ, e.g. EST5EDT,M3.2.0,M11.1.0" },
    { STATION_FIELD_SYSLOG_HOST,    "syslog_host", "Syslog host",  "system",   STATION_KIND_TEXT,     false, 0, 0,          63, "Events as RFC 5424 over UDP; empty turns logging off" },
    { STATION_FIELD_SYSLOG_PORT,    "syslog_port", "Syslog port",  "system",   STATION_KIND_NUMBER,   false, 1, 65535,      0, "514 is the standard" },
};

const station_schema_t *station_schema(size_t *count)
{
    if (count) *count = sizeof schema / sizeof schema[0];
    return schema;
}

const station_schema_t *station_schema_find(station_field_t field)
{
    for (size_t i = 0; i < sizeof schema / sizeof schema[0]; i++) if (schema[i].field == field) return &schema[i];
    return NULL;
}

const station_group_t *station_groups(size_t *count)
{
    if (count) *count = sizeof groups / sizeof groups[0];
    return groups;
}

const uint32_t station_palette[STATION_PALETTE_N] = {
    0xD64545, 0xE8842C, 0x3FA34D, 0x2AA198, 0x3B82C4, 0x8E5BB5, 0xD86FA1, 0x8A8F98,
};

const station_db_preset_t station_db_presets[STATION_DB_PRESETS] = {
    { "Off", -60 }, { "Low", -18 }, { "Medium", -12 }, { "High", -6 },
};
