#ifndef DS_MIN_MAX_HEAP_H
#define DS_MIN_MAX_HEAP_H

#include <stddef.h>
#include <stdint.h>
#include "ds-common.h"
#include "ds-cell.h"
#include "ds-typed.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct dyn_mmheap dyn_mmheap_t;

/* Empty min-max heap keyed by double priority; NULL on OOM. */
dyn_mmheap_t* dyn_mmheap_new(void);

/* Releases every cell (fn may be NULL) and the heap. */
void dyn_mmheap_free(dyn_mmheap_t* h, dyn_cell_free_fn fn, void* ud);

/* 0 or -1 OOM/limit; the heap takes the cell. pri must not be NaN. */
int dyn_mmheap_push(dyn_mmheap_t* h, double pri, const dyn_cell_t* v);

/* 1 with the smallest priority entry moved out, 0 when empty. */
int dyn_mmheap_pop_min(dyn_mmheap_t* h, double* pri, dyn_cell_t* out);

/* 1 with the largest priority entry moved out, 0 when empty. */
int dyn_mmheap_pop_max(dyn_mmheap_t* h, double* pri, dyn_cell_t* out);

/* 1 with the smallest entry (cell stays owned by the heap), 0 when empty. */
int dyn_mmheap_peek_min(const dyn_mmheap_t* h, double* pri,
    const dyn_cell_t** v);

/* 1 with the largest entry (cell stays owned by the heap), 0 when empty. */
int dyn_mmheap_peek_max(const dyn_mmheap_t* h, double* pri,
    const dyn_cell_t** v);

/* Entry count. */
uint32_t dyn_mmheap_size(const dyn_mmheap_t* h);

/* Cell at array index i (heap order); i < size. */
const dyn_cell_t* dyn_mmheap_cell_at(const dyn_mmheap_t* h, uint32_t i);

/* Priority at array index i (heap order); i < size. */
double dyn_mmheap_pri_at(const dyn_mmheap_t* h, uint32_t i);

/* Capacity for need entries: 0 or -1 OOM. */
int dyn_mmheap_reserve(dyn_mmheap_t* h, uint32_t need);

/* Adds n entries in one heapify: 0 or -1 OOM/limit (nothing stored). No NaN priorities. */
int dyn_mmheap_push_many(dyn_mmheap_t* h, const double* pri, const dyn_cell_t* vals, uint32_t n);

/* Releases every cell; capacity is kept. */
void dyn_mmheap_clear(dyn_mmheap_t* h, dyn_cell_free_fn fn, void* ud);

/* Shrinks capacity toward size; OOM keeps the old array. */
void dyn_mmheap_shrink(dyn_mmheap_t* h);

/* Exact heap bytes owned (struct and array). */
size_t dyn_mmheap_bytes(const dyn_mmheap_t* h);

/* Pops up to want entries from the max (max) or min end into vals/pri; returns the count. */
uint32_t dyn_mmheap_pop_many(dyn_mmheap_t* h, uint32_t want, int max, dyn_cell_t* vals, double* pri);

/* Pops up to t->n priorities into t from the chosen end, releasing each cell; returns the count. */
uint32_t dyn_mmheap_drain_typed(dyn_mmheap_t* h, const dyn_tview_t* t, int max, dyn_cell_free_fn release, void* ud);

/* Copies every entry (sorted: by priority then array index; reverse flips): count or -1 OOM. */
int64_t dyn_mmheap_copy(const dyn_mmheap_t* h, int sorted, int reverse, dyn_cell_t* vals, double* pri,
    dyn_cell_dup_fn dup, void* ud);

/* Calls fn on every cell in array order. */
void dyn_mmheap_each(const dyn_mmheap_t* h, dyn_cell_visit_fn fn, void* ud);

/* dst (empty) gets dup copies of src: 0 or -1 OOM. */
int dyn_mmheap_clone(dyn_mmheap_t* dst, const dyn_mmheap_t* src, dyn_cell_dup_fn dup, void* ud);

/* 1 when both sorted orders match by priority and eq, 0 if not, -1 OOM, or eq's negative result. */
int dyn_mmheap_equal(const dyn_mmheap_t* x, const dyn_mmheap_t* y, dyn_cell_eq_fn eq, void* ud);

#ifdef __cplusplus
}
#endif

#endif
