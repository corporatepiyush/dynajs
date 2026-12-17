/*
 * bench_keys_core.c -- CPU and memory of src/core/termkeys (input decoder and encoders) against the hardware floor, a naive
 * byte-switch model and the repo's vtparse (the same-class byte-stream parser, which cannot decode keys, mouse or paste).
 * Timing is process CPU time, best of 3 trials for the decoder (other builds on the host add wall-clock noise).
 * Build and run: dash tests/term/bench_keys.sh   (clang -O2, no sanitizers; one process per kind so RSS is attributable).
 * Floor: memchr for ESC over the same bytes and memcpy of the stream. Naive model: a byte switch (no UTF-8 validation, no
 * limits, counts events only). The real decoder validates UTF-8 (WHATWG), enforces string and paste limits, sanitizes paste
 * text, decodes kitty/xterm/mouse/reply forms and emits typed events.
 * Kinds: type (ASCII words, Enter, arrows), kitty (CSI u press/release with modifiers, alternates and text), mouse (SGR drag
 * reports), paste (one bracketed paste), reply (DA1/DECRPM/CPR/OSC colour answers), mixed. Sizes N = 64 .. 1M events, a 1 GiB
 * stream in 1 MiB feeds, 1-byte feeds, repeated-run growth over 200 rounds (plateau), idle decoder state, encoder rates.
 */
#include "dyn-termkeys.h"
#include "dyn-vtparse.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <time.h>

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &t);
    return (double)t.tv_sec + (double)t.tv_nsec * 1e-9;
}

static long rss_kb(void)
{
    struct rusage r;
    getrusage(RUSAGE_SELF, &r);
#ifdef __APPLE__
    return r.ru_maxrss / 1024;
#else
    return r.ru_maxrss;
#endif
}

static uint64_t rs = 88172645463325252ull;
static uint32_t rnd(uint32_t n)
{
    rs ^= rs << 13;
    rs ^= rs >> 7;
    rs ^= rs << 17;
    return (uint32_t)(rs % n);
}

typedef struct {
    uint8_t* p;
    size_t n, cap;
} buf_t;

static void put(buf_t* b, const char* s, size_t n)
{
    if (b->n + n > b->cap) {
        b->cap = (b->n + n) * 2 + 64;
        b->p = (uint8_t*)realloc(b->p, b->cap);
        if (!b->p)
            abort();
    }
    memcpy(b->p + b->n, s, n);
    b->n += n;
}

static const char* const WORDS[] = { "the", "quick", "brown", "fox", "caf\xc3\xa9", "\xe2\x82\xac", "\xf0\x9f\x98\x80", "dog" };
static const char ARROWS[] = "ABCD";
static const char* const REPLIES[] = { "\x1b[?62;4c", "\x1b[?2026;2$y", "\x1b[?0u", "\x1b[12;40R", "\x1b]11;rgb:1e1e/1e1e/2e2e\x1b\\", "\x1bP>|kitty(0.35)\x1b\\", "\x1b[?997;1n" };

static size_t gen_event(buf_t* b, int kind)
{
    char t[96];
    int k;
    switch (kind) {
    case 0:
        if (rnd(16) == 0) {
            put(b, "\r", 1);
        } else if (rnd(8) == 0) {
            t[0] = 0x1b;
            t[1] = '[';
            t[2] = ARROWS[rnd(4)];
            put(b, t, 3);
        } else {
            const char* w = WORDS[rnd(8)];
            put(b, w, strlen(w));
            return 1;
        }
        return 1;
    case 1:
        k = snprintf(t, sizeof t, "\x1b[%u:%u;%u:%uu", 97 + rnd(26), 65 + rnd(26), 1 + rnd(8), 1 + rnd(3));
        put(b, t, (size_t)k);
        return 1;
    case 2:
        k = snprintf(t, sizeof t, "\x1b[<%u;%u;%uM", 32 + rnd(3), 1 + rnd(250), 1 + rnd(80));
        put(b, t, (size_t)k);
        return 1;
    case 3: {
        const char* w = WORDS[rnd(8)];
        put(b, w, strlen(w));
        put(b, rnd(10) ? " " : "\n", 1);
        return 0;
    }
    case 4: {
        const char* r = REPLIES[rnd(7)];
        put(b, r, strlen(r));
        return 1;
    }
    default:
        return gen_event(b, (int)rnd(5));
    }
}

static void gen(buf_t* b, int kind, size_t events)
{
    size_t i;
    b->n = 0;
    if (kind == 3) {
        put(b, "\x1b[200~", 6);
        for (i = 0; i < events; i++)
            (void)gen_event(b, 3);
        put(b, "\x1b[201~", 6);
        return;
    }
    for (i = 0; i < events; i++)
        (void)gen_event(b, kind);
}

static size_t g_events;

static void count(void* ud, const tk_event_t* e)
{
    (void)ud;
    (void)e;
    g_events++;
}

static void vcount(void* ud, const vtp_event_t* e)
{
    (void)ud;
    (void)e;
    g_events++;
}

static size_t naive(const uint8_t* s, size_t n)
{
    size_t i, ev = 0;
    int st = 0;
    for (i = 0; i < n; i++) {
        uint8_t b = s[i];
        switch (st) {
        case 0:
            if (b == 0x1b)
                st = 1;
            else if (b < 0x80)
                ev++;
            break;
        case 1:
            st = b == '[' ? 2 : b == ']' ? 3 : 0;
            if (!st)
                ev++;
            break;
        case 2:
            if (b >= 0x40 && b <= 0x7e) {
                ev++;
                st = 0;
            }
            break;
        default:
            if (b == 0x07 || b == '\\') {
                ev++;
                st = 0;
            }
        }
    }
    return ev;
}

static size_t floor_scan(const uint8_t* s, size_t n)
{
    size_t c = 0;
    const uint8_t* p = s;
    while ((p = (const uint8_t*)memchr(p, 0x1b, n - (size_t)(p - s))) != NULL) {
        c++;
        p++;
        if (p >= s + n)
            break;
    }
    return c;
}

static const char* const KIND[] = { "type", "kitty", "mouse", "paste", "reply", "mixed" };

static double reps_for(size_t n)
{
    double r = 2e8 / (double)(n + 64);
    return r < 3 ? 3 : r > 2e5 ? 2e5 : r;
}

static void sweep(int kind)
{
    static const size_t SZ[] = { 64, 512, 4096, 16384, 262144, 1048576 };
    size_t k;
    for (k = 0; k < sizeof SZ / sizeof SZ[0]; k++) {
        size_t n = SZ[k], r, reps, ev, trial;
        buf_t b = { NULL, 0, 0 };
        double t0, tf, tc, tn, tv, tk;
        volatile size_t sink = 0;
        uint8_t* cp;
        tk_t* d = tk_new(NULL);
        vtp_t* p = vtp_new(NULL);
        long r0, r1;
        gen(&b, kind, n);
        reps = (size_t)reps_for(b.n);
        cp = (uint8_t*)malloc(b.n);
        if (!cp || !b.p || !d || !p)
            abort();
        t0 = now();
        for (r = 0; r < reps; r++)
            sink += floor_scan(b.p, b.n);
        tf = (now() - t0) / (double)reps;
        t0 = now();
        for (r = 0; r < reps; r++) {
            memcpy(cp, b.p, b.n);
            sink += cp[b.n / 2];
        }
        tc = (now() - t0) / (double)reps;
        t0 = now();
        for (r = 0; r < reps; r++)
            sink += naive(b.p, b.n);
        tn = (now() - t0) / (double)reps;
        g_events = 0;
        t0 = now();
        for (r = 0; r < reps; r++) {
            (void)vtp_feed(p, b.p, b.n, vcount, NULL);
            vtp_finish(p, vcount, NULL);
        }
        tv = (now() - t0) / (double)reps;
        r0 = rss_kb();
        g_events = 0;
        tk = 1e30;
        for (trial = 0; trial < 3; trial++) {
            t0 = now();
            for (r = 0; r < reps; r++) {
                (void)tk_feed(d, b.p, b.n, count, NULL);
                tk_finish(d, count, NULL);
            }
            t0 = (now() - t0) / (double)reps;
            if (t0 < tk)
                tk = t0;
        }
        g_events /= 3;
        r1 = rss_kb();
        ev = g_events / reps;
        printf("%-5s N=%-8zu bytes=%-9zu memchr %6.2f GB/s | memcpy %6.2f GB/s | naive %6.2f GB/s | vtparse %6.2f GB/s | termkeys %6.2f GB/s %7.2f ns/event (%zu events) | vs naive x%.2f vs vtparse x%.2f vs memchr x%.1f | RSS +%ld KB\n",
            KIND[kind], n, b.n, (double)b.n / tf / 1e9, (double)b.n / tc / 1e9, (double)b.n / tn / 1e9, (double)b.n / tv / 1e9, (double)b.n / tk / 1e9, ev ? tk * 1e9 / (double)ev : 0.0, ev, tn / tk, tv / tk, tk / tf, r1 - r0);
        (void)sink;
        tk_free(d);
        vtp_free(p);
        free(b.p);
        free(cp);
    }
}

static void stream_gb(int kind)
{
    size_t chunk = 1u << 20, i, total = (size_t)1 << 30;
    buf_t b = { NULL, 0, 0 };
    tk_t* d = tk_new(NULL);
    double t0;
    long r0 = rss_kb(), r1;
    gen(&b, kind, chunk / (kind == 3 ? 8 : 8));
    g_events = 0;
    t0 = now();
    for (i = 0; i < total; i += b.n)
        (void)tk_feed(d, b.p, b.n, count, NULL);
    tk_finish(d, count, NULL);
    t0 = now() - t0;
    r1 = rss_kb();
    printf("%-5s 1 GiB in %zu-byte feeds: %.2f s = %.2f GB/s, %zu events, peak RSS %ld KB -> %ld KB (+%ld KB)\n", KIND[kind], b.n, t0, (double)total / t0 / 1e9, g_events, r0, r1, r1 - r0);
    tk_free(d);
    free(b.p);
}

static void one_byte(int kind)
{
    buf_t b = { NULL, 0, 0 };
    tk_t* d = tk_new(NULL);
    size_t i, reps = 20, r;
    double t0;
    gen(&b, kind, 50000);
    g_events = 0;
    t0 = now();
    for (r = 0; r < reps; r++)
        for (i = 0; i < b.n; i++)
            (void)tk_feed(d, b.p + i, 1, count, NULL);
    t0 = now() - t0;
    printf("%-5s 1-byte feeds: %.1f MB/s, %.1f ns/byte (%zu events)\n", KIND[kind], (double)b.n * (double)reps / t0 / 1e6, t0 * 1e9 / ((double)b.n * (double)reps), g_events / reps);
    tk_free(d);
    free(b.p);
}

static void growth(int kind)
{
    size_t round;
    buf_t b = { NULL, 0, 0 };
    long r[5], base;
    gen(&b, kind, 20000);
    base = rss_kb();
    for (round = 0; round < 200; round++) {
        tk_t* d = tk_new(NULL);
        (void)tk_feed(d, b.p, b.n, count, NULL);
        tk_finish(d, count, NULL);
        tk_free(d);
        if (round == 0)
            r[0] = rss_kb();
        else if (round == 49)
            r[1] = rss_kb();
        else if (round == 99)
            r[2] = rss_kb();
        else if (round == 149)
            r[3] = rss_kb();
        else if (round == 199)
            r[4] = rss_kb();
    }
    printf("%-5s repeated-run growth (new decoder + %zu-byte feed per round): RSS KB at start %ld, round 1 %ld, 50 %ld, 100 %ld, 150 %ld, 200 %ld\n", KIND[kind], b.n, base, r[0], r[1], r[2], r[3], r[4]);
    free(b.p);
}

static void state_size(void)
{
    tk_t* many[1000];
    size_t i;
    long a = rss_kb();
    for (i = 0; i < 1000; i++)
        many[i] = tk_new(NULL);
    printf("decoder state: 1000 idle decoders add %ld KB of peak RSS (%.0f bytes each)\n", rss_kb() - a, (double)(rss_kb() - a) * 1024 / 1000);
    for (i = 0; i < 1000; i++)
        tk_free(many[i]);
}

static void big_strings(void)
{
    static const size_t SZ[] = { 1u << 10, 1u << 16, 1u << 20, 1u << 24 };
    size_t k;
    for (k = 0; k < 4; k++) {
        buf_t b = { NULL, 0, 0 };
        tk_cfg_t cfg;
        tk_t* d;
        double t0;
        long r0 = rss_kb();
        size_t i;
        memset(&cfg, 0, sizeof cfg);
        cfg.max_paste = (uint32_t)SZ[k] * 2;
        d = tk_new(&cfg);
        put(&b, "\x1b[200~", 6);
        for (i = 0; i < SZ[k]; i++)
            put(&b, "x", 1);
        put(&b, "\x1b[201~", 6);
        g_events = 0;
        t0 = now();
        (void)tk_feed(d, b.p, b.n, count, NULL);
        t0 = now() - t0;
        printf("paste %9zu bytes: %.3f ms = %.2f GB/s, %zu events, RSS +%ld KB (one growing buffer, at most the paste size)\n", SZ[k], t0 * 1e3, (double)SZ[k] / t0 / 1e9, g_events, rss_kb() - r0);
        tk_free(d);
        free(b.p);
    }
}

static void enc_bench(void)
{
    static const uint32_t KEYS[] = { 'a', 'z', 0xe9, TK_K_UP, TK_K_F5, TK_K_KP_ENTER, TK_KEY_ENTER, TK_KEY_TAB };
    static const unsigned KIT[] = { 0, 1, 3, 31 };
    size_t k, i, reps = 2000000;
    for (k = 0; k < 4; k++) {
        uint8_t out[64];
        tk_enc_t en;
        tk_event_t e;
        double t0;
        volatile ptrdiff_t sink = 0;
        memset(&en, 0, sizeof en);
        memset(&e, 0, sizeof e);
        en.kitty = KIT[k];
        e.kind = TK_KEY;
        e.action = TK_PRESS;
        t0 = now();
        for (i = 0; i < reps; i++) {
            e.key = KEYS[i & 7];
            e.mods = (uint16_t)(i & 7);
            sink += tk_encode_key(out, sizeof out, &e, &en);
        }
        t0 = now() - t0;
        printf("encode_key kitty=%-2u %6.1f ns/key (%.1f M keys/s)\n", KIT[k], t0 * 1e9 / (double)reps, (double)reps / t0 / 1e6);
        (void)sink;
    }
    {
        uint8_t out[64];
        tk_event_t e;
        double t0;
        volatile ptrdiff_t sink = 0;
        memset(&e, 0, sizeof e);
        e.kind = TK_MOUSE;
        e.action = TK_MOUSE_DRAG;
        e.button = 1;
        t0 = now();
        for (i = 0; i < reps; i++) {
            e.a = (int32_t)(i & 255);
            e.b = (int32_t)(i & 63);
            sink += tk_encode_mouse(out, sizeof out, &e);
        }
        t0 = now() - t0;
        printf("encode_mouse        %6.1f ns/report (%.1f M/s)\n", t0 * 1e9 / (double)reps, (double)reps / t0 / 1e6);
        (void)sink;
    }
}

int main(int argc, char** argv)
{
    int kind = argc > 2 ? atoi(argv[2]) : 0;
    if (argc > 1 && !strcmp(argv[1], "enc"))
        enc_bench();
    else if (argc > 1 && !strcmp(argv[1], "state"))
        state_size();
    else if (argc > 1 && !strcmp(argv[1], "big"))
        big_strings();
    else if (argc > 1 && !strcmp(argv[1], "sweep"))
        sweep(kind);
    else if (argc > 1 && !strcmp(argv[1], "gb"))
        stream_gb(kind);
    else if (argc > 1 && !strcmp(argv[1], "byte"))
        one_byte(kind);
    else if (argc > 1 && !strcmp(argv[1], "growth"))
        growth(kind);
    else {
        fprintf(stderr, "usage: bench_keys_core sweep|gb|byte|growth KIND | enc | state | big\n");
        return 2;
    }
    return 0;
}
