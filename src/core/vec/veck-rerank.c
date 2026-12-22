#include "veck-rerank.h"
#include "../tensork/tensork.h"
#include "../dyn-harden.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

static int rr_maxsim_one(const tk_kern_t* kern, const float* q, size_t nq, const float* d, size_t nd,
    size_t dim, double* out_score, dyn_vec_stop_fn stop, void* stop_arg)
{
    double total = 0.0;
    for (size_t i = 0; i < nq; i++) {
        const float* qi = q + i * dim;
        float best = -INFINITY;
        int has_nan = 0;
        for (size_t j = 0; j < nd; j++) {
            if ((j & 255u) == 0u && stop && stop(stop_arg))
                return DYN_VEC_EINTR;
            float dot = kern->dot_f32(qi, d + j * dim, dim);
            if (dot != dot) {
                has_nan = 1;
                break;
            }
            if (dot > best)
                best = dot;
        }
        if (has_nan) {
            *out_score = (double)NAN;
            return DYN_VEC_OK;
        }
        total += (double)best;
    }
    *out_score = total;
    return DYN_VEC_OK;
}

int dyn_vec_maxsim(const float* q, size_t nq, const float* d, size_t nd, size_t dim,
    double* out_score, dyn_vec_stop_fn stop, void* stop_arg)
{
    if (!out_score)
        return DYN_VEC_EARG;
    *out_score = 0.0;
    if (nq == 0u || nd == 0u || dim == 0u)
        return DYN_VEC_OK;
    if (!q || !d)
        return DYN_VEC_EARG;
    size_t qn = 0, dn = 0;
    if (DYN_CKD_MUL(&qn, nq, dim) || DYN_CKD_MUL(&dn, nd, dim))
        return DYN_VEC_ERANGE;
    const tk_kern_t* kern = tk_kern_best();
    if (!kern || !kern->dot_f32)
        return DYN_VEC_EARG;
    return rr_maxsim_one(kern, q, nq, d, nd, dim, out_score, stop, stop_arg);
}

int dyn_vec_maxsim_batch(const float* q, size_t nq, const float* docs, const uint32_t* doc_lens,
    size_t n_docs, size_t dim, float* out_scores, dyn_vec_stop_fn stop, void* stop_arg)
{
    if (n_docs == 0u)
        return DYN_VEC_OK;
    if (!doc_lens || !out_scores)
        return DYN_VEC_EARG;
    if (nq == 0u || dim == 0u) {
        size_t ob = 0;
        if (DYN_CKD_MUL(&ob, n_docs, sizeof(float)))
            return DYN_VEC_ERANGE;
        memset(out_scores, 0, ob);
        return DYN_VEC_OK;
    }
    if (!q)
        return DYN_VEC_EARG;
    size_t qn = 0;
    if (DYN_CKD_MUL(&qn, nq, dim))
        return DYN_VEC_ERANGE;
    const tk_kern_t* kern = tk_kern_best();
    if (!kern || !kern->dot_f32)
        return DYN_VEC_EARG;
    size_t off_vecs = 0;
    for (size_t di = 0; di < n_docs; di++) {
        size_t nd = (size_t)doc_lens[di];
        if (nd == 0u) {
            out_scores[di] = 0.0f;
            continue;
        }
        if (!docs)
            return DYN_VEC_EARG;
        size_t d_elems = 0;
        if (DYN_CKD_MUL(&d_elems, nd, dim))
            return DYN_VEC_ERANGE;
        double sc = 0.0;
        int rc = rr_maxsim_one(kern, q, nq, docs + off_vecs, nd, dim, &sc, stop, stop_arg);
        if (rc != DYN_VEC_OK)
            return rc;
        out_scores[di] = (float)sc;
        if (DYN_CKD_ADD(&off_vecs, off_vecs, d_elems))
            return DYN_VEC_ERANGE;
    }
    return DYN_VEC_OK;
}

typedef struct {
    uint64_t key;
    double score;
    uint32_t seen_stamp;
    uint8_t used;
} RrfSlot;

static uint64_t rrf_hash(uint64_t x)
{
    x ^= x >> 30;
    x *= 0xbf58476d1ce4e5b9ULL;
    x ^= x >> 27;
    x *= 0x94d049bb133111ebULL;
    x ^= x >> 31;
    return x;
}

static int rrf_grow(RrfSlot** tbl_p, size_t* cap_p)
{
    size_t old_cap = *cap_p;
    if (old_cap > SIZE_MAX / 2u)
        return DYN_VEC_ERANGE;
    size_t ncap = old_cap * 2u;
    size_t nbytes = 0;
    if (DYN_CKD_MUL(&nbytes, ncap, sizeof(RrfSlot)))
        return DYN_VEC_ERANGE;
    RrfSlot* ntbl = (RrfSlot*)calloc(ncap, sizeof(RrfSlot));
    if (!ntbl)
        return DYN_VEC_ENOMEM;
    size_t nmask = ncap - 1u;
    RrfSlot* old = *tbl_p;
    for (size_t i = 0; i < old_cap; i++) {
        if (!old[i].used)
            continue;
        size_t idx = (size_t)(rrf_hash(old[i].key) & nmask);
        while (ntbl[idx].used)
            idx = (idx + 1u) & nmask;
        ntbl[idx] = old[i];
    }
    free(old);
    *tbl_p = ntbl;
    *cap_p = ncap;
    return DYN_VEC_OK;
}

static int rrf_cmp_desc(const void* a, const void* b)
{
    const dyn_vec_rrf_hit_t* ha = (const dyn_vec_rrf_hit_t*)a;
    const dyn_vec_rrf_hit_t* hb = (const dyn_vec_rrf_hit_t*)b;
    int na = (ha->score != ha->score);
    int nb = (hb->score != hb->score);
    if (na != nb)
        return na - nb;
    if (!na && ha->score != hb->score)
        return ha->score > hb->score ? -1 : 1;
    if (ha->id < hb->id)
        return -1;
    if (ha->id > hb->id)
        return 1;
    return 0;
}

int dyn_vec_rrf(const uint64_t* const* lists, const size_t* lens, size_t n_lists,
    const double* weights, double k, size_t limit,
    dyn_vec_rrf_hit_t** out_hits, size_t* out_len, dyn_vec_stop_fn stop, void* stop_arg)
{
    if (!out_hits || !out_len || !isfinite(k) || k <= 0.0)
        return DYN_VEC_EARG;
    *out_hits = NULL;
    *out_len = 0u;
    if (n_lists == 0u)
        return DYN_VEC_OK;
    if (!lists || !lens || n_lists >= (size_t)UINT32_MAX)
        return DYN_VEC_EARG;
    size_t max_len = 0, total = 0;
    for (size_t l = 0; l < n_lists; l++) {
        if (weights && (!isfinite(weights[l]) || weights[l] < 0.0))
            return DYN_VEC_EARG;
        if (lens[l] > 0u && !lists[l])
            return DYN_VEC_EARG;
        if (lens[l] > max_len)
            max_len = lens[l];
        if (DYN_CKD_ADD(&total, total, lens[l]))
            return DYN_VEC_ERANGE;
    }
    if (total == 0u)
        return DYN_VEC_OK;
    size_t need = 0;
    if (DYN_CKD_MUL(&need, max_len, 2u))
        return DYN_VEC_ERANGE;
    size_t cap = 16u;
    while (cap < need) {
        if (cap > SIZE_MAX / 2u)
            return DYN_VEC_ERANGE;
        cap *= 2u;
    }
    size_t tbytes = 0;
    if (DYN_CKD_MUL(&tbytes, cap, sizeof(RrfSlot)))
        return DYN_VEC_ERANGE;
    RrfSlot* tbl = (RrfSlot*)calloc(cap, sizeof(RrfSlot));
    if (!tbl)
        return DYN_VEC_ENOMEM;
    size_t unique = 0u;
    for (size_t l = 0; l < n_lists; l++) {
        double w = weights ? weights[l] : 1.0;
        uint32_t stamp = (uint32_t)(l + 1u);
        const uint64_t* ids = lists[l];
        size_t n = lens[l];
        for (size_t r = 0; r < n; r++) {
            if ((r & 1023u) == 0u && stop && stop(stop_arg)) {
                free(tbl);
                return DYN_VEC_EINTR;
            }
            if (unique >= cap / 2u) {
                int grc = rrf_grow(&tbl, &cap);
                if (grc != DYN_VEC_OK) {
                    free(tbl);
                    return grc;
                }
            }
            size_t mask = cap - 1u;
            uint64_t id = ids[r];
            double contrib = w / (k + (double)(r + 1u));
            size_t idx = (size_t)(rrf_hash(id) & mask);
            for (;;) {
                if (!tbl[idx].used) {
                    tbl[idx].used = 1u;
                    tbl[idx].key = id;
                    tbl[idx].score = contrib;
                    tbl[idx].seen_stamp = stamp;
                    unique++;
                    break;
                }
                if (tbl[idx].key == id) {
                    if (tbl[idx].seen_stamp != stamp) {
                        tbl[idx].score += contrib;
                        tbl[idx].seen_stamp = stamp;
                    }
                    break;
                }
                idx = (idx + 1u) & mask;
            }
        }
    }
    size_t hbytes = 0;
    if (DYN_CKD_MUL(&hbytes, unique, sizeof(dyn_vec_rrf_hit_t))) {
        free(tbl);
        return DYN_VEC_ERANGE;
    }
    dyn_vec_rrf_hit_t* hits = (dyn_vec_rrf_hit_t*)malloc(hbytes);
    if (!hits) {
        free(tbl);
        return DYN_VEC_ENOMEM;
    }
    size_t wpos = 0u;
    for (size_t i = 0; i < cap; i++) {
        if ((i & 4095u) == 0u && stop && stop(stop_arg)) {
            free(hits);
            free(tbl);
            return DYN_VEC_EINTR;
        }
        if (tbl[i].used) {
            hits[wpos].id = tbl[i].key;
            hits[wpos].score = tbl[i].score;
            wpos++;
        }
    }
    free(tbl);
    qsort(hits, unique, sizeof(dyn_vec_rrf_hit_t), rrf_cmp_desc);
    size_t keep = (limit > 0u && limit < unique) ? limit : unique;
    *out_hits = hits;
    *out_len = keep;
    return DYN_VEC_OK;
}
