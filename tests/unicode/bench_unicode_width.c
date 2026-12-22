/*
 * bench_unicode_width.c -- CPU and memory of the core: ./bench_uw gen KIND BYTES FILE | run FILE REPS | sweep KIND BYTES REPS | growth KIND BYTES REPS
 * Kinds: ascii latin cjk emoji indic mixed. Output is one TSV row: op, kind, bytes, reps, best ms, MB/s, ns/cluster, peak RSS MB, result.
 * Peak RSS is the process high-water mark, so a sweep runs one size per process (tools/bench-unicode.sh).
 */
#include "dyn-unicode-width.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <time.h>

static double now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec * 1e3 + (double)t.tv_nsec / 1e6;
}

static double rss_mb(void)
{
    struct rusage r;
    getrusage(RUSAGE_SELF, &r);
#ifdef __APPLE__
    return (double)r.ru_maxrss / 1048576.0;
#else
    return (double)r.ru_maxrss / 1024.0;
#endif
}

static uint64_t rs = 88172645463325252ull;
static uint32_t rnd(void)
{
    rs ^= rs << 13;
    rs ^= rs >> 7;
    rs ^= rs << 17;
    return (uint32_t)(rs >> 11);
}

static size_t put(uint8_t* o, uint32_t c)
{
    if (c < 0x80) {
        o[0] = (uint8_t)c;
        return 1;
    }
    if (c < 0x800) {
        o[0] = (uint8_t)(0xC0 | c >> 6);
        o[1] = (uint8_t)(0x80 | (c & 0x3F));
        return 2;
    }
    if (c < 0x10000) {
        o[0] = (uint8_t)(0xE0 | c >> 12);
        o[1] = (uint8_t)(0x80 | (c >> 6 & 0x3F));
        o[2] = (uint8_t)(0x80 | (c & 0x3F));
        return 3;
    }
    o[0] = (uint8_t)(0xF0 | c >> 18);
    o[1] = (uint8_t)(0x80 | (c >> 12 & 0x3F));
    o[2] = (uint8_t)(0x80 | (c >> 6 & 0x3F));
    o[3] = (uint8_t)(0x80 | (c & 0x3F));
    return 4;
}

static const char* const WORDS[] = { "the ", "quick ", "brown ", "fox ", "jumps ", "over ", "a ", "lazy ", "dog, ", "and ", "runs ", "away. ", "Unicode ", "text ", "width " };

static size_t gen_unit(const char* kind, uint8_t* o)
{
    size_t n = 0, i;
    uint32_t r = rnd();
    if (!strcmp(kind, "ascii")) {
        const char* w = WORDS[r % 15];
        for (i = 0; w[i]; i++)
            o[n++] = (uint8_t)w[i];
    } else if (!strcmp(kind, "latin")) {
        static const uint32_t L[] = { 0xE9, 0xE8, 0xFC, 0xF1, 0xE7, 0xDF, 0xE5 };
        const char* w = WORDS[r % 15];
        for (i = 0; w[i]; i++)
            o[n++] = (uint8_t)w[i];
        if (r & 4)
            n += put(o + n, L[(r >> 4) % 7]);
        if (r % 11 == 0) {
            n += put(o + n, 'e');
            n += put(o + n, 0x301);
        }
    } else if (!strcmp(kind, "cjk")) {
        n += put(o + n, 0x4E00 + r % 20000);
        if (r % 9 == 0)
            n += put(o + n, 0x3001);
    } else if (!strcmp(kind, "emoji")) {
        uint32_t k = r % 8;
        if (k == 0) {
            n += put(o + n, 0x1F468);
            n += put(o + n, 0x200D);
            n += put(o + n, 0x1F469);
            n += put(o + n, 0x200D);
            n += put(o + n, 0x1F467);
        } else if (k == 1) {
            n += put(o + n, 0x1F1E6 + (r >> 4) % 26);
            n += put(o + n, 0x1F1E6 + (r >> 9) % 26);
        } else if (k == 2) {
            n += put(o + n, 0x1F44D);
            n += put(o + n, 0x1F3FB + (r >> 4) % 5);
        } else if (k == 3) {
            n += put(o + n, 0x2764);
            n += put(o + n, 0xFE0F);
        } else if (k == 4) {
            n += put(o + n, '1');
            n += put(o + n, 0xFE0F);
            n += put(o + n, 0x20E3);
        } else {
            n += put(o + n, 0x1F600 + (r >> 4) % 80);
        }
    } else if (!strcmp(kind, "indic")) {
        static const uint32_t C[] = { 0x915, 0x916, 0x917, 0x918, 0x91A, 0x91F, 0x924, 0x92A, 0x92E, 0x930, 0x937 };
        n += put(o + n, C[r % 11]);
        if (r & 8) {
            n += put(o + n, 0x94D);
            n += put(o + n, C[(r >> 8) % 11]);
        }
        if (r & 16)
            n += put(o + n, 0x93E);
        if (r % 7 == 0)
            n += put(o + n, 0x20);
    } else {
        uint32_t k = r % 20;
        if (k < 13) {
            const char* w = WORDS[(r >> 5) % 15];
            for (i = 0; w[i]; i++)
                o[n++] = (uint8_t)w[i];
        } else if (k < 15) {
            n += put(o + n, 0xE9);
        } else if (k < 18) {
            n += put(o + n, 0x4E00 + (r >> 5) % 20000);
        } else if (k == 18) {
            n += put(o + n, 0x1F600 + (r >> 5) % 80);
        } else {
            n += put(o + n, 0x1F468);
            n += put(o + n, 0x200D);
            n += put(o + n, 0x1F469);
        }
    }
    return n;
}

static uint8_t* gen(const char* kind, size_t bytes)
{
    uint8_t* b = malloc(bytes + 16);
    size_t n = 0;
    if (!b)
        return NULL;
    rs = 88172645463325252ull;
    while (n + 16 <= bytes)
        n += gen_unit(kind, b + n);
    while (n < bytes)
        b[n++] = ' ';
    return b;
}

static void row(const char* op, const char* kind, size_t bytes, int reps, double best, uint64_t clusters, uint64_t res)
{
    printf("%s\t%s\t%zu\t%d\t%.4f\t%.1f\t%.2f\t%.1f\t%llu\n", op, kind, bytes, reps, best, (double)bytes / 1048576.0 / (best / 1e3), clusters ? best * 1e6 / (double)clusters : 0.0, rss_mb(),
        (unsigned long long)res);
}

static const char* only;

static void measure(const char* kind, const uint8_t* b, size_t bytes, int reps)
{
    uw_opts o = uw_opts_default();
    uint64_t w = 0, c = 0;
    double best, t;
    int i, k, inner = (int)(4194304 / (bytes ? bytes : 1)) + 1;
    for (t = now_ms(); now_ms() - t < 300;)
        uw_count(&o, b, bytes, &c);
    best = 1e18;
    for (i = 0; i < reps && (!only || !strcmp(only, "count")); i++) {
        t = now_ms();
        for (k = 0; k < inner; k++)
            uw_count(&o, b, bytes, &c);
        t = (now_ms() - t) / inner;
        if (t < best)
            best = t;
    }
    if (!only || !strcmp(only, "count"))
        row("count", kind, bytes, reps, best, c, c);
    best = 1e18;
    for (i = 0; i < reps && (!only || !strcmp(only, "width")); i++) {
        t = now_ms();
        for (k = 0; k < inner; k++)
            uw_width(&o, b, bytes, &w);
        t = (now_ms() - t) / inner;
        if (t < best)
            best = t;
    }
    if (!only || !strcmp(only, "width"))
        row("width", kind, bytes, reps, best, c, w);
}

int main(int argc, char** argv)
{
    if (argc >= 5 && !strcmp(argv[1], "gen")) {
        size_t bytes = (size_t)strtoull(argv[3], NULL, 10);
        uint8_t* b = gen(argv[2], bytes);
        FILE* f = fopen(argv[4], "wb");
        if (!b || !f || fwrite(b, 1, bytes, f) != bytes)
            return 1;
        fclose(f);
        free(b);
        return 0;
    }
    if (argc >= 4 && !strcmp(argv[1], "run")) {
        FILE* f = fopen(argv[2], "rb");
        uint8_t* b;
        size_t n;
        if (!f)
            return 1;
        fseek(f, 0, SEEK_END);
        n = (size_t)ftell(f);
        fseek(f, 0, SEEK_SET);
        b = malloc(n + 1);
        if (!b || fread(b, 1, n, f) != n)
            return 1;
        fclose(f);
        measure("file", b, n, atoi(argv[3]));
        free(b);
        return 0;
    }
    if (argc >= 5 && !strcmp(argv[1], "sweep")) {
        size_t bytes = (size_t)strtoull(argv[3], NULL, 10);
        uint8_t* b = gen(argv[2], bytes);
        if (!b)
            return 1;
        only = argc > 5 ? argv[5] : NULL;
        measure(argv[2], b, bytes, atoi(argv[4]));
        free(b);
        return 0;
    }
    if (argc >= 5 && !strcmp(argv[1], "growth")) {
        size_t bytes = (size_t)strtoull(argv[3], NULL, 10);
        int reps = atoi(argv[4]), i;
        double first = 0, last = 0;
        for (i = 0; i < reps; i++) {
            uint8_t* b = gen(argv[2], bytes);
            uw_opts o = uw_opts_default();
            uint64_t w, c;
            if (!b)
                return 1;
            uw_width(&o, b, bytes, &w);
            uw_count(&o, b, bytes, &c);
            free(b);
            if (i == 0)
                first = rss_mb();
            last = rss_mb();
        }
        printf("growth\t%s\t%zu\t%d\t0\t0\t0\t%.1f\t%.1f\n", argv[2], bytes, reps, last, last - first);
        return 0;
    }
    fprintf(stderr, "usage: bench_uw gen KIND BYTES FILE | run FILE REPS | sweep KIND BYTES REPS | growth KIND BYTES REPS\n");
    return 2;
}
