/*
 * bench_args_core.c -- CPU and memory of src/core/args against libc getopt_long (the C floor) over an option-count sweep
 * N = 16 .. 65536 and an argument-count sweep M = 16 .. 1M. One process per row so peak RSS (getrusage) is attributable.
 * Usage: bench_args_core spec|parse|pos|help|comp|getopt|growth N [R]   (see bench.sh for the sweep and the table)
 * Columns: mode N ms ns_per_item rss_kb bytes_per_item.
 */
#include <getopt.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <time.h>

#include "args/args.h"

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec * 1e3 + (double)t.tv_nsec * 1e-6;
}

static long rss_kb(void)
{
    struct rusage u;
    getrusage(RUSAGE_SELF, &u);
#ifdef __APPLE__
    return (long)(u.ru_maxrss / 1024);
#else
    return (long)u.ru_maxrss;
#endif
}

static char (*names)[24];

static void* must(void* p)
{
    if (!p)
        abort();
    return p;
}

static args_spec* build(uint32_t n, int variadic)
{
    args_spec* s = args_spec_new();
    args_cmd* r = args_spec_root(s);
    args_status st;
    args_cmd_def cd;
    uint32_t i;
    memset(&cd, 0, sizeof cd);
    cd.name = "bench";
    if (args_cmd_set(r, &cd, &st))
        abort();
    for (i = 0; i < n; i++) {
        args_opt_def d;
        memset(&d, 0, sizeof d);
        snprintf(names[i], sizeof names[i], "opt%u", i);
        d.name = names[i];
        d.type = ARGS_T_INT;
        d.description = "an integer option";
        if (args_opt_add(r, &d, &st))
            abort();
    }
    if (variadic) {
        args_pos_def p;
        memset(&p, 0, sizeof p);
        p.name = "rest";
        p.flags = ARGS_F_VARIADIC;
        if (args_pos_add(r, &p, &st))
            abort();
    }
    if (args_spec_finalize(s, &st))
        abort();
    return s;
}

static void row(const char* mode, uint32_t n, double ms, double items, long base_rss)
{
    long rss = rss_kb();
    printf("%-7s %8u %10.2f %10.1f %9ld %10.1f\n", mode, n, ms, items > 0 ? ms * 1e6 / items : 0.0, rss, items > 0 ? (double)(rss - base_rss) * 1024.0 / items : 0.0);
}

int main(int argc, char** argv)
{
    const char* mode = argc > 1 ? argv[1] : "parse";
    uint32_t n = argc > 2 ? (uint32_t)strtoul(argv[2], NULL, 10) : 1024, i, reps = argc > 3 ? (uint32_t)strtoul(argv[3], NULL, 10) : 20;
    long base = rss_kb();
    double t0;
    names = must(calloc(n > 65536 ? n : 65536, sizeof *names));
    if (!strcmp(mode, "spec")) {
        t0 = now();
        args_spec* s = build(n, 0);
        row("spec", n, now() - t0, n, base);
        args_spec_free(s);
    } else if (!strcmp(mode, "parse")) {
        args_spec* s = build(n, 0);
        char** av = must(calloc(n, sizeof(char*)));
        args_parse_opts po;
        args_result* r;
        memset(&po, 0, sizeof po);
        for (i = 0; i < n; i++) {
            av[i] = must(malloc(40));
            snprintf(av[i], 40, "--opt%u=%u", n - 1u - i, i);
        }
        base = rss_kb();
        t0 = now();
        r = args_parse(s, &po, n, (const char* const*)av);
        row("parse", n, now() - t0, n, base);
        if (!r || args_res_code(r))
            return 1;
        args_result_free(r);
    } else if (!strcmp(mode, "pos")) {
        args_spec* s = build(8, 1);
        char** av = must(calloc(n, sizeof(char*)));
        args_parse_opts po;
        args_result* r;
        memset(&po, 0, sizeof po);
        for (i = 0; i < n; i++)
            av[i] = (i & 7u) == 0 ? "--opt1=5" : "value";
        base = rss_kb();
        t0 = now();
        r = args_parse(s, &po, n, (const char* const*)av);
        row("pos", n, now() - t0, n, base);
        if (!r || args_res_code(r))
            return 1;
        args_result_free(r);
    } else if (!strcmp(mode, "help") || !strcmp(mode, "comp")) {
        args_spec* s = build(n, 0);
        dyn_sb_t sb;
        dyn_sb_init(&sb);
        base = rss_kb();
        t0 = now();
        if (mode[0] == 'h')
            args_help(args_spec_root(s), 80, &sb);
        else
            args_completion(s, ARGS_SH_BASH, "bench", &sb);
        row(mode, n, now() - t0, n, base);
        dyn_sb_free(&sb);
    } else if (!strcmp(mode, "getopt")) {
        struct option* lo = must(calloc((size_t)n + 1u, sizeof *lo));
        char** av = must(calloc((size_t)n + 1u, sizeof(char*)));
        int c, seen = 0;
        for (i = 0; i < n; i++) {
            snprintf(names[i], sizeof names[i], "opt%u", i);
            lo[i].name = names[i];
            lo[i].has_arg = required_argument;
            lo[i].val = 1;
            av[i + 1] = must(malloc(40));
            snprintf(av[i + 1], 40, "--opt%u=%u", n - 1u - i, i);
        }
        av[0] = "bench";
        base = rss_kb();
        opterr = 0;
        optind = 1;
#ifndef __GLIBC__
        optreset = 1;
#else
        optind = 0;
#endif
        t0 = now();
        while ((c = getopt_long((int)n + 1, av, "", lo, NULL)) != -1)
            seen += c == 1;
        row("getopt", n, now() - t0, n, base);
        if ((uint32_t)seen != n)
            return 1;
    } else if (!strcmp(mode, "growth")) {
        args_spec* s = build(256, 1);
        char* av[32];
        uint32_t k;
        long first = 0;
        args_parse_opts po;
        memset(&po, 0, sizeof po);
        for (k = 0; k < 32; k++)
            av[k] = (k & 3u) == 0 ? "--opt3=9" : "value";
        for (i = 0; i < reps; i++) {
            args_result* r = args_parse(s, &po, 32, (const char* const*)av);
            if (!r || args_res_code(r))
                return 1;
            args_result_free(r);
            if (i == reps / 10u)
                first = rss_kb();
        }
        printf("growth  rounds=%u rss_after_10pct=%ldKB rss_end=%ldKB delta=%ldKB\n", reps, first, rss_kb(), rss_kb() - first);
    } else
        return 2;
    return 0;
}
