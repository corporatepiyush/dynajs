#ifndef VECK_PERSIST_H
#define VECK_PERSIST_H

#include "veck.h"
#include "../dyn-persist.h"

/* One index as dyna persist sections (type 200): w points into the index and into this struct. */
typedef struct {
    dyn_persist_w w;
    uint64_t meta[DYN_VEC_META_WORDS];
    uint64_t ivf[DYN_VEC_IVF_WORDS];
    float* model;
    uint32_t* lens;
} dyn_vec_pack_t;

/* Builds p->w for save or image; ENOMEM on failure. v must stay unchanged until p is freed, which is always needed. */
DYN_MUST_USE int dyn_vec_pack(const dyn_vec_t* v, dyn_vec_pack_t* p);

void dyn_vec_pack_free(dyn_vec_pack_t* p);

/* Checks and restores an opened file: ECORRUPT with *why, or ENOMEM; v is then empty. map keeps f32 rows and list
   codes inside r's buffer: when dyn_vec_borrows(v), r must outlive v. */
DYN_MUST_USE int dyn_vec_unpack(dyn_vec_t* v, const dyn_persist_r* r, int map, const char** why);

DYN_MUST_USE int dyn_vec_borrows(const dyn_vec_t* v);

#endif
