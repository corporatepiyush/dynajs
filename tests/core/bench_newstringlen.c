// JS_NewStringLen throughput and memory across sizes (64 B .. 1 MiB) and input classes; CPU best-of-5 in ns per call and MB/s, peak RSS after each class,
// and RSS growth over 300 repeated 1 MiB conversions (plateau check). Usage: bench_newstringlen [--quick]. Build: like test-newstringlen-utf8 in tests/ctest/run.sh (the configured engine objects without dyna-cli.o and dyna-repl.o).
#include "dynajs.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/resource.h>

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec * 1e9 + (double)t.tv_nsec;
}

static long rss_kb(void)
{
    struct rusage r;
    getrusage(RUSAGE_SELF, &r);
#ifdef __APPLE__
    return (long)(r.ru_maxrss / 1024);
#else
    return (long)r.ru_maxrss;
#endif
}

static uint32_t rs = 12345;
static uint32_t rnd(void)
{
    rs ^= rs << 13;
    rs ^= rs >> 17;
    rs ^= rs << 5;
    return rs;
}

static const char* UNITS[][8] = {
    { "the quick brown fox jumps over the lazy dog 0123456789\n", 0 },
    { "naïve café résumé Ünïcødé àèìòù ÿ ñ ç\n", 0 },
    { "naïve café — ünïcødé ✓ 日本語テキスト résumé\n", 0 },
    { "emoji \xF0\x9F\x98\x80\xF0\x9F\x98\x81 mixed ascii\n", 0 },
};
static const char* NAMES[] = { "ascii", "latin1", "bmp", "astral", "invalid" };

static size_t fill(int cls, uint8_t* b, size_t n)
{
    size_t o = 0;
    if (cls == 4) {
        for (o = 0; o < n; o++) {
            uint32_t r = rnd();
            b[o] = (r & 7) ? (uint8_t)(0x20 + (r >> 8) % 90) : (uint8_t)(r >> 8);
        }
        return n;
    }
    while (o < n) {
        const char* u = UNITS[cls][0];
        size_t l = strlen(u);
        if (o + l > n)
            l = n - o;
        memcpy(b + o, u, l);
        o += l;
    }
    return o;
}

int main(int argc, char** argv)
{
    static const size_t SIZES[] = { 64, 256, 1024, 4096, 16384, 65536, 262144, 1048576 };
    JSRuntime* rt = JS_NewRuntime();
    JSContext* ctx = JS_NewContext(rt);
    uint8_t* buf = malloc(1048576 + 16);
    int quick = argc > 1 && !strcmp(argv[1], "--quick"), cls;
    size_t si;
    long r0, r1;

    printf("class\tbytes\tns_per_call\tMB_per_s\tpeak_rss_kb_after\n");
    for (cls = 0; cls < 5; cls++) {
        for (si = 0; si < sizeof SIZES / sizeof SIZES[0]; si++) {
            size_t n = SIZES[si], len = fill(cls, buf, n);
            double best = 1e30;
            int rep;
            for (rep = 0; rep < (quick ? 2 : 5); rep++) {
                long it = 0, target = (long)(3e7 / (double)(n + 200)) + 3;
                double t0, dt;
                t0 = now();
                for (it = 0; it < target; it++) {
                    JSValue v = JS_NewStringLen(ctx, (const char*)buf, len);
                    if (JS_IsException(v))
                        return 2;
                    JS_FreeValue(ctx, v);
                }
                dt = (now() - t0) / (double)target;
                if (dt < best)
                    best = dt;
            }
            printf("%s\t%zu\t%.1f\t%.1f\t%ld\n", NAMES[cls], n, best, (double)n / best * 1e3, rss_kb());
        }
    }
    {
        int round;
        fill(2, buf, 1048576);
        for (round = 0; round < 50; round++) {
            JSValue v = JS_NewStringLen(ctx, (const char*)buf, 1048576);
            JS_FreeValue(ctx, v);
        }
        r0 = rss_kb();
        for (round = 0; round < 300; round++) {
            JSValue v = JS_NewStringLen(ctx, (const char*)buf, 1048576);
            JS_FreeValue(ctx, v);
        }
        fill(4, buf, 1048576);
        for (round = 0; round < 300; round++) {
            JSValue v = JS_NewStringLen(ctx, (const char*)buf, 1048576);
            JS_FreeValue(ctx, v);
        }
        r1 = rss_kb();
        printf("rss_growth\tafter 300 bmp + 300 invalid 1MiB conversions\t%ld kB -> %ld kB\n", r0, r1);
    }
    free(buf);
    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);
    return 0;
}
