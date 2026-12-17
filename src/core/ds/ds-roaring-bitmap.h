#ifndef DS_ROARING_BITMAP_H
#define DS_ROARING_BITMAP_H

#include <stddef.h>
#include <stdint.h>
#include "ds-common.h"
#include "ds-typed.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DYN_ROAR_ARR 1
#define DYN_ROAR_BMP 2
#define DYN_ROAR_FULL 3
#define DYN_ROAR_ARR_MAX 4096u
#define DYN_ROAR_WORDS 1024
#define DYN_ROAR_AND 0
#define DYN_ROAR_OR 1
#define DYN_ROAR_XOR 2
#define DYN_ROAR_ANDNOT 3

typedef struct {
    uint16_t key;
    uint8_t type;
    uint32_t card;
    uint32_t cap;
    void* data;
} dyn_roar_ct;

typedef struct {
    dyn_roar_ct* c;
    uint32_t n, cap;
} dyn_roar_t;

void dyn_roar_clear(dyn_roar_t* r);

int dyn_roar_reserve(dyn_roar_t* r, uint32_t need);

uint32_t dyn_roar_popcnt(const uint64_t* w);

int dyn_roar_add(dyn_roar_t* r, uint32_t x);

int dyn_roar_remove(dyn_roar_t* r, uint32_t x);

int dyn_roar_has(const dyn_roar_t* r, uint32_t x);

int dyn_roar_range(dyn_roar_t* r, uint64_t lo, uint64_t hi, int add);

uint64_t dyn_roar_card(const dyn_roar_t* r);

int dyn_roar_op(dyn_roar_t* a, const dyn_roar_t* b, int op);

int dyn_roar_or_many(dyn_roar_t* out, const dyn_roar_t* const* in, uint32_t n);

uint64_t dyn_roar_op_card(const dyn_roar_t* a, const dyn_roar_t* b, int op);

uint64_t dyn_roar_rank(const dyn_roar_t* r, uint32_t x);

int dyn_roar_select(const dyn_roar_t* r, uint64_t i, uint32_t* out);

/* The smallest value >= x into out; 1 found, 0 none. O(log containers) plus one container scan. */
int dyn_roar_next_ge(const dyn_roar_t* r, uint32_t x, uint32_t* out);

/* The largest value <= x into out; 1 found, 0 none. */
int dyn_roar_prev_le(const dyn_roar_t* r, uint32_t x, uint32_t* out);

typedef struct {
    uint32_t ci, pos;
} dyn_roar_hint;

/* As next_ge/prev_le, reusing h (container and array slot of the last answer; any value is safe, it is validated) so a
   walk costs O(1) amortized per step; h starts as {UINT32_MAX, UINT32_MAX}. */
int dyn_roar_next_ge_hint(const dyn_roar_t* r, uint32_t x, uint32_t* out, dyn_roar_hint* h);

int dyn_roar_prev_le_hint(const dyn_roar_t* r, uint32_t x, uint32_t* out, dyn_roar_hint* h);

void dyn_roar_fill(const dyn_roar_t* r, uint32_t* out);

int dyn_roar_clone(dyn_roar_t* dst, const dyn_roar_t* src);

int dyn_roar_u32_cmp(const void* a, const void* b);

/* Adds v[0..n) (sorted in place first); all or nothing. Newly added count, or -1 out of memory. */
int64_t dyn_roar_add_many(dyn_roar_t* r, uint32_t* v, uint32_t n);

/* Removes v[0..n) (sorted in place first); all or nothing. Removed count, or -1 out of memory. */
int64_t dyn_roar_remove_many(dyn_roar_t* r, uint32_t* v, uint32_t n);

/* out[i] = 1 when v[i] is present. */
void dyn_roar_has_many(const dyn_roar_t* r, const uint32_t* v, uint32_t n, uint8_t* out);

/* Ascending values from the start-th (0-based) into out; returns the count, at most max. */
uint32_t dyn_roar_fill_from(const dyn_roar_t* r, uint64_t start, uint32_t* out, uint32_t max);

/* As dyn_roar_fill_from into a typed view (JS typed-array conversion); returns the count, at most t->n. */
uint32_t dyn_roar_copy_into(const dyn_roar_t* r, uint64_t start, const dyn_tview_t* t);

/* Trims array containers and the container list to their sizes (a failed realloc keeps the old block). */
void dyn_roar_shrink(dyn_roar_t* r);

/* Bytes held: the container list plus 2 per array slot and 8192 per bitmap container. */
size_t dyn_roar_bytes(const dyn_roar_t* r);

/* 1 when both hold the same values (containers are canonical, so this compares them directly). */
int dyn_roar_equal(const dyn_roar_t* a, const dyn_roar_t* b);

/* 1 when r is canonical: ascending keys, arrays of 1..4096 sorted values, bitmaps of 4097..65535, full = 65536. */
int dyn_roar_validate(const dyn_roar_t* r);

/* Writes the record: u32 count, then per container u16 key, u8 type, u32 card and its data. 0, or -1 sink failed. */
int dyn_roar_encode(const dyn_roar_t* r, const dyn_ds_sink* s);

/* Reads a record into an empty r, accepting only canonical containers; 0, -1 malformed or over budget,
   -2 out of memory (r is cleared on failure). */
int dyn_roar_decode(dyn_roar_t* r, const dyn_ds_source* s);

#ifdef __cplusplus
}
#endif

#endif
