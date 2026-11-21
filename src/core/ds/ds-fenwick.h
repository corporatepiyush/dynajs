#ifndef DS_FENWICK_H
#define DS_FENWICK_H

#include <stddef.h>
#include <stdint.h>
#include "ds-common.h"
#include "ds-typed.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    double* tree;
    uint32_t n;
} dyn_fenwick_t;

int dyn_fenwick_init(dyn_fenwick_t* f, uint32_t n);

void dyn_fenwick_free(dyn_fenwick_t* f);

double dyn_fenwick_range(const dyn_fenwick_t* f, uint32_t lo, uint32_t hi);

/* Initialises f holding v[0..n) in O(n); 0, or -1 out of memory. */
int dyn_fenwick_from(dyn_fenwick_t* f, const double* v, uint32_t n);

/* Every value back to 0. */
void dyn_fenwick_clear(dyn_fenwick_t* f);

/* dst is uninitialised; 0, or -1 out of memory. */
int dyn_fenwick_clone(dyn_fenwick_t* dst, const dyn_fenwick_t* src);

/* 1 when same n and SameValueZero partial sums, so every query answers alike. */
int dyn_fenwick_equal(const dyn_fenwick_t* a, const dyn_fenwick_t* b);

/* add(idx[i], delta[i]) in order; indices must be < n. */
void dyn_fenwick_add_many(dyn_fenwick_t* f, const uint32_t* idx, const double* delta, uint32_t k);

/* out[i] = prefix(idx[i]); indices must be < n. */
void dyn_fenwick_prefix_many(const dyn_fenwick_t* f, const uint32_t* idx, uint32_t k, double* out);

/* out[i] = range(lo[i], hi[i]); indices must be < n. */
void dyn_fenwick_range_many(const dyn_fenwick_t* f, const uint32_t* lo, const uint32_t* hi, uint32_t k, double* out);

/* Stores get(start + i) into t; returns the count, min(t->n, n - start). */
uint32_t dyn_fenwick_copy_into(const dyn_fenwick_t* f, uint32_t start, const dyn_tview_t* t);

/* Values must be >= 0: first i whose prefix is >= target (strict: > target), n when none. O(log n). */
uint32_t dyn_fenwick_bound(const dyn_fenwick_t* f, double target, int strict);

/* Bytes of the array. */
size_t dyn_fenwick_bytes(const dyn_fenwick_t* f);

static inline void dyn_fenwick_add(dyn_fenwick_t* f, uint32_t i, double delta)
{
    uint32_t idx;
    for (idx = i + 1; idx <= f->n; idx += idx & (~idx + 1))
        f->tree[idx] += delta;
}

static inline double dyn_fenwick_prefix(const dyn_fenwick_t* f, uint32_t i)
{
    uint32_t idx;
    double s = 0.0;
    for (idx = i + 1; idx > 0; idx -= idx & (~idx + 1))
        s += f->tree[idx];
    return s;
}

/* Value at i derived from the partial sums: exact for integer sums below 2^53. Amortised O(1). */
static inline double dyn_fenwick_get(const dyn_fenwick_t* f, uint32_t i)
{
    uint32_t idx = i + 1, stop = idx - (idx & (~idx + 1)), j;
    double v = f->tree[idx];
    for (j = idx - 1; j > stop; j -= j & (~j + 1))
        v -= f->tree[j];
    return v;
}

#ifdef __cplusplus
}
#endif

#endif
