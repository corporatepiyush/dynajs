#ifndef DS_SEGMENT_TREE_H
#define DS_SEGMENT_TREE_H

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
    int op;
} dyn_segtree_t;

double dyn_segtree_identity(int op);

int dyn_segtree_init(dyn_segtree_t* s, uint32_t n, int op);

void dyn_segtree_free(dyn_segtree_t* s);

/* min and max follow Math.min/Math.max: a NaN leaf makes every fold over it NaN, and -0 < +0. */
void dyn_segtree_set(dyn_segtree_t* s, uint32_t i, double v);

double dyn_segtree_query(const dyn_segtree_t* s, uint32_t lo, uint32_t hi);

/* Initialises s (n >= 1) with leaves v[0..n) in O(n); 0, or -1 out of memory. */
int dyn_segtree_from(dyn_segtree_t* s, const double* v, uint32_t n, int op);

/* Recomputes every internal node from the leaves. */
void dyn_segtree_rebuild(dyn_segtree_t* s);

/* Every leaf back to the identity. */
void dyn_segtree_clear(dyn_segtree_t* s);

/* dst is uninitialised; 0, or -1 out of memory. */
int dyn_segtree_clone(dyn_segtree_t* dst, const dyn_segtree_t* src);

/* 1 when same op, n and SameValueZero leaves. */
int dyn_segtree_equal(const dyn_segtree_t* a, const dyn_segtree_t* b);

/* set(idx[i], v[i]) in order with the same result bit for bit; indices must be < n. */
void dyn_segtree_set_many(dyn_segtree_t* s, const uint32_t* idx, const double* v, uint32_t k);

/* out[i] = query(lo[i], hi[i]); indices must be < n. */
void dyn_segtree_query_many(const dyn_segtree_t* s, const uint32_t* lo, const uint32_t* hi, uint32_t k, double* out);

/* Stores leaf start + i into t; returns the count, min(t->n, n - start). */
uint32_t dyn_segtree_copy_into(const dyn_segtree_t* s, uint32_t start, const dyn_tview_t* t);

/* Bytes of the array. */
size_t dyn_segtree_bytes(const dyn_segtree_t* s);

static inline double dyn_segtree_get(const dyn_segtree_t* s, uint32_t i)
{
    return s->tree[(size_t)s->n + i];
}

#ifdef __cplusplus
}
#endif

#endif
