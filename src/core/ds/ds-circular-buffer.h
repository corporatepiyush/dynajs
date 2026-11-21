#ifndef DS_CIRCULAR_BUFFER_H
#define DS_CIRCULAR_BUFFER_H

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
} dyn_circbuf_t;

/* Fixed capacity cap (0 holds nothing: every push evicts the pushed cell); release drops overwritten cells. 0 or -1 OOM. */
int dyn_circbuf_init(dyn_circbuf_t* c, uint32_t cap, dyn_cell_free_fn release, void* ud);

/* Releases every cell and the buffer. */
void dyn_circbuf_free(dyn_circbuf_t* c);

/* Oldest cell to out: 1, or 0 when empty. */
int dyn_circbuf_shift(dyn_circbuf_t* c, dyn_cell_t* out);

/* Newest cell to out: 1, or 0 when empty. */
int dyn_circbuf_pop(dyn_circbuf_t* c, dyn_cell_t* out);

/* Releases every cell; capacity is kept. */
void dyn_circbuf_clear(dyn_circbuf_t* c);

/* Rotates by k (k>0 moves the newest to the front); any int64 k. */
void dyn_circbuf_rotate(dyn_circbuf_t* c, int64_t k);

/* Exact heap bytes owned (buffer only). */
size_t dyn_circbuf_bytes(const dyn_circbuf_t* c);

/* Pushes n cells in order; each one past capacity overwrites and releases the oldest. */
void dyn_circbuf_push_many(dyn_circbuf_t* c, const dyn_cell_t* v, uint32_t n);

/* Moves up to want cells out from the oldest (front) or newest end into out; returns the count. */
uint32_t dyn_circbuf_take(dyn_circbuf_t* c, uint32_t want, int front, dyn_cell_t* out);

/* Copies up to want cells from index start (from the newest when reverse); dup NULL copies bits. */
uint32_t dyn_circbuf_copy(const dyn_circbuf_t* c, uint32_t start, uint32_t want, int reverse,
    dyn_cell_t* out, dyn_cell_dup_fn dup, void* ud);

/* Calls fn on every cell oldest first. */
void dyn_circbuf_each(const dyn_circbuf_t* c, dyn_cell_visit_fn fn, void* ud);

/* 1 when capacity, size and every eq match, 0 if not, or eq's negative result. */
int dyn_circbuf_equal(const dyn_circbuf_t* a, const dyn_circbuf_t* b, dyn_cell_eq_fn eq, void* ud);

/* dst (empty, cap >= src count) gets dup copies of src: 0, or -1 when dst does not fit. */
int dyn_circbuf_clone(dyn_circbuf_t* dst, const dyn_circbuf_t* src, dyn_cell_dup_fn dup, void* ud);

/* Moves min(t->n, count) cells into t via num, oldest first: count, or -1 with *bad set and nothing moved. */
int64_t dyn_circbuf_drain_typed(dyn_circbuf_t* c, const dyn_tview_t* t, dyn_cell_num_fn num, void* ud, uint32_t* bad);

/* Cell i from the oldest, NULL when i >= count. */
static inline dyn_cell_t* dyn_circbuf_at(const dyn_circbuf_t* c, uint32_t i)
{
    uint32_t idx;
    if (i >= c->count)
        return NULL;
    idx = c->head + i;
    return &c->buf[idx >= c->cap ? idx - c->cap : idx];
}

/* Appends v: 0, or 1 when full and the oldest (cap 0: v itself) went to *evicted, else was released. */
static inline int dyn_circbuf_push(dyn_circbuf_t* c, const dyn_cell_t* v, dyn_cell_t* evicted)
{
    if (c->cap == 0) {
        if (evicted)
            *evicted = *v;
        else if (c->release)
            c->release(c->ud, v);
        return 1;
    }
    if (c->count < c->cap) {
        uint32_t idx = c->head + c->count;
        c->buf[idx >= c->cap ? idx - c->cap : idx] = *v;
        c->count++;
        return 0;
    }
    if (evicted)
        *evicted = c->buf[c->head];
    else if (c->release)
        c->release(c->ud, &c->buf[c->head]);
    c->buf[c->head] = *v;
    if (++c->head == c->cap)
        c->head = 0;
    return 1;
}

#ifdef __cplusplus
}
#endif

#endif
