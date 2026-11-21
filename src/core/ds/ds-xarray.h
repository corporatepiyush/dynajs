#ifndef DS_XARRAY_H
#define DS_XARRAY_H

#include <stddef.h>
#include <stdint.h>
#include "ds-common.h"
#include "ds-typed.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct dyn_xarray dyn_xarray_t;

/* Sparse uint64-indexed array of fixed-size values (val->size bytes, copied by val ops); NULL on OOM. */
dyn_xarray_t* dyn_xarray_new(const dyn_ds_ops* val);

/* Releases every value and node. */
void dyn_xarray_free(dyn_xarray_t* x);

/* Present entries. */
size_t dyn_xarray_count(const dyn_xarray_t* x);

/* Pointer to the value at index (owned by the array), NULL when absent. */
void* dyn_xarray_load(const dyn_xarray_t* x, uint64_t index);

/* Copies val into index: 1 new, 0 replaced (old released), -1 OOM. */
int dyn_xarray_store(dyn_xarray_t* x, uint64_t index, const void* val);

/* 1 when index was present and released, else 0. */
int dyn_xarray_erase(dyn_xarray_t* x, uint64_t index);

/* First present index in [*index, max]: 1 with *index and *val (may be NULL), else 0. */
int dyn_xarray_find(const dyn_xarray_t* x, uint64_t* index, uint64_t max, void** val);

/* Sets or clears mark (< 3) on a present index: 0, or -1 when absent or mark out of range. */
int dyn_xarray_set_mark(dyn_xarray_t* x, uint64_t index, unsigned mark, int on);

/* 1 when index carries mark, else 0. */
int dyn_xarray_get_mark(const dyn_xarray_t* x, uint64_t index, unsigned mark);

/* First index in [*index, max] carrying mark: 1 with *index and *val, else 0. */
int dyn_xarray_find_marked(const dyn_xarray_t* x, uint64_t* index, uint64_t max, unsigned mark, void** val);

/* Releases every entry in [from, max]; returns how many. */
uint64_t dyn_xarray_erase_range(dyn_xarray_t* x, uint64_t from, uint64_t max);

/* Exact heap bytes owned (struct and nodes). */
size_t dyn_xarray_bytes(const dyn_xarray_t* x);

/* Lowers the tree height while the top holds only slot 0. */
void dyn_xarray_shrink(dyn_xarray_t* x);

/* Visits one present index and its value; must not mutate the array. */
typedef void (*dyn_xarray_visit_fn)(void* ud, uint64_t index, const void* val);

/* 1 equal, 0 not, <0 aborts the comparison and is returned. */
typedef int (*dyn_xarray_eq_fn)(void* ud, const void* a, const void* b);

/* Calls fn on every present entry in index order. */
void dyn_xarray_each(const dyn_xarray_t* x, dyn_xarray_visit_fn fn, void* ud);

/* Bitmask of the marks index carries (bit m = mark m). */
unsigned dyn_xarray_marks(const dyn_xarray_t* x, uint64_t index);

/* Up to limit entries in [from, max] in index order (reverse flips the result) into idx/vals/marks (each may be
   NULL); returns the count. */
uint32_t dyn_xarray_collect(const dyn_xarray_t* x, uint64_t from, uint64_t max, uint32_t limit, int reverse,
    uint64_t* idx, const void** vals, uint8_t* marks);

/* out[i] = dyn_xarray_load(ix[i]). */
void dyn_xarray_load_many(const dyn_xarray_t* x, const uint64_t* ix, uint32_t n, const void** out);

/* out[i] = 1 when ix[i] is present. */
void dyn_xarray_has_many(const dyn_xarray_t* x, const uint64_t* ix, uint32_t n, uint8_t* out);

/* Erases each present index; returns how many. */
uint64_t dyn_xarray_erase_many(dyn_xarray_t* x, const uint64_t* ix, uint32_t n);

/* Stores n values (vals + i*stride): 0 or -1 OOM (earlier stores stay). */
int dyn_xarray_store_many(dyn_xarray_t* x, const uint64_t* ix, const void* vals, size_t stride, uint32_t n);

/* Up to limit marked indexes in [from, max] as doubles in a core buffer (*out, dyn_ds_free): count, -1 OOM, -2
   an index > max_index. */
int64_t dyn_xarray_find_marked_many(const dyn_xarray_t* x, unsigned mark, uint64_t from, uint64_t max,
    uint32_t limit, uint64_t max_index, double** out);

/* Same into typed view t (64-bit kinds get exact indexes): count or -2 for an index > max_index. */
int64_t dyn_xarray_find_marked_into(const dyn_xarray_t* x, unsigned mark, uint64_t from, uint64_t max,
    const dyn_tview_t* t, uint64_t max_index);

/* dst (empty) gets copies of src's values and marks: 0 or -1 (OOM or dst not empty). */
int dyn_xarray_clone(dyn_xarray_t* dst, const dyn_xarray_t* src);

/* 1 when indexes, marks and eq values all match, 0 if not, or eq's negative result. */
int dyn_xarray_equal(const dyn_xarray_t* a, const dyn_xarray_t* b, dyn_xarray_eq_fn eq, void* ud);

#ifdef __cplusplus
}
#endif

#endif
