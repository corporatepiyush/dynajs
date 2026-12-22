/*
 * bench_prompt_core.c -- CPU and memory of src/core/prompt against the hardware floor and a naive matcher.
 * Build and run: dash tests/term/bench_prompt.sh   (clang -O2, no sanitizers; one process per measurement so RSS is attributable).
 * Floor: a boolean subsequence scan over the same labels (no scoring, no sorting): what a filter that only keeps or drops items costs.
 * Kinds: build (pr_list_add N items), type (six keystrokes of one path-like query, incremental refilter), erase (the same six backspaces),
 * fuzzy (pr_fz_score over N items, no list), floor (subsequence scan), cmd (cursor moves and a 20-row render over the full view),
 * growth (rounds of build/query/free: RSS plateau). Sizes N = 64 .. 1M items; labels are path-like, 20 to 40 bytes.
 */
#include "dyn-prompt.h"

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

static size_t label(size_t i, uint8_t* b)
{
    static const char* const dirs[] = { "src", "tests", "tools", "docs", "examples", "build", "lib", "include" };
    static const char* const exts[] = { "c", "h", "js", "md", "tsv", "sh" };
    return (size_t)snprintf((char*)b, 64, "%s/mod%zu/file-%zu.%s", dirs[i % 8], (i * 7) % 97, i, exts[i % 6]);
}

static pr_list_t* build(size_t n)
{
    pr_list_cfg_t c;
    pr_list_t* l;
    size_t i;
    memset(&c, 0, sizeof c);
    l = pr_list_new(&c);
    (void)pr_list_reserve(l, n, n * 32);
    for (i = 0; i < n; i++) {
        uint8_t b[64];
        size_t k = label(i, b);
        if (pr_list_add(l, b, k, NULL, 0, 0))
            abort();
    }
    return l;
}

static const char* const KEYS[] = { "s", "sr", "src", "src/", "src/m", "src/m1" };

static int subseq(const uint8_t* q, size_t nq, const uint8_t* s, size_t ns)
{
    size_t i = 0, j;
    for (j = 0; j < ns && i < nq; j++)
        if (q[i] == s[j])
            i++;
    return i == nq;
}

static void report(const char* kind, size_t n, double secs, size_t units, long rss0)
{
    long r = rss_kb();
    printf("%-8s N=%-8zu %10.3f ms  %9.1f ns/item  rss=%ldMB  +%.1f B/item\n", kind, n, secs * 1e3, secs * 1e9 / (double)(units ? units : 1), r / 1024, n ? (double)(r - rss0) * 1024.0 / (double)n : 0.0);
}

int main(int argc, char** argv)
{
    const char* kind = argc > 1 ? argv[1] : "build";
    size_t n = argc > 2 ? (size_t)atol(argv[2]) : 4096, i, k;
    int reps = argc > 3 ? atoi(argv[3]) : 0;
    long rss0 = rss_kb();
    double t0;
    pr_list_t* l;
    if (!strcmp(kind, "build")) {
        t0 = now();
        l = build(n);
        report("build", n, now() - t0, n, rss0);
        pr_list_free(l);
    } else if (!strcmp(kind, "type")) {
        double tot = 0, per[6];
        l = build(n);
        rss0 = rss_kb();
        for (k = 0; k < 6; k++) {
            t0 = now();
            if (pr_list_set_query(l, (const uint8_t*)KEYS[k], strlen(KEYS[k])) < 0)
                abort();
            per[k] = now() - t0;
            tot += per[k];
        }
        report("type", n, tot, n * 6, rss0);
        printf("         keystroke ms: %.3f %.3f %.3f %.3f %.3f %.3f\n", per[0] * 1e3, per[1] * 1e3, per[2] * 1e3, per[3] * 1e3, per[4] * 1e3, per[5] * 1e3);
        pr_list_free(l);
    } else if (!strcmp(kind, "erase")) {
        double tot = 0;
        l = build(n);
        (void)pr_list_set_query(l, (const uint8_t*)KEYS[5], strlen(KEYS[5]));
        rss0 = rss_kb();
        for (k = 6; k-- > 0;) {
            t0 = now();
            if (pr_list_set_query(l, (const uint8_t*)KEYS[k], strlen(KEYS[k])) < 0)
                abort();
            tot += now() - t0;
        }
        report("erase", n, tot, n * 6, rss0);
        pr_list_free(l);
    } else if (!strcmp(kind, "fuzzy")) {
        pr_fz_t* fz;
        long hits = 0;
        if (pr_fz_new(&fz, NULL, (const uint8_t*)"smf1", 4))
            abort();
        t0 = now();
        for (i = 0; i < n; i++) {
            uint8_t b[64];
            size_t kk = label(i, b);
            int32_t sc;
            uint32_t ncp;
            hits += pr_fz_score(fz, b, kk, &sc, &ncp) == 1;
        }
        report("fuzzy", n, now() - t0, n, rss0);
        printf("         hits %ld\n", hits);
        pr_fz_free(fz);
    } else if (!strcmp(kind, "floor")) {
        long hits = 0;
        t0 = now();
        for (i = 0; i < n; i++) {
            uint8_t b[64];
            size_t kk = label(i, b);
            hits += subseq((const uint8_t*)"smf1", 4, b, kk);
        }
        report("floor", n, now() - t0, n, rss0);
        printf("         hits %ld\n", hits);
    } else if (!strcmp(kind, "cmd")) {
        pr_list_view_t v;
        size_t moves = 2000;
        l = build(n);
        rss0 = rss_kb();
        t0 = now();
        for (i = 0; i < moves; i++) {
            (void)pr_list_cmd(l, i % 7 == 6 ? PR_C_PAGE_UP : PR_C_DOWN);
            if (pr_list_render(l, 80, 20, PR_R_HIGHLIGHT, &v))
                abort();
        }
        report("cmd", n, now() - t0, moves, rss0);
        pr_list_free(l);
    } else if (!strcmp(kind, "growth")) {
        size_t round;
        long first = 0;
        for (round = 0; round < (size_t)(reps ? reps : 40); round++) {
            l = build(n);
            for (k = 0; k < 6; k++)
                (void)pr_list_set_query(l, (const uint8_t*)KEYS[k], strlen(KEYS[k]));
            pr_list_free(l);
            if (round == 3)
                first = rss_kb();
        }
        printf("growth   N=%-8zu rounds=%d rss after 4 rounds %ldMB, at end %ldMB\n", n, reps ? reps : 40, first / 1024, rss_kb() / 1024);
    } else {
        fprintf(stderr, "unknown kind\n");
        return 2;
    }
    return 0;
}
