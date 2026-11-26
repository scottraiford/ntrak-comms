#!/usr/bin/env python3
"""How many Mumble clients does the server hold, and what does each cost?

Connects Mumble clients to the server one at a time and keeps them all: each
sends Version and Authenticate (as load-1, load-2, ...) and waits for its
ServerSync. After each one the server's heap is read from http://HOST/api/heap.
It stops at N clients or the first refusal, then holds every client for HOLD
seconds with a Ping every 5 s (as a Mumble client does), reads the heap again,
closes them one at a time and reads it once more (it should return to where it
started).

    make server-load HOST=<server ip> [N=40] [HOLD=30]
"""
import argparse, json, select, socket, ssl, struct, sys, time, urllib.request

MT_VERSION, MT_AUTHENTICATE, MT_PING, MT_REJECT, MT_SERVERSYNC = 0, 2, 3, 4, 5

NO_HEAP = False

def heap(host):
    if NO_HEAP:                        # a server without the page (make server-run): protocol only
        return {"free": 0, "min_free": 0, "largest": 0, "handshake_ms_last": 0, "handshake_ms_max": 0}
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

def varint(v):
    out = bytearray()
    while True:
        b = v & 0x7f; v >>= 7
        out.append(b | (0x80 if v else 0))
        if not v: return bytes(out)

def pb_varint(field, v): return varint(field << 3) + varint(v)
def pb_str(field, s): b = s.encode(); return varint(field << 3 | 2) + varint(len(b)) + b
def frame(t, payload): return struct.pack(">HI", t, len(payload)) + payload

class Client:
    def __init__(self, ctx, host, port, name):
        self.s = ctx.wrap_socket(socket.create_connection((host, port), timeout=15))
        self.buf = b""
        self.s.sendall(frame(MT_VERSION, pb_varint(1, 0x010204) + pb_str(2, "server_load")) +
                       frame(MT_AUTHENTICATE, pb_str(1, name) + pb_varint(5, 1)))

    def frames(self, wait):
        """Reads what is waiting (up to `wait` s for the first bytes); yields (type, payload)."""
        self.s.settimeout(wait)
        try:
            chunk = self.s.recv(65536)
            if not chunk: raise ConnectionError("closed")
            self.buf += chunk
            self.s.setblocking(False)
            while True:
                try:
                    chunk = self.s.recv(65536)
                except (ssl.SSLWantReadError, BlockingIOError): break
                if not chunk: break
                self.buf += chunk
        except (socket.timeout, ssl.SSLWantReadError, BlockingIOError):
            pass
        while len(self.buf) >= 6:
            t, n = struct.unpack(">HI", self.buf[:6])
            if len(self.buf) < 6 + n: break
            yield t, self.buf[6:6 + n]
            self.buf = self.buf[6 + n:]

    def wait_sync(self, timeout=15):
        end = time.time() + timeout
        while time.time() < end:
            for t, p in self.frames(1):
                if t == MT_SERVERSYNC: return True
                if t == MT_REJECT: raise ConnectionError(f"rejected: {p!r}")
        raise ConnectionError("no ServerSync")

    def ping(self):
        self.s.setblocking(True)
        self.s.settimeout(5)
        self.s.sendall(frame(MT_PING, pb_varint(1, int(time.time() * 1000))))

    def drain(self):
        for _ in self.frames(0.01): pass

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("host")
    ap.add_argument("--port", type=int, default=64738)
    ap.add_argument("-n", type=int, default=40)
    ap.add_argument("--hold", type=int, default=30)
    ap.add_argument("--no-heap", action="store_true", help="the server has no /api/heap (make server-run)")
    a = ap.parse_args()
    global NO_HEAP
    NO_HEAP = a.no_heap

    ctx = tls_ctx()
    h0 = heap(a.host)
    print(f"baseline: free {h0['free']}, min {h0['min_free']}, largest {h0['largest']}, users {h0.get('users', '?')}")
    print(f"{'n':>3} {'free':>7} {'cost':>6} {'largest':>8} {'min':>7} {'hs ms':>6} {'users':>5}")
    clients, prev = [], h0["free"]
    stopped = None
    for i in range(1, a.n + 1):
        try:
            c = Client(ctx, a.host, a.port, f"load-{i}")
            c.wait_sync()
        except (OSError, ssl.SSLError, ConnectionError) as e:
            stopped = f"client {i} refused or failed: {e}"
            break
        clients.append(c)
        for o in clients: o.drain()            # everyone hears each join; keep their buffers empty
        time.sleep(0.2)
        h = heap(a.host)
        print(f"{i:>3} {h['free']:>7} {prev - h['free']:>6} {h['largest']:>8} {h['min_free']:>7} "
              f"{h['handshake_ms_last']:>6} {h.get('users', '?'):>5}")
        prev = h["free"]
    if stopped: print(stopped)
    if not clients: sys.exit("no client connected")

    print(f"holding {len(clients)} clients for {a.hold} s, a Ping on each every 5 s ...")
    t_end = time.time() + a.hold
    lost = 0
    while time.time() < t_end:
        for c in list(clients):
            try: c.ping(); c.drain()
            except (OSError, ssl.SSLError, ConnectionError):
                clients.remove(c); lost += 1
        time.sleep(5)
    hh = heap(a.host)
    print(f"held: {len(clients)} clients ({lost} lost), server says {hh.get('users', '?')} users, free {hh['free']}, "
          f"min {hh['min_free']}, largest {hh['largest']}, handshake max {hh['handshake_ms_max']} ms")

    for c in clients:                          # one at a time, as clients really leave
        try: c.s.close()
        except OSError: pass
        time.sleep(0.05)
    time.sleep(2)
    he = heap(a.host)
    print(f"after close: free {he['free']} (baseline {h0['free']}, difference {h0['free'] - he['free']}), "
          f"min {he['min_free']}, largest {he['largest']}, users {he.get('users', '?')}")
    cost = (h0["free"] - hh["free"]) / max(1, len(clients))
    print(f"average cost per held client: {cost:.0f} B; lowest free since boot {hh['min_free']} B")

if __name__ == "__main__":
    main()
