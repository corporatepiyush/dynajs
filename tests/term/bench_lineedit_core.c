/*
 * bench_lineedit_core.c -- CPU and memory of src/core/lineedit against the hardware floor (memmove) and a naive flat array.
 * Build and run: dash tests/term/bench_lineedit.sh   (clang -O2, no sanitizers; one process per measurement so RSS is attributable).
 * Floor: memmove of the bytes a flat array must shift. Naive: a flat byte array that memmoves the tail on every insert and
 * delete and finds the previous grapheme by the same lineedit core library. Sizes N = 64 .. 1M graphemes; history up to 1M entries (dedupe all up to 256K).
 * Kinds: type-end (append), type-mid (typing in the middle), jump (alternating C-a / C-e then one insert: the gap buffer's worst
 * case), move (one grapheme left/right across the line), render (80 columns, whole line), hist (add + dedupe-all + prefix search),
 * undo (type N then undo all), growth (200 build/clear rounds: RSS plateau).
 */
#include "dyn-lineedit.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <time.h>

static void* xalloc(size_t a, size_t b, size_t add)
{
    void* p;
    if (b && a > (SIZE_MAX - add) / b)
        abort();
    p = malloc(a * b + add);
    if (!p)
        abort();
    return p;
}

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

static const char* const KIND_TEXT[] = { "a", "\xe4\xb8\xad", "e\xcc\x81", "\xf0\x9f\x91\xa8\xe2\x80\x8d\xf0\x9f\x91\xa9\xe2\x80\x8d\xf0\x9f\x91\xa7" };
static const char* const KIND_NAME[] = { "ascii", "cjk", "combining", "zwj" };

static le_t* mk(size_t n, int kind, size_t maxb)
{
    le_cfg_t c;
    le_t* e;
    size_t i, k = strlen(KIND_TEXT[kind]);
    uint8_t* b = (uint8_t*)xalloc(n, k, 1);
    memset(&c, 0, sizeof c);
    c.max_bytes = maxb;
    c.undo_bytes = (size_t)1 << 20;
    e = le_new(&c);
    for (i = 0; i < n; i++)
        memcpy(b + i * k, KIND_TEXT[kind], k);
    (void)le_set(e, b, n * k, n * k);
    free(b);
    return e;
}

static void report(const char* what, const char* kind, size_t n, double secs, size_t ops, long rss0)
{
    printf("%-10s %-9s N=%-8zu %9.1f ns/op   %8.3f ms total   rss %6ld KB (+%ld KB)\n", what, kind, n, secs * 1e9 / (double)(ops ? ops : 1), secs * 1e3, rss_kb(), rss_kb() - rss0);
}

static void m_type(size_t n, int kind, int mid)
{
    long r0 = rss_kb();
    le_t* e = mk(n, kind, LE_MAX_BYTES_LIMIT);
    size_t ops = 20000, i, k = strlen(KIND_TEXT[kind]);
    double t;
    if (mid) {
        (void)le_set_cursor(e, n * k / 2 / k * k);
    }
    t = now();
    for (i = 0; i < ops; i++)
        (void)le_insert(e, (const uint8_t*)KIND_TEXT[kind], k);
    report(mid ? "type-mid" : "type-end", KIND_NAME[kind], n, now() - t, ops, r0);
    le_free(e);
}

static void m_naive(size_t n, int kind, int jump)
{
    long r0 = rss_kb();
    size_t k = strlen(KIND_TEXT[kind]), len = n * k, ops = jump ? 2000 : 20000, i, cur = jump ? 0 : len / 2;
    uint8_t* b = (uint8_t*)xalloc(ops, k, len + 16);
    double t;
    for (i = 0; i < n; i++)
        memcpy(b + i * k, KIND_TEXT[kind], k);
    t = now();
    for (i = 0; i < ops; i++) {
        if (jump)
            cur = (i & 1) ? len : 0;
        memmove(b + cur + k, b + cur, len - cur);
        memcpy(b + cur, KIND_TEXT[kind], k);
        len += k;
        cur += k;
    }
    report(jump ? "naive-jump" : "naive-mid", KIND_NAME[kind], n, now() - t, ops, r0);
    free(b);
}

static void m_jump(size_t n, int kind)
{
    long r0 = rss_kb();
    le_t* e = mk(n, kind, LE_MAX_BYTES_LIMIT);
    size_t ops = 2000, i, k = strlen(KIND_TEXT[kind]);
    double t = now();
    for (i = 0; i < ops; i++) {
        (void)le_key(e, (i & 1) ? "C-e" : "C-a", 3);
        (void)le_insert(e, (const uint8_t*)KIND_TEXT[kind], k);
    }
    report("jump", KIND_NAME[kind], n, now() - t, ops, r0);
    le_free(e);
}

static void m_move(size_t n, int kind)
{
    long r0 = rss_kb();
    le_t* e = mk(n, kind, LE_MAX_BYTES_LIMIT);
    size_t ops = n < 100000 ? n : 100000, i;
    double t;
    (void)le_key(e, "C-a", 3);
    (void)le_key(e, "C-e", 3);
    t = now();
    for (i = 0; i < ops; i++)
        (void)le_key(e, "left", 4);
    report("move-left", KIND_NAME[kind], n, now() - t, ops, r0);
    t = now();
    for (i = 0; i < ops; i++)
        (void)le_key(e, "right", 5);
    report("move-right", KIND_NAME[kind], n, now() - t, ops, r0);
    le_free(e);
}

static void m_render(size_t n, int kind)
{
    long r0 = rss_kb();
    le_t* e = mk(n, kind, LE_MAX_BYTES_LIMIT);
    le_view_t v;
    size_t i, rounds = n >= 100000 ? 3 : 20;
    double t = now();
    for (i = 0; i < rounds; i++)
        (void)le_render(e, 80, 2, &v);
    report("render", KIND_NAME[kind], n, now() - t, rounds, r0);
    le_free(e);
}

static void m_undo(size_t n, int kind)
{
    long r0 = rss_kb();
    le_t* e = mk(0, kind, LE_MAX_BYTES_LIMIT);
    size_t i, k = strlen(KIND_TEXT[kind]), steps = 0, un, redo;
    double t = now();
    for (i = 0; i < n; i++) {
        (void)le_insert(e, (const uint8_t*)KIND_TEXT[kind], k);
        if (i % 6 == 5)
            (void)le_insert(e, (const uint8_t*)" ", 1);
    }
    report("type", KIND_NAME[kind], n, now() - t, n, r0);
    un = le_undo_count(e, &redo);
    t = now();
    while (le_key(e, "C-_", 3) == (int)LE_EV_CHANGED)
        steps++;
    report("undo-all", KIND_NAME[kind], n, now() - t, steps ? steps : 1, r0);
    printf("           undo steps kept %zu of %zu typed words\n", un, n / 6);
    le_free(e);
}

static void m_hist(size_t n, int dedupe)
{
    long r0 = rss_kb();
    le_cfg_t c;
    le_t* e;
    size_t i, hits = 0;
    char line[64];
    double t;
    memset(&c, 0, sizeof c);
    c.hist_max = n;
    c.hist_bytes = (size_t)256 << 20;
    c.dedupe = (uint32_t)dedupe;
    e = le_new(&c);
    t = now();
    for (i = 0; i < n; i++) {
        int l = snprintf(line, sizeof line, "command %zu --flag=%zu /path/to/file", (i * 2654435761u) % (n / 2 + 1), i % 7);
        (void)le_hist_add(e, (const uint8_t*)line, (size_t)l);
    }
    report(dedupe == 2 ? "hist-all" : dedupe == 1 ? "hist-cons" : "hist-none", "ascii", n, now() - t, n, r0);
    printf("           entries %zu  bytes/entry %.1f\n", le_hist_count(e), le_hist_count(e) ? (double)(rss_kb() - r0) * 1024.0 / (double)le_hist_count(e) : 0.0);
    (void)le_insert(e, (const uint8_t*)"command 1", 9);
    t = now();
    for (i = 0; i < 50; i++)
        hits += (size_t)(le_key(e, "M-p", 3) > 0);
    report("hsearch", "ascii", n, now() - t, 50, r0);
    (void)le_key(e, "C-r", 3);
    (void)le_insert(e, (const uint8_t*)"zzz-no-match", 12);
    t = now();
    (void)le_insert(e, (const uint8_t*)"!", 1);
    report("isearch-miss", "ascii", n, now() - t, 1, r0);
    (void)hits;
    le_free(e);
}

static void m_growth(void)
{
    le_t* e = mk(0, 0, LE_MAX_BYTES_LIMIT);
    size_t round, i;
    long r20 = 0, r60 = 0, r100 = 0, after;
    uint8_t* b = (uint8_t*)xalloc(100000, 1, 0);
    memset(b, 'x', 100000);
    for (round = 0; round < 200; round++) {
        (void)le_insert(e, b, 100000);
        for (i = 0; i < 50; i++)
            (void)le_key(e, "C-a", 3);
        (void)le_key(e, "C-k", 3);
        (void)le_key(e, "C-y", 3);
        le_clear(e);
        if (round == 19)
            r20 = rss_kb();
        if (round == 59)
            r60 = rss_kb();
        if (round == 99)
            r100 = rss_kb();
    }
    after = rss_kb();
    printf("growth     rounds=200 rss KB after round 20/60/100/200: %ld %ld %ld %ld\n", r20, r60, r100, after);
    free(b);
    le_free(e);
}

int main(int argc, char** argv)
{
    const char* m = argc > 1 ? argv[1] : "";
    size_t n = argc > 2 ? (size_t)strtoull(argv[2], NULL, 10) : 1000;
    int kind = argc > 3 ? atoi(argv[3]) : 0;
    if (!strcmp(m, "type-end"))
        m_type(n, kind, 0);
    else if (!strcmp(m, "type-mid"))
        m_type(n, kind, 1);
    else if (!strcmp(m, "naive-mid"))
        m_naive(n, kind, 0);
    else if (!strcmp(m, "naive-jump"))
        m_naive(n, kind, 1);
    else if (!strcmp(m, "jump"))
        m_jump(n, kind);
    else if (!strcmp(m, "move"))
        m_move(n, kind);
    else if (!strcmp(m, "render"))
        m_render(n, kind);
    else if (!strcmp(m, "undo"))
        m_undo(n, kind);
    else if (!strcmp(m, "hist"))
        m_hist(n, kind);
    else if (!strcmp(m, "growth"))
        m_growth();
    else {
        fprintf(stderr, "usage: bench_lineedit_core type-end|type-mid|naive-mid|naive-jump|jump|move|render|undo|hist|growth N [kind]\n");
        return 2;
    }
    return 0;
}
