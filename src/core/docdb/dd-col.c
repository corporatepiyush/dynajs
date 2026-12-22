#include <limits.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include "dd.h"
#include "../dyn-harden.h"
#include "../dyn-par.h"

#define DD_COL_MAX_BYTES (64u * 1024u * 1024u)
#define DD_COL_MAX_COLS 16u
#define DD_COL_DICT_POOL_CAP (64u * 1024u)
#define DD_COL_SEEN_SLOTS 32u
#define DD_COL_MUT_COOLDOWN 8u

typedef struct {
    uint64_t hash;
    uint32_t last_op;
    uint16_t mut_streak;
    uint8_t cooldown;
    uint8_t seen;
} dd_col_adm;

_Static_assert(sizeof(dd_col_adm) == 16, "dd_col_adm size changed");

struct dd_colcache {
    pthread_mutex_t mu;
    dd_col_ent* ents[DD_COL_MAX_COLS];
    dd_col_adm adm[DD_COL_SEEN_SLOTS];
    uint64_t max_bytes;
    uint64_t total_bytes;
    uint64_t gen;
    uint32_t n;
    uint32_t adm_hand;
    uint32_t adm_clock;
};

static int col_same_path(const dd_path* a, const dd_path* b)
{
    return a->tlen == b->tlen && (a->tlen == 0 || memcmp(a->text, b->text, a->tlen) == 0);
}

static int col_path_copy(dd_path* dst, const dd_path* src, dd_err* e)
{
    return dd_path_parse(dst, src->text, src->tlen, e);
}

static void col_ent_free(dd_col_ent* e)
{
    if (!e)
        return;
    dd_path_free(&e->path);
    free(e->zones);
    free(e->f64);
    free(e->tag);
    free(e->code);
    free(e->dict_pool);
    free(e->dict_off);
    free(e->dict_len);
    free(e);
}

dd_colcache* dd_colcache_new(uint64_t max_bytes)
{
    dd_colcache* cc = calloc(1, sizeof *cc);
    if (!cc)
        return NULL;
    if (pthread_mutex_init(&cc->mu, NULL) != 0) {
        free(cc);
        return NULL;
    }
    if (max_bytes == 0u || max_bytes > DD_COL_MAX_BYTES)
        cc->max_bytes = DD_COL_MAX_BYTES;
    else
        cc->max_bytes = max_bytes;
    return cc;
}

void dd_colcache_free(dd_colcache* cc)
{
    uint32_t i;
    if (!cc)
        return;
    for (i = 0u; i < cc->n; i++)
        dd_col_release(cc->ents[i]);
    pthread_mutex_destroy(&cc->mu);
    free(cc);
}

static uint64_t col_adm_hash(const dd_path* path)
{
    uint64_t h = dd_hash_bytes((const uint8_t*)path->text, path->tlen);
    return h ? h : 1u;
}

static dd_col_adm* col_adm_find(dd_colcache* cc, uint64_t h)
{
    uint32_t i;
    for (i = 0u; i < DD_COL_SEEN_SLOTS; i++) {
        if (cc->adm[i].hash == h)
            return &cc->adm[i];
    }
    return NULL;
}

static int col_adm_is_pinned(const dd_col_adm* a, uint32_t now)
{
    return (a->cooldown > 0u || a->mut_streak > 0u) && (uint32_t)(now - a->last_op) < 128u;
}

static dd_col_adm* col_adm_get(dd_colcache* cc, uint64_t h)
{
    uint32_t now = ++cc->adm_clock;
    dd_col_adm* a = col_adm_find(cc, h);
    uint32_t i, best = 0u, have_best = 0u;
    if (a) {
        a->last_op = now;
        return a;
    }
    for (i = 0u; i < DD_COL_SEEN_SLOTS; i++) {
        if (cc->adm[i].hash == 0u) {
            best = i;
            have_best = 1u;
            break;
        }
    }
    if (!have_best) {
        for (i = 0u; i < DD_COL_SEEN_SLOTS; i++) {
            uint32_t idx = (cc->adm_hand + i) & (DD_COL_SEEN_SLOTS - 1u);
            if (!col_adm_is_pinned(&cc->adm[idx], now)) {
                best = idx;
                cc->adm_hand = (idx + 1u) & (DD_COL_SEEN_SLOTS - 1u);
                have_best = 1u;
                break;
            }
        }
    }
    if (!have_best) {
        best = cc->adm_hand & (DD_COL_SEEN_SLOTS - 1u);
        for (i = 1u; i < DD_COL_SEEN_SLOTS; i++) {
            uint32_t idx = (cc->adm_hand + i) & (DD_COL_SEEN_SLOTS - 1u);
            if (cc->adm[idx].cooldown < cc->adm[best].cooldown
                || (cc->adm[idx].cooldown == cc->adm[best].cooldown
                    && cc->adm[idx].mut_streak < cc->adm[best].mut_streak))
                best = idx;
        }
        cc->adm_hand = (best + 1u) & (DD_COL_SEEN_SLOTS - 1u);
    }
    a = &cc->adm[best];
    a->hash = h;
    a->last_op = now;
    a->mut_streak = 0u;
    a->cooldown = 0u;
    a->seen = 0u;
    return a;
}

static void col_adm_bump(dd_colcache* cc, const dd_path* path)
{
    dd_col_adm* a = col_adm_get(cc, col_adm_hash(path));
    a->seen = 0u;
    a->mut_streak = a->mut_streak < 1024u ? (uint16_t)(a->mut_streak + 1u) : 1024u;
    a->cooldown = (uint8_t)(a->mut_streak >= 2u ? (a->mut_streak >= 4u ? 32u : DD_COL_MUT_COOLDOWN) : 2u);
}

static void col_adm_clear_seen(dd_colcache* cc, const dd_path* path)
{
    dd_col_adm* a = col_adm_find(cc, col_adm_hash(path));
    if (a)
        a->seen = 0u;
}

static void col_adm_reset(dd_colcache* cc, const dd_path* path)
{
    dd_col_adm* a = col_adm_find(cc, col_adm_hash(path));
    if (a && a->cooldown == 0u) {
        a->mut_streak = 0u;
        a->cooldown = 0u;
        a->seen = 0u;
    }
}

void dd_colcache_invalidate_all(dd_colcache* cc)
{
    uint32_t i, n;
    dd_col_ent* drop[DD_COL_MAX_COLS];
    if (!cc)
        return;
    pthread_mutex_lock(&cc->mu);
    cc->gen++;
    n = cc->n;
    for (i = 0u; i < n; i++) {
        drop[i] = cc->ents[i];
        col_adm_bump(cc, &drop[i]->path);
    }
    for (i = 0u; i < DD_COL_SEEN_SLOTS; i++)
        cc->adm[i].seen = 0u;
    cc->n = 0u;
    cc->total_bytes = 0u;
    pthread_mutex_unlock(&cc->mu);
    for (i = 0u; i < n; i++)
        dd_col_release(drop[i]);
}

static int col_field_eq(const uint8_t* a, const uint8_t* b, const dd_path* p)
{
    dyn_bson_val va, vb;
    int fa = dd_path_get_exact(a, p, &va);
    int fb = dd_path_get_exact(b, p, &vb);
    if (fa != fb)
        return 0;
    if (!fa)
        return 1;
    if (va.type != vb.type || va.vlen != vb.vlen)
        return 0;
    return va.vlen == 0u || memcmp(va.val, vb.val, va.vlen) == 0;
}

void dd_colcache_on_update(dd_colcache* cc, const uint8_t* old_doc, const uint8_t* new_doc)
{
    uint32_t i, kept = 0u, ndrop = 0u;
    dd_col_ent* drop[DD_COL_MAX_COLS];
    if (!cc)
        return;
    pthread_mutex_lock(&cc->mu);
    cc->gen++;
    for (i = 0u; i < cc->n; i++) {
        dd_col_ent* e = cc->ents[i];
        if (col_field_eq(old_doc, new_doc, &e->path)) {
            cc->ents[kept++] = e;
        } else {
            cc->total_bytes -= e->bytes;
            drop[ndrop++] = e;
            col_adm_bump(cc, &e->path);
        }
    }
    cc->n = kept;
    pthread_mutex_unlock(&cc->mu);
    for (i = 0u; i < ndrop; i++)
        dd_col_release(drop[i]);
}

void dd_col_release(dd_col_ent* e)
{
    if (!e)
        return;
    if (atomic_fetch_sub_explicit(&e->refs, 1u, memory_order_acq_rel) == 1u)
        col_ent_free(e);
}

typedef struct {
    char* pool;
    uint32_t doff[DD_COL_MAX_DICT];
    uint32_t dlen[DD_COL_MAX_DICT];
    uint32_t plen;
    uint32_t pcap;
    uint32_t ndict;
    uint32_t b_lo;
    uint32_t b_hi;
    uint8_t fail;
} col_wdict;

typedef struct {
    dd_view v;
    uint32_t ndocs;
    uint32_t nblocks;
    const dd_path* path;
    uint8_t* tag;
    double* f64;
    dd_zone* zones;
    uint8_t* code;
    col_wdict* wd;
} col_build_job;

static int dict_append(char** pool, uint32_t* plen, uint32_t* pcap, uint32_t* doff, uint32_t* dlen,
    uint32_t* ndict, const char* sp, uint32_t slen)
{
    uint32_t need;
    if (*ndict >= DD_COL_MAX_DICT || slen >= DD_COL_DICT_POOL_CAP - *plen)
        return -1;
    need = slen + 1u;
    if (*plen + need > *pcap) {
        uint32_t target = *plen + need;
        uint32_t nc = *pcap ? *pcap : 256u;
        size_t nbytes;
        char* np;
        while (nc < target)
            nc = nc <= DD_COL_DICT_POOL_CAP / 2u ? nc + nc : DD_COL_DICT_POOL_CAP;
        if (DYN_CKD_MUL(&nbytes, (size_t)nc, 1u) || nbytes > DD_COL_DICT_POOL_CAP)
            return -1;
        np = realloc(*pool, nbytes);
        if (!np)
            return -1;
        *pool = np;
        *pcap = nc;
    }
    if (slen)
        memcpy(*pool + *plen, sp, slen);
    (*pool)[*plen + slen] = 0;
    doff[*ndict] = *plen;
    dlen[*ndict] = slen;
    *plen += need;
    return (int)((*ndict)++);
}

static void col_build_blocks(void* arg, unsigned wi, unsigned nw, dyn_par_t* par)
{
    col_build_job* j = arg;
    uint32_t b_lo = (uint32_t)(((uint64_t)j->nblocks * wi) / nw);
    uint32_t b_hi = (uint32_t)(((uint64_t)j->nblocks * (wi + 1u)) / nw);
    uint32_t b;
    col_wdict lw;
    dd_kmap dm;
    dd_view_rc_t vrc;
    int do_dict = j->code != NULL && j->wd != NULL;
    (void)par;
    memset(&lw, 0, sizeof lw);
    lw.b_lo = b_lo;
    lw.b_hi = b_hi;
    if (do_dict)
        dd_kmap_init(&dm);
    dd_view_rc_init(&vrc, j->v);
    for (b = b_lo; b < b_hi; b++) {
        uint32_t lo = b << DD_ZONE_SHIFT;
        uint32_t rem = j->ndocs - lo;
        uint32_t hi = rem < DD_ZONE_SIZE ? j->ndocs : lo + DD_ZONE_SIZE;
        uint32_t i, flags = 0u;
        double zmin = HUGE_VAL, zmax = -HUGE_VAL;
        for (i = lo; i < hi; i++) {
            const uint8_t* fidx = NULL;
            uint16_t boff = 0u;
            const uint8_t* doc = dd_view_rc_get_fidx(&vrc, i, NULL, &fidx, &boff);
            dyn_bson_val v;
            int got;
            if (!doc) {
                j->tag[i] = DD_CT_DEAD;
                flags |= DD_Z_DEAD | DD_Z_MISSING;
                continue;
            }
            got = j->path->n == 1
                ? dd_doc_find_field(doc, fidx, boff, j->path->part[0], j->path->plen[0], &v)
                : dd_path_get_exact(doc, j->path, &v);
            if (!got) {
                j->tag[i] = DD_CT_MISSING;
                flags |= DD_Z_MISSING;
                continue;
            }
            switch (v.type) {
            case DYN_BSON_NULL:
            case DYN_BSON_UNDEFINED:
                j->tag[i] = DD_CT_NULL;
                flags |= DD_Z_NULL;
                break;
            case DYN_BSON_INT32: {
                double d = (double)(int32_t)dyn_bson_rd32(v.val);
                j->tag[i] = DD_CT_NUM;
                j->f64[i] = d;
                flags |= DD_Z_NUM;
                if (d < zmin)
                    zmin = d;
                if (d > zmax)
                    zmax = d;
                break;
            }
            case DYN_BSON_INT64: {
                int64_t iv = (int64_t)dyn_bson_rd64(v.val);
                if (iv < -(1LL << 53) || iv > (1LL << 53)) {
                    j->tag[i] = DD_CT_OTHER;
                    flags |= DD_Z_OTHER;
                    if (do_dict)
                        lw.fail = 1u;
                } else {
                    double d = (double)iv;
                    j->tag[i] = DD_CT_NUM;
                    j->f64[i] = d;
                    flags |= DD_Z_NUM;
                    if (d < zmin)
                        zmin = d;
                    if (d > zmax)
                        zmax = d;
                }
                break;
            }
            case DYN_BSON_DOUBLE: {
                double d = dyn_bson_rdf64(v.val);
                j->tag[i] = DD_CT_NUM;
                j->f64[i] = d;
                if (d == d) {
                    flags |= DD_Z_NUM;
                    if (d < zmin)
                        zmin = d;
                    if (d > zmax)
                        zmax = d;
                } else {
                    flags |= DD_Z_NAN;
                }
                break;
            }
            case DYN_BSON_BOOL:
                if (v.val[0]) {
                    j->tag[i] = DD_CT_TRUE;
                    flags |= DD_Z_TRUE;
                } else {
                    j->tag[i] = DD_CT_FALSE;
                    flags |= DD_Z_FALSE;
                }
                break;
            case DYN_BSON_STRING:
                j->tag[i] = DD_CT_DICT_STR;
                flags |= DD_Z_STR;
                if (do_dict && !lw.fail) {
                    if (v.vlen < 5u || v.vlen > DD_COL_DICT_POOL_CAP) {
                        lw.fail = 1u;
                    } else {
                        uint32_t slen = v.vlen - 1u, id = 0u;
                        const char* sp = (const char*)v.val;
                        int put = dd_kmap_put(&dm, (const uint8_t*)sp, slen, lw.ndict, &id);
                        if (put < 0) {
                            lw.fail = 1u;
                        } else if (put == 0) {
                            int nid = dict_append(&lw.pool, &lw.plen, &lw.pcap, lw.doff, lw.dlen,
                                &lw.ndict, sp, slen);
                            if (nid < 0)
                                lw.fail = 1u;
                            else
                                id = (uint32_t)nid;
                        }
                        if (!lw.fail)
                            j->code[i] = (uint8_t)id;
                    }
                }
                break;
            default:
                j->tag[i] = DD_CT_OTHER;
                flags |= DD_Z_OTHER;
                if (do_dict)
                    lw.fail = 1u;
                break;
            }
        }
        j->zones[b].min = (flags & DD_Z_NUM) ? zmin : 0.0;
        j->zones[b].max = (flags & DD_Z_NUM) ? zmax : 0.0;
        j->zones[b].flags = flags;
        j->zones[b].pad = 0u;
    }
    dd_view_rc_release(&vrc);
    if (do_dict) {
        dd_kmap_free(&dm);
        j->wd[wi] = lw;
    }
}

static void col_merge_dicts(dd_col_ent* e, col_wdict* wd, unsigned ran, uint32_t ndocs, uint32_t flags_all)
{
    unsigned w;
    int ok = (flags_all & DD_Z_STR) != 0u && (flags_all & DD_Z_OTHER) == 0u;
    dd_kmap gm;
    char* pool = NULL;
    uint32_t* doff = NULL;
    uint32_t* dlen = NULL;
    uint32_t ndict = 0u, plen = 0u, pcap = 0u;
    uint8_t(*remap)[DD_COL_MAX_DICT] = NULL;
    if (ok) {
        for (w = 0u; w < ran; w++) {
            if (wd[w].fail) {
                ok = 0;
                break;
            }
        }
    }
    if (ok && ran == 1u && wd[0].ndict > 0u) {
        doff = malloc(DD_COL_MAX_DICT * sizeof *doff);
        dlen = malloc(DD_COL_MAX_DICT * sizeof *dlen);
        if (doff && dlen) {
            memcpy(doff, wd[0].doff, (size_t)wd[0].ndict * sizeof *doff);
            memcpy(dlen, wd[0].dlen, (size_t)wd[0].ndict * sizeof *dlen);
            e->dict_pool = wd[0].pool;
            wd[0].pool = NULL;
            e->dict_off = doff;
            e->dict_len = dlen;
            e->ndict = wd[0].ndict;
            e->dict_state = 1u;
            e->bytes += (uint64_t)ndocs + (uint64_t)wd[0].pcap + (uint64_t)DD_COL_MAX_DICT * 8u;
            return;
        }
        free(doff);
        free(dlen);
        doff = NULL;
        dlen = NULL;
        ok = 0;
    }
    if (ok) {
        doff = malloc(DD_COL_MAX_DICT * sizeof *doff);
        dlen = malloc(DD_COL_MAX_DICT * sizeof *dlen);
        remap = malloc((size_t)ran * sizeof *remap);
        if (!doff || !dlen || !remap)
            ok = 0;
    }
    if (ok) {
        dd_kmap_init(&gm);
        for (w = 0u; w < ran && ok; w++) {
            uint32_t d;
            for (d = 0u; d < wd[w].ndict; d++) {
                const char* sp = wd[w].pool + wd[w].doff[d];
                uint32_t slen = wd[w].dlen[d], gid = 0u;
                int put = dd_kmap_put(&gm, (const uint8_t*)sp, slen, ndict, &gid);
                if (put < 0) {
                    ok = 0;
                    break;
                }
                if (put == 0) {
                    int nid = dict_append(&pool, &plen, &pcap, doff, dlen, &ndict, sp, slen);
                    if (nid < 0) {
                        ok = 0;
                        break;
                    }
                    gid = (uint32_t)nid;
                }
                remap[w][d] = (uint8_t)gid;
            }
        }
        dd_kmap_free(&gm);
    }
    if (ok && ndict > 0u) {
        for (w = 0u; w < ran; w++) {
            uint32_t d, ident = 1u;
            for (d = 0u; d < wd[w].ndict; d++) {
                if (remap[w][d] != d) {
                    ident = 0u;
                    break;
                }
            }
            if (!ident) {
                uint32_t lo = wd[w].b_lo << DD_ZONE_SHIFT;
                uint32_t hi_b = wd[w].b_hi;
                uint32_t hi = hi_b >= ((ndocs + DD_ZONE_SIZE - 1u) >> DD_ZONE_SHIFT) ? ndocs : (hi_b << DD_ZONE_SHIFT);
                uint32_t i;
                for (i = lo; i < hi; i++) {
                    if (e->tag[i] == DD_CT_DICT_STR)
                        e->code[i] = remap[w][e->code[i]];
                }
            }
        }
        e->dict_pool = pool;
        e->dict_off = doff;
        e->dict_len = dlen;
        e->ndict = ndict;
        e->dict_state = 1u;
        e->bytes += (uint64_t)ndocs + (uint64_t)pcap + (uint64_t)DD_COL_MAX_DICT * 8u;
    } else {
        free(pool);
        free(doff);
        free(dlen);
        free(e->code);
        e->code = NULL;
        e->dict_state = 2u;
    }
    free(remap);
    for (w = 0u; w < ran; w++)
        free(wd[w].pool);
}

static dd_col_ent* col_build(dd_view v, const dd_path* path, int want_dict)
{
    dd_col_ent* e;
    col_build_job j;
    col_wdict* wd = NULL;
    uint32_t ndocs = v.ndocs;
    uint32_t nblocks = (ndocs + DD_ZONE_SIZE - 1u) >> DD_ZONE_SHIFT;
    uint32_t b, flags_all = 0u;
    unsigned nw, ran = 1u;
    size_t zb, fb;
    if (ndocs < DD_COL_MIN_DOCS || nblocks == 0u)
        return NULL;
    if (DYN_CKD_MUL(&zb, (size_t)nblocks, sizeof *e->zones) || DYN_CKD_MUL(&fb, (size_t)ndocs, sizeof *e->f64))
        return NULL;
    e = calloc(1, sizeof *e);
    if (!e)
        return NULL;
    if (col_path_copy(&e->path, path, NULL) < 0) {
        free(e);
        return NULL;
    }
    e->tag = malloc(ndocs);
    e->f64 = malloc(fb);
    e->zones = calloc(nblocks, sizeof *e->zones);
    if (!e->tag || !e->f64 || !e->zones) {
        col_ent_free(e);
        return NULL;
    }
    nw = ndocs >= DD_EXEC_PAR_MIN ? dyn_par_plan(nblocks, 4u, 0) : 1u;
    if (want_dict) {
        e->code = malloc(ndocs);
        wd = calloc(nw, sizeof *wd);
        if (!e->code || !wd) {
            free(e->code);
            e->code = NULL;
            free(wd);
            wd = NULL;
            e->dict_state = 2u;
        }
    }
    j.v = v;
    j.ndocs = ndocs;
    j.nblocks = nblocks;
    j.path = &e->path;
    j.tag = e->tag;
    j.f64 = e->f64;
    j.zones = e->zones;
    j.code = wd ? e->code : NULL;
    j.wd = wd;
    if (nw > 1u)
        ran = dyn_par_run(nw, col_build_blocks, &j);
    else
        col_build_blocks(&j, 0u, 1u, NULL);
    for (b = 0u; b < nblocks; b++)
        flags_all |= e->zones[b].flags;
    e->ndocs = ndocs;
    e->nblocks = nblocks;
    e->has_num = (flags_all & (DD_Z_NUM | DD_Z_NAN)) != 0u;
    e->has_other = (flags_all & DD_Z_OTHER) != 0u;
    e->bytes = (uint64_t)ndocs + (uint64_t)zb;
    if (!e->has_num) {
        free(e->f64);
        e->f64 = NULL;
    } else {
        e->bytes += (uint64_t)fb;
    }
    if (wd) {
        col_merge_dicts(e, wd, ran, ndocs, flags_all);
        free(wd);
    }
    atomic_init(&e->refs, 1u);
    return e;
}

static dd_col_ent* colcache_acquire_ex(dd_colcache* cc, dd_view v,
    const dd_path* path, int want_dict, int allow_admit)
{
    uint32_t i, ndocs = v.ndocs;
    uint64_t start_gen;
    dd_col_ent* built;
    dd_col_ent* found = NULL;
    dd_col_ent* evict[DD_COL_MAX_COLS];
    uint32_t nevict = 0u;
    int need_upgrade = 0;
    if (!cc || !path || path->n != 1 || ndocs < DD_COL_MIN_DOCS)
        return NULL;
    pthread_mutex_lock(&cc->mu);
    start_gen = cc->gen;
    for (i = 0u; i < cc->n; i++) {
        dd_col_ent* e = cc->ents[i];
        if (e->ndocs == ndocs && col_same_path(&e->path, path)) {
            if (!want_dict || e->dict_state != 0u)
                found = e;
            else
                need_upgrade = 1;
            break;
        }
    }
    if (found) {
        col_adm_reset(cc, path);
        atomic_fetch_add_explicit(&found->refs, 1u, memory_order_relaxed);
        pthread_mutex_unlock(&cc->mu);
        return found;
    }
    if (need_upgrade) {
        dd_col_adm* a = col_adm_find(cc, col_adm_hash(path));
        if (a && a->cooldown > 0u) {
            a->cooldown--;
            a->last_op = ++cc->adm_clock;
            pthread_mutex_unlock(&cc->mu);
            return NULL;
        }
    } else {
        dd_col_adm* a;
        if (!allow_admit) {
            pthread_mutex_unlock(&cc->mu);
            return NULL;
        }
        a = col_adm_get(cc, col_adm_hash(path));
        if (a->cooldown > 0u) {
            a->cooldown--;
            pthread_mutex_unlock(&cc->mu);
            return NULL;
        }
        if (!a->seen) {
            a->seen = 1u;
            pthread_mutex_unlock(&cc->mu);
            return NULL;
        }
    }
    pthread_mutex_unlock(&cc->mu);
    built = col_build(v, path, want_dict);
    if (!built) {
        pthread_mutex_lock(&cc->mu);
        if (cc->gen == start_gen)
            col_adm_clear_seen(cc, path);
        pthread_mutex_unlock(&cc->mu);
        return NULL;
    }
    if (built->bytes > cc->max_bytes) {
        pthread_mutex_lock(&cc->mu);
        if (cc->gen == start_gen)
            col_adm_bump(cc, path);
        pthread_mutex_unlock(&cc->mu);
        return built;
    }
    pthread_mutex_lock(&cc->mu);
    if (cc->gen != start_gen) {
        pthread_mutex_unlock(&cc->mu);
        return built;
    }
    for (i = 0u; i < cc->n; i++) {
        dd_col_ent* e = cc->ents[i];
        if (e->ndocs == ndocs && col_same_path(&e->path, path)) {
            if (!want_dict || e->dict_state != 0u || built->dict_state == 0u) {
                found = e;
                break;
            }
            evict[nevict++] = e;
            cc->total_bytes -= e->bytes;
            cc->n--;
            if (i < cc->n)
                memmove(cc->ents + i, cc->ents + i + 1, (size_t)(cc->n - i) * sizeof *cc->ents);
            break;
        }
    }
    if (found) {
        atomic_fetch_add_explicit(&found->refs, 1u, memory_order_relaxed);
        pthread_mutex_unlock(&cc->mu);
        col_ent_free(built);
        return found;
    }
    while (cc->n > 0u && (cc->n == DD_COL_MAX_COLS || cc->total_bytes + built->bytes > cc->max_bytes)) {
        dd_col_ent* old = cc->ents[0];
        evict[nevict++] = old;
        cc->total_bytes -= old->bytes;
        cc->n--;
        if (cc->n)
            memmove(cc->ents, cc->ents + 1, (size_t)cc->n * sizeof *cc->ents);
    }
    if (cc->n < DD_COL_MAX_COLS && cc->total_bytes + built->bytes <= cc->max_bytes) {
        cc->ents[cc->n++] = built;
        cc->total_bytes += built->bytes;
        col_adm_clear_seen(cc, path);
        atomic_fetch_add_explicit(&built->refs, 1u, memory_order_relaxed);
    }
    pthread_mutex_unlock(&cc->mu);
    for (i = 0u; i < nevict; i++)
        dd_col_release(evict[i]);
    return built;
}

dd_col_ent* dd_colcache_acquire(dd_colcache* cc, dd_view v, const dd_path* path, int want_dict)
{
    return colcache_acquire_ex(cc, v, path, want_dict, 1);
}

static int node_num_pred(const dd_fnode* k, double* val_out, uint8_t* op_out)
{
    if (!k || k->kind != DD_F_FIELD || k->neg)
        return 0;
    if (k->op != DD_OP_GT && k->op != DD_OP_GTE && k->op != DD_OP_LT && k->op != DD_OP_LTE && k->op != DD_OP_EQ)
        return 0;
    if (k->arg.type == DYN_BSON_INT32) {
        *val_out = (double)(int32_t)dyn_bson_rd32(k->arg.val);
    } else if (k->arg.type == DYN_BSON_INT64) {
        int64_t iv = (int64_t)dyn_bson_rd64(k->arg.val);
        if (iv < -(1LL << 53) || iv > (1LL << 53))
            return 0;
        *val_out = (double)iv;
    } else if (k->arg.type == DYN_BSON_DOUBLE) {
        double d = dyn_bson_rdf64(k->arg.val);
        if (!isfinite(d))
            return 0;
        *val_out = d;
    } else {
        return 0;
    }
    *op_out = k->op;
    return 1;
}

static void zone_add_leaf(dd_zone_plan* zp, dd_colcache* cc, dd_view v,
    const dd_path* path, const dd_fnode* k, uint32_t* total_clauses,
    const dd_path* missed[DD_ZONE_MAX_PREDS], uint32_t* nmissed)
{
    double val;
    uint8_t op;
    uint32_t m;
    dd_col_ent* ent = NULL;
    if (k->kind == DD_F_AND) {
        for (m = 0u; m < k->nkids; m++)
            zone_add_leaf(zp, cc, v, path, k->kids[m], total_clauses, missed, nmissed);
        return;
    }
    (*total_clauses)++;
    if (zp->n >= DD_ZONE_MAX_PREDS || path->n != 1 || !node_num_pred(k, &val, &op))
        return;
    for (m = 0u; m < zp->n; m++) {
        if (col_same_path(&zp->p[m].ent->path, path)) {
            ent = zp->p[m].ent;
            atomic_fetch_add_explicit(&ent->refs, 1u, memory_order_relaxed);
            break;
        }
    }
    if (!ent) {
        for (m = 0u; m < *nmissed; m++) {
            if (col_same_path(missed[m], path))
                return;
        }
        ent = colcache_acquire_ex(cc, v, path, 0, *nmissed < DD_ZONE_MAX_PREDS);
        if (!ent) {
            if (*nmissed < DD_ZONE_MAX_PREDS)
                missed[(*nmissed)++] = path;
            return;
        }
    }
    zp->p[zp->n].ent = ent;
    zp->p[zp->n].val = val;
    zp->p[zp->n].op = op;
    zp->n++;
}

void dd_zone_plan_init(dd_zone_plan* zp, dd_colcache* cc, dd_view v, const dd_filter* f)
{
    const dd_fnode* root = f ? f->root : NULL;
    const dd_path* missed[DD_ZONE_MAX_PREDS] = { 0 };
    uint32_t i, total_clauses = 0u, nmissed = 0u;
    memset(zp, 0, sizeof *zp);
    if (!cc || !root || f->empty || v.ndocs < DD_COL_MIN_DOCS || root->kind != DD_F_AND)
        return;
    for (i = 0u; i < root->nkids; i++) {
        const dd_fnode* h = root->kids[i];
        if (h->kind == DD_F_AND && h->owns_path)
            zone_add_leaf(zp, cc, v, h->path, h, &total_clauses, missed, &nmissed);
        else
            total_clauses++;
    }
    if (zp->n == 1u && total_clauses == 1u && zp->p[0].ent->has_num)
        zp->single_exact = 1u;
}

void dd_zone_plan_free(dd_zone_plan* zp)
{
    uint32_t i;
    for (i = 0u; i < zp->n; i++)
        dd_col_release(zp->p[i].ent);
    zp->n = 0u;
    zp->single_exact = 0u;
}

int dd_zone_block_skip(const dd_zone_plan* zp, uint32_t blk)
{
    uint32_t i;
    for (i = 0u; i < zp->n; i++) {
        const dd_col_ent* e = zp->p[i].ent;
        const dd_zone* z;
        double x = zp->p[i].val;
        if (blk >= e->nblocks)
            continue;
        z = &e->zones[blk];
        if (z->flags & DD_Z_OTHER)
            continue;
        if (!(z->flags & DD_Z_NUM))
            return 1;
        switch (zp->p[i].op) {
        case DD_OP_GT:
            if (z->max <= x)
                return 1;
            break;
        case DD_OP_GTE:
            if (z->max < x)
                return 1;
            break;
        case DD_OP_LT:
            if (z->min >= x)
                return 1;
            break;
        case DD_OP_LTE:
            if (z->min > x)
                return 1;
            break;
        case DD_OP_EQ:
            if (x < z->min || x > z->max)
                return 1;
            break;
        default:
            break;
        }
    }
    return 0;
}

int dd_zone_doc_match_single(const dd_zone_plan* zp, uint32_t docno)
{
    const dd_col_ent* e = zp->p[0].ent;
    double x = zp->p[0].val;
    double d;
    if (e->tag[docno] != DD_CT_NUM)
        return 0;
    d = e->f64[docno];
    if (d != d)
        return 0;
    switch (zp->p[0].op) {
    case DD_OP_GT:
        return d > x;
    case DD_OP_GTE:
        return d >= x;
    case DD_OP_LT:
        return d < x;
    case DD_OP_LTE:
        return d <= x;
    case DD_OP_EQ:
        return d == x;
    default:
        return 0;
    }
}
