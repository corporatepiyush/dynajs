#ifndef DS_HEAP_H
#define DS_HEAP_H

#include <stddef.h>
#include <stdint.h>
#include "ds-common.h"
#include "ds-cell.h"
#include "ds-typed.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DYN_HEAP_ABORT (-2147483647 - 1)

#define DYN_HEAP_REJECTED 0
#define DYN_HEAP_SWAPPED 1
#define DYN_HEAP_INSERTED 2

/* <0, 0, >0 like qsort; DYN_HEAP_ABORT stops the operation, which restores the heap. Must not mutate the heap. */
typedef int (*dyn_heap_cmp_fn)(void* ud, const dyn_cell_t* a, const dyn_cell_t* b);

typedef struct {
    dyn_cell_t* items;
    uint32_t count;
    uint32_t cap;
} dyn_heap_t;

/* Empty min-heap under the caller's comparator. */
void dyn_heap_init(dyn_heap_t* h);

/* Releases every cell (release may be NULL) and the array. */
void dyn_heap_free(dyn_heap_t* h, dyn_cell_free_fn release, void* ud);

/* Capacity for need cells: 0 or -1 OOM. */
int dyn_heap_reserve(dyn_heap_t* h, uint32_t need);

/* Moves idx toward the root: 0, or -1 when cmp aborted (the path is restored). */
static inline int dyn_heap_sift_up(dyn_heap_t* h, uint32_t idx, dyn_heap_cmp_fn cmp, void* ud)
{
    uint32_t path[33];
    int depth = 0;
    path[0] = idx;
    while (idx > 0) {
        uint32_t parent = (idx - 1) / 2;
        int c = cmp(ud, &h->items[idx], &h->items[parent]);
        dyn_cell_t tmp;
        if (c == DYN_HEAP_ABORT) {
            while (depth > 0) {
                tmp = h->items[path[depth]];
                h->items[path[depth]] = h->items[path[depth - 1]];
                h->items[path[depth - 1]] = tmp;
                depth--;
            }
            return -1;
        }
        if (c >= 0)
            break;
        tmp = h->items[idx];
        h->items[idx] = h->items[parent];
        h->items[parent] = tmp;
        idx = parent;
        path[++depth] = idx;
    }
    return 0;
}

/* Moves idx toward the leaves comparing children first, moving only once settled: 0 or -1 on abort (unchanged). */
static inline int dyn_heap_sift_down(dyn_heap_t* h, uint32_t idx, dyn_heap_cmp_fn cmp, void* ud)
{
    uint32_t path[64];
    int depth = 0, m, c;
    dyn_cell_t x = h->items[idx];
    path[0] = idx;
    while (2 * path[depth] + 1 < h->count && depth < 63) {
        uint32_t l = 2 * path[depth] + 1, r = l + 1, pick = l;
        if (r < h->count) {
            c = cmp(ud, &h->items[r], &h->items[l]);
            if (c == DYN_HEAP_ABORT)
                return -1;
            if (c < 0)
                pick = r;
        }
        path[++depth] = pick;
    }
    m = depth;
    while (m > 0) {
        c = cmp(ud, &x, &h->items[path[m]]);
        if (c == DYN_HEAP_ABORT)
            return -1;
        if (c >= 0)
            break;
        m--;
    }
    for (c = 0; c < m; c++)
        h->items[path[c]] = h->items[path[c + 1]];
    h->items[path[m]] = x;
    return 0;
}

/* Restores order after cells [start, count) were appended: 0 or -1 on abort (order then partial). */
int dyn_heap_heapify(dyn_heap_t* h, uint32_t start, dyn_heap_cmp_fn cmp, void* ud);

/* 1 with the top in out, 0 when empty, -1 on abort with the heap unchanged. */
int dyn_heap_pop(dyn_heap_t* h, dyn_cell_t* out, dyn_heap_cmp_fn cmp, void* ud);

/* dyn_heap_pop that records the sift path in *log for dyn_heap_unpop. */
int dyn_heap_pop_log(dyn_heap_t* h, dyn_cell_t* out, uint64_t* log, dyn_heap_cmp_fn cmp, void* ud);

/* Undoes the dyn_heap_pop_log that produced v and log, restoring the exact array. */
void dyn_heap_unpop(dyn_heap_t* h, const dyn_cell_t* v, uint64_t log);

/* Swaps in for the top (out) and sifts: 0 or -1 on abort (unchanged). Heap must be non-empty. */
int dyn_heap_replace_top(dyn_heap_t* h, const dyn_cell_t* in, dyn_cell_t* out, dyn_heap_cmp_fn cmp, void* ud);

/* Shrinks capacity toward count; OOM keeps the old array. */
void dyn_heap_shrink(dyn_heap_t* h);

/* Exact heap bytes owned (array). */
size_t dyn_heap_bytes(const dyn_heap_t* h);

/* 0, -1 OOM/limit (not stored), or -2 abort (not stored, heap unchanged). */
int dyn_heap_push(dyn_heap_t* h, const dyn_cell_t* v, dyn_heap_cmp_fn cmp, void* ud);

/* Adds n cells: -3 when accept rejects v[*bad] (nothing stored), -1 OOM/limit, -2 abort (exact: restored), 0. */
int dyn_heap_push_many(dyn_heap_t* h, const dyn_cell_t* v, uint32_t n, dyn_cell_num_fn accept, void* accept_ud,
    uint32_t* bad, int exact, dyn_heap_cmp_fn cmp, void* ud);

/* Pops up to want cells in order (stopping where accept rejects the top): count, or -2 on abort (restored). */
int64_t dyn_heap_take(dyn_heap_t* h, uint32_t want, dyn_cell_t* out, uint64_t* log,
    dyn_cell_num_fn accept, void* accept_ud, dyn_heap_cmp_fn cmp, void* ud);

/* Pushes back n cells taken by dyn_heap_take, restoring the exact array. */
void dyn_heap_untake(dyn_heap_t* h, const dyn_cell_t* out, const uint64_t* log, uint32_t n);

/* replace: pop then push; else push then pop. DYN_HEAP_REJECTED/SWAPPED/INSERTED, -1 OOM or -2 abort. */
int dyn_heap_push_pop(dyn_heap_t* h, const dyn_cell_t* in, dyn_cell_t* out, int replace,
    dyn_heap_cmp_fn cmp, void* ud);

/* Copies the array order (not sorted) into out; returns count. */
uint32_t dyn_heap_copy(const dyn_heap_t* h, dyn_cell_t* out, dyn_cell_dup_fn dup, void* ud);

/* Calls fn on every cell in array order. */
void dyn_heap_each(const dyn_heap_t* h, dyn_cell_visit_fn fn, void* ud);

/* dst (empty) gets dup copies of src in the same array order: 0 or -1 OOM. */
int dyn_heap_clone(dyn_heap_t* dst, const dyn_heap_t* src, dyn_cell_dup_fn dup, void* ud);

/* k smallest (reverse: then descending) as dup copies into out, heap untouched: count, -1 OOM, -2 abort (copies
   released). */
int64_t dyn_heap_sorted(const dyn_heap_t* h, uint32_t k, int reverse, dyn_cell_t* out, dyn_cell_dup_fn dup,
    dyn_cell_free_fn release, void* cell_ud, dyn_heap_cmp_fn cmp, void* ud);

/* Pairwise eq over sorted runs; group (may be NULL) treats equal-key runs as multisets: 1, 0, -1 OOM, -2 abort. */
int dyn_heap_sorted_equal(const dyn_cell_t* a, const dyn_cell_t* b, uint32_t n,
    dyn_heap_cmp_fn group, void* ud, dyn_cell_eq_fn eq, void* eq_ud);

#ifdef __cplusplus
}
#endif

#endif
