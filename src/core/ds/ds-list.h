#ifndef DS_LIST_H
#define DS_LIST_H

#include <stddef.h>
#include <stdint.h>
#include "ds-common.h"
#include "ds-cell.h"
#include "ds-typed.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct dyn_list_node {
    struct dyn_list_node *prev, *next;
    dyn_cell_t value;
} dyn_list_node_t;

typedef struct {
    dyn_list_node_t *head, *tail;
    uint32_t length;
    dyn_cell_free_fn release;
    void* ud;
} dyn_list_t;

/* Empty list; release is called on cells dropped by free. */
void dyn_list_init(dyn_list_t* l, dyn_cell_free_fn release, void* ud);

/* Releases every cell and node. */
void dyn_list_free(dyn_list_t* l);

/* 0 or -1 OOM/limit; the list takes the cell. */
int dyn_list_push_front(dyn_list_t* l, const dyn_cell_t* v);

/* 0 or -1 OOM/limit; the list takes the cell. */
int dyn_list_push_back(dyn_list_t* l, const dyn_cell_t* v);

/* 0 with the cell moved to out, -1 when empty. */
int dyn_list_pop_front(dyn_list_t* l, dyn_cell_t* out);

/* 0 with the cell moved to out, -1 when empty. */
int dyn_list_pop_back(dyn_list_t* l, dyn_cell_t* out);

/* Reverses in place, O(n), no allocation. */
void dyn_list_reverse(dyn_list_t* l);

/* Exact heap bytes owned (nodes). */
size_t dyn_list_bytes(const dyn_list_t* l);

/* Adds n cells at the back (front: each unshifted): 0, -1 OOM or -2 limit, rolled back on failure. */
int dyn_list_push_many(dyn_list_t* l, const dyn_cell_t* v, uint32_t n, int front);

/* Moves up to want cells out from the front or back into out in pop order; returns the count. */
uint32_t dyn_list_take(dyn_list_t* l, uint32_t want, int front, dyn_cell_t* out);

/* Copies every cell (tail first when reverse) into out; dup NULL copies bits. */
uint32_t dyn_list_copy(const dyn_list_t* l, int reverse, dyn_cell_t* out, dyn_cell_dup_fn dup, void* ud);

/* Calls fn on every cell head to tail. */
void dyn_list_each(const dyn_list_t* l, dyn_cell_visit_fn fn, void* ud);

/* 1 when lengths match and eq holds pairwise, 0 if not, or eq's negative result. */
int dyn_list_equal(const dyn_list_t* a, const dyn_list_t* b, dyn_cell_eq_fn eq, void* ud);

/* dst (empty) gets dup copies of src: 0 or -1 OOM with dst empty again. */
int dyn_list_clone(dyn_list_t* dst, const dyn_list_t* src, dyn_cell_dup_fn dup, void* ud);

/* Moves min(t->n, length) cells into t via num, head first: count, or -1 with *bad set and nothing moved. */
int64_t dyn_list_drain_typed(dyn_list_t* l, const dyn_tview_t* t, dyn_cell_num_fn num, void* ud, uint32_t* bad);

#ifdef __cplusplus
}
#endif

#endif
