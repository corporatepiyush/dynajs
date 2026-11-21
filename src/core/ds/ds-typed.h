#ifndef DS_TYPED_H
#define DS_TYPED_H

#include <stddef.h>
#include <stdint.h>
#include "ds-cell.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    DYN_ELEM_I8,
    DYN_ELEM_U8,
    DYN_ELEM_U8C,
    DYN_ELEM_I16,
    DYN_ELEM_U16,
    DYN_ELEM_I32,
    DYN_ELEM_U32,
    DYN_ELEM_F32,
    DYN_ELEM_F64,
    DYN_ELEM_I64,
    DYN_ELEM_U64
} dyn_elem_kind;

typedef struct {
    uint8_t* p;
    size_t n;
    dyn_elem_kind kind;
} dyn_tview_t;

/* Bytes per element of a typed view kind. */
size_t dyn_elem_size(dyn_elem_kind kind);

/* Element i as a double (I64 signed, U64 unsigned; both round above 2^53). */
double dyn_tview_get(const dyn_tview_t* t, size_t i);

/* Stores x with JS typed-array conversion: modular wrap for ints, round-half-even clamp for U8C, IEEE for F32. */
void dyn_tview_put(const dyn_tview_t* t, size_t i, double x);
/* Stores v[0..k) at t[at..at+k), converting as dyn_tview_put does; at + k <= t->n. */
void dyn_tview_put_f64s(const dyn_tview_t* t, size_t at, const double* v, size_t k);
/* As dyn_tview_put_f64s for uint32 values. */
void dyn_tview_put_u32s(const dyn_tview_t* t, size_t at, const uint32_t* v, size_t k);

/* Stores min(n, t->n) cells through num; a slot whose cell num rejects is left untouched. */
void dyn_tview_put_cells(const dyn_tview_t* t, const dyn_cell_t* c, uint32_t n, dyn_cell_num_fn num, void* ud);

/* Calls release on n cells; release NULL is a no-op. */
void dyn_cells_release(const dyn_cell_t* c, uint32_t n, dyn_cell_free_fn release, void* ud);

/* Index of the first NaN in v[0..n), or -1. */
int64_t dyn_f64_find_nan(const double* v, uint32_t n);

/* Index of the first v[i] >= limit in v[0..n), or -1. */
int64_t dyn_u32_find_ge(const uint32_t* v, uint32_t n, uint32_t limit);

/* Owned key list for batch sketch ops: key i is buf[off[i]..off[i+1]); off holds n + 1 entries. */
typedef struct {
    uint8_t* buf;
    uint32_t* off;
    uint32_t n, cap, bytes, bcap;
} dyn_ds_keybuf;

/* Appends one key; 0, -1 on allocation failure, -2 when the keys would pass 2^32 - 1 bytes or 2^28 keys. */
int dyn_ds_keybuf_push(dyn_ds_keybuf* k, const char* p, size_t n);

/* Appends every element of an integer view as its decimal ToString key; 0, -1 OOM, -2 too big, -3 float kind. */
int dyn_ds_keybuf_ints(dyn_ds_keybuf* k, const dyn_tview_t* t);

void dyn_ds_keybuf_free(dyn_ds_keybuf* k);

#ifdef __cplusplus
}
#endif

#endif
