#!/usr/bin/env python3
"""Milestone 0: how many TLS clients does the server hold, and what does each cost?

Opens TLS connections to the server one at a time and keeps them all open. After
each one it sends a few bytes, waits for the echo, and reads the server's heap
from http://HOST/api/heap. It stops at N clients or at the first refusal, then
holds every connection for HOLD seconds with a small message on each every 5 s
(a Mumble client pings about that often), reads the heap again, closes them all
and reads it once more (it should return to where it started).

    make server-load HOST=192.168.8.x [N=40] [HOLD=30]
"""
import argparse, json, socket, ssl, sys, time, urllib.request

def heap(host):
    for attempt in range(3):           # the page has few sockets; a busy moment is not a failure
        try:
            with urllib.request.urlopen(f"http://{host}/api/heap", timeout=5) as r:
                return json.load(r)
        except OSError as e:
            err = e
            time.sleep(1)
    raise SystemExit(f"cannot read http://{host}/api/heap: {err}")

def tls_ctx():
    c = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
    c.check_hostname = False
    c.verify_mode = ssl.CERT_NONE
    c.minimum_version = c.maximum_version = ssl.TLSVersion.TLSv1_2
    c.set_ciphers("ECDHE-ECDSA-AES128-GCM-SHA256")
    return c

def echo(s, payload):
    s.sendall(payload)
    got = b""
    while len(got) < len(payload):
        chunk = s.recv(len(payload) - len(got))
        if not chunk: raise ConnectionError("closed")
        got += chunk
    if got != payload: raise ConnectionError("echo mismatch")

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("host")
    ap.add_argument("--port", type=int, default=64738)
    ap.add_argument("-n", type=int, default=40)
    ap.add_argument("--hold", type=int, default=30)
    a = ap.parse_args()

    ctx = tls_ctx()
    h0 = heap(a.host)
    print(f"baseline: free {h0['free']}, min {h0['min_free']}, largest {h0['largest']}, clients {h0['clients']}")
    print(f"{'n':>3} {'free':>7} {'cost':>6} {'largest':>8} {'min':>7} {'hs ms':>6}")
    conns, prev = [], h0["free"]
    stopped = None
    for i in range(1, a.n + 1):
        try:
            raw = socket.create_connection((a.host, a.port), timeout=15)
            s = ctx.wrap_socket(raw)
            echo(s, b"hello %d" % i)
        except (OSError, ssl.SSLError, ConnectionError) as e:
            stopped = f"client {i} refused or failed: {e}"
            break
        conns.append(s)
        time.sleep(0.3)
        h = heap(a.host)
        print(f"{i:>3} {h['free']:>7} {prev - h['free']:>6} {h['largest']:>8} {h['min_free']:>7} {h['handshake_ms_last']:>6}")
        prev = h["free"]
    if stopped: print(stopped)
    n = len(conns)
    if not n: sys.exit("no client connected")

    print(f"holding {n} clients for {a.hold} s, a message on each every 5 s ...")
    t_end = time.time() + a.hold
    lost = 0
    while time.time() < t_end:
        for s in list(conns):
            try: echo(s, b"ping")
            except (OSError, ssl.SSLError, ConnectionError):
                conns.remove(s); lost += 1
        time.sleep(5)
    hh = heap(a.host)
    print(f"held: {len(conns)} clients ({lost} lost), free {hh['free']}, min {hh['min_free']}, largest {hh['largest']}, "
          f"handshake max {hh['handshake_ms_max']} ms")

    for s in conns:                     # one at a time, as clients really leave
        try: s.close()
        except OSError: pass
        time.sleep(0.05)
    time.sleep(2)
    he = heap(a.host)
    print(f"after close: free {he['free']} (baseline {h0['free']}, difference {h0['free'] - he['free']}), "
          f"min {he['min_free']}, largest {he['largest']}, clients {he['clients']}")
    cost = (h0["free"] - hh["free"]) / max(1, len(conns))
    print(f"average cost per held client: {cost:.0f} B; lowest free since boot {hh['min_free']} B")

if __name__ == "__main__":
    main()
