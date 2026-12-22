#ifndef MDS_INTERNER_H
#define MDS_INTERNER_H

#include "mds-store.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MDS_INTERN_MAGIC 0x4D44494Eu

typedef struct {
    uint32_t part_id;
    uint32_t off;
    uint32_t len;
    uint32_t hash32;
} mds_intern_id_rec_t;

_Static_assert(sizeof(mds_intern_id_rec_t) == 16, "mds_intern_id_rec_t must be 16 bytes");

typedef struct {
    uint64_t hash;
    uint32_t id;
    uint32_t state;
} mds_intern_hslot_t;

_Static_assert(sizeof(mds_intern_hslot_t) == 16, "mds_intern_hslot_t must be 16 bytes");

typedef struct {
    uint32_t magic;
    uint32_t size;
    uint32_t id_parts;
    uint32_t id_epp;
    uint32_t hash_parts;
    uint32_t hash_epp;
    uint32_t hash_cap;
    uint32_t active_str_part;
    uint32_t active_str_off;
    uint32_t pad0;
} mds_intern_smeta_t;

_Static_assert(sizeof(mds_intern_smeta_t) <= 256, "mds_intern_smeta_t must fit in smeta[256]");

int mds_intern_init(mds_store_t* st);
int mds_intern_intern(mds_store_t* st, const char* s, size_t len, uint32_t* out_id);
int mds_intern_lookup(mds_store_t* st, const char* s, size_t len, uint32_t* out_id, int* out_found);
int mds_intern_get(mds_store_t* st, uint32_t id, char** out_str, size_t* out_len, int* out_found);
int mds_intern_clear(mds_store_t* st);

#ifdef __cplusplus
}
#endif

#endif
