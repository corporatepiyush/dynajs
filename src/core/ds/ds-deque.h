#ifndef DS_DEQUE_H
#define DS_DEQUE_H

#include <stddef.h>
#include <stdint.h>
#include "ds-common.h"
#include "ds-cell.h"
#include "ds-typed.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    dyn_cell_t* buf;
    uint32_t cap;
    uint32_t head;
    uint32_t count;
    dyn_cell_free_fn release;
    void* ud;
} dyn_deque_t;

/* Empty deque; release is called on cells dropped by clear/free. */
void dyn_deque_init(dyn_deque_t* d, dyn_cell_free_fn release, void* ud);

/* Releases every cell and the buffer; the deque is reusable after init. */
void dyn_deque_free(dyn_deque_t* d);

/* Doubles capacity (power of two): 0 or -1 on OOM or DYN_DS_MAX_ITEMS. */
int dyn_deque_grow(dyn_deque_t* d);

/* Halves capacity when count <= cap/4 and cap >= 64; OOM keeps the old buffer. */
void dyn_deque_shrink(dyn_deque_t* d);

/* Capacity for need cells without moving any: 0 or -1 on OOM/limit. */
int dyn_deque_reserve(dyn_deque_t* d, uint32_t need);

/* Smallest power-of-two capacity that holds count; OOM keeps the old buffer. */
void dyn_deque_shrink_to_fit(dyn_deque_t* d);

/* Repeats dyn_deque_shrink until it stops shrinking. */
void dyn_deque_trim(dyn_deque_t* d);

/* Rotates by k mod count (k>0 moves the back to the front); any int64 k. */
void dyn_deque_rotate(dyn_deque_t* d, int64_t k);

/* Releases every cell; capacity is kept. */
void dyn_deque_clear(dyn_deque_t* d);

/* Exact heap bytes owned (buffer only, not the struct). */
size_t dyn_deque_bytes(const dyn_deque_t* d);

/* Appends n cells (front: each unshifted, so they end up reversed): all or nothing, 0 or -1 OOM/limit. */
int dyn_deque_push_many(dyn_deque_t* d, const dyn_cell_t* v, uint32_t n, int front);

/* Moves up to want cells out from the front or back into out in pop order; returns the count. */
uint32_t dyn_deque_take(dyn_deque_t* d, uint32_t want, int front, dyn_cell_t* out);

/* Copies up to want cells from index start (from the back when reverse); dup NULL copies bits. */
uint32_t dyn_deque_copy(const dyn_deque_t* d, uint32_t start, uint32_t want, int reverse,
    dyn_cell_t* out, dyn_cell_dup_fn dup, void* ud);

/* Calls fn on every cell front to back. */
void dyn_deque_each(const dyn_deque_t* d, dyn_cell_visit_fn fn, void* ud);

/* 1 when sizes match and eq holds pairwise, 0 if not, or eq's negative result. */
int dyn_deque_equal(const dyn_deque_t* a, const dyn_deque_t* b, dyn_cell_eq_fn eq, void* ud);

/* dst (empty, initialised) gets dup copies of src: 0, or -1 (dst not empty or OOM) with dst unchanged. */
int dyn_deque_clone(dyn_deque_t* dst, const dyn_deque_t* src, dyn_cell_dup_fn dup, void* ud);

/* Moves min(t->n, count) cells into t via num, front first, releasing each: count, or -1 with *bad set and
   nothing moved. */
int64_t dyn_deque_drain_typed(dyn_deque_t* d, const dyn_tview_t* t, dyn_cell_num_fn num, void* ud, uint32_t* bad);

/* Cell i from the front, NULL when i >= count. */
static inline dyn_cell_t* dyn_deque_at(const dyn_deque_t* d, uint32_t i)
{
    if (i >= d->count)
        return NULL;
    return &d->buf[(d->head + i) & (d->cap - 1)];
}

/* 0 or -1 OOM/limit; the deque takes the cell. */
static inline int dyn_deque_push_back(dyn_deque_t* d, const dyn_cell_t* v)
{
    if ((d->count < d->cap ? 0 : dyn_deque_grow(d)) < 0)
        return -1;
    d->buf[(d->head + d->count) & (d->cap - 1)] = *v;
    d->count++;
    return 0;
}

/* 0 or -1 OOM/limit; the deque takes the cell. */
static inline int dyn_deque_push_front(dyn_deque_t* d, const dyn_cell_t* v)
{
    if ((d->count < d->cap ? 0 : dyn_deque_grow(d)) < 0)
        return -1;
    d->head = (d->head - 1) & (d->cap - 1);
    d->buf[d->head] = *v;
    d->count++;
    return 0;
}

/* 0 with the cell moved to out, -1 when empty; may shrink. */
static inline int dyn_deque_pop_front(dyn_deque_t* d, dyn_cell_t* out)
{
    if (d->count == 0)
        return -1;
    *out = d->buf[d->head];
    d->head = (d->head + 1) & (d->cap - 1);
    d->count--;
    if (d->cap >= 64 && d->count <= d->cap / 4)
        dyn_deque_shrink(d);
    return 0;
}

/* 0 with the cell moved to out, -1 when empty; may shrink. */
static inline int dyn_deque_pop_back(dyn_deque_t* d, dyn_cell_t* out)
{
    if (d->count == 0)
        return -1;
    d->count--;
    *out = d->buf[(d->head + d->count) & (d->cap - 1)];
    if (d->cap >= 64 && d->count <= d->cap / 4)
        dyn_deque_shrink(d);
    return 0;
}

#ifdef __cplusplus
}
#endif

#endif
