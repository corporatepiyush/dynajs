#ifndef DYN_SKETCHK_LSH_FILE_H
#define DYN_SKETCHK_LSH_FILE_H

#include "../dyn-persist.h"
#include "sketchk-lsh.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DYN_LSH_PERSIST_TYPE 201u
#define DYN_LSH_PERSIST_FORMAT 1u
/* Version 1: band b of a signature is dyn_hash_key64(seed, its rows slots as little-endian uint32). Frozen. */
#define DYN_LSH_BAND_HASH 1u

typedef struct {
    dyn_persist_w w;
    uint64_t *id, *key;
} dyn_lsh_pack_t;

/* Stages a dyna persist v1 image of L (live ids and their band keys); p holds copies, so L may change before the save.
   0 or DYN_SK_E_NOMEM; free p either way. */
int dyn_lsh_pack(dyn_lsh_t* L, dyn_lsh_pack_t* p);

void dyn_lsh_pack_free(dyn_lsh_pack_t* p);

/* Builds L (not initialised) from a validated persist image that is treated as hostile. 0, DYN_SK_E_ARG with *why,
   DYN_SK_E_NOMEM or DYN_SK_STOP; on failure L is empty and needs no free. */
int dyn_lsh_unpack(dyn_lsh_t* L, const dyn_persist_r* r, const dyn_ds_mem* mem, const char** why,
    dyn_lsh_poll_fn poll, void* ctx);

#ifdef __cplusplus
}
#endif

#endif
