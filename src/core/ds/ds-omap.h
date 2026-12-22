#ifndef DS_OMAP_H
#define DS_OMAP_H

#include <stddef.h>
#include <stdint.h>
#include "ds-common.h"
#include "ds-cell.h"
#include "ds-mem.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum { DYN_OMAP_F64, DYN_OMAP_I64, DYN_OMAP_U64, DYN_OMAP_BYTES, DYN_OMAP_F64_BYTES } dyn_omap_key_kind;
typedef enum { DYN_OMAP_VAL_NONE, DYN_OMAP_VAL_CELL, DYN_OMAP_VAL_F64 } dyn_omap_val_kind;
typedef enum { DYN_OMAP_AGG_NONE, DYN_OMAP_AGG_SUM, DYN_OMAP_AGG_MIN, DYN_OMAP_AGG_MAX } dyn_omap_agg;

enum { DYN_OMAP_OK = 0,
    DYN_OMAP_ENOMEM = -1,
    DYN_OMAP_ELIMIT = -2,
    DYN_OMAP_ECORRUPT = -3,
    DYN_OMAP_ESHAPE = -4 };

enum { DYN_OMAP_LT, DYN_OMAP_LE, DYN_OMAP_GE, DYN_OMAP_GT, DYN_OMAP_FIRST, DYN_OMAP_LAST };

enum { DYN_OMAP_LO_OPEN = 1,
    DYN_OMAP_HI_OPEN = 2 };

#define DYN_OMAP_NPOS UINT64_MAX

/* agg, aux_f64, agg_on_aux, dups and the byte key kinds are reserved (new returns ESHAPE). cell_free releases a
   cell the tree drops and must not touch that tree; mem is copied (NULL: the dyn_ds_malloc hooks). */
typedef struct {
    dyn_omap_key_kind key;
    dyn_omap_val_kind val;
    dyn_omap_agg agg;
    uint8_t aux_f64;
    uint8_t agg_on_aux;
    uint8_t dups;
    dyn_cell_free_fn cell_free;
    void* ud;
    const dyn_ds_mem* mem;
} dyn_omap_opts;

typedef struct dyn_omap dyn_omap_t;

/* F64/I64/U64 keys: p points at the 8-byte double/int64_t/uint64_t, n is 8. NaN is invalid; -0 is +0. */
typedef struct {
    const void* p;
    size_t n;
} dyn_omap_key;

/* Zero it or fill it with seek/select; valid on that tree across put, del and clear, never past dyn_omap_free. */
typedef struct {
    uint64_t epoch, gen, ord, raw;
    uint32_t leaf, slot;
} dyn_omap_cur;

/* Per-cell serializer for CELL trees. enc: 0 or -1 (sink failed); dec: 0, ENOMEM, ELIMIT (budget) or ECORRUPT
   (also for a short source), leaving no cell on error. */
typedef struct {
    int (*enc)(void* ud, const dyn_cell_t* c, const dyn_ds_sink* s);
    int (*dec)(void* ud, dyn_cell_t* out, const dyn_ds_source* s);
    void* ud;
} dyn_omap_cell_codec;

static inline dyn_omap_key dyn_omap_k8(const void* p)
{
    dyn_omap_key k;
    k.p = p;
    k.n = 8;
    return k;
}

/* 0, ENOMEM, or ESHAPE for an unknown or reserved option. */
int dyn_omap_new(dyn_omap_t** out, const dyn_omap_opts* o);

/* free releases every cell and the tree; clear releases every cell and node and ends every cursor. */
void dyn_omap_free(dyn_omap_t* t);
void dyn_omap_clear(dyn_omap_t* t);

size_t dyn_omap_size(const dyn_omap_t* t);

/* Bytes asked from the allocator (struct, node table, nodes). */
size_t dyn_omap_bytes(const dyn_omap_t* t);

/* val: 0, 8 or 16 bytes by kind. A replaced value goes to old, else CELL is released. 0, ENOMEM, ELIMIT (bad key,
   2^28 entries); a failed call changes no entry (capacity may stay grown) and the caller keeps val. */
int dyn_omap_put(dyn_omap_t* t, dyn_omap_key k, const void* val, void* old, int* replaced);

/* 1 found (value copied when val != NULL), 0 absent, ELIMIT bad key. */
int dyn_omap_get(const dyn_omap_t* t, dyn_omap_key k, void* val);

/* 1 removed (value moved to old, else CELL released), 0 absent, ELIMIT bad key. Never allocates. */
int dyn_omap_del(dyn_omap_t* t, dyn_omap_key k, void* old);

/* Positions c at the LT/LE/GE/GT neighbour of k, or at FIRST/LAST (k ignored). 1, 0 none, ELIMIT bad key or mode. */
int dyn_omap_seek(const dyn_omap_t* t, dyn_omap_key k, int mode, dyn_omap_cur* c);

/* Moves to the next (dir > 0) or previous key after the cursor's key, even if that key was removed; 1, or 0 with c
   unchanged at an end or after clear. */
int dyn_omap_cur_step(const dyn_omap_t* t, dyn_omap_cur* c, int dir);

/* 1 and the entry under the cursor (k->p points into c), or 0 when it was removed or cleared. */
int dyn_omap_cur_read(const dyn_omap_t* t, dyn_omap_cur* c, dyn_omap_key* k, void* val);

/* Number of keys below k, or DYN_OMAP_NPOS for a bad key. */
uint64_t dyn_omap_rank(const dyn_omap_t* t, dyn_omap_key k);

/* Positions c at the i-th smallest key (0-based): 1, or 0 when i >= size. */
int dyn_omap_select(const dyn_omap_t* t, uint64_t i, dyn_omap_cur* c);

/* Keys in [lo, hi] (flags open an end; p NULL leaves it unbounded), or DYN_OMAP_NPOS for a bad key. */
uint64_t dyn_omap_count_range(const dyn_omap_t* t, dyn_omap_key lo, dyn_omap_key hi, int flags);

/* Batch calls take n contiguous 8-byte keys and n values; off is reserved for byte keys and must be NULL (ESHAPE).
   bulk_load: empty tree (else ESHAPE), strictly ascending keys (else ELIMIT), O(n), all or nothing. */
int dyn_omap_bulk_load(dyn_omap_t* t, const void* keys, const uint32_t* off, const void* vals, size_t n);

/* put in array order (a later duplicate wins). All or nothing: 0, ENOMEM or ELIMIT; *inserted = new keys. */
int dyn_omap_put_many(dyn_omap_t* t, const void* keys, const uint32_t* off, const void* vals, size_t n, size_t* inserted);

/* vals[i] (zeroed when absent) and found[i], either may be NULL; returns hits, or ELIMIT/ESHAPE writing nothing. */
int64_t dyn_omap_get_many(const dyn_omap_t* t, const void* keys, const uint32_t* off, size_t n, void* vals, uint8_t* found);

/* Removes every present key, releasing CELLs; returns the count, or ELIMIT/ESHAPE changing nothing. */
int64_t dyn_omap_del_many(dyn_omap_t* t, const void* keys, const uint32_t* off, size_t n);

/* Record: 'O', 1, key kind, value kind, u32 n, n LE keys ascending, n values. 0, ESHAPE no codec, or -1: the sink
   failed (encode never allocates). */
int dyn_omap_encode(const dyn_omap_t* t, const dyn_ds_sink* s, const dyn_omap_cell_codec* cc);

/* Reads one record into a new tree of o's kinds, charging n * (8 + value size) first. 0, ENOMEM, ELIMIT (n or
   budget), ECORRUPT, ESHAPE (kinds, no codec); *out is NULL on error. */
int dyn_omap_decode(dyn_omap_t** out, const dyn_ds_source* s, const dyn_omap_opts* o, const dyn_omap_cell_codec* cc);

/* Walks every invariant: 0, or ECORRUPT. */
int dyn_omap_check(const dyn_omap_t* t);

#ifdef __cplusplus
}
#endif

#endif
