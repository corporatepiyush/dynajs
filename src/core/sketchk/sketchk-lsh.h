#ifndef DYN_SKETCHK_LSH_H
#define DYN_SKETCHK_LSH_H

#include <stddef.h>
#include <stdint.h>

#include "../ds/ds-flat.h"
#include "sketchk.h"

#ifdef __cplusplus
extern "C" {
#endif

enum { DYN_LSH_E_EXISTS = -3, DYN_LSH_E_EMPTY = -4, DYN_LSH_E_FULL = -5 };

#ifndef DYN_LSH_MAX_ITEMS
#define DYN_LSH_MAX_ITEMS (1u << 26)
#endif
#define DYN_LSH_NIL 0xFFFFFFFFu

typedef int (*dyn_lsh_poll_fn)(void* ctx);

typedef struct {
    uint64_t* v;
    size_t n, cap;
} dyn_lsh_ids_t;

typedef struct {
    uint32_t key[2], head;
} dyn_lsh_bucket_t;

typedef struct {
    dyn_lsh_bucket_t* e;
    uint32_t cap, used;
    uint64_t salt;
} dyn_lsh_band_t;

/* One thread. Slot s of band b links through next[s * bands + b]; removed slots stay chained until a rebuild; add rollback pops newest-first. */
typedef struct {
    unsigned k, bands, rows;
    uint64_t seed;
    uint32_t used, live, cap, epoch;
    uint64_t* id;
    uint32_t* next;
    uint32_t* mark;
    dyn_flat_t ids;
    dyn_lsh_band_t* band;
    dyn_ds_mem mem;
} dyn_lsh_t;

/* Bands and rows (bands * rows <= k) with the least false-positive plus false-negative area of 1-(1-s^rows)^bands around
   threshold in (0, 1); ties take fewer slots. 0, or DYN_SK_E_ARG. Same result on every platform. */
int dyn_lsh_params(unsigned k, double threshold, unsigned* bands, unsigned* rows);

/* Signatures of k 32-bit slots; band b is the slots [b * rows, (b + 1) * rows). mem is copied. 0, E_ARG or E_NOMEM. */
int dyn_lsh_init(dyn_lsh_t* L, unsigned k, unsigned bands, unsigned rows, uint64_t seed, const dyn_ds_mem* mem);

void dyn_lsh_free(dyn_lsh_t* L);

/* Adds n signatures (sig holds n * k slots, unchanged for the whole call): all or none. 0, E_EXISTS (present or repeated id),
   E_EMPTY (all slots DYN_SK_EMPTY), E_FULL, E_NOMEM, or DYN_SK_STOP when poll returns nonzero. */
int dyn_lsh_add(dyn_lsh_t* L, const uint64_t* id, const uint32_t* sig, size_t n, dyn_lsh_poll_fn poll, void* ctx);

int dyn_lsh_has(const dyn_lsh_t* L, uint64_t id);

/* 1 removed, 0 absent. Never fails: a rebuild that cannot allocate is left for later. */
int dyn_lsh_remove(dyn_lsh_t* L, uint64_t id);

/* Appends the ids sharing at least one band hash with sig, ascending and distinct (none for an empty sig). 0 or E_NOMEM with
   out->n unchanged. out->v grows with out_mem. */
int dyn_lsh_query(dyn_lsh_t* L, const uint32_t* sig, dyn_lsh_ids_t* out, const dyn_ds_mem* out_mem);

/* The seeded 64-bit hash of band b of sig: two bands match exactly when these are equal. */
uint64_t dyn_lsh_band_key(const dyn_lsh_t* L, const uint32_t* sig, unsigned b);

size_t dyn_lsh_bytes(const dyn_lsh_t* L);

/* Writes the live items in slot order: id[live] and key[live * bands], the dyn_lsh_band_key values. 0 or E_NOMEM. */
int dyn_lsh_export(dyn_lsh_t* L, uint64_t* id, uint64_t* key);

/* Fills a new L from n ids and n * bands keys at any alignment. 0, E_ARG (id 2^64-1), E_EXISTS, E_FULL, E_NOMEM or STOP;
   after a failure only dyn_lsh_free is allowed. */
int dyn_lsh_import(dyn_lsh_t* L, const uint8_t* id, const uint8_t* key, size_t n, dyn_lsh_poll_fn poll, void* ctx);

#ifdef __cplusplus
}
#endif

#endif
