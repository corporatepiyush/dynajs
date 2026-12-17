#include "sketchk-lsh-file.h"

#include <stdlib.h>
#include <string.h>

#define LSH_S_ID 1u
#define LSH_S_KEY 2u
#define LSH_P_FORMAT 0
#define LSH_P_HASH 1
#define LSH_P_K 2
#define LSH_P_BANDS 3
#define LSH_P_ROWS 4
#define LSH_P_SEED 5
#define LSH_LINEAGE 0x31764853486E694Dull

void dyn_lsh_pack_free(dyn_lsh_pack_t* p)
{
    dyn_persist_w_free(&p->w);
    free(p->id);
    free(p->key);
    p->id = NULL;
    p->key = NULL;
}

int dyn_lsh_pack(dyn_lsh_t* L, dyn_lsh_pack_t* p)
{
    static const uint64_t nil = 0;
    dyn_persist_w* w = &p->w;
    size_t n = L->live, cells = n * L->bands;
    int rc = 0;
    memset(p, 0, sizeof *p);
    dyn_persist_w_init(w);
    if (n) {
        p->id = (uint64_t*)malloc(n * sizeof *p->id);
        p->key = (uint64_t*)malloc(cells * sizeof *p->key);
        if (!p->id || !p->key || dyn_lsh_export(L, p->id, p->key))
            return DYN_SK_E_NOMEM;
    }
    rc |= dyn_persist_w_begin(w, DYN_LSH_PERSIST_TYPE, n);
    dyn_persist_w_param(w, LSH_P_FORMAT, DYN_LSH_PERSIST_FORMAT);
    dyn_persist_w_param(w, LSH_P_HASH, DYN_LSH_BAND_HASH);
    dyn_persist_w_param(w, LSH_P_K, L->k);
    dyn_persist_w_param(w, LSH_P_BANDS, L->bands);
    dyn_persist_w_param(w, LSH_P_ROWS, L->rows);
    dyn_persist_w_param(w, LSH_P_SEED, L->seed);
    rc |= dyn_persist_w_ref(w, LSH_S_ID, 0, 8, 0, n ? (const void*)p->id : &nil, (uint64_t)n * 8);
    rc |= dyn_persist_w_ref(w, LSH_S_KEY, 0, 8, 0, n ? (const void*)p->key : &nil, (uint64_t)cells * 8);
    w->lineage = LSH_LINEAGE;
    w->gen = 0;
    return rc ? DYN_SK_E_NOMEM : DYN_SK_OK;
}

static const dyn_persist_rsect* lsh_sect(const dyn_persist_r* r, uint32_t kind, uint64_t len)
{
    const dyn_persist_rsect* s = dyn_persist_find(r, kind, 0);
    return s && s->elem == 8 && !s->noverlay && s->len == len ? s : NULL;
}

int dyn_lsh_unpack(dyn_lsh_t* L, const dyn_persist_r* r, const dyn_ds_mem* mem, const char** why,
    dyn_lsh_poll_fn poll, void* ctx)
{
    const dyn_persist_rsect *id, *key;
    uint64_t n = r->count, k = r->params[LSH_P_K], bands = r->params[LSH_P_BANDS], rows = r->params[LSH_P_ROWS];
    int rc;
    memset(L, 0, sizeof *L);
    *why = NULL;
    if (r->type_id != DYN_LSH_PERSIST_TYPE)
        *why = "the file holds another dyna persist type, not a MinHashLSH";
    else if (r->params[LSH_P_FORMAT] != DYN_LSH_PERSIST_FORMAT)
        *why = "unsupported MinHashLSH format version";
    else if (r->params[LSH_P_HASH] != DYN_LSH_BAND_HASH)
        *why = "unsupported band hash version";
    else if (!k || k > DYN_SK_MAX_HASHES || !bands || bands > k || !rows || rows > k / bands)
        *why = "numHashes, bands or rows out of range";
    else if (n > DYN_LSH_MAX_ITEMS)
        *why = "more signatures than an index holds";
    else if (r->params[6] || r->params[7] || r->nsect != 2)
        *why = "unexpected header fields or sections";
    if (*why)
        return DYN_SK_E_ARG;
    id = lsh_sect(r, LSH_S_ID, n * 8);
    key = lsh_sect(r, LSH_S_KEY, n * bands * 8);
    if (!id || !key) {
        *why = "a section is missing or its size does not match the signature count";
        return DYN_SK_E_ARG;
    }
    rc = dyn_lsh_init(L, (unsigned)k, (unsigned)bands, (unsigned)rows, r->params[LSH_P_SEED], mem);
    if (rc == DYN_SK_OK)
        rc = dyn_lsh_import(L, id->p, key->p, (size_t)n, poll, ctx);
    if (rc == DYN_SK_OK)
        return rc;
    dyn_lsh_free(L);
    if (rc == DYN_LSH_E_EXISTS || rc == DYN_SK_E_ARG) {
        *why = "an id is repeated or reserved";
        return DYN_SK_E_ARG;
    }
    return rc;
}
