#include "mds-invidx.h"

#include <math.h>
#include <stdlib.h>

static inline int mds_inv_is_tok_byte(uint8_t c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c >= 0x80u;
}

static inline char mds_inv_lower(uint8_t c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c + 32u) : (char)c;
}

int mds_inv_tokenize(const char* text, size_t len, char*** out_toks, uint32_t** out_lens, size_t* out_n)
{
    *out_toks = NULL;
    *out_lens = NULL;
    *out_n = 0u;
    if (!text || len == 0u)
        return MDS_OK;

    char** toks = NULL;
    uint32_t* lens = NULL;
    size_t n = 0u, cap = 0u;
    size_t i = 0u;
    while (i < len) {
        while (i < len && !mds_inv_is_tok_byte((uint8_t)text[i]))
            i++;
        if (i >= len)
            break;
        size_t start = i;
        while (i < len && mds_inv_is_tok_byte((uint8_t)text[i]))
            i++;
        size_t tlen = i - start;
        if (tlen > MDS_INV_MAX_TOK)
            tlen = MDS_INV_MAX_TOK;
        if (n == cap) {
            size_t nc = cap ? (cap << 1) : 32u;
            char** nt = toks ? (char**)realloc(toks, nc * sizeof(char*)) : (char**)malloc(nc * sizeof(char*));
            if (!nt) {
                mds_inv_tokens_free(toks, lens, n);
                return MDS_ERR_OOM;
            }
            toks = nt;
            uint32_t* nl = lens ? (uint32_t*)realloc(lens, nc * sizeof(uint32_t)) : (uint32_t*)malloc(nc * sizeof(uint32_t));
            if (!nl) {
                mds_inv_tokens_free(toks, lens, n);
                return MDS_ERR_OOM;
            }
            lens = nl;
            cap = nc;
        }
        char* s = (char*)malloc(tlen + 1u);
        if (!s) {
            mds_inv_tokens_free(toks, lens, n);
            return MDS_ERR_OOM;
        }
        for (size_t k = 0; k < tlen; k++)
            s[k] = mds_inv_lower((uint8_t)text[start + k]);
        s[tlen] = '\0';
        toks[n] = s;
        lens[n] = (uint32_t)tlen;
        n++;
    }
    *out_toks = toks;
    *out_lens = lens;
    *out_n = n;
    return MDS_OK;
}

void mds_inv_tokens_free(char** toks, uint32_t* lens, size_t n)
{
    if (toks) {
        for (size_t i = 0; i < n; i++)
            free(toks[i]);
        free(toks);
    }
    free(lens);
}

// Routing layout: [doc_pids[doc_parts], term_pids[term_parts], post_pids[post_parts]]
static const uint32_t* mds_inv_doc_pids(const mds_store_t* st)
{
    return (const uint32_t*)mds_store_routing_ptr_const(st, NULL);
}

static const uint32_t* mds_inv_term_pids(const mds_store_t* st, const mds_inv_smeta_t* sm)
{
    return mds_inv_doc_pids(st) + sm->doc_parts;
}

static const uint32_t* mds_inv_post_pids(const mds_store_t* st, const mds_inv_smeta_t* sm)
{
    return mds_inv_doc_pids(st) + sm->doc_parts + sm->term_parts;
}

static inline int mds_inv_post_loc(const mds_inv_smeta_t* sm, uint32_t id, uint64_t post_inv,
    uint32_t* out_pi, uint32_t* out_off)
{
    uint32_t pepp = sm->post_epp;
    if (__builtin_expect(pepp == 0u, 0))
        return MDS_ERR_CORRUPT;
    uint32_t pi = mds_fastdiv32_q(id, pepp, post_inv);
    if (__builtin_expect(pi >= sm->post_parts, 0))
        return MDS_ERR_CORRUPT;
    *out_pi = pi;
    *out_off = id - pi * pepp;
    return MDS_OK;
}

static int mds_inv_read_doc(mds_store_t* st, uint32_t slot, mds_inv_doc_t* out)
{
    const mds_inv_smeta_t* sm = (const mds_inv_smeta_t*)mds_store_smeta_const(st);
    uint32_t sh = mds_store_part_shift(st) - 4u;
    uint32_t pi = slot >> sh;
    if (__builtin_expect(pi >= sm->doc_parts, 0))
        return MDS_ERR_CORRUPT;
    uint32_t pid = mds_inv_doc_pids(st)[pi];
    const void* pbase = NULL;
    int rc = mds_part_acquire_ro(st, pid, &pbase);
    if (rc != MDS_OK)
        return rc;
    *out = ((const mds_inv_doc_t*)pbase)[slot & ((1u << sh) - 1u)];
    mds_part_release_ro(st, pid);
    return MDS_OK;
}

static int mds_inv_write_doc(mds_store_t* st, uint32_t slot, const mds_inv_doc_t* in)
{
    const mds_inv_smeta_t* sm = (const mds_inv_smeta_t*)mds_store_smeta_const(st);
    uint32_t sh = mds_store_part_shift(st) - 4u;
    uint32_t pi = slot >> sh;
    if (__builtin_expect(pi >= sm->doc_parts, 0))
        return MDS_ERR_CORRUPT;
    uint32_t pid = mds_inv_doc_pids(st)[pi];
    void* pbase = NULL;
    int rc = mds_part_acquire_rw(st, pid, &pbase);
    if (rc != MDS_OK)
        return rc;
    ((mds_inv_doc_t*)pbase)[slot & ((1u << sh) - 1u)] = *in;
    mds_part_release_rw(st, pid, 1);
    return MDS_OK;
}

static int mds_inv_read_term(mds_store_t* st, uint32_t slot, mds_inv_term_t* out)
{
    const mds_inv_smeta_t* sm = (const mds_inv_smeta_t*)mds_store_smeta_const(st);
    uint32_t sh = mds_store_part_shift(st) - 5u;
    uint32_t pi = slot >> sh;
    if (__builtin_expect(pi >= sm->term_parts, 0))
        return MDS_ERR_CORRUPT;
    uint32_t pid = mds_inv_term_pids(st, sm)[pi];
    const void* pbase = NULL;
    int rc = mds_part_acquire_ro(st, pid, &pbase);
    if (rc != MDS_OK)
        return rc;
    *out = ((const mds_inv_term_t*)pbase)[slot & ((1u << sh) - 1u)];
    mds_part_release_ro(st, pid);
    return MDS_OK;
}

static int mds_inv_write_term(mds_store_t* st, uint32_t slot, const mds_inv_term_t* in)
{
    const mds_inv_smeta_t* sm = (const mds_inv_smeta_t*)mds_store_smeta_const(st);
    uint32_t sh = mds_store_part_shift(st) - 5u;
    uint32_t pi = slot >> sh;
    if (__builtin_expect(pi >= sm->term_parts, 0))
        return MDS_ERR_CORRUPT;
    uint32_t pid = mds_inv_term_pids(st, sm)[pi];
    void* pbase = NULL;
    int rc = mds_part_acquire_rw(st, pid, &pbase);
    if (rc != MDS_OK)
        return rc;
    ((mds_inv_term_t*)pbase)[slot & ((1u << sh) - 1u)] = *in;
    mds_part_release_rw(st, pid, 1);
    return MDS_OK;
}

static int mds_inv_read_post(mds_store_t* st, uint32_t id, mds_inv_post_t* out)
{
    const mds_inv_smeta_t* sm = (const mds_inv_smeta_t*)mds_store_smeta_const(st);
    uint32_t pi = 0u, off = 0u;
    int rc = mds_inv_post_loc(sm, id, mds_fastdiv32_inv(sm->post_epp), &pi, &off);
    if (rc != MDS_OK)
        return rc;
    uint32_t pid = mds_inv_post_pids(st, sm)[pi];
    const void* pbase = NULL;
    rc = mds_part_acquire_ro(st, pid, &pbase);
    if (rc != MDS_OK)
        return rc;
    *out = ((const mds_inv_post_t*)pbase)[off];
    mds_part_release_ro(st, pid);
    return MDS_OK;
}

static int mds_inv_write_post(mds_store_t* st, uint32_t id, const mds_inv_post_t* in)
{
    const mds_inv_smeta_t* sm = (const mds_inv_smeta_t*)mds_store_smeta_const(st);
    uint32_t pi = 0u, off = 0u;
    int rc = mds_inv_post_loc(sm, id, mds_fastdiv32_inv(sm->post_epp), &pi, &off);
    if (rc != MDS_OK)
        return rc;
    uint32_t pid = mds_inv_post_pids(st, sm)[pi];
    void* pbase = NULL;
    rc = mds_part_acquire_rw(st, pid, &pbase);
    if (rc != MDS_OK)
        return rc;
    ((mds_inv_post_t*)pbase)[off] = *in;
    mds_part_release_rw(st, pid, 1);
    return MDS_OK;
}

static int mds_inv_is_stop(mds_store_t* st, const char* s, uint32_t len, int* out_stop)
{
    *out_stop = 0;
    const mds_inv_smeta_t* sm = (const mds_inv_smeta_t*)mds_store_smeta_const(st);
    if (sm->stop_count == 0u || sm->stop_pid == MDS_INVALID_ID)
        return MDS_OK;
    const void* pbase = NULL;
    int rc = mds_part_acquire_ro(st, sm->stop_pid, &pbase);
    if (rc != MDS_OK)
        return rc;
    const uint8_t* p = (const uint8_t*)pbase;
    uint32_t off = 0u;
    while (off + 4u <= sm->stop_bytes) {
        uint32_t sl = 0u;
        memcpy(&sl, p + off, 4u);
        off += 4u;
        if (off + sl > sm->stop_bytes)
            break;
        if (sl == len && memcmp(p + off, s, len) == 0) {
            *out_stop = 1;
            break;
        }
        off += sl;
    }
    mds_part_release_ro(st, sm->stop_pid);
    return MDS_OK;
}

static int mds_inv_alloc_zero_parts(mds_store_t* st, uint32_t np, uint32_t** out_pids)
{
    uint32_t* pids = (uint32_t*)malloc((size_t)(np ? np : 1u) * sizeof(uint32_t));
    if (!pids)
        return MDS_ERR_OOM;
    uint32_t psize = mds_store_part_size(st);
    for (uint32_t i = 0; i < np; i++) {
        int rc = mds_part_alloc(st, MDS_PART_ACTIVE, &pids[i]);
        if (rc != MDS_OK) {
            for (uint32_t k = 0; k < i; k++)
                (void)mds_part_free(st, pids[k]);
            free(pids);
            return rc;
        }
        void* pbase = NULL;
        rc = mds_part_acquire_rw(st, pids[i], &pbase);
        if (rc != MDS_OK) {
            for (uint32_t k = 0; k <= i; k++)
                (void)mds_part_free(st, pids[k]);
            free(pids);
            return rc;
        }
        memset(pbase, 0, psize);
        mds_part_release_rw(st, pids[i], 1);
    }
    *out_pids = pids;
    return MDS_OK;
}

int mds_inv_init(mds_store_t* st, double k1, double b, const char* const* stops, const uint32_t* stop_lens, size_t nstops)
{
    if (!st || !(k1 >= 0.0) || !(b >= 0.0 && b <= 1.0))
        return MDS_ERR_INVALID;
    mds_inv_smeta_t* sm = (mds_inv_smeta_t*)mds_store_smeta(st);
    if (sm->magic == MDS_INV_MAGIC)
        return MDS_OK;

    uint32_t psize = mds_store_part_size(st);
    uint32_t doc_epp = psize / (uint32_t)sizeof(mds_inv_doc_t);
    uint32_t term_epp = psize / (uint32_t)sizeof(mds_inv_term_t);
    uint32_t post_epp = psize / (uint32_t)sizeof(mds_inv_post_t);
    uint32_t doc_cap = doc_epp;
    uint32_t term_cap = term_epp;
    uint32_t* dp = NULL;
    uint32_t* tp = NULL;
    uint32_t* pp = NULL;

    int rc = mds_inv_alloc_zero_parts(st, 1u, &dp);
    if (rc == MDS_OK)
        rc = mds_inv_alloc_zero_parts(st, 1u, &tp);
    if (rc == MDS_OK)
        rc = mds_inv_alloc_zero_parts(st, 1u, &pp);
    if (rc != MDS_OK) {
        free(dp);
        free(tp);
        free(pp);
        return rc;
    }

    uint32_t stop_pid = MDS_INVALID_ID;
    uint32_t stop_bytes = 0u;
    uint32_t stop_cnt = 0u;
    if (nstops > 0u) {
        rc = mds_part_alloc(st, MDS_PART_ACTIVE, &stop_pid);
        if (rc != MDS_OK) {
            free(dp);
            free(tp);
            free(pp);
            return rc;
        }
        void* sbase = NULL;
        rc = mds_part_acquire_rw(st, stop_pid, &sbase);
        if (rc != MDS_OK) {
            free(dp);
            free(tp);
            free(pp);
            return rc;
        }
        uint8_t* dst = (uint8_t*)sbase;
        for (size_t i = 0; i < nstops; i++) {
            char** toks = NULL;
            uint32_t* tlens = NULL;
            size_t tn = 0u;
            if (mds_inv_tokenize(stops[i], stop_lens[i], &toks, &tlens, &tn) == MDS_OK) {
                for (size_t j = 0; j < tn; j++) {
                    if (stop_bytes + 4u + tlens[j] <= psize) {
                        memcpy(dst + stop_bytes, &tlens[j], 4u);
                        memcpy(dst + stop_bytes + 4u, toks[j], tlens[j]);
                        stop_bytes += 4u + tlens[j];
                        stop_cnt++;
                    }
                }
                mds_inv_tokens_free(toks, tlens, tn);
            }
        }
        mds_part_release_rw(st, stop_pid, 1);
    }

    rc = mds_store_routing_resize(st, 3u * sizeof(uint32_t));
    if (rc != MDS_OK) {
        free(dp);
        free(tp);
        free(pp);
        return rc;
    }
    uint32_t* rout = (uint32_t*)mds_store_routing_ptr(st, NULL);
    rout[0] = dp[0];
    rout[1] = tp[0];
    rout[2] = pp[0];
    free(dp);
    free(tp);
    free(pp);

    sm = (mds_inv_smeta_t*)mds_store_smeta(st);
    sm->magic = MDS_INV_MAGIC;
    sm->doc_count = 0u;
    sm->term_count = 0u;
    sm->live_terms = 0u;
    sm->total_tokens = 0u;
    sm->k1 = k1;
    sm->b = b;
    sm->doc_parts = 1u;
    sm->doc_cap = doc_cap;
    sm->doc_epp = doc_epp;
    sm->term_parts = 1u;
    sm->term_cap = term_cap;
    sm->term_epp = term_epp;
    sm->post_parts = 1u;
    sm->post_count = 0u;
    sm->post_free = MDS_INVALID_ID;
    sm->post_epp = post_epp;
    sm->str_pid = MDS_INVALID_ID;
    sm->str_off = 0u;
    sm->stop_count = stop_cnt;
    sm->stop_pid = stop_pid;
    sm->stop_bytes = stop_bytes;
    sm->doc_tombstones = 0u;
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}

static int mds_inv_find_doc_slot(mds_store_t* st, uint32_t doc_id, uint32_t* out_slot, int* out_found)
{
    *out_found = 0;
    const mds_inv_smeta_t* sm = (const mds_inv_smeta_t*)mds_store_smeta_const(st);
    if (sm->doc_cap == 0u || !mds_is_pow2_u32(sm->doc_cap))
        return MDS_ERR_CORRUPT;
    const uint32_t* dpids = mds_inv_doc_pids(st);
    uint32_t dsh = mds_store_part_shift(st) - 4u;
    uint32_t dmask = (1u << dsh) - 1u;
    uint32_t mask = sm->doc_cap - 1u;
    uint32_t idx = (uint32_t)mds_mix64(doc_id) & mask;
    uint32_t first_tomb = MDS_INVALID_ID;
    mds_part_rc_t drc;
    mds_part_rc_init(&drc, st);
    for (uint32_t probe = 0; probe < sm->doc_cap; probe++) {
        uint32_t pi = idx >> dsh;
        if (__builtin_expect(pi >= sm->doc_parts, 0)) {
            mds_part_rc_done(&drc);
            return MDS_ERR_CORRUPT;
        }
        int rc = mds_part_rc_pin(&drc, dpids[pi]);
        if (rc != MDS_OK) {
            mds_part_rc_done(&drc);
            return rc;
        }
        const mds_inv_doc_t* d = &((const mds_inv_doc_t*)drc.base)[idx & dmask];
        if (d->state == 0u) {
            mds_part_rc_done(&drc);
            *out_slot = (first_tomb != MDS_INVALID_ID) ? first_tomb : idx;
            return MDS_OK;
        }
        if (d->state == 2u) {
            if (first_tomb == MDS_INVALID_ID)
                first_tomb = idx;
        } else if (d->doc_id == doc_id) {
            mds_part_rc_done(&drc);
            *out_slot = idx;
            *out_found = 1;
            return MDS_OK;
        }
        idx = (idx + 1u) & mask;
    }
    mds_part_rc_done(&drc);
    *out_slot = first_tomb;
    return MDS_OK;
}

static int mds_inv_rehash_docs(mds_store_t* st, uint32_t new_cap)
{
    mds_inv_smeta_t* sm = (mds_inv_smeta_t*)mds_store_smeta(st);
    uint32_t old_dp = sm->doc_parts;
    uint32_t old_dc = sm->doc_cap;
    uint32_t tp = sm->term_parts;
    uint32_t pp = sm->post_parts;
    uint32_t depp = sm->doc_epp;

    mds_inv_doc_t* saved = (mds_inv_doc_t*)malloc((size_t)(sm->doc_count ? sm->doc_count : 1u) * sizeof(mds_inv_doc_t));
    uint32_t* old_pids = (uint32_t*)malloc((size_t)(old_dp + tp + pp) * sizeof(uint32_t));
    if (!saved || !old_pids) {
        free(saved);
        free(old_pids);
        return MDS_ERR_OOM;
    }
    memcpy(old_pids, mds_inv_doc_pids(st), (size_t)(old_dp + tp + pp) * sizeof(uint32_t));

    uint32_t nlive = 0u;
    for (uint32_t i = 0; i < old_dc; i++) {
        mds_inv_doc_t d;
        int rc = mds_inv_read_doc(st, i, &d);
        if (rc != MDS_OK) {
            free(saved);
            free(old_pids);
            return rc;
        }
        if (d.state == 1u && nlive < sm->doc_count)
            saved[nlive++] = d;
    }

    uint32_t new_dp = (new_cap + depp - 1u) / depp;
    uint32_t* new_dpids = NULL;
    int rc = mds_inv_alloc_zero_parts(st, new_dp, &new_dpids);
    if (rc != MDS_OK) {
        free(saved);
        free(old_pids);
        return rc;
    }

    rc = mds_store_routing_resize(st, (size_t)(new_dp + tp + pp) * sizeof(uint32_t));
    if (rc != MDS_OK) {
        for (uint32_t i = 0; i < new_dp; i++)
            (void)mds_part_free(st, new_dpids[i]);
        free(new_dpids);
        free(saved);
        free(old_pids);
        return rc;
    }
    uint32_t* rout = (uint32_t*)mds_store_routing_ptr(st, NULL);
    memcpy(rout, new_dpids, (size_t)new_dp * sizeof(uint32_t));
    memcpy(rout + new_dp, old_pids + old_dp, (size_t)(tp + pp) * sizeof(uint32_t));
    free(new_dpids);

    sm = (mds_inv_smeta_t*)mds_store_smeta(st);
    sm->doc_parts = new_dp;
    sm->doc_cap = new_cap;
    sm->doc_tombstones = 0u;
    for (uint32_t i = 0; i < old_dp; i++)
        (void)mds_part_free(st, old_pids[i]);
    free(old_pids);

    for (uint32_t i = 0; i < nlive; i++) {
        uint32_t slot = 0u;
        int f = 0;
        rc = mds_inv_find_doc_slot(st, saved[i].doc_id, &slot, &f);
        if (rc == MDS_OK)
            rc = mds_inv_write_doc(st, slot, &saved[i]);
        if (rc != MDS_OK) {
            free(saved);
            return rc;
        }
    }
    free(saved);
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}

static int mds_inv_term_eq(mds_store_t* st, const mds_inv_term_t* t, const char* s, uint32_t len, int* out_eq)
{
    if (t->str_len != len) {
        *out_eq = 0;
        return MDS_OK;
    }
    uint32_t psize = mds_store_part_size(st);
    if ((uint64_t)t->str_off + (uint64_t)t->str_len > psize)
        return MDS_ERR_CORRUPT;
    const void* pbase = NULL;
    int rc = mds_part_acquire_ro(st, t->str_pid, &pbase);
    if (rc != MDS_OK)
        return rc;
    *out_eq = (memcmp(((const uint8_t*)pbase) + t->str_off, s, len) == 0) ? 1 : 0;
    mds_part_release_ro(st, t->str_pid);
    return MDS_OK;
}

static int mds_inv_find_term_slot(mds_store_t* st, const char* s, uint32_t len, uint64_t h,
    uint32_t* out_slot, int* out_found)
{
    *out_found = 0;
    const mds_inv_smeta_t* sm = (const mds_inv_smeta_t*)mds_store_smeta_const(st);
    if (sm->term_cap == 0u || !mds_is_pow2_u32(sm->term_cap))
        return MDS_ERR_CORRUPT;
    const uint32_t* tpids = mds_inv_term_pids(st, sm);
    uint32_t tsh = mds_store_part_shift(st) - 5u;
    uint32_t tmask = (1u << tsh) - 1u;
    uint32_t mask = sm->term_cap - 1u;
    uint32_t idx = (uint32_t)h & mask;
    mds_part_rc_t trc;
    mds_part_rc_init(&trc, st);
    for (uint32_t probe = 0; probe < sm->term_cap; probe++) {
        uint32_t pi = idx >> tsh;
        if (__builtin_expect(pi >= sm->term_parts, 0)) {
            mds_part_rc_done(&trc);
            return MDS_ERR_CORRUPT;
        }
        int rc = mds_part_rc_pin(&trc, tpids[pi]);
        if (rc != MDS_OK) {
            mds_part_rc_done(&trc);
            return rc;
        }
        mds_inv_term_t t = ((const mds_inv_term_t*)trc.base)[idx & tmask];
        if (t.state == 0u) {
            mds_part_rc_done(&trc);
            *out_slot = idx;
            return MDS_OK;
        }
        if (t.hash == h) {
            int eq = 0;
            rc = mds_inv_term_eq(st, &t, s, len, &eq);
            if (rc != MDS_OK) {
                mds_part_rc_done(&trc);
                return rc;
            }
            if (eq) {
                mds_part_rc_done(&trc);
                *out_slot = idx;
                *out_found = 1;
                return MDS_OK;
            }
        }
        idx = (idx + 1u) & mask;
    }
    mds_part_rc_done(&trc);
    return MDS_ERR_FULL;
}

static int mds_inv_rehash_terms(mds_store_t* st, uint32_t new_cap)
{
    mds_inv_smeta_t* sm = (mds_inv_smeta_t*)mds_store_smeta(st);
    uint32_t dp = sm->doc_parts;
    uint32_t old_tp = sm->term_parts;
    uint32_t old_tc = sm->term_cap;
    uint32_t pp = sm->post_parts;
    uint32_t tepp = sm->term_epp;

    mds_inv_term_t* saved = (mds_inv_term_t*)malloc((size_t)(sm->term_count ? sm->term_count : 1u) * sizeof(mds_inv_term_t));
    uint32_t* old_pids = (uint32_t*)malloc((size_t)(dp + old_tp + pp) * sizeof(uint32_t));
    if (!saved || !old_pids) {
        free(saved);
        free(old_pids);
        return MDS_ERR_OOM;
    }
    memcpy(old_pids, mds_inv_doc_pids(st), (size_t)(dp + old_tp + pp) * sizeof(uint32_t));

    uint32_t nlive = 0u;
    for (uint32_t i = 0; i < old_tc; i++) {
        mds_inv_term_t t;
        int rc = mds_inv_read_term(st, i, &t);
        if (rc != MDS_OK) {
            free(saved);
            free(old_pids);
            return rc;
        }
        if (t.state == 1u && nlive < sm->term_count)
            saved[nlive++] = t;
    }

    uint32_t new_tp = (new_cap + tepp - 1u) / tepp;
    uint32_t* new_tpids = NULL;
    int rc = mds_inv_alloc_zero_parts(st, new_tp, &new_tpids);
    if (rc != MDS_OK) {
        free(saved);
        free(old_pids);
        return rc;
    }
    rc = mds_store_routing_resize(st, (size_t)(dp + new_tp + pp) * sizeof(uint32_t));
    if (rc != MDS_OK) {
        for (uint32_t i = 0; i < new_tp; i++)
            (void)mds_part_free(st, new_tpids[i]);
        free(new_tpids);
        free(saved);
        free(old_pids);
        return rc;
    }
    uint32_t* rout = (uint32_t*)mds_store_routing_ptr(st, NULL);
    memcpy(rout, old_pids, (size_t)dp * sizeof(uint32_t));
    memcpy(rout + dp, new_tpids, (size_t)new_tp * sizeof(uint32_t));
    memcpy(rout + dp + new_tp, old_pids + dp + old_tp, (size_t)pp * sizeof(uint32_t));
    free(new_tpids);

    sm = (mds_inv_smeta_t*)mds_store_smeta(st);
    sm->term_parts = new_tp;
    sm->term_cap = new_cap;
    for (uint32_t i = 0; i < old_tp; i++)
        (void)mds_part_free(st, old_pids[dp + i]);
    free(old_pids);

    // Reinsert terms and update each posting's term_id to its new slot!
    uint32_t mask = new_cap - 1u;
    for (uint32_t i = 0; i < nlive; i++) {
        uint32_t idx = (uint32_t)saved[i].hash & mask;
        for (;;) {
            mds_inv_term_t cur;
            rc = mds_inv_read_term(st, idx, &cur);
            if (rc != MDS_OK) {
                free(saved);
                return rc;
            }
            if (cur.state == 0u) {
                rc = mds_inv_write_term(st, idx, &saved[i]);
                if (rc != MDS_OK) {
                    free(saved);
                    return rc;
                }
                uint32_t p = saved[i].post_head;
                while (p != MDS_INVALID_ID) {
                    mds_inv_post_t po;
                    rc = mds_inv_read_post(st, p, &po);
                    if (rc != MDS_OK) {
                        free(saved);
                        return rc;
                    }
                    po.term_id = idx;
                    rc = mds_inv_write_post(st, p, &po);
                    if (rc != MDS_OK) {
                        free(saved);
                        return rc;
                    }
                    p = po.next_in_term;
                }
                break;
            }
            idx = (idx + 1u) & mask;
        }
    }
    free(saved);
    mds_store_mark_meta_dirty(st);
    return MDS_OK;
}

static int mds_inv_alloc_post(mds_store_t* st, uint32_t* out_id)
{
    mds_inv_smeta_t* sm = (mds_inv_smeta_t*)mds_store_smeta(st);
    if (sm->post_free != MDS_INVALID_ID) {
        uint32_t id = sm->post_free;
        mds_inv_post_t po;
        int rc = mds_inv_read_post(st, id, &po);
        if (rc != MDS_OK)
            return rc;
        sm->post_free = po.next_in_doc;
        *out_id = id;
        return MDS_OK;
    }
    uint32_t id = sm->post_count;
    if (id / sm->post_epp >= sm->post_parts) {
        uint32_t npid = MDS_INVALID_ID;
        int rc = mds_part_alloc(st, MDS_PART_ACTIVE, &npid);
        if (rc != MDS_OK)
            return rc;
        sm = (mds_inv_smeta_t*)mds_store_smeta(st);
        uint32_t dp = sm->doc_parts, tp = sm->term_parts, pp = sm->post_parts;
        rc = mds_store_routing_resize(st, (size_t)(dp + tp + pp + 1u) * sizeof(uint32_t));
        if (rc != MDS_OK)
            return rc;
        ((uint32_t*)mds_store_routing_ptr(st, NULL))[dp + tp + pp] = npid;
        sm = (mds_inv_smeta_t*)mds_store_smeta(st);
        sm->post_parts = pp + 1u;
    }
    sm->post_count = id + 1u;
    *out_id = id;
    return MDS_OK;
}

int mds_inv_remove(mds_store_t* st, uint32_t doc_id, int* out_removed)
{
    if (!st || !out_removed)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;
    *out_removed = 0;

    uint32_t dslot = 0u;
    int found = 0;
    int rc = mds_inv_find_doc_slot(st, doc_id, &dslot, &found);
    if (rc != MDS_OK || !found)
        return rc;

    mds_inv_doc_t doc;
    rc = mds_inv_read_doc(st, dslot, &doc);
    if (rc != MDS_OK)
        return rc;

    // Unlink all postings owned by this document from their term chains
    const mds_inv_smeta_t* smc = (const mds_inv_smeta_t*)mds_store_smeta_const(st);
    uint32_t max_steps = smc->post_count;
    uint32_t steps = 0u;
    uint32_t pid = doc.first_dpost;
    while (pid != MDS_INVALID_ID) {
        if (++steps > max_steps)
            return MDS_ERR_CORRUPT;
        mds_inv_post_t po;
        rc = mds_inv_read_post(st, pid, &po);
        if (rc != MDS_OK)
            return rc;
        if (po.term_id >= smc->term_cap)
            return MDS_ERR_CORRUPT;
        uint32_t next_doc = po.next_in_doc;

        mds_inv_term_t tm;
        rc = mds_inv_read_term(st, po.term_id, &tm);
        if (rc != MDS_OK)
            return rc;
        if (po.prev_in_term == MDS_INVALID_ID) {
            tm.post_head = po.next_in_term;
        } else {
            mds_inv_post_t prev_p;
            rc = mds_inv_read_post(st, po.prev_in_term, &prev_p);
            if (rc != MDS_OK)
                return rc;
            prev_p.next_in_term = po.next_in_term;
            rc = mds_inv_write_post(st, po.prev_in_term, &prev_p);
            if (rc != MDS_OK)
                return rc;
        }
        if (po.next_in_term != MDS_INVALID_ID) {
            mds_inv_post_t nxt_p;
            rc = mds_inv_read_post(st, po.next_in_term, &nxt_p);
            if (rc != MDS_OK)
                return rc;
            nxt_p.prev_in_term = po.prev_in_term;
            rc = mds_inv_write_post(st, po.next_in_term, &nxt_p);
            if (rc != MDS_OK)
                return rc;
        }
        if (tm.df > 0u) {
            tm.df--;
            if (tm.df == 0u) {
                mds_inv_smeta_t* sm = (mds_inv_smeta_t*)mds_store_smeta(st);
                if (sm->live_terms > 0u)
                    sm->live_terms--;
            }
        }
        rc = mds_inv_write_term(st, po.term_id, &tm);
        if (rc != MDS_OK)
            return rc;

        mds_inv_smeta_t* sm = (mds_inv_smeta_t*)mds_store_smeta(st);
        po.next_in_doc = sm->post_free;
        rc = mds_inv_write_post(st, pid, &po);
        if (rc != MDS_OK)
            return rc;
        sm->post_free = pid;
        pid = next_doc;
    }

    doc.state = 2u;
    doc.first_dpost = MDS_INVALID_ID;
    rc = mds_inv_write_doc(st, dslot, &doc);
    if (rc != MDS_OK)
        return rc;

    mds_inv_smeta_t* sm = (mds_inv_smeta_t*)mds_store_smeta(st);
    if (sm->doc_count > 0u)
        sm->doc_count--;
    sm->doc_tombstones++;
    if (sm->total_tokens >= doc.doc_len)
        sm->total_tokens -= doc.doc_len;
    mds_store_mark_meta_dirty(st);
    *out_removed = 1;
    return MDS_OK;
}

static int mds_str_ptr_cmp(const void* a, const void* b)
{
    const char* sa = *(const char* const*)a;
    const char* sb = *(const char* const*)b;
    return strcmp(sa, sb);
}

int mds_inv_add(mds_store_t* st, uint32_t doc_id, const char* text, size_t len)
{
    if (!st)
        return MDS_ERR_INVALID;
    if (mds_store_is_readonly(st))
        return MDS_ERR_RDONLY;

    int rem = 0;
    int rc = mds_inv_remove(st, doc_id, &rem);
    if (rc != MDS_OK)
        return rc;

    mds_inv_smeta_t* sm = (mds_inv_smeta_t*)mds_store_smeta(st);
    if ((uint64_t)(sm->doc_count + sm->doc_tombstones + 1u) * 10u >= (uint64_t)sm->doc_cap * 7u) {
        uint32_t ncap = (sm->doc_count * 2u >= sm->doc_cap) ? (sm->doc_cap << 1) : sm->doc_cap;
        rc = mds_inv_rehash_docs(st, ncap);
        if (rc != MDS_OK)
            return rc;
    }

    char** toks = NULL;
    uint32_t* tlens = NULL;
    size_t tn = 0u;
    rc = mds_inv_tokenize(text, len, &toks, &tlens, &tn);
    if (rc != MDS_OK)
        return rc;

    // Filter stop words and sort tokens to group unique (term, tf) pairs
    char** kept = NULL;
    size_t kn = 0u;
    if (tn > 0u) {
        kept = (char**)malloc(tn * sizeof(char*));
        if (!kept) {
            mds_inv_tokens_free(toks, tlens, tn);
            return MDS_ERR_OOM;
        }
        for (size_t i = 0; i < tn; i++) {
            int is_st = 0;
            rc = mds_inv_is_stop(st, toks[i], tlens[i], &is_st);
            if (rc != MDS_OK) {
                free(kept);
                mds_inv_tokens_free(toks, tlens, tn);
                return rc;
            }
            if (!is_st)
                kept[kn++] = toks[i];
        }
        if (kn > 1u)
            qsort(kept, kn, sizeof(char*), mds_str_ptr_cmp);
    }

    uint32_t doc_post_head = MDS_INVALID_ID;
    uint32_t psize = mds_store_part_size(st);
    size_t i = 0u;
    while (i < kn) {
        const char* term = kept[i];
        uint32_t tf = 1u;
        while (i + tf < kn && strcmp(kept[i + tf], term) == 0)
            tf++;
        uint32_t tlen = (uint32_t)strlen(term);
        uint64_t h = mds_hash_bytes(term, tlen);

        sm = (mds_inv_smeta_t*)mds_store_smeta(st);
        if ((uint64_t)(sm->term_count + 1u) * 10u >= (uint64_t)sm->term_cap * 7u) {
            rc = mds_inv_rehash_terms(st, sm->term_cap << 1);
            if (rc != MDS_OK)
                goto fail;
        }

        uint32_t tslot = 0u;
        int tfound = 0;
        rc = mds_inv_find_term_slot(st, term, tlen, h, &tslot, &tfound);
        if (rc != MDS_OK)
            goto fail;

        mds_inv_term_t tm;
        if (!tfound) {
            sm = (mds_inv_smeta_t*)mds_store_smeta(st);
            uint32_t spid = sm->str_pid;
            uint32_t soff = sm->str_off;
            if (spid == MDS_INVALID_ID || soff + tlen > psize) {
                rc = mds_part_alloc(st, MDS_PART_ACTIVE, &spid);
                if (rc != MDS_OK)
                    goto fail;
                soff = 0u;
                sm = (mds_inv_smeta_t*)mds_store_smeta(st);
                sm->str_pid = spid;
                sm->str_off = 0u;
            }
            void* sbase = NULL;
            rc = mds_part_acquire_rw(st, spid, &sbase);
            if (rc != MDS_OK)
                goto fail;
            memcpy(((uint8_t*)sbase) + soff, term, tlen);
            mds_part_release_rw(st, spid, 1);
            sm = (mds_inv_smeta_t*)mds_store_smeta(st);
            sm->str_off = soff + tlen;
            sm->term_count++;

            memset(&tm, 0, sizeof(tm));
            tm.hash = h;
            tm.str_pid = spid;
            tm.str_off = soff;
            tm.str_len = tlen;
            tm.df = 0u;
            tm.post_head = MDS_INVALID_ID;
            tm.state = 1u;
        } else {
            rc = mds_inv_read_term(st, tslot, &tm);
            if (rc != MDS_OK)
                goto fail;
        }

        uint32_t post_id = MDS_INVALID_ID;
        rc = mds_inv_alloc_post(st, &post_id);
        if (rc != MDS_OK)
            goto fail;

        if (tm.post_head != MDS_INVALID_ID) {
            mds_inv_post_t old_head;
            rc = mds_inv_read_post(st, tm.post_head, &old_head);
            if (rc != MDS_OK)
                goto fail;
            old_head.prev_in_term = post_id;
            rc = mds_inv_write_post(st, tm.post_head, &old_head);
            if (rc != MDS_OK)
                goto fail;
        }

        mds_inv_post_t po;
        po.term_id = tslot;
        po.doc_id = doc_id;
        po.tf = tf;
        po.next_in_term = tm.post_head;
        po.prev_in_term = MDS_INVALID_ID;
        po.next_in_doc = doc_post_head;
        rc = mds_inv_write_post(st, post_id, &po);
        if (rc != MDS_OK)
            goto fail;

        if (tm.df == 0u)
            ((mds_inv_smeta_t*)mds_store_smeta(st))->live_terms++;
        tm.df++;
        tm.post_head = post_id;
        rc = mds_inv_write_term(st, tslot, &tm);
        if (rc != MDS_OK)
            goto fail;

        doc_post_head = post_id;
        i += tf;
    }

    uint32_t dslot = 0u;
    int dfound = 0;
    rc = mds_inv_find_doc_slot(st, doc_id, &dslot, &dfound);
    if (rc != MDS_OK)
        goto fail;
    mds_inv_doc_t prev_doc;
    rc = mds_inv_read_doc(st, dslot, &prev_doc);
    if (rc != MDS_OK)
        goto fail;
    mds_inv_doc_t doc = { doc_id, (uint32_t)kn, doc_post_head, 1u };
    rc = mds_inv_write_doc(st, dslot, &doc);
    if (rc != MDS_OK)
        goto fail;

    sm = (mds_inv_smeta_t*)mds_store_smeta(st);
    if (prev_doc.state == 2u && sm->doc_tombstones > 0u)
        sm->doc_tombstones--;
    sm->doc_count++;
    sm->total_tokens += kn;
    mds_store_mark_meta_dirty(st);

fail:
    free(kept);
    mds_inv_tokens_free(toks, tlens, tn);
    return rc;
}

int mds_inv_has(mds_store_t* st, uint32_t doc_id, int* out_has, uint32_t* out_len)
{
    if (!st || !out_has)
        return MDS_ERR_INVALID;
    *out_has = 0;
    if (out_len)
        *out_len = 0u;
    uint32_t slot = 0u;
    int found = 0;
    int rc = mds_inv_find_doc_slot(st, doc_id, &slot, &found);
    if (rc != MDS_OK || !found)
        return rc;
    mds_inv_doc_t doc;
    rc = mds_inv_read_doc(st, slot, &doc);
    if (rc != MDS_OK)
        return rc;
    *out_has = 1;
    if (out_len)
        *out_len = doc.doc_len;
    return MDS_OK;
}

int mds_inv_doc_freq(mds_store_t* st, const char* term, size_t len, uint32_t* out_df)
{
    if (!st || !out_df)
        return MDS_ERR_INVALID;
    *out_df = 0u;
    char** toks = NULL;
    uint32_t* tlens = NULL;
    size_t tn = 0u;
    int rc = mds_inv_tokenize(term, len, &toks, &tlens, &tn);
    if (rc != MDS_OK)
        return rc;
    if (tn == 1u) {
        uint64_t h = mds_hash_bytes(toks[0], tlens[0]);
        uint32_t slot = 0u;
        int found = 0;
        rc = mds_inv_find_term_slot(st, toks[0], tlens[0], h, &slot, &found);
        if (rc == MDS_OK && found) {
            mds_inv_term_t tm;
            rc = mds_inv_read_term(st, slot, &tm);
            if (rc == MDS_OK)
                *out_df = tm.df;
        }
    }
    mds_inv_tokens_free(toks, tlens, tn);
    return rc;
}

typedef struct {
    double score;
    uint32_t doc_id;
    uint32_t matched_cnt;
    uint32_t last_qidx;
    uint32_t _pad;
    uint64_t _pad2;
} mds_inv_acc_t;

_Static_assert(sizeof(mds_inv_acc_t) == 32u, "mds_inv_acc_t 32B aligned");

static int mds_inv_hit_cmp(const void* a, const void* b)
{
    const mds_inv_hit_t* x = (const mds_inv_hit_t*)a;
    const mds_inv_hit_t* y = (const mds_inv_hit_t*)b;
    int xn = isnan(x->score);
    int yn = isnan(y->score);
    if (xn != yn)
        return xn ? 1 : -1;
    if (!xn && x->score != y->score)
        return x->score > y->score ? -1 : 1;
    return (x->doc_id > y->doc_id) - (x->doc_id < y->doc_id);
}

static int mds_inv_acc_add(mds_inv_acc_t** tab, size_t* cap, size_t* cnt, uint32_t doc_id, double delta, uint32_t qidx)
{
    if (*cnt * 10u >= *cap * 7u) {
        if (*cap > SIZE_MAX / (2u * sizeof(mds_inv_acc_t)))
            return MDS_ERR_OOM;
        size_t nc = *cap ? (*cap << 1) : 64u;
        mds_inv_acc_t* nt = (mds_inv_acc_t*)calloc(nc, sizeof(mds_inv_acc_t));
        if (!nt)
            return MDS_ERR_OOM;
        size_t mask = nc - 1u;
        for (size_t i = 0; i < *cap; i++) {
            if ((*tab)[i].matched_cnt == 0u)
                continue;
            size_t j = (size_t)mds_mix64((*tab)[i].doc_id) & mask;
            while (nt[j].matched_cnt != 0u)
                j = (j + 1u) & mask;
            nt[j] = (*tab)[i];
        }
        free(*tab);
        *tab = nt;
        *cap = nc;
    }
    size_t mask = *cap - 1u;
    size_t j = (size_t)mds_mix64(doc_id) & mask;
    for (;;) {
        if ((*tab)[j].matched_cnt == 0u) {
            (*tab)[j].doc_id = doc_id;
            (*tab)[j].score = delta;
            (*tab)[j].matched_cnt = 1u;
            (*tab)[j].last_qidx = qidx;
            (*cnt)++;
            return MDS_OK;
        }
        if ((*tab)[j].doc_id == doc_id) {
            (*tab)[j].score += delta;
            if ((*tab)[j].last_qidx != qidx) {
                (*tab)[j].matched_cnt++;
                (*tab)[j].last_qidx = qidx;
            }
            return MDS_OK;
        }
        j = (j + 1u) & mask;
    }
}

static inline int mds_inv_hit_better(const mds_inv_hit_t* a, const mds_inv_hit_t* b)
{
    int an = isnan(a->score);
    int bn = isnan(b->score);
    if (an != bn)
        return !an;
    if (!an && a->score != b->score)
        return a->score > b->score;
    return a->doc_id < b->doc_id;
}

static int mds_inv_acc_reserve(mds_inv_acc_t** tab, size_t* cap, uint32_t df)
{
    if (*cap > 0u || df == 0u)
        return MDS_OK;
    size_t want = (size_t)df * 2u;
    size_t nc = 64u;
    while (nc < want && nc < (1u << 24))
        nc <<= 1;
    mds_inv_acc_t* nt = (mds_inv_acc_t*)calloc(nc, sizeof(mds_inv_acc_t));
    if (!nt)
        return MDS_ERR_OOM;
    *tab = nt;
    *cap = nc;
    return MDS_OK;
}

static int mds_inv_score_term(mds_store_t* st, const mds_inv_term_t* tm, double N, double avgdl,
    double k1, double b, uint32_t qidx, mds_part_rc_t* prc, mds_part_rc_t* drc,
    const void* const* doc_bases, uint32_t pinned_dp,
    uint64_t post_inv, mds_inv_acc_t** tab, size_t* cap, size_t* cnt)
{
    if (tm->df == 0u)
        return MDS_OK;
    const mds_inv_smeta_t* sm = (const mds_inv_smeta_t*)mds_store_smeta_const(st);
    const uint32_t* ppids = mds_inv_post_pids(st, sm);
    const uint32_t* dpids = mds_inv_doc_pids(st);
    uint32_t dsh = mds_store_part_shift(st) - 4u;
    uint32_t dmask = (1u << dsh) - 1u;
    uint32_t doc_mask = sm->doc_cap - 1u;
    int rrc = mds_inv_acc_reserve(tab, cap, tm->df);
    if (rrc != MDS_OK)
        return rrc;
    double idf_k1p1 = log(1.0 + (N - (double)tm->df + 0.5) / ((double)tm->df + 0.5)) * (k1 + 1.0);
    double k1_base = k1 * (1.0 - b);
    double k1_slope = (k1 * b) / avgdl;
    uint32_t pid = tm->post_head;
    uint32_t steps = 0u;
    while (pid != MDS_INVALID_ID) {
        if (++steps > sm->post_count)
            return MDS_ERR_CORRUPT;
        uint32_t ppi = 0u, poff = 0u;
        int rc = mds_inv_post_loc(sm, pid, post_inv, &ppi, &poff);
        if (rc == MDS_OK)
            rc = mds_part_rc_pin(prc, ppids[ppi]);
        if (rc != MDS_OK)
            return rc;
        mds_inv_post_t po = ((const mds_inv_post_t*)prc->base)[poff];

        // Probe doc length via pre-pinned doc_bases[] (0 locks / 0 pin-thrash on random doc_ids!)
        uint32_t dlen = 1u;
        uint32_t didx = (uint32_t)mds_mix64(po.doc_id) & doc_mask;
        for (uint32_t probe = 0u; probe < sm->doc_cap; probe++) {
            uint32_t dpi = didx >> dsh;
            if (__builtin_expect(dpi >= sm->doc_parts, 0))
                return MDS_ERR_CORRUPT;
            const mds_inv_doc_t* dbase;
            if (__builtin_expect(dpi < pinned_dp, 1)) {
                dbase = (const mds_inv_doc_t*)doc_bases[dpi];
            } else {
                rc = mds_part_rc_pin(drc, dpids[dpi]);
                if (rc != MDS_OK)
                    return rc;
                dbase = (const mds_inv_doc_t*)drc->base;
            }
            const mds_inv_doc_t* d = &dbase[didx & dmask];
            if (d->state == 0u)
                break;
            if (d->state == 1u && d->doc_id == po.doc_id) {
                dlen = d->doc_len;
                break;
            }
            didx = (didx + 1u) & doc_mask;
        }

        double tf = (double)po.tf;
        double denom = tf + k1_base + k1_slope * (double)dlen;
        double sc = (idf_k1p1 * tf) / (denom > 0.0 ? denom : 1.0);
        rc = mds_inv_acc_add(tab, cap, cnt, po.doc_id, sc, qidx);
        if (rc != MDS_OK)
            return rc;
        pid = po.next_in_term;
    }
    return MDS_OK;
}

int mds_inv_search(mds_store_t* st, const char* query, size_t qlen, int mode_and, int prefix, size_t limit,
    mds_inv_hit_t** out_hits, size_t* out_n)
{
    if (!st || !out_hits || !out_n)
        return MDS_ERR_INVALID;
    *out_hits = NULL;
    *out_n = 0u;
    const mds_inv_smeta_t* sm = (const mds_inv_smeta_t*)mds_store_smeta_const(st);
    if (sm->doc_count == 0u || limit == 0u)
        return MDS_OK;

    char** raw = NULL;
    uint32_t* rlens = NULL;
    size_t rn = 0u;
    int rc = mds_inv_tokenize(query, qlen, &raw, &rlens, &rn);
    if (rc != MDS_OK)
        return rc;

    // Filter stop words and deduplicate query terms preserving order
    char** qtoks = (char**)malloc((rn ? rn : 1u) * sizeof(char*));
    uint32_t* qlens = (uint32_t*)malloc((rn ? rn : 1u) * sizeof(uint32_t));
    size_t qn = 0u;
    if (!qtoks || !qlens) {
        free(qtoks);
        free(qlens);
        mds_inv_tokens_free(raw, rlens, rn);
        return MDS_ERR_OOM;
    }
    for (size_t i = 0; i < rn; i++) {
        int is_st = 0;
        rc = mds_inv_is_stop(st, raw[i], rlens[i], &is_st);
        if (rc != MDS_OK)
            break;
        if (is_st)
            continue;
        int dup = 0;
        for (size_t j = 0; j < qn; j++) {
            if (qlens[j] == rlens[i] && memcmp(qtoks[j], raw[i], rlens[i]) == 0) {
                dup = 1;
                break;
            }
        }
        if (!dup) {
            qtoks[qn] = raw[i];
            qlens[qn] = rlens[i];
            qn++;
        }
    }
    if (rc != MDS_OK || qn == 0u) {
        free(qtoks);
        free(qlens);
        mds_inv_tokens_free(raw, rlens, rn);
        return rc;
    }

    double N = (double)sm->doc_count;
    double avgdl = sm->total_tokens > 0u ? ((double)sm->total_tokens / N) : 1.0;
    mds_inv_acc_t* tab = NULL;
    size_t tcap = 0u, tcnt = 0u;
    uint64_t post_inv = mds_fastdiv32_inv(sm->post_epp);
    mds_part_rc_t prc, drc, trc, src;
    mds_part_rc_init(&prc, st);
    mds_part_rc_init(&drc, st);
    mds_part_rc_init(&trc, st);
    mds_part_rc_init(&src, st);
    const uint32_t* tpids = mds_inv_term_pids(st, sm);
    const uint32_t* dpids = mds_inv_doc_pids(st);
    uint32_t tsh = mds_store_part_shift(st) - 5u;
    uint32_t tmask = (1u << tsh) - 1u;
    uint32_t psize = mds_store_part_size(st);

    // Pin up to 32 random-access doc-table partitions once for the entire search (0 thrashing!)
    const void* doc_bases[32];
    uint32_t pinned_dp = 0u;
    uint32_t want_dp = sm->doc_parts < 32u ? sm->doc_parts : 32u;
    for (uint32_t i = 0u; i < want_dp; i++) {
        rc = mds_part_acquire_ro(st, dpids[i], &doc_bases[i]);
        if (rc != MDS_OK)
            break;
        pinned_dp++;
    }

    for (size_t qi = 0; qi < qn && rc == MDS_OK; qi++) {
        if (prefix && qi + 1u == qn) {
            for (uint32_t s = 0; s < sm->term_cap && rc == MDS_OK; s++) {
                uint32_t tpi = s >> tsh;
                if (tpi >= sm->term_parts) {
                    rc = MDS_ERR_CORRUPT;
                    break;
                }
                rc = mds_part_rc_pin(&trc, tpids[tpi]);
                if (rc != MDS_OK)
                    break;
                mds_inv_term_t tm = ((const mds_inv_term_t*)trc.base)[s & tmask];
                if (tm.state != 1u || tm.df == 0u || tm.str_len < qlens[qi])
                    continue;
                if ((uint64_t)tm.str_off + (uint64_t)tm.str_len > psize) {
                    rc = MDS_ERR_CORRUPT;
                    break;
                }
                rc = mds_part_rc_pin(&src, tm.str_pid);
                if (rc != MDS_OK)
                    break;
                if (memcmp(((const uint8_t*)src.base) + tm.str_off, qtoks[qi], qlens[qi]) == 0)
                    rc = mds_inv_score_term(st, &tm, N, avgdl, sm->k1, sm->b, (uint32_t)qi,
                        &prc, &drc, doc_bases, pinned_dp, post_inv, &tab, &tcap, &tcnt);
            }
        } else {
            uint64_t h = mds_hash_bytes(qtoks[qi], qlens[qi]);
            uint32_t slot = 0u;
            int found = 0;
            rc = mds_inv_find_term_slot(st, qtoks[qi], qlens[qi], h, &slot, &found);
            if (rc == MDS_OK && found) {
                mds_inv_term_t tm;
                rc = mds_inv_read_term(st, slot, &tm);
                if (rc == MDS_OK && tm.df > 0u)
                    rc = mds_inv_score_term(st, &tm, N, avgdl, sm->k1, sm->b, (uint32_t)qi,
                        &prc, &drc, doc_bases, pinned_dp, post_inv, &tab, &tcap, &tcnt);
            }
        }
    }
    for (uint32_t i = 0u; i < pinned_dp; i++)
        mds_part_release_ro(st, dpids[i]);
    mds_part_rc_done(&src);
    mds_part_rc_done(&trc);
    mds_part_rc_done(&drc);
    mds_part_rc_done(&prc);

    free(qtoks);
    free(qlens);
    mds_inv_tokens_free(raw, rlens, rn);

    if (rc != MDS_OK) {
        free(tab);
        return rc;
    }

    // Bounded top-K min-heap when limit < tcnt (avoids O(N log N) qsort over thousands of hits)
    size_t out_cap = (limit < tcnt) ? limit : (tcnt ? tcnt : 1u);
    mds_inv_hit_t* hits = (mds_inv_hit_t*)malloc(out_cap * sizeof(mds_inv_hit_t));
    if (!hits) {
        free(tab);
        return MDS_ERR_OOM;
    }
    size_t hn = 0u;
    if (limit < tcnt) {
        for (size_t i = 0; i < tcap; i++) {
            if (tab[i].matched_cnt == 0u)
                continue;
            if (mode_and && (size_t)tab[i].matched_cnt < qn)
                continue;
            mds_inv_hit_t x = { tab[i].doc_id, tab[i].score };
            if (hn < limit) {
                size_t pos = hn++;
                while (pos > 0u) {
                    size_t par = (pos - 1u) >> 1;
                    // Min-heap root is the WORST element so better elements push it down
                    if (!mds_inv_hit_better(&hits[par], &x))
                        break;
                    hits[pos] = hits[par];
                    pos = par;
                }
                hits[pos] = x;
            } else if (mds_inv_hit_better(&x, &hits[0])) {
                size_t pos = 0u;
                for (;;) {
                    size_t l = (pos << 1) + 1u;
                    if (l >= hn)
                        break;
                    size_t r = l + 1u;
                    size_t worst = (r < hn && mds_inv_hit_better(&hits[l], &hits[r])) ? r : l;
                    if (!mds_inv_hit_better(&x, &hits[worst]))
                        break;
                    hits[pos] = hits[worst];
                    pos = worst;
                }
                hits[pos] = x;
            }
        }
    } else {
        for (size_t i = 0; i < tcap; i++) {
            if (tab[i].matched_cnt == 0u)
                continue;
            if (mode_and && (size_t)tab[i].matched_cnt < qn)
                continue;
            hits[hn].doc_id = tab[i].doc_id;
            hits[hn].score = tab[i].score;
            hn++;
        }
    }
    free(tab);
    if (hn > 1u)
        qsort(hits, hn, sizeof(mds_inv_hit_t), mds_inv_hit_cmp);
    *out_hits = hits;
    *out_n = hn;
    return MDS_OK;
}

static int mds_inv_sug_cmp(const void* a, const void* b)
{
    const mds_inv_sug_t* x = (const mds_inv_sug_t*)a;
    const mds_inv_sug_t* y = (const mds_inv_sug_t*)b;
    if (x->df != y->df)
        return x->df > y->df ? -1 : 1;
    return strcmp(x->term, y->term);
}

int mds_inv_suggest(mds_store_t* st, const char* pfx, size_t plen, size_t limit,
    mds_inv_sug_t** out_sugs, size_t* out_n)
{
    if (!st || !out_sugs || !out_n)
        return MDS_ERR_INVALID;
    *out_sugs = NULL;
    *out_n = 0u;
    if (limit == 0u)
        return MDS_OK;

    char lpfx[MDS_INV_MAX_TOK + 1u];
    size_t ll = plen > MDS_INV_MAX_TOK ? MDS_INV_MAX_TOK : plen;
    for (size_t i = 0; i < ll; i++)
        lpfx[i] = mds_inv_lower((uint8_t)pfx[i]);

    const mds_inv_smeta_t* sm = (const mds_inv_smeta_t*)mds_store_smeta_const(st);
    const uint32_t* tpids = mds_inv_term_pids(st, sm);
    uint32_t tsh = mds_store_part_shift(st) - 5u;
    uint32_t tmask = (1u << tsh) - 1u;
    uint32_t psize = mds_store_part_size(st);
    mds_part_rc_t trc, src;
    mds_part_rc_init(&trc, st);
    mds_part_rc_init(&src, st);
    mds_inv_sug_t* sugs = NULL;
    size_t n = 0u, cap = 0u;
    for (uint32_t s = 0; s < sm->term_cap; s++) {
        uint32_t tpi = s >> tsh;
        if (tpi >= sm->term_parts) {
            mds_part_rc_done(&src);
            mds_part_rc_done(&trc);
            mds_inv_sugs_free(sugs, n);
            return MDS_ERR_CORRUPT;
        }
        int rc = mds_part_rc_pin(&trc, tpids[tpi]);
        if (rc != MDS_OK) {
            mds_part_rc_done(&src);
            mds_part_rc_done(&trc);
            mds_inv_sugs_free(sugs, n);
            return rc;
        }
        mds_inv_term_t tm = ((const mds_inv_term_t*)trc.base)[s & tmask];
        if (tm.state != 1u || tm.df == 0u || tm.str_len < ll)
            continue;
        if ((uint64_t)tm.str_off + (uint64_t)tm.str_len > psize) {
            mds_part_rc_done(&src);
            mds_part_rc_done(&trc);
            mds_inv_sugs_free(sugs, n);
            return MDS_ERR_CORRUPT;
        }
        rc = mds_part_rc_pin(&src, tm.str_pid);
        if (rc != MDS_OK) {
            mds_part_rc_done(&src);
            mds_part_rc_done(&trc);
            mds_inv_sugs_free(sugs, n);
            return rc;
        }
        int match = (ll == 0u) || (memcmp(((const uint8_t*)src.base) + tm.str_off, lpfx, ll) == 0);
        if (!match)
            continue;
        char* copy = (char*)malloc((size_t)tm.str_len + 1u);
        if (!copy) {
            mds_part_rc_done(&src);
            mds_part_rc_done(&trc);
            mds_inv_sugs_free(sugs, n);
            return MDS_ERR_OOM;
        }
        memcpy(copy, ((const uint8_t*)src.base) + tm.str_off, tm.str_len);
        copy[tm.str_len] = '\0';
        if (n == cap) {
            size_t nc = cap ? (cap << 1) : 32u;
            mds_inv_sug_t* ns = (mds_inv_sug_t*)realloc(sugs, nc * sizeof(mds_inv_sug_t));
            if (!ns) {
                free(copy);
                mds_part_rc_done(&src);
                mds_part_rc_done(&trc);
                mds_inv_sugs_free(sugs, n);
                return MDS_ERR_OOM;
            }
            sugs = ns;
            cap = nc;
        }
        sugs[n].term = copy;
        sugs[n].len = tm.str_len;
        sugs[n].df = tm.df;
        n++;
    }
    mds_part_rc_done(&src);
    mds_part_rc_done(&trc);
    if (n > 1u)
        qsort(sugs, n, sizeof(mds_inv_sug_t), mds_inv_sug_cmp);
    if (n > limit) {
        for (size_t i = limit; i < n; i++)
            free(sugs[i].term);
        n = limit;
    }
    *out_sugs = sugs;
    *out_n = n;
    return MDS_OK;
}

void mds_inv_sugs_free(mds_inv_sug_t* sugs, size_t n)
{
    if (!sugs)
        return;
    for (size_t i = 0; i < n; i++)
        free(sugs[i].term);
    free(sugs);
}
