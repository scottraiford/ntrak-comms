#!/usr/bin/env python3
"""The server's configuration as a flashable NVS image.

Reads server.csv (gitignored - it holds the WiFi password and the Tailscale
key; see server.example.csv): a header row and one row of values. Writes
build-host/server-nvs.bin in the layout server/main reads.

    make server-provision          # -> build-host/server-nvs.bin
    make server-flash-config       # the XIAO: writes it at the nvs partition offset
    make server-p4-flash-config    # the P4-ETH: build-host/server-nvs-p4.bin

One CSV serves both boards: --board leaves out the columns the board has no use
for (the XIAO's WiFi and light on the P4-ETH, Tailscale on the XIAO), as the
server's page does.

Runs under ESP-IDF's Python (the Makefile sources export.sh) because the image
is produced by IDF's own nvs_partition_gen.
"""
import argparse, csv, os, pathlib, subprocess, sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
NVS_SIZE = 0x6000           # server/partitions.csv and partitions_p4.csv

def s(maxlen):
    return lambda v: v if len(v.encode()) <= maxlen else sys.exit(f"'{v}' longer than {maxlen} bytes")

def n(lo, hi):
    return lambda v: str(int(v)) if lo <= int(v) <= hi else sys.exit(f"{v} not in {lo}..{hi}")
def onoff(v):
    return {"off": "0", "on": "1"}.get(v.lower()) or n(0, 1)(v)
def name(v):
    if "/" in v: sys.exit(f"'{v}': channel names cannot contain '/'")
    return s(31)(v)

# column -> (namespace, key, type, validator): the same namespaces and keys as
# the table in server/components/server_config/server_config.c. BOARD_ONLY: the
# columns tagged there with a capability, and the boards that have it.
FIELDS = {
    "wifi_ssid":       ("wifi",   "ssid",        "string", s(32)),
    "wifi_psk":        ("wifi",   "psk",         "string", s(63)),
    "antenna":         ("wifi",   "ant",         "u8",     lambda v: {"automatic": "0", "built-in": "1", "builtin": "1", "external": "2"}.get(v.lower()) or n(0, 2)(v)),
    "welcome":         ("server", "welcome",     "string", s(127)),
    "admin_password":  ("server", "admin_pw",    "string", s(63)),    # the page's changes need it; Mumble clients with it are admin
    "max_users":       ("server", "max_users",   "u16",    n(1, 44)),    # the XIAO's limit; the P4-ETH's is 38
    "max_bitrate":     ("server", "max_kbps",    "u16",    n(8, 144)),   # kbps per user, overhead included
    "lobby_hears_all": ("server", "lobby_all",   "u8",     onoff),
    "root":            ("chans",  "root",        "string", name),
    "lobby":           ("chans",  "lobby",       "string", name),
    "ntp_server":      ("system", "ntp",         "string", s(63)),
    "timezone":        ("system", "tz",          "string", s(47)),    # POSIX TZ; quote it in the CSV, it holds commas
    "syslog_host":     ("system", "syslog",      "string", s(63)),
    "syslog_port":     ("system", "syslog_port", "u16",    n(1, 65535)),
    "syslog_listen":   ("system", "syslog_rx",   "u8",     onoff),
    "led":             ("system", "led",         "u8",     onoff),
    "ts_key":          ("tailscale", "key",      "string", s(127)),   # an auth key from the admin console
    "ts_name":         ("tailscale", "name",     "string", s(63)),
}
BOARD_ONLY = {"wifi_ssid": "xiao", "wifi_psk": "xiao", "antenna": "xiao", "led": "xiao",
              "ts_key": "p4", "ts_name": "p4"}
MAX_USERS = {"xiao": 44, "p4": 38}          # server/main/control.h: sockets less those kept back
def token(v):
    if "," in v: sys.exit(f"'{v}': access tokens cannot contain ','")
    return s(31)(v)
for i in range(1, 9):
    FIELDS[f"ch{i}"] = ("chans", f"c{i}", "string", name)
    FIELDS[f"ch{i}_token"] = ("chans", f"t{i}", "string", token)   # empty: open to all

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--csv", default=ROOT / "server.csv")
    ap.add_argument("--out", default=ROOT / "build-host" / "server-nvs.bin")
    ap.add_argument("--idf-path", default=os.environ.get("IDF_PATH"))
    ap.add_argument("--board", choices=["xiao", "p4"], default="xiao")
    args = ap.parse_args()

    with open(args.csv, newline="") as f:
        rows = list(csv.DictReader(f))
    if len(rows) != 1:
        sys.exit(f"{args.csv}: expected a header and exactly one row, found {len(rows)} rows")
    row = rows[0]

    by_ns = {}
    for col, (ns, key, typ, check) in FIELDS.items():
        v = (row.get(col) or "").strip()
        if not v or BOARD_ONLY.get(col, args.board) != args.board: continue
        if col == "max_users" and int(v) > MAX_USERS[args.board] and int(v) <= 44:
            print(f"max_users {v}: this board takes {MAX_USERS[args.board]} at most; writing {MAX_USERS[args.board]}")
            v = str(MAX_USERS[args.board])
        by_ns.setdefault(ns, []).append((key, typ, check(v)))
    if args.board == "xiao" and "wifi" not in by_ns:
        print(f"{args.csv}: no wifi_ssid - the server will open its setup network, ntrak-server-XXXX, "
              "with its page at http://192.168.4.1/")
    if args.board == "p4" and not (row.get("ts_key") or "").strip():
        print(f"{args.csv}: no ts_key - the server's page will show a link to sign it in to Tailscale")
    lines = ["key,type,encoding,value"]
    for ns, items in by_ns.items():
        lines.append(f"{ns},namespace,,")
        for key, typ, v in items:
            q = f'"{v}"' if "," in str(v) else v
            lines.append(f"{key},data,{typ},{q}")

    out = pathlib.Path(args.out).resolve()
    out.parent.mkdir(parents=True, exist_ok=True)
    gen_csv = out.with_suffix(".csv")
    gen_csv.write_text("\n".join(lines) + "\n")
    if not args.idf_path:
        sys.exit("IDF_PATH not set: run through `make server-provision` so export.sh is sourced")
    gen = pathlib.Path(args.idf_path) / "components/nvs_flash/nvs_partition_generator/nvs_partition_gen.py"
    subprocess.run([sys.executable, str(gen), "generate", str(gen_csv), str(out), hex(NVS_SIZE)],
                   check=True, stdout=subprocess.DEVNULL)
    gen_csv.unlink()                                   # it holds the password in clear
    print(f"{out.relative_to(ROOT) if out.is_relative_to(ROOT) else out}: "
          f"{sum(len(v) for v in by_ns.values())} keys in {len(by_ns)} namespaces")

if __name__ == "__main__":
    main()
