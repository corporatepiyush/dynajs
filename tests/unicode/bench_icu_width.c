/*
 * bench_icu_width.c -- ICU reference for bench_unicode_width: ./bench_icu FILE REPS prints count (ubrk grapheme boundaries over UText)
 * and width (sum of East Asian Width per code point: W/F = 2, Mn/Me/Cf/Cc zero, else 1), the closest ICU offers. Test-only harness.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/resource.h>
#include <time.h>
#include <unicode/ubrk.h>
#include <unicode/uchar.h>
#include <unicode/utext.h>
#include <unicode/utf8.h>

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
    return (double)r.ru_maxrss / 1048576.0;
}

static UBreakIterator* g_it;
static UText* g_ut;

static uint64_t icu_count(const uint8_t* b, size_t n)
{
    UErrorCode e = U_ZERO_ERROR;
    uint64_t c = 0;
    g_ut = utext_openUTF8(g_ut, (const char*)b, (int64_t)n, &e);
    if (!g_it)
        g_it = ubrk_open(UBRK_CHARACTER, "en", NULL, 0, &e);
    if (U_FAILURE(e))
        return 0;
    ubrk_setUText(g_it, g_ut, &e);
    while (ubrk_next(g_it) != UBRK_DONE)
        c++;
    return c;
}

static uint64_t icu_width(const uint8_t* b, size_t n)
{
    uint64_t w = 0;
    int32_t i = 0, len = (int32_t)n;
    while (i < len) {
        UChar32 c;
        int eaw;
        U8_NEXT(b, i, len, c);
        if (c < 0)
            c = 0xFFFD;
        eaw = u_getIntPropertyValue(c, UCHAR_EAST_ASIAN_WIDTH);
        if (eaw == U_EA_WIDE || eaw == U_EA_FULLWIDTH)
            w += 2;
        else {
            int gc = u_charType(c);
            if (!(gc == U_NON_SPACING_MARK || gc == U_ENCLOSING_MARK || gc == U_FORMAT_CHAR || gc == U_CONTROL_CHAR))
                w += 1;
        }
    }
    return w;
}

int main(int argc, char** argv)
{
    FILE* f;
    uint8_t* b;
    size_t n;
    int reps, i, k, inner;
    double best = 1e18, t;
    uint64_t c = 0, w = 0;
    if (argc < 3)
        return 2;
    f = fopen(argv[1], "rb");
    if (!f)
        return 1;
    fseek(f, 0, SEEK_END);
    n = (size_t)ftell(f);
    fseek(f, 0, SEEK_SET);
    b = malloc(n);
    if (!b || fread(b, 1, n, f) != n)
        return 1;
    fclose(f);
    reps = atoi(argv[2]);
    inner = (int)(4194304 / (n ? n : 1)) + 1;
    for (i = 0; i < reps; i++) {
        t = now_ms();
        for (k = 0; k < inner; k++)
            c = icu_count(b, n);
        t = (now_ms() - t) / inner;
        if (t < best)
            best = t;
    }
    printf("icu-count\t%s\t%zu\t%d\t%.4f\t%.1f\t%.2f\t%.1f\t%llu\n", argv[1], n, reps, best, (double)n / 1048576.0 / (best / 1e3), c ? best * 1e6 / (double)c : 0.0, rss_mb(),
        (unsigned long long)c);
    best = 1e18;
    for (i = 0; i < reps; i++) {
        t = now_ms();
        for (k = 0; k < inner; k++)
            w = icu_width(b, n);
        t = (now_ms() - t) / inner;
        if (t < best)
            best = t;
    }
    printf("icu-width-cp\t%s\t%zu\t%d\t%.4f\t%.1f\t%.2f\t%.1f\t%llu\n", argv[1], n, reps, best, (double)n / 1048576.0 / (best / 1e3), c ? best * 1e6 / (double)c : 0.0, rss_mb(),
        (unsigned long long)w);
    return 0;
}
