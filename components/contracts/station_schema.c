#include "contracts/station_schema.h"

static const station_group_t groups[] = {
    { "wifi",     "WiFi configuration" },
    { "channels", "Channel configuration" },
    { "audio",    "Audio configuration" },
    { "gate",     "Mic gate configuration" },
    { "system",   "System configuration" },
};

static const char *const ptt_modes[] = { "Latching", "Momentary" };   // STATION_PTT_*
static const char *const off_on[] = { "Off", "On" };
static const char *const gate_modes[] = { "Off", "On" };
static const char *const syslog_tos[] = { "Off", "The server", "Address" };   // STATION_SYSLOG_*

static const station_schema_t schema[] = {
    { STATION_FIELD_WIFI_SSID,      "wifi_ssid", "SSID",         "wifi",     STATION_KIND_SSID,     false, 0, 0,          32, NULL, NULL, 0, NULL },
    { STATION_FIELD_WIFI_PSK,       "wifi_psk",  "Password",     "wifi",     STATION_KIND_PASSWORD, false, 0, 0,          63, "Empty for an open network", NULL, 0, NULL },
    { STATION_FIELD_BUTTON_LABEL,   "label",     "Label",        "channels", STATION_KIND_TEXT,     true,  0, 0,          15, "Wraps by character on the button", NULL, 0, NULL },
    { STATION_FIELD_BUTTON_CHANNEL, "channel",   "Channel",      "channels", STATION_KIND_CHANNEL,  true,  0, 0,          63, "A path from the root (Lobby/Red), or a bare name found anywhere", NULL, 0, NULL },
    { STATION_FIELD_BUTTON_COLOR,   "color",     "Color",        "channels", STATION_KIND_PALETTE,  true,  0, STATION_PALETTE_N - 1, 0, NULL, NULL, 0, NULL },
    { STATION_FIELD_NAME,           "name",      "Station name", "audio",    STATION_KIND_TEXT,     false, 0, 0,          31, "The Mumble user name", NULL, 0, NULL },
    { STATION_FIELD_HOST,           "host",      "Server",       "audio",    STATION_KIND_TEXT,     false, 0, 0,          63, "Empty: the station finds the server on the network", NULL, 0, NULL },
    { STATION_FIELD_PORT,           "port",      "Port",         "audio",    STATION_KIND_NUMBER,   false, 1, 65535,      0, "Mumble's default is 64738", NULL, 0, NULL },
    { STATION_FIELD_CERT_FP,        "cert_fp",   "Certificate",  "audio",    STATION_KIND_TEXT,     false, 0, 0,          64, "The server's certificate fingerprint (SHA-256), as its page shows it; picking a server on the touch screen fills it in. Empty accepts any", NULL, 0, NULL },
    { STATION_FIELD_ACCESS_TOKENS,  "access_tokens", "Access tokens", "audio", STATION_KIND_TOKENS, false, 0, 0, STATION_TOKENS_LIST - 1, "Codes for the server's locked channels: up to 16, each up to 31 characters, no commas", NULL, 0, NULL },
    { STATION_FIELD_BITRATE,        "bitrate",   "Bitrate",      "audio",    STATION_KIND_NUMBER,   false, 6000, 128000,  0, "bits per second; the server's limit caps it", NULL, 0, NULL },
    { STATION_FIELD_INITIAL_VOLUME, "initial_volume", "Initial volume", "audio", STATION_KIND_NUMBER, false, 0, 100, 0, "The earpiece volume at each boot; the PTT screen's drag changes it until the next", NULL, 0, NULL },
    { STATION_FIELD_SIDETONE,       "sidetone_db", "Sidetone",     "audio",    STATION_KIND_DB,       false, -60, 0,        0, "Your own voice in the earpiece while transmitting; -60 is off", NULL, 0, NULL },
    { STATION_FIELD_PTT_MODE,       "ptt_mode",    "PTT mode",     "audio",    STATION_KIND_CHOICE,   false, 0, 1,          0, "Latching: a tap starts transmitting, another stops it. Momentary: transmit while held", ptt_modes, 2, NULL },
    { STATION_FIELD_ECHO_CANCEL,    "echo_cancel", "Echo canceller", "audio", STATION_KIND_CHOICE,  false, 0, 1,          0, "Removes the far end's voice where the earpiece leaks it back into the mic", off_on, 2, NULL },
    { STATION_FIELD_GATE,           "mic_gate",    "Mic gate",     "gate",     STATION_KIND_CHOICE,   false, 0, 1,          0, "Silences the mic between words while transmitting; you still hear yourself", gate_modes, 2, NULL },
    { STATION_FIELD_GATE_LEVEL,     "gate_level_dbfs", "Opens at", "gate",     STATION_KIND_SLIDER,   false, -70, -20,      0, "The mic level that opens the gate; it closes 3 dB under", NULL, 0, "dBFS" },
    { STATION_FIELD_GATE_ATTACK,    "gate_attack_ms", "Attack",    "gate",     STATION_KIND_SLIDER,   false, 1, 50,         0, "How fast it opens; slow softens the start of a word", NULL, 0, "ms" },
    { STATION_FIELD_GATE_HOLD,      "gate_hold_ms",   "Hold",      "gate",     STATION_KIND_SLIDER,   false, 0, 2000,       0, "How long it stays open after the voice drops, bridging gaps between words", NULL, 0, "ms" },
    { STATION_FIELD_GATE_RELEASE,   "gate_release_ms", "Release",  "gate",     STATION_KIND_SLIDER,   false, 10, 2000,      0, "How fast it closes after the hold", NULL, 0, "ms" },
    { STATION_FIELD_NTP_SERVER,     "ntp_server",  "NTP server",   "system",   STATION_KIND_TEXT,     false, 0, 0,          63, "Tried after the one DHCP offers, if any", NULL, 0, NULL },
    { STATION_FIELD_TIMEZONE,       "timezone",    "Time zone",    "system",   STATION_KIND_TEXT,     false, 0, 0,          47, "POSIX TZ, e.g. EST5EDT,M3.2.0,M11.1.0", NULL, 0, NULL },
    { STATION_FIELD_SYSLOG_TO,      "syslog_to",   "Syslog to",    "system",   STATION_KIND_CHOICE,   false, 0, 2,          0, "Events over UDP: to the log of the server this station uses (port 514), or to the Syslog host", syslog_tos, 3, NULL },
    { STATION_FIELD_SYSLOG_HOST,    "syslog_host", "Syslog host",  "system",   STATION_KIND_TEXT,     false, 0, 0,          63, "Where events go when Syslog to is Address", NULL, 0, NULL },
    { STATION_FIELD_SYSLOG_PORT,    "syslog_port", "Syslog port",  "system",   STATION_KIND_NUMBER,   false, 1, 65535,      0, "With Address; 514 is the standard", NULL, 0, NULL },
    { STATION_FIELD_LED_BRIGHTNESS, "led_brightness", "LED brightness", "system", STATION_KIND_NUMBER, false, 0, 100, 0, "The audio module's lights while transmitting, %; 0 turns them off", NULL, 0, NULL },
};

bool station_kind_numeric(station_kind_t k)
{
    return k == STATION_KIND_NUMBER || k == STATION_KIND_DB || k == STATION_KIND_PALETTE || k == STATION_KIND_CHOICE ||
           k == STATION_KIND_SLIDER;
}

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
