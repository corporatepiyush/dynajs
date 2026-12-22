#ifndef DS_SA_H
#define DS_SA_H
#define _DEFAULT_SOURCE 1
#define _DARWIN_C_SOURCE 1
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/resource.h>
#include "ds-alloc.h"
#include "ds-cell.h"

static long sa_checks, sa_fails;
static long sa_live_allocs, sa_alloc_calls, sa_fail_at, sa_fail_from;
static long sa_live_bytes, sa_peak_bytes;
static long sa_vals;

#define SA_OK(c, msg) do { sa_checks++; if (!(c)) { sa_fails++; fprintf(stderr, "FAIL %s:%d %s\n", __FILE__, __LINE__, msg); } } while (0)

typedef struct {
    size_t n;
} sa_hdr;

static inline void* sa_malloc(size_t n)
{
    sa_hdr* h;
    sa_alloc_calls++;
    if ((sa_fail_at && sa_alloc_calls == sa_fail_at) || (sa_fail_from && sa_alloc_calls >= sa_fail_from))
        return NULL;
    h = (sa_hdr*)malloc(sizeof(sa_hdr) * 2 + n);
    if (!h)
        return NULL;
    h->n = n;
    sa_live_allocs++;
    sa_live_bytes += (long)n;
    if (sa_live_bytes > sa_peak_bytes)
        sa_peak_bytes = sa_live_bytes;
    return (char*)h + sizeof(sa_hdr) * 2;
}

static inline void sa_free(void* p)
{
    sa_hdr* h;
    if (!p)
        return;
    h = (sa_hdr*)((char*)p - sizeof(sa_hdr) * 2);
    sa_live_allocs--;
    sa_live_bytes -= (long)h->n;
    free(h);
}

static inline void* sa_realloc(void* p, size_t n)
{
    void* q;
    sa_hdr* h;
    if (!p)
        return sa_malloc(n);
    sa_alloc_calls++;
    if ((sa_fail_at && sa_alloc_calls == sa_fail_at) || (sa_fail_from && sa_alloc_calls >= sa_fail_from))
        return NULL;
    h = (sa_hdr*)((char*)p - sizeof(sa_hdr) * 2);
    q = malloc(sizeof(sa_hdr) * 2 + n);
    if (!q)
        return NULL;
    memcpy((char*)q + sizeof(sa_hdr) * 2, p, h->n < n ? h->n : n);
    sa_live_bytes += (long)n - (long)h->n;
    if (sa_live_bytes > sa_peak_bytes)
        sa_peak_bytes = sa_live_bytes;
    ((sa_hdr*)q)->n = n;
    free(h);
    return (char*)q + sizeof(sa_hdr) * 2;
}

static inline void sa_hook(void)
{
    dyn_ds_set_allocator(sa_malloc, sa_realloc, sa_free);
}

static inline dyn_cell_t sa_cell(uint64_t v)
{
    dyn_cell_t c;
    c.w[0] = v;
    c.w[1] = 0xC0FFEEull;
    sa_vals++;
    return c;
}

static inline void sa_release(void* ud, const dyn_cell_t* c)
{
    (void)ud;
    if (c->w[1] != 0xC0FFEEull)
        abort();
    sa_vals--;
}

static inline void sa_dup(void* ud, const dyn_cell_t* in, dyn_cell_t* out)
{
    (void)ud;
    *out = *in;
    sa_vals++;
}

static inline int sa_eq(void* ud, const dyn_cell_t* a, const dyn_cell_t* b)
{
    (void)ud;
    return a->w[0] == b->w[0];
}

static inline int sa_eq_abort(void* ud, const dyn_cell_t* a, const dyn_cell_t* b)
{
    (void)ud;
    (void)a;
    (void)b;
    return -5;
}

static inline int sa_num(void* ud, const dyn_cell_t* c, double* out)
{
    (void)ud;
    if (c->w[0] >= 1000000000ull)
        return 0;
    *out = (double)c->w[0];
    return 1;
}

static uint64_t sa_rng = 0x9E3779B97F4A7C15ull;
static inline uint64_t sa_rand(void)
{
    sa_rng ^= sa_rng << 13;
    sa_rng ^= sa_rng >> 7;
    sa_rng ^= sa_rng << 17;
    return sa_rng;
}

static inline double sa_now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e9 + (double)ts.tv_nsec;
}

static long sa_peak_rss_kb(void)
{
    struct rusage ru;
    getrusage(RUSAGE_SELF, &ru);
#ifdef __APPLE__
    return ru.ru_maxrss / 1024;
#else
    return ru.ru_maxrss;
#endif
}

typedef int (*sa_scenario)(void);

static inline void sa_oom_sweep(const char* name, sa_scenario fn)
{
    long k, fails_seen = 0;
    for (k = 1; k < 100000; k++) {
        int r;
        long vals0 = sa_vals;
        sa_alloc_calls = 0;
        sa_fail_at = k;
        r = fn();
        sa_fail_at = 0;
        SA_OK(sa_live_allocs == 0, "oom: allocations leaked");
        SA_OK(sa_vals == vals0, "oom: values leaked or double released");
        if (sa_live_allocs || sa_vals != vals0) {
            fprintf(stderr, "  %s fail_at=%ld allocs=%ld vals=%ld\n", name, k, sa_live_allocs, sa_vals - vals0);
            sa_live_allocs = 0;
            sa_vals = vals0;
            break;
        }
        if (r == 0)
            break;
        fails_seen++;
    }
    SA_OK(k < 100000, "oom: sweep never completed");
    printf("  oom %s: %ld fault points, %ld failed cleanly, then passed\n", name, k, fails_seen);
}

static const uint32_t sa_sizes[] = { 64, 512, 4096, 16384, 262144, 1048576 };

static inline void sa_load_row(const char* name, uint32_t n, double ns_total, uint64_t ops, size_t bytes)
{
    printf("  load %-10s N=%-8u ns/op=%7.1f bytes=%-10zu bytes/entry=%6.1f peak_live=%ld peak_rss_kb=%ld\n",
        name, n, ns_total / (double)ops, bytes, (double)bytes / (double)n, sa_peak_bytes, sa_peak_rss_kb());
}

static inline int sa_finish(const char* name)
{
    SA_OK(sa_live_allocs == 0, "allocations leaked at exit");
    SA_OK(sa_vals == 0, "values leaked at exit");
    printf("%s: %ld checks, %ld failures\n", name, sa_checks, sa_fails);
    return sa_fails ? 1 : 0;
}
#endif
