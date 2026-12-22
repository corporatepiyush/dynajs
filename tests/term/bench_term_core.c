/*
 * bench_term_core.c -- CPU and memory of src/core/vtparse and src/core/ansi against the hardware floor and a naive model.
 * Build and run: dash tests/term/bench.sh   (clang -O2, no sanitizers; one process per kind so RSS is attributable).
 * Floor for the parser: memchr for ESC over the same bytes (what any escape scanner must at least do) and memcpy of the stream.
 * Naive model: a byte switch (ground/esc/csi/osc/string states, no UTF-8 validation, no limits, no parameter parsing beyond
 * digits, counts events only) -- what a first-draft parser costs. The real parser also validates UTF-8, enforces limits,
 * decodes parameters and sub-parameters and emits typed events.
 * Streams: text (ASCII words), sgr (a CSI every ~16 bytes), tui (cursor addressing every ~6 bytes), utf8 (half non-ASCII),
 * osc (OSC 8 hyperlinks and titles), mixed. Sizes N = 64 .. 1M bytes, and a 1 GiB stream fed in 1 MiB chunks.
 * Memory: peak RSS (getrusage) before and after, bytes of parser state, repeated-run growth over 200 rounds (plateau check).
 */
#include "dyn-ansi.h"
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
    clock_gettime(CLOCK_MONOTONIC, &t);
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

static const char* const WORDS[] = { "the ", "quick ", "brown ", "fox ", "jumps ", "over ", "lazy ", "dog ", "terminal ", "render ", "frame " };
static const char* const WIDE[] = { "\xc3\xa9", "\xe2\x82\xac", "\xe6\x97\xa5\xe6\x9c\xac", "\xf0\x9f\x98\x80", "\xce\xb1\xce\xb2" };

typedef struct {
    uint8_t* p;
    size_t n, cap;
} buf_t;

static void put(buf_t* b, const char* s, size_t n)
{
    if (b->n + n > b->cap)
        n = b->cap - b->n;
    memcpy(b->p + b->n, s, n);
    b->n += n;
}

static void gen(buf_t* b, int kind, size_t want)
{
    char t[64];
    b->n = 0;
    b->cap = want;
    while (b->n < want) {
        switch (kind) {
        case 0: {
            const char* w = WORDS[rnd(11)];
            put(b, w, strlen(w));
            break;
        }
        case 1:
            if (rnd(3) == 0) {
                int k = snprintf(t, sizeof t, "\x1b[%d;%dm", (int)rnd(8), 30 + (int)rnd(8));
                put(b, t, (size_t)k);
            } else
                put(b, "abcdef ", 7);
            break;
        case 2: {
            int k = snprintf(t, sizeof t, "\x1b[%d;%dH%c", 1 + (int)rnd(50), 1 + (int)rnd(200), 'a' + (int)rnd(26));
            put(b, t, (size_t)k);
            break;
        }
        case 3:
            if (rnd(2)) {
                const char* w = WIDE[rnd(5)];
                put(b, w, strlen(w));
            } else
                put(b, "ab ", 3);
            break;
        case 4:
            if (rnd(4) == 0) {
                int k = snprintf(t, sizeof t, "\x1b]8;;http://e.x/%d\x1b\\", (int)rnd(1000));
                put(b, t, (size_t)k);
                put(b, "link", 4);
                put(b, "\x1b]8;;\x1b\\", 7);
            } else if (rnd(8) == 0)
                put(b, "\x1b]0;window title\x07", 16);
            else
                put(b, "text ", 5);
            break;
        default:
            switch (rnd(5)) {
            case 0:
                put(b, "\x1b[1;38:2::10:20:30m", 18);
                break;
            case 1:
                put(b, "\x1b[2K\x1b[1G", 8);
                break;
            case 2: {
                const char* w = WIDE[rnd(5)];
                put(b, w, strlen(w));
                break;
            }
            case 3:
                put(b, "\r\n", 2);
                break;
            default: {
                const char* w = WORDS[rnd(11)];
                put(b, w, strlen(w));
            }
            }
        }
    }
}

static size_t g_events;

static void count(void* ud, const vtp_event_t* e)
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
            else if (b < 0x20)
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

static const char* const KIND[] = { "text", "sgr", "tui", "utf8", "osc", "mixed" };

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
        size_t n = SZ[k], r, reps = (size_t)reps_for(n), ev = 0;
        buf_t b;
        double t0, tf, tc, tn, tv;
        volatile size_t sink = 0;
        uint8_t* cp = (uint8_t*)malloc(n);
        vtp_t* p = vtp_new(NULL);
        b.p = (uint8_t*)malloc(n + 64);
        gen(&b, kind, n);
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
            (void)vtp_feed(p, b.p, b.n, count, NULL);
            vtp_finish(p, count, NULL);
        }
        tv = (now() - t0) / (double)reps;
        ev = g_events / reps;
        printf("%-5s N=%-8zu memchr %7.2f GB/s | memcpy %7.2f GB/s | naive %6.2f GB/s | vtparse %6.2f GB/s %7.2f ns/event (%zu events) | vs naive x%.2f | vs memchr x%.1f\n",
            KIND[kind], b.n, (double)b.n / tf / 1e9, (double)b.n / tc / 1e9, (double)b.n / tn / 1e9, (double)b.n / tv / 1e9, ev ? tv * 1e9 / (double)ev : 0.0, ev, tn / tv, tv / tf);
        (void)sink;
        vtp_free(p);
        free(b.p);
        free(cp);
    }
}

static void stream_gb(int kind)
{
    size_t chunk = 1u << 20, i, total = (size_t)1 << 30;
    buf_t b;
    vtp_t* p = vtp_new(NULL);
    double t0;
    long r0 = rss_kb(), r1;
    b.p = (uint8_t*)malloc(chunk + 64);
    gen(&b, kind, chunk);
    g_events = 0;
    t0 = now();
    for (i = 0; i < total; i += chunk)
        (void)vtp_feed(p, b.p, b.n, count, NULL);
    vtp_finish(p, count, NULL);
    t0 = now() - t0;
    r1 = rss_kb();
    printf("%-5s 1 GiB in 1 MiB feeds: %.2f s = %.2f GB/s, %zu events, peak RSS %ld KB -> %ld KB (+%ld KB)\n", KIND[kind], t0, (double)total / t0 / 1e9, g_events, r0, r1, r1 - r0);
    vtp_free(p);
    free(b.p);
}

static void growth(int kind)
{
    size_t n = 262144, round;
    buf_t b;
    long r[5], base;
    b.p = (uint8_t*)malloc(n + 64);
    gen(&b, kind, n);
    base = rss_kb();
    for (round = 0; round < 200; round++) {
        vtp_t* p = vtp_new(NULL);
        (void)vtp_feed(p, b.p, b.n, count, NULL);
        vtp_finish(p, count, NULL);
        vtp_free(p);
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
    printf("%-5s repeated-run growth (new parser + 256 KiB feed per round): RSS KB at start %ld, round 1 %ld, 50 %ld, 100 %ld, 150 %ld, 200 %ld\n", KIND[kind], base, r[0], r[1], r[2], r[3], r[4]);
    free(b.p);
}

static void state_size(void)
{
    vtp_t* p = vtp_new(NULL);
    long a = rss_kb();
    size_t i;
    vtp_t* many[1000];
    for (i = 0; i < 1000; i++)
        many[i] = vtp_new(NULL);
    printf("parser state: 1000 idle parsers add %ld KB of peak RSS (%.0f bytes each)\n", rss_kb() - a, (double)(rss_kb() - a) * 1024 / 1000);
    for (i = 0; i < 1000; i++)
        vtp_free(many[i]);
    vtp_free(p);
}

static void osc_big(void)
{
    static const size_t SZ[] = { 64, 4096, 65536, 1048576 };
    size_t k;
    for (k = 0; k < sizeof SZ / sizeof SZ[0]; k++) {
        size_t n = SZ[k], i, reps = (size_t)reps_for(n);
        uint8_t* s = (uint8_t*)malloc(n + 8);
        vtp_t* p = vtp_new(NULL);
        double t0;
        long r0 = rss_kb();
        if (!s || !p)
            abort();
        s[0] = 0x1b;
        s[1] = ']';
        s[2] = '0';
        s[3] = ';';
        memset(s + 4, 'x', n);
        s[n + 4] = 0x07;
        t0 = now();
        for (i = 0; i < reps; i++)
            (void)vtp_feed(p, s, n + 5, count, NULL);
        t0 = (now() - t0) / (double)reps;
        printf("osc payload %-8zu %7.2f GB/s (%.0f ns/call), peak RSS +%ld KB\n", n, (double)n / t0 / 1e9, t0 * 1e9, rss_kb() - r0);
        vtp_free(p);
        free(s);
    }
}

static void ansi_bench(void)
{
    static const size_t SZ[] = { 64, 512, 4096, 65536, 1048576 };
    size_t k, r, reps;
    char o[256];
    double t0, t;
    volatile ptrdiff_t sink = 0;
    ansi_style_t st;
    ansi_profile_t pr;
    memset(&st, 0, sizeof st);
    st.fg.kind = 2;
    st.fg.a = 10;
    st.fg.b = 200;
    st.fg.c = 30;
    st.attrs = ANSI_BOLD | (ANSI_UL_CURLY << ANSI_UL_SHIFT);
    pr.depth = ANSI_DEPTH_TRUE;
    pr.caps = ANSI_CAP_MODERN;
    reps = 2000000;
    t0 = now();
    for (r = 0; r < reps; r++)
        sink += ansi_cursor_to(o, sizeof o, 1 + (int)(r & 63), 1 + (int)(r & 127));
    t = (now() - t0) / (double)reps;
    printf("ansi cursor_to: %.1f ns/call", t * 1e9);
    t0 = now();
    for (r = 0; r < reps; r++)
        sink += snprintf(o, sizeof o, "\x1b[%d;%dH", 1 + (int)(r & 63), 1 + (int)(r & 127));
    printf(" (snprintf floor %.1f ns)\n", (now() - t0) / (double)reps * 1e9);
    t0 = now();
    for (r = 0; r < reps; r++)
        sink += ansi_sgr(o, sizeof o, &st, pr);
    printf("ansi sgr truecolor+bold+curly: %.1f ns/call\n", (now() - t0) / (double)reps * 1e9);
    t0 = now();
    for (r = 0; r < reps; r++) {
        pr.depth = ANSI_DEPTH_16;
        sink += ansi_sgr(o, sizeof o, &st, pr);
    }
    printf("ansi sgr downsample to 16: %.1f ns/call\n", (now() - t0) / (double)reps * 1e9);
    t0 = now();
    for (r = 0; r < reps; r++)
        sink += ansi_link_open(o, sizeof o, "https://example.com/some/path?q=1", 33, "id1", 3, NULL);
    printf("ansi link_open: %.1f ns/call\n", (now() - t0) / (double)reps * 1e9);
    for (k = 0; k < sizeof SZ / sizeof SZ[0]; k++) {
        size_t n = SZ[k], i;
        uint8_t* in = (uint8_t*)malloc(n);
        char* out = n < SIZE_MAX / 4 ? (char*)malloc(n * 3 + 8) : NULL;
        double ts, tm, tl;
        long r0 = rss_kb();
        if (!in || !out)
            abort();
        for (i = 0; i < n; i++)
            in[i] = rnd(1000) == 0 ? (uint8_t)rnd(32) : (rnd(40) == 0 ? 0xc3 : (uint8_t)('a' + rnd(26)));
        for (i = 0; i + 1 < n; i++)
            if (in[i] == 0xc3)
                in[i + 1] = 0xa9;
        if (n && in[n - 1] == 0xc3)
            in[n - 1] = 'x';
        reps = (size_t)reps_for(n);
        t0 = now();
        for (r = 0; r < reps; r++)
            sink += ansi_sanitize(out, n * 3 + 8, in, n, ANSI_SAN_KEEP_NL);
        ts = (now() - t0) / (double)reps;
        t0 = now();
        for (r = 0; r < reps; r++) {
            memcpy(out, in, n);
            sink += out[n / 2];
        }
        tm = (now() - t0) / (double)reps;
        t0 = now();
        for (r = 0; r < reps; r++) {
            size_t o2 = 0;
            for (i = 0; i < n; i++)
                if (in[i] >= 0x20 && in[i] != 0x7f)
                    out[o2++] = (char)in[i];
            sink += (ptrdiff_t)o2;
        }
        tl = (now() - t0) / (double)reps;
        printf("sanitize N=%-8zu %6.2f GB/s | memcpy %6.2f GB/s | naive byte filter (no UTF-8 check) %6.2f GB/s | x%.2f of naive, peak RSS +%ld KB\n", n, (double)n / ts / 1e9, (double)n / tm / 1e9, (double)n / tl / 1e9, tl / ts, rss_kb() - r0);
        free(in);
        free(out);
    }
    (void)sink;
}

int main(int argc, char** argv)
{
    int kind;
    if (argc > 1 && !strcmp(argv[1], "ansi")) {
        ansi_bench();
        return 0;
    }
    if (argc > 1 && !strcmp(argv[1], "state")) {
        state_size();
        osc_big();
        return 0;
    }
    kind = argc > 2 ? atoi(argv[2]) : 0;
    if (argc > 1 && !strcmp(argv[1], "sweep"))
        sweep(kind);
    else if (argc > 1 && !strcmp(argv[1], "gb"))
        stream_gb(kind);
    else if (argc > 1 && !strcmp(argv[1], "growth"))
        growth(kind);
    return 0;
}
