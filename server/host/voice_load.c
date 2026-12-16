// How many people can talk at once before a server stops passing clean audio?
//
// Connects TALKERS + LISTENERS Mumble clients (the stations' own client, over
// TLS and UDP with OCB2, as a station does) into one channel, then runs steps:
// in each, k of them send a 20 ms voice packet every 20 ms for SECONDS while
// every client counts what the server relays to it. One process, one clock,
// so each packet's own send time gives its exact trip through the server.
//
// Payloads are real Opus at a station's settings (24 kHz mono, 20 ms, 32 kbit/s
// CBR): each talker chimes its own note once a second, so a person in the
// channel hears the crowd grow. Talker and frame come from the session and the
// sequence number (each step starts its own range), so nothing is stamped into
// the audio.
//
// A stream is clean when the listener's jitter buffer could play it: under 1 %
// of its frames missing or arriving more than LATE ms after that stream's
// fastest frame (a station prefills 40 ms).

#include "mumble/mumble.h"
#include "transport_openssl.h"
#include "udp_posix.h"
#include "opus.h"

#include <math.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define MAX_CLIENTS 64
#define BINS        1000              // latency histogram, 1 ms bins; the last holds everything later
#define RATE        24000             // a station's sample rate (AUDIO_SAMPLE_RATE)
#define FRAME       (RATE / 50)       // 20 ms
#define LOOP        50                // frames in a talker's one-second chime
#define SEQ_STEP    100000            // sequence range per step, in 10 ms units
#define MAX_FRAMES  (SEQ_STEP / 2)

static uint64_t now_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
}
static uint32_t now_ms(void) { return (uint32_t)(now_us() / 1000u); }

typedef struct {
    uint32_t got, udp, stale;          // this step's frames; stale: from an earlier step
    uint32_t last_frame; bool any;     // order check
    uint32_t reordered;
    uint32_t hist[BINS];
} stream_t;

typedef struct client {
    int idx;
    mumble_client_t *c;
    mumble_transport_t *tr;
    mumble_udp_t *udp;
    int joined;
    unsigned denied;
    bool rejected;
} client_t;

static client_t cl[MAX_CLIENTS];
static int n_clients;
static stream_t *st;                   // [receiver * MAX_CLIENTS + talker]
static uint16_t step_id;
static bool verbose;
static uint32_t session_of[MAX_CLIENTS];
static uint64_t *sent_at;              // [talker * MAX_FRAMES + frame], this step
static uint8_t opus_frame[MAX_CLIENTS][LOOP][400];
static int     opus_len[MAX_CLIENTS][LOOP];

// A chime per talker: a pentatonic note (by index, rising through octaves), on
// for 250 ms of each second with soft edges, silent at the loop's ends so the
// encoded loop repeats without a click. Encoded once, replayed.
static int encode_chimes(int talkers, int bitrate)
{
    static const double ratio[5] = { 1.0, 9.0 / 8, 5.0 / 4, 3.0 / 2, 5.0 / 3 };
    int err;
    for (int t = 0; t < talkers; t++) {
        OpusEncoder *e = opus_encoder_create(RATE, 1, OPUS_APPLICATION_VOIP, &err);
        if (!e) return -1;
        opus_encoder_ctl(e, OPUS_SET_BITRATE(bitrate));
        opus_encoder_ctl(e, OPUS_SET_VBR(0));
        opus_encoder_ctl(e, OPUS_SET_COMPLEXITY(5));
        double hz = 220.0 * ratio[t % 5] * (double)(1 << (t / 5 % 4));
        int on0 = RATE / 10 + (t * 7 % 30) * FRAME / 2, on1 = on0 + RATE / 4;   // spread the chimes over the second
        opus_int16 pcm[FRAME];
        for (int f = 0; f < LOOP; f++) {
            for (int i = 0; i < FRAME; i++) {
                int n = f * FRAME + i;
                double env = 0;
                if (n >= on0 && n < on1) {
                    double a = (n - on0) / (RATE / 100.0), b = (on1 - n) / (RATE / 10.0);   // 10 ms in, 100 ms out
                    env = (a < 1 ? a : 1) * (b < 1 ? b : 1);
                }
                pcm[i] = (opus_int16)(8000.0 * env * sin(2 * M_PI * hz * n / (double)RATE));
            }
            opus_len[t][f] = opus_encode(e, pcm, FRAME, opus_frame[t][f], sizeof opus_frame[t][f]);
            if (opus_len[t][f] <= 0) return -1;
        }
        opus_encoder_destroy(e);
    }
    return 0;
}

static stream_t *S(int rx, int tx) { return &st[rx * MAX_CLIENTS + tx]; }

static void on_log(void *user, int level, const char *msg)
{
    client_t *x = user;
    if (level <= 1 || verbose) fprintf(stderr, "[client %d] %s\n", x->idx, msg);
}

static void on_event(void *user, const mumble_event_t *ev)
{
    client_t *x = user;
    switch (ev->kind) {
    case MUMBLE_EVT_SELF_CHANNEL: x->joined = (int)ev->self_channel.channel; break;
    case MUMBLE_EVT_PERMISSION_DENIED: x->denied++; break;
    case MUMBLE_EVT_REJECT:
        fprintf(stderr, "client %d rejected: %s\n", x->idx, ev->reject.reason);
        x->rejected = true;
        break;
    case MUMBLE_EVT_VOICE: {
        uint64_t t = now_us();
        int tx = -1;
        for (int i = 0; i < n_clients && tx < 0; i++) if (session_of[i] == ev->voice.session) tx = i;
        if (tx < 0) break;                             // someone else talking
        stream_t *s = S(x->idx, tx);
        int64_t rel = ev->voice.sequence - (int64_t)step_id * SEQ_STEP;
        if (rel < 0 || rel >= SEQ_STEP) { s->stale++; break; }
        uint32_t frame = (uint32_t)(rel / 2);
        uint64_t sent = sent_at[tx * MAX_FRAMES + frame];
        if (!sent) break;
        s->got++;
        if (ev->voice.udp) s->udp++;
        if (s->any && frame < s->last_frame) s->reordered++;
        if (!s->any || frame > s->last_frame) s->last_frame = frame;
        s->any = true;
        uint64_t ms = (t - sent) / 1000u;
        s->hist[ms < BINS ? ms : BINS - 1]++;
        break;
    }
    default: break;
    }
}

// This Mac's UDP drops (full socket buffers), so a result can be told from the
// Mac's own limits: what the server sent and this Mac then dropped is not the
// server's loss.
static long mac_udp_drops(void)
{
    FILE *f = popen("netstat -s -p udp 2>/dev/null", "r");
    if (!f) return -1;
    char line[256];
    long n = -1;
    while (fgets(line, sizeof line, f)) if (strstr(line, "full socket buffers")) n = atol(line);
    pclose(f);
    return n;
}

static void poll_all(void)
{
    for (int i = 0; i < n_clients; i++)
        if (mumble_client_state(cl[i].c) != MUMBLE_DISCONNECTED) mumble_client_poll(cl[i].c, 0);
}

static void spin_ms(uint32_t ms)
{
    uint64_t end = now_us() + ms * 1000u;
    while (now_us() < end) { poll_all(); usleep(500); }
}

static int alive(void)
{
    int n = 0;
    for (int i = 0; i < n_clients; i++) n += mumble_client_state(cl[i].c) == MUMBLE_READY;
    return n;
}

static void usage(void)
{
    fprintf(stderr,
        "usage: voice_load HOST [-p PORT] [-f SHA256HEX] [-n TALKERS] [-L LISTENERS] [-t SECONDS]\n"
        "                  [-c CHANNEL_ID] [-b BITRATE] [--late MS] [--steps 1,2,4,...] [-v]\n"
        "  -n  most talkers at once (default 12); -L  clients that only listen (default 2)\n"
        "  -t  seconds each step talks (default 10); -c  channel id (default 0, the root)\n"
        "  -b  Opus bit/s, constant (default 32000, a station's); --late  jitter allowance (default 60)\n");
    exit(2);
}

int main(int argc, char **argv)
{
    if (argc < 2) usage();
    const char *host = argv[1], *fp = NULL, *steps_arg = NULL;
    int port = 64738, talkers = 12, listeners = 2, secs = 10, chan = 0, bitrate = 32000, late_ms = 60;
    for (int i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "-v")) verbose = true;
        else if (i + 1 >= argc) usage();
        else if (!strcmp(argv[i], "-p")) port = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-f")) fp = argv[++i];
        else if (!strcmp(argv[i], "-n")) talkers = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-L")) listeners = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-t")) secs = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-c")) chan = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-b")) bitrate = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--late")) late_ms = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--steps")) steps_arg = argv[++i];
        else usage();
    }
    if (talkers < 1 || listeners < 0 || talkers + listeners > MAX_CLIENTS || bitrate < 6000 || bitrate > 128000 || secs * 50 >= MAX_FRAMES) usage();

    int steps[64], n_steps = 0;
    if (steps_arg) {
        for (const char *q = steps_arg; *q && n_steps < 64; ) {
            int k = atoi(q);
            if (k >= 1 && k <= talkers) steps[n_steps++] = k;
            while (*q && *q != ',') q++;
            if (*q == ',') q++;
        }
    } else {
        static const int ladder[] = { 1, 2, 3, 4, 6, 8, 10, 12, 16, 20, 24, 28, 32, 36, 40, 48, 56, 64 };
        for (size_t i = 0; i < sizeof ladder / sizeof *ladder; i++) if (ladder[i] < talkers) steps[n_steps++] = ladder[i];
        steps[n_steps++] = talkers;
    }

    st = calloc((size_t)MAX_CLIENTS * MAX_CLIENTS, sizeof *st);
    sent_at = calloc((size_t)MAX_CLIENTS * MAX_FRAMES, sizeof *sent_at);
    if (!st || !sent_at) return 1;
    if (encode_chimes(talkers, bitrate)) { fprintf(stderr, "opus encode failed\n"); return 1; }

    // ---- connect everyone, one at a time, into the test channel
    int want = talkers + listeners;
    printf("connecting %d clients (%d talkers, %d listeners) to %s:%d, channel %d ...\n", want, talkers, listeners, host, port, chan);
    fflush(stdout);
    for (int i = 0; i < want; i++) {
        client_t *x = &cl[i];
        x->idx = i; x->joined = -1;
        char name[32];
        snprintf(name, sizeof name, i < talkers ? "load-talk-%d" : "load-ear-%d", i < talkers ? i + 1 : i - talkers + 1);
        x->tr = transport_openssl_new();
        x->udp = udp_posix_new();
        mumble_config_t cfg = {
            .host = host, .port = (uint16_t)port, .username = name, .cert_sha256_hex = fp,
            .os = "host", .os_version = "voice_load", .now_ms = now_ms, .on_event = on_event, .user = x,
            .log = on_log, .log_level = verbose ? 3 : 1,
        };
        if (mumble_client_create(&x->c, &cfg, x->tr, x->udp) != MUMBLE_OK || mumble_client_connect(x->c) != MUMBLE_OK) {
            fprintf(stderr, "client %d: connect failed\n", i); break;
        }
        n_clients = i + 1;
        uint64_t t0 = now_us();
        while (now_us() - t0 < 15000000u && mumble_client_state(x->c) != MUMBLE_READY && !x->rejected
               && mumble_client_state(x->c) != MUMBLE_DISCONNECTED) { poll_all(); usleep(1000); }
        if (mumble_client_state(x->c) != MUMBLE_READY) { fprintf(stderr, "client %d never became ready\n", i); n_clients = i; break; }
        if (mumble_client_channel(x->c) != chan) {
            mumble_join_channel(x->c, (uint32_t)chan);
            t0 = now_us();
            while (now_us() - t0 < 5000000u && x->joined != chan && !x->denied) { poll_all(); usleep(1000); }
            if (x->joined != chan) { fprintf(stderr, "client %d could not join channel %d\n", i, chan); n_clients = i + 1; break; }
        }
    }
    if (n_clients < want) {
        fprintf(stderr, "only %d of %d clients connected\n", n_clients, want);
        if (n_clients < 2) return 1;
        if (n_clients <= talkers) { talkers = n_clients - 1; listeners = 1; }
        else listeners = n_clients - talkers;
        int m = 0;
        for (int i = 0; i < n_steps; i++) if (steps[i] <= talkers) steps[m++] = steps[i];
        n_steps = m;
    }
    spin_ms(3000);                                     // let every UDP path come up
    int on_udp = 0;
    for (int i = 0; i < n_clients; i++) { on_udp += mumble_client_udp(cl[i].c); session_of[i] = mumble_client_session(cl[i].c); }
    printf("%d clients ready, %d on UDP\n\n", alive(), on_udp);
    printf("%7s %9s %8s %7s %7s %7s %7s %7s %10s %9s %9s  %s\n",
           "talkers", "pkts/s", "lost", "late", "p50 ms", "p99 ms", "max ms", "worst", "clean", "mac slip", "mac drop", "");
    fflush(stdout);

    for (int si = 0; si < n_steps; si++) {
        int k = steps[si];
        step_id = (uint16_t)(si + 1);
        memset(st, 0, (size_t)MAX_CLIENTS * MAX_CLIENTS * sizeof *st);
        memset(sent_at, 0, (size_t)MAX_CLIENTS * MAX_FRAMES * sizeof *sent_at);

        // Talkers start spread across one frame, as unsynchronised people do.
        uint64_t start = now_us() + 50000u, end = start + (uint64_t)secs * 1000000u;
        uint64_t next[MAX_CLIENTS];
        uint32_t sent[MAX_CLIENTS] = { 0 };
        int64_t seq[MAX_CLIENTS];
        for (int t = 0; t < k; t++) seq[t] = (int64_t)step_id * SEQ_STEP;
        for (int t = 0; t < k; t++) next[t] = start + (uint64_t)t * 20000u / (uint64_t)k;
        uint64_t slip_max = 0;
        long drops0 = mac_udp_drops();
        int failed_sends = 0;
        for (;;) {
            uint64_t t = now_us();
            bool more = false;
            for (int i = 0; i < k; i++) {
                if (next[i] >= end) continue;
                more = true;
                if (t < next[i]) continue;
                if (t - next[i] > slip_max) slip_max = t - next[i];
                bool last = next[i] + 20000u >= end;
                int f = (int)((sent[i] + (uint32_t)i * 7) % LOOP);
                sent_at[i * MAX_FRAMES + sent[i]] = t;
                if (mumble_send_voice(cl[i].c, opus_frame[i][f], (size_t)opus_len[i][f], seq[i], last) != MUMBLE_OK) failed_sends++;
                sent[i]++;
                seq[i] += 2;
                next[i] += 20000u;
            }
            if (!more) break;
            poll_all();
            usleep(200);
        }
        spin_ms(1500);                                 // stragglers
        long drops1 = mac_udp_drops();
        long mac_drop = drops0 >= 0 && drops1 >= drops0 ? drops1 - drops0 : -1;

        // ---- score the step
        uint64_t expected = 0, got = 0, late = 0, reord = 0;
        uint64_t all[BINS] = { 0 };
        double worst = 0;
        int dirty = 0, streams = 0;
        for (int rx = 0; rx < n_clients; rx++) {
            if (mumble_client_state(cl[rx].c) != MUMBLE_READY) continue;
            for (int tx = 0; tx < k; tx++) {
                if (tx == rx) continue;
                stream_t *s = S(rx, tx);
                streams++;
                expected += sent[tx];
                got += s->got;
                reord += s->reordered;
                int lo = 0;
                while (lo < BINS && !s->hist[lo]) lo++;
                uint32_t lt = 0;
                for (int b = 0; b < BINS; b++) { all[b] += s->hist[b]; if (b > lo + late_ms) lt += s->hist[b]; }
                late += lt;
                double bad = sent[tx] ? (double)(sent[tx] - (s->got < sent[tx] ? s->got : sent[tx]) + lt) / sent[tx] : 1;
                if (bad > worst) worst = bad;
                if (bad >= 0.01) dirty++;
            }
        }
        uint64_t acc = 0; int p50 = -1, p99 = -1, mx = 0;
        for (int b = 0; b < BINS; b++) {
            acc += all[b];
            if (all[b]) mx = b;
            if (p50 < 0 && acc * 2 >= got) p50 = b;
            if (p99 < 0 && acc * 100 >= got * 99) p99 = b;
        }
        double lost_pct = expected ? 100.0 * (double)(expected - (got < expected ? got : expected)) / (double)expected : 0;
        double late_pct = got ? 100.0 * (double)late / (double)got : 0;
        char clean[24];
        snprintf(clean, sizeof clean, "%d/%d", streams - dirty, streams);
        printf("%7d %9.0f %7.2f%% %6.2f%% %7d %7d %6d%s %6.1f%% %10s %7.1f ms %9ld  %s%s\n",
               k, (double)got / secs, lost_pct, late_pct, p50, p99, mx, mx == BINS - 1 ? "+" : " ", 100 * worst, clean,
               slip_max / 1000.0, mac_drop, dirty ? (mac_drop > 0 ? "NOT CLEAN (this Mac dropped some)" : "NOT CLEAN") : "clean",
               failed_sends ? " (send errors)" : "");
        if (reord) printf("        %llu frames out of order\n", (unsigned long long)reord);
        fflush(stdout);
        if (alive() < n_clients) printf("        %d clients dropped\n", n_clients - alive());
        spin_ms(2000);
    }

    for (int i = 0; i < n_clients; i++) {
        mumble_client_disconnect(cl[i].c);
        mumble_client_destroy(cl[i].c);
        transport_openssl_free(cl[i].tr);
        udp_posix_free(cl[i].udp);
    }
    return 0;
}
