#!/usr/bin/env python3
"""Per-station configuration as a flashable NVS image.

Reads one row of stations.csv (gitignored - it holds the WiFi password; see
stations.example.csv) and writes build-host/nvs-<station>.bin in the layout
components/station/station_nvs.c reads. Flashing only the NVS partition
leaves the firmware alone, and reflashing the firmware leaves configuration
alone: they are separate partitions.

    make provision STATION=3        # -> build-host/nvs-3.bin
    make flash-config STATION=3     # writes it at the nvs partition offset

Runs under ESP-IDF's Python (the Makefile sources export.sh) because the
image is produced by IDF's own nvs_partition_gen.
"""
import argparse, csv, os, pathlib, subprocess, sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
NVS_SIZE = 0x6000           # partitions.csv

# column -> (namespace, key, type, validator)
def s(maxlen):
    return lambda v: v if len(v.encode()) <= maxlen else sys.exit(f"'{v}' longer than {maxlen} bytes")
def n(lo, hi):
    return lambda v: str(int(v)) if lo <= int(v) <= hi else sys.exit(f"{v} not in {lo}..{hi}")
def tokens(v):
    # Access tokens: codes for the server's locked channels, comma-separated in the cell (quote it).
    codes = [c.strip() for c in v.split(",") if c.strip()]
    if len(codes) > 16: sys.exit(f"access_tokens: {len(codes)} codes, at most 16")
    for c in codes:
        if len(c.encode()) > 31: sys.exit(f"access token '{c}' longer than 31 bytes")
        if '"' in c: sys.exit(f"access token '{c}' has a double quote")
    return ",".join(dict.fromkeys(codes))
def fp(v):
    if v and (len(v) != 64 or any(c not in "0123456789abcdefABCDEF" for c in v)): sys.exit("cert_fp must be 64 hex chars or empty")
    return v.lower()

FIELDS = {
    "wifi_ssid":   ("wifi",    "ssid",        "string", s(32)),
    "wifi_psk":    ("wifi",    "psk",         "string", s(63)),
    "name":        ("station", "name",        "string", s(31)),
    "host":        ("station", "host",        "string", s(63)),
    "port":        ("station", "port",        "u16",    n(1, 65535)),
    "cert_fp":     ("station", "cert_fp",     "string", fp),
    "access_tokens": ("station", "tokens",    "string", tokens),
    "bitrate":     ("audio",   "bitrate",     "u32",    n(6000, 128000)),
    "initial_volume": ("audio", "init_vol",   "u8",     n(0, 100)),
    "ptt_mode":    ("audio",   "ptt_mode",    "u8",     lambda v: {"latching": "0", "momentary": "1"}.get(v.lower(), n(0, 1)(v))),   # 0 latching, 1 momentary
    "sidetone_db": ("audio",   "sidetone_db", "i8",     n(-60, 0)),
    "echo_cancel": ("audio",   "aec",         "u8",     lambda v: {"off": "0", "on": "1"}.get(v.lower(), n(0, 1)(v))),   # 0 off, 1 on
    "mic_gate":    ("audio",   "gate",        "u8",     lambda v: {"off": "0", "on": "1"}.get(v.lower(), n(0, 1)(v))),
    "gate_level_dbfs": ("audio", "gate_lvl",  "i8",     n(-70, -20)),
    "gate_attack_ms":  ("audio", "gate_att",  "u16",    n(1, 50)),
    "gate_hold_ms":    ("audio", "gate_hold", "u16",    n(0, 2000)),
    "gate_release_ms": ("audio", "gate_rel",  "u16",    n(10, 2000)),
    "ntp_server":  ("system",  "ntp",         "string", s(63)),
    "timezone":    ("system",  "tz",          "string", s(47)),   # POSIX TZ; quote it in the CSV, it holds commas
    "syslog_to":   ("system",  "syslog_to",   "u8",     lambda v: {"off": "0", "server": "1", "address": "2"}.get(v.lower(), n(0, 2)(v))),   # empty: address if syslog_host is set, else off
    "syslog_host": ("system",  "syslog",      "string", s(63)),
    "syslog_port": ("system",  "syslog_port", "u16",    n(1, 65535)),
    "led_brightness": ("system", "led_bright", "u8",    n(0, 100)),
}
for b in range(4):
    FIELDS[f"b{b+1}_label"]   = (f"ch{b}", "label",   "string", s(15))
    FIELDS[f"b{b+1}_channel"] = (f"ch{b}", "channel", "string", s(63))   # a path: "Lobby/Red"
    FIELDS[f"b{b+1}_color"]   = (f"ch{b}", "color",   "u8",     n(0, 7))

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("station", help="value of the `station` column to build")
    ap.add_argument("--csv", default=ROOT / "stations.csv")
    ap.add_argument("--out", default=None)
    ap.add_argument("--idf-path", default=os.environ.get("IDF_PATH"))
    args = ap.parse_args()

    with open(args.csv, newline="") as f:
        rows = {r["station"]: r for r in csv.DictReader(f)}
    if args.station not in rows:
        sys.exit(f"no station '{args.station}' in {args.csv} (have: {', '.join(rows)})")
    row = rows[args.station]

    # Group by namespace, in the generator's CSV form; empty values are
    # omitted so the firmware's defaults apply.
    by_ns = {}
    for col, (ns, key, typ, check) in FIELDS.items():
        v = (row.get(col) or "").strip()
        if not v: continue
        by_ns.setdefault(ns, []).append((key, typ, check(v)))
    lines = ["key,type,encoding,value"]
    for ns, items in by_ns.items():
        lines.append(f"{ns},namespace,,")
        for key, typ, v in items:
            q = f'"{v}"' if "," in str(v) else v     # the generator reads CSV too
            lines.append(f"{key},data,{typ},{q}")

    out = pathlib.Path(args.out or ROOT / "build-host" / f"nvs-{args.station}.bin").resolve()
    out.parent.mkdir(parents=True, exist_ok=True)
    gen_csv = out.with_suffix(".csv")
    gen_csv.write_text("\n".join(lines) + "\n")

    if not args.idf_path:
        sys.exit("IDF_PATH not set: run through `make provision` so export.sh is sourced")
    gen = pathlib.Path(args.idf_path) / "components/nvs_flash/nvs_partition_generator/nvs_partition_gen.py"
    subprocess.run([sys.executable, str(gen), "generate", str(gen_csv), str(out), hex(NVS_SIZE)], check=True)
    shown = out.relative_to(ROOT) if out.is_relative_to(ROOT) else out
    print(f"{shown}: station '{args.station}' ({row.get('name', '')}), "
          f"{sum(len(v) for v in by_ns.values())} keys in {len(by_ns)} namespaces")

if __name__ == "__main__":
    main()
