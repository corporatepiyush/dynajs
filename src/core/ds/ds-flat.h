#ifndef DS_FLAT_H
#define DS_FLAT_H

#include <stddef.h>
#include <stdint.h>
#include "ds-common.h"
#include "ds-flat-index.h"
#include "ds-mem.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DYN_FLAT_MAX DYN_DS_MAX_ITEMS

typedef enum {
    DYN_FLAT_NONE,
    DYN_FLAT_U32,
    DYN_FLAT_I32,
    DYN_FLAT_U64,
    DYN_FLAT_I64,
    DYN_FLAT_F64
} dyn_flat_kind;

/* Caller-held handle of a map-owned cursor; slot 0 is closed, a zeroed handle is closed. */
typedef struct {
    uint32_t slot;
    uint32_t epoch;
} dyn_flat_iter_t;

/* Insertion-ordered flat hash map (set when val is NONE). ix.used entries are live, used counts deleted ones too;
   the owner may lower limit (live-entry cap; values over DYN_FLAT_MAX count as it; over it is -2). One thread. */
typedef struct {
    uint8_t* ent;
    uint64_t* dead;
    dyn_fx_t ix;
    uint32_t used;
    uint32_t cap;
    uint8_t kkind, vkind, ksz, vsz;
    uint32_t limit;
    uint64_t seed;
    uint32_t* cur;
    uint32_t ncur, curcap, curfree, epoch;
    dyn_ds_mem mem;
} dyn_flat_t;

/* Keys and values are raw 4 or 8 bytes per kind, arrays tightly packed; f64 keys follow SameValueZero. mem NULL =
   dyn_ds_set_allocator hooks (the map never resizes a block in place). 0, or -2 bad kind. No allocation. */
int dyn_flat_init(dyn_flat_t* m, dyn_flat_kind key, dyn_flat_kind val, uint64_t seed, const dyn_ds_mem* mem);

void dyn_flat_free(dyn_flat_t* m);

/* Removes every entry, releases memory and ends every open iterator. */
void dyn_flat_clear(dyn_flat_t* m);

static inline uint32_t dyn_flat_size(const dyn_flat_t* m)
{
    return m->ix.used;
}

/* Room for n live entries without further allocation until a delete; 0, -1 out of memory, -2 n > limit. */
int dyn_flat_reserve(dyn_flat_t* m, size_t n);

/* The seeded hash of a key (canonicalised first). */
uint64_t dyn_flat_hash(const dyn_flat_t* m, const void* key);

/* 1 inserted, 0 overwritten, -1 out of memory, -2 full. val NULL stores 0; ignored for a set. */
int dyn_flat_put(dyn_flat_t* m, const void* key, const void* val);

/* 1 and copies the value into val (may be NULL) when present, else 0 and val untouched. */
int dyn_flat_get(const dyn_flat_t* m, const void* key, void* val);

int dyn_flat_has(const dyn_flat_t* m, const void* key);

/* 1 removed, 0 absent; never allocates. May compact (open iterators are remapped). */
int dyn_flat_del(dyn_flat_t* m, const void* key);

/* Adds delta (NULL = 1) to the value (delta when absent; a NaN result is the canonical NaN); out may be NULL.
   1 inserted, 0 updated, -1 out of memory, -2 full or integer overflow, -4 on a set. */
int dyn_flat_incr(dyn_flat_t* m, const void* key, const void* delta, void* out);

/* put for keys[i], vals[i] (vals NULL = 0) in order; added (may be NULL) counts new keys. 0, -1 or -2; on failure
   no entry changed (capacity may have grown). */
int dyn_flat_put_many(dyn_flat_t* m, const void* keys, const void* vals, size_t n, size_t* added);

/* As dyn_flat_put_many for incr (deltas NULL = all 1); also -4 on a set. Overflow or out of memory rolls the whole
   batch back. */
int dyn_flat_incr_many(dyn_flat_t* m, const void* keys, const void* deltas, size_t n, size_t* added);

/* vals[i] (may be NULL) = value or 0, found[i] (may be NULL) = 1 or 0; returns the number found. */
size_t dyn_flat_get_many(const dyn_flat_t* m, const void* keys, size_t n, void* vals, uint8_t* found);

size_t dyn_flat_has_many(const dyn_flat_t* m, const void* keys, size_t n, uint8_t* found);

/* Returns the number removed; compaction runs at most once, after the batch. */
size_t dyn_flat_del_many(dyn_flat_t* m, const void* keys, size_t n);

/* Insertion-order walk from *pos (start 0): 1 with key/val filled (either may be NULL), 0 at the end. Any call that
   changes m (put, incr, del, reserve, shrink, clear, batches even when they fail) voids *pos: use an iterator. */
int dyn_flat_next(const dyn_flat_t* m, uint32_t* pos, void* key, void* val);

/* Cursor like a Map iterator (sees later inserts, skips removed keys) except that clear ends it; reopening an open
   handle leaks it until clear. 0, -1 out of memory, -2 over DYN_FLAT_MAX cursors (handle closed). */
int dyn_flat_iter_open(dyn_flat_t* m, dyn_flat_iter_t* it);

/* As dyn_flat_next; the first 0 closes it for good. */
int dyn_flat_iter_next(dyn_flat_t* m, dyn_flat_iter_t* it, void* key, void* val);

/* Safe on a closed handle and after clear or free of m. Never pass a copy of a handle closed before, nor one opened
   before m was initialised again. */
void dyn_flat_iter_close(dyn_flat_t* m, dyn_flat_iter_t* it);

/* Copies up to max entries in order into packed arrays (either may be NULL); returns how many. */
size_t dyn_flat_copy(const dyn_flat_t* m, void* keys, void* vals, size_t max);

/* dst is uninitialised and gets src's kinds, seed and allocator; 0, or -1 with dst empty. */
int dyn_flat_clone(dyn_flat_t* dst, const dyn_flat_t* src);

/* 1 when kinds match and both hold the same keys with SameValueZero-equal values; order and seed are ignored. */
int dyn_flat_equal(const dyn_flat_t* a, const dyn_flat_t* b);

/* Drops spare and deleted slots; 0, or -1 with nothing changed. */
int dyn_flat_shrink(dyn_flat_t* m);

/* Heap bytes held. */
size_t dyn_flat_bytes(const dyn_flat_t* m);

/* Record: u8 1, u8 key kind, u8 val kind, u8 0, u32 count, then count entries in order, little-endian; no seed.
   0, or -1 when the sink fails. */
int dyn_flat_encode(const dyn_flat_t* m, const dyn_ds_sink* s);

/* Reads one record into uninitialised m with the caller's seed: 0, -1 out of memory, -2 over DYN_FLAT_MAX or the
   budget, -3 malformed, duplicate or non-canonical key. On failure m holds nothing. */
int dyn_flat_decode(dyn_flat_t* m, const dyn_ds_source* s, uint64_t seed, const dyn_ds_mem* mem);

/* Walks every invariant without allocating: 0, or -3. */
int dyn_flat_check(const dyn_flat_t* m);

#ifdef __cplusplus
}
#endif

#endif
