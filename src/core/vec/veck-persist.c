#include <float.h>
#include <math.h>
#include "veck-int.h"
#include "veck-persist.h"
#include "veck-pq.h"

#define VK_LINEAGE 0x5645434958563031ull
#define VK_SQ8_LIMIT (4.0 * (double)FLT_MAX)

enum { VK_S_META = 48,
    VK_S_DATA,
    VK_S_EXT,
    VK_S_DEAD,
    VK_S_LVL,
    VK_S_LINKS,
    VK_S_QPARAM,
    VK_S_CODES,
    VK_S_IVF,
    VK_S_CENT,
    VK_S_BOOKS,
    VK_S_LIST_LEN,
    VK_S_LIST_SLOT,
    VK_S_LIST_CODE };

int dyn_vec_ids_sorted(const uint64_t* ids, uint64_t n)
{
    uint64_t i;
    for (i = 1; i < n; i++)
        if (ids[i - 1] >= ids[i])
            return 0;
    return 1;
}

static uint64_t vk_block_for(uint32_t M, uint32_t lvl)
{
    return (uint64_t)(1 + 2 * M) + (uint64_t)lvl * (1 + M);
}

uint64_t dyn_vec_block_words(const dyn_vec_t* v, uint32_t slot)
{
    return vk_block_for(v->M, v->lvl[slot]);
}

void dyn_vec_meta(const dyn_vec_t* v, uint64_t* meta)
{
    uint64_t lw = 0;
    uint32_t i;
    memset(meta, 0, DYN_VEC_META_WORDS * sizeof(uint64_t));
    if (v->kind == DYN_VEC_HNSW)
        for (i = 0; i < v->n; i++)
            lw += dyn_vec_block_words(v, i);
    meta[0] = DYN_VEC_LAYOUT;
    meta[1] = v->dim;
    meta[2] = v->metric;
    meta[3] = v->kind;
    meta[4] = v->M;
    meta[5] = v->efc;
    meta[6] = v->efs;
    meta[7] = (uint64_t)v->heuristic | ((uint64_t)v->exact_fallback << 1) | ((uint64_t)!v->keep << 2)
        | ((uint64_t)v->trained << 3);
    meta[8] = v->quant;
    meta[9] = v->rng;
    meta[10] = v->n;
    meta[11] = v->live;
    meta[12] = v->entry;
    meta[13] = (uint64_t)(int64_t)v->top;
    meta[14] = lw;
    meta[15] = v->pool;
    if (v->kind == DYN_VEC_IVFPQ) {
        meta[4] = 16;
        meta[5] = 200;
        meta[7] = ((uint64_t)v->exact_fallback << 1) | ((uint64_t)!v->keep << 2);
        meta[12] = DYN_VEC_NONE;
        meta[13] = UINT64_MAX;
        meta[15] = 0;
    }
}

#define VK_BAD(msg) \
    do {            \
        *why = msg; \
        goto bad;   \
    } while (0)

DYN_MUST_USE static int vk_restore_links(dyn_vec_t* v, const dyn_vec_image_t* img, const char** why)
{
    uint64_t want = 0, at = 0;
    uint32_t i, j, n = v->n, maxl = 0;
    int l;
    for (i = 0; i < n; i++) {
        if (img->lvl[i] > DYN_VEC_MAX_LEVEL) {
            *why = "node level out of range";
            return -1;
        }
        if (img->lvl[i] > maxl)
            maxl = img->lvl[i];
        want += vk_block_for(v->M, img->lvl[i]);
    }
    if (want != img->meta[14] || img->links_bytes != want * 4) {
        *why = "link section size does not match the node levels";
        return -1;
    }
    if (n == 0) {
        if (v->entry != DYN_VEC_NONE || v->top != -1) {
            *why = "empty graph with an entry point";
            return -1;
        }
        return 0;
    }
    if (v->entry >= n || v->top != (int)img->lvl[v->entry] || (uint32_t)v->top != maxl) {
        *why = "entry point is not a top-level node";
        return -1;
    }
    for (i = 0; i < n; i++) {
        const uint32_t* b = img->links + at;
        for (l = 0; l <= img->lvl[i]; l++) {
            const uint32_t* L = l == 0 ? b : b + (1 + 2 * v->M) + (size_t)(l - 1) * (1 + v->M);
            uint32_t cap = l == 0 ? 2 * v->M : v->M;
            if (L[0] > cap) {
                *why = "link count exceeds the degree bound";
                return -1;
            }
            for (j = 0; j < L[0]; j++) {
                uint32_t nb = L[j + 1];
                if (nb >= n || nb == i || img->lvl[nb] < l) {
                    *why = "link points outside its layer";
                    return -1;
                }
            }
        }
        at += vk_block_for(v->M, img->lvl[i]);
    }
    v->lwords = want;
    v->lpool = (uint32_t*)malloc((size_t)(want ? want : 1) * sizeof(uint32_t));
    v->lvl = (uint8_t*)malloc(n);
    v->links = (uint32_t**)malloc((size_t)n * sizeof(uint32_t*));
    v->vis = (uint32_t*)calloc(n, sizeof(uint32_t));
    if (!v->lpool || !v->lvl || !v->links || !v->vis) {
        *why = NULL;
        return -1;
    }
    memcpy(v->lpool, img->links, (size_t)want * sizeof(uint32_t));
    memcpy(v->lvl, img->lvl, n);
    for (i = 0, at = 0; i < n; i++) {
        v->links[i] = v->lpool + at;
        at += vk_block_for(v->M, img->lvl[i]);
    }
    return 0;
}

DYN_MUST_USE static int vk_restore_quant_check(const uint64_t* m, const dyn_vec_image_t* img, const char** why)
{
    uint64_t n = m[10], d = m[1], i, j, w = (d + 63) / 64;
    if (m[8] == DYN_VEC_F32) {
        if (img->codes || img->qparam) {
            *why = "an f32 index carries quantization sections";
            return -1;
        }
        return 0;
    }
    if (!img->codes) {
        *why = "quantized index without codes";
        return -1;
    }
    if (m[8] == DYN_VEC_BINARY) {
        uint64_t tail = d & 63 ? ~(((uint64_t)1 << (d & 63)) - 1) : 0;
        const uint64_t* b = (const uint64_t*)(const void*)img->codes;
        if (img->qparam || img->codes_bytes != n * w * 8) {
            *why = "binary code section size does not match";
            return -1;
        }
        for (i = 0; i < n; i++)
            if (b[i * w + w - 1] & tail) {
                *why = "binary code sets bits past dims";
                return -1;
            }
        return 0;
    }
    if (!img->qparam || img->qparam_bytes != 2 * d * 8 || img->codes_bytes != n * d) {
        *why = "sq8 section size does not match";
        return -1;
    }
    for (j = 0; j < d; j++) {
        double lo = img->qparam[j], hi = img->qparam[d + j];
        if (!(fabs(lo) <= VK_SQ8_LIMIT) || !(fabs(hi) <= VK_SQ8_LIMIT) || lo > hi || (!(m[7] & 8) && (lo != 0 || hi != 0))) {
            *why = "sq8 range is not finite and ordered";
            return -1;
        }
    }
    if (n && !(m[7] & 8)) {
        *why = "sq8 codes without a trained range";
        return -1;
    }
    for (i = 0; i < n * d; i++)
        if ((int8_t)img->codes[i] == -128) {
            *why = "sq8 code out of range";
            return -1;
        }
    return 0;
}

static int vk_within(const float* x, uint64_t n, float limit)
{
    uint64_t i;
    uint32_t bad = 0;
    for (i = 0; i < n; i++)
        bad |= (uint32_t) !(fabsf(x[i]) <= limit);
    return !bad;
}

DYN_MUST_USE static int vk_restore_ivf_check(const uint64_t* m, const dyn_vec_image_t* img, const char** why)
{
    const uint64_t* w = img->ivf;
    uint64_t n = m[10], d = m[1], trained, nlist, sub;
    if (m[8] != DYN_VEC_F32 || (m[7] & 9) || m[4] != 16 || m[5] != 200 || m[12] != DYN_VEC_NONE || m[13] != UINT64_MAX
        || m[14] || img->lvl_bytes || img->links_bytes) {
        *why = "ivfpq metadata out of range";
        return -1;
    }
    if (!w || img->ivf_bytes != DYN_VEC_IVF_WORDS * 8) {
        *why = "ivfpq model metadata is missing";
        return -1;
    }
    trained = w[0];
    nlist = w[1];
    sub = w[2];
    if (trained > 1 || nlist > DYN_VPQ_MAX_NLIST || (trained && !nlist) || sub < 1 || sub > d || w[3] != 8 || w[4] < 1
        || w[4] > DYN_VPQ_MAX_NLIST || ((m[7] & 4) ? w[5] != 0 : (w[5] < 1 || w[5] > DYN_VEC_MAX_POOL))) {
        *why = "ivfpq model parameter out of range";
        return -1;
    }
    if (!trained) {
        if (n || img->cent || img->books || img->list_len || img->list_slot || img->list_code) {
            *why = "untrained ivfpq index holds a model or rows";
            return -1;
        }
        return 0;
    }
    if (!img->cent || !img->books || !img->list_len || !img->list_slot || !img->list_code
        || img->cent_bytes != nlist * d * 4 || img->books_bytes != (uint64_t)DYN_VPQ_KSUB * d * 4
        || img->list_len_bytes != nlist * 4 || img->list_slot_bytes != n * 4 || img->list_code_bytes != n * sub) {
        *why = "ivfpq section size does not match";
        return -1;
    }
    return 0;
}

int dyn_vec_restore(dyn_vec_t* v, const dyn_vec_image_t* img, const char** why)
{
    const uint64_t* m = img->meta;
    dyn_vec_params_t p;
    uint64_t n, i, live = 0, cells;
    int ivf;
    memset(v, 0, sizeof(*v));
    *why = NULL;
    if (m[0] != DYN_VEC_LAYOUT)
        VK_BAD("unknown layout version");
    ivf = m[3] == DYN_VEC_IVFPQ;
    if (m[1] < 1 || m[1] > DYN_VEC_MAX_DIM || m[2] > DYN_VEC_IP || m[3] > DYN_VEC_IVFPQ
        || m[4] < DYN_VEC_MIN_M || m[4] > DYN_VEC_MAX_M || m[5] < 1 || m[5] > DYN_VEC_MAX_EF
        || m[6] < 1 || m[6] > DYN_VEC_MAX_EF || m[7] > 15)
        VK_BAD("parameter out of range");
    if (m[8] > DYN_VEC_BINARY)
        VK_BAD("unknown quantization");
    if ((m[8] == DYN_VEC_F32 && (m[7] & (ivf ? 8u : 12u))) || (m[8] == DYN_VEC_BINARY && (m[7] & 8)))
        VK_BAD("flags do not fit the quantization");
    if ((m[8] == DYN_VEC_F32 || (m[7] & 4)) ? m[15] != 0 : (m[15] < 1 || m[15] > DYN_VEC_MAX_POOL))
        VK_BAD("rerank factor out of range");
    if (m[10] > DYN_VEC_MAX_SIZE || m[11] > m[10])
        VK_BAD("size out of range");
    if (m[12] > DYN_VEC_NONE || (m[13] != UINT64_MAX && m[13] > DYN_VEC_MAX_LEVEL))
        VK_BAD("entry point out of range");
    n = m[10];
    cells = n * m[1];
    if (img->data_bytes != ((m[7] & 4) ? 0 : cells * 4) || img->ext_bytes != n * 8 || img->dead_bytes != n)
        VK_BAD("section size does not match the vector count");
    if (vk_restore_quant_check(m, img, why))
        goto bad;
    if (m[3] == DYN_VEC_FLAT
        && (img->lvl_bytes || img->links_bytes || m[14] || m[12] != DYN_VEC_NONE || m[13] != UINT64_MAX))
        VK_BAD("flat index carries graph data");
    if (m[3] == DYN_VEC_HNSW && img->lvl_bytes != n)
        VK_BAD("level section size does not match the vector count");
    if (ivf && vk_restore_ivf_check(m, img, why))
        goto bad;
    if (!ivf && (img->ivf || img->cent || img->books || img->list_len || img->list_slot || img->list_code))
        VK_BAD("ivfpq sections on another index kind");
    for (i = 0; i < n; i++) {
        if (img->dead[i] > 1)
            VK_BAD("tombstone flag out of range");
        if (!img->dead[i]) {
            if (img->ext[i] == DYN_VEC_NOID)
                VK_BAD("live slot holds the reserved id");
            live++;
        }
    }
    if (live != m[11])
        VK_BAD("live count does not match the tombstones");
    if (!(m[7] & 4) && !vk_within(img->data, cells, ivf ? DYN_VKM_MAX_ABS : FLT_MAX))
        VK_BAD(vk_within(img->data, cells, FLT_MAX) ? "stored vector out of the ivfpq range"
                                                    : "stored vector holds NaN or Infinity");
    memset(&p, 0, sizeof(p));
    p.dim = (uint32_t)m[1];
    p.metric = (uint32_t)m[2];
    p.kind = (uint32_t)m[3];
    p.M = (uint32_t)m[4];
    p.efc = (uint32_t)m[5];
    p.efs = (uint32_t)m[6];
    p.heuristic = (int)(m[7] & 1);
    p.exact_fallback = (int)((m[7] >> 1) & 1);
    p.quant = (uint32_t)m[8];
    p.rerank = !(m[7] & 4);
    p.pool = (uint32_t)m[15];
    if (ivf) {
        p.nlist = (uint32_t)img->ivf[1];
        p.pq_m = (uint32_t)img->ivf[2];
        p.nprobe = (uint32_t)img->ivf[4];
        p.pool = (uint32_t)img->ivf[5];
    }
    if (dyn_vec_init(v, &p))
        goto bad;
    v->rng = m[9];
    v->n = (uint32_t)n;
    v->cap = (uint32_t)n;
    v->live = (uint32_t)live;
    v->entry = (uint32_t)m[12];
    v->top = (int)(int64_t)m[13];
    v->ext = (uint64_t*)malloc((size_t)(n ? n : 1) * sizeof(uint64_t));
    v->dead = (uint8_t*)malloc((size_t)(n ? n : 1));
    if (!v->ext || !v->dead)
        goto bad;
    if (n) {
        memcpy(v->ext, img->ext, (size_t)n * sizeof(uint64_t));
        memcpy(v->dead, img->dead, (size_t)n);
    }
    if (!v->keep) {
    } else if (img->borrow_data && n) {
        v->data = (float*)(uintptr_t)img->data;
        v->data_borrowed = 1;
    } else {
        v->data = (float*)malloc((size_t)(cells ? cells : 1) * sizeof(float));
        if (!v->data)
            goto bad;
        if (cells)
            memcpy(v->data, img->data, (size_t)cells * sizeof(float));
    }
    if (v->quant != DYN_VEC_F32) {
        if (vk_quant_alloc(v, (uint32_t)(n ? n : 1)))
            goto bad;
        if (n)
            memcpy(v->codes, img->codes, (size_t)n * v->cb);
        if (v->quant == DYN_VEC_SQ8) {
            memcpy(v->lo, img->qparam, (size_t)v->dim * sizeof(double));
            memcpy(v->hi, img->qparam + v->dim, (size_t)v->dim * sizeof(double));
            v->trained = (uint8_t)((m[7] >> 3) & 1);
            vk_sq8_refresh(v);
        }
    }
    if (v->kind == DYN_VEC_HNSW && vk_restore_links(v, img, why))
        goto bad;
    if (ivf && img->ivf[0] && vk_ivf_import(v, img, (uint32_t)img->ivf[1], why))
        goto bad;
    if (n && vk_rehash(v, (uint32_t)n))
        goto bad;
    for (i = 0; i < n; i++)
        if (!v->dead[i] && dyn_vec_find(v, v->ext[i]) != (uint32_t)i)
            VK_BAD("live id appears twice");
    return DYN_VEC_OK;
bad:
    v->n = 0;
    dyn_vec_free(v);
    return *why ? DYN_VEC_ECORRUPT : DYN_VEC_ENOMEM;
}

DYN_MUST_USE static int vk_pack_ivf(const dyn_vec_t* v, dyn_vec_pack_t* p)
{
    static const uint8_t nil = 0;
    dyn_persist_w* w = &p->w;
    uint32_t i, nlist, sub, len;
    const uint8_t* code;
    size_t cells, bytes;
    int rc = 0;
    vk_ivf_meta(v, p->ivf);
    rc |= dyn_persist_w_ref(w, VK_S_IVF, 0, 8, 0, p->ivf, sizeof p->ivf);
    if (!p->ivf[0])
        return rc;
    nlist = (uint32_t)p->ivf[1];
    sub = (uint32_t)p->ivf[2];
    if (DYN_CKD_MUL(&cells, (size_t)nlist + DYN_VPQ_KSUB, (size_t)v->dim) || DYN_CKD_MUL(&bytes, cells, sizeof(float)))
        return -1;
    p->model = (float*)malloc(bytes);
    p->lens = (uint32_t*)malloc((size_t)nlist * sizeof(uint32_t));
    if (!p->model || !p->lens)
        return -1;
    vk_ivf_export(v, p->model, p->model + (size_t)nlist * v->dim);
    for (i = 0; i < nlist; i++) {
        (void)vk_ivf_list(v, i, &code, &len);
        p->lens[i] = len;
    }
    rc |= dyn_persist_w_ref(w, VK_S_CENT, 0, 4, 0, p->model, (uint64_t)nlist * v->dim * 4);
    rc |= dyn_persist_w_ref(w, VK_S_BOOKS, 0, 4, 0, p->model + (size_t)nlist * v->dim, (uint64_t)DYN_VPQ_KSUB * v->dim * 4);
    rc |= dyn_persist_w_ref(w, VK_S_LIST_LEN, 0, 4, 0, p->lens, (uint64_t)nlist * 4);
    rc |= dyn_persist_w_open(w, VK_S_LIST_SLOT, 0, 4, 0);
    for (i = 0; i < nlist && !rc; i++) {
        const uint32_t* slot = vk_ivf_list(v, i, &code, &len);
        rc |= dyn_persist_w_put(w, len ? (const void*)slot : &nil, (size_t)len * sizeof(uint32_t));
    }
    rc |= dyn_persist_w_close(w);
    rc |= dyn_persist_w_open(w, VK_S_LIST_CODE, 0, 1, DYN_PERSIST_S_PAGE);
    for (i = 0; i < nlist && !rc; i++) {
        (void)vk_ivf_list(v, i, &code, &len);
        rc |= dyn_persist_w_put(w, len ? (const void*)code : &nil, (size_t)len * sub);
    }
    rc |= dyn_persist_w_close(w);
    return rc;
}

int dyn_vec_pack(const dyn_vec_t* v, dyn_vec_pack_t* p)
{
    static const uint8_t nil = 0;
    dyn_persist_w* w = &p->w;
    uint32_t i;
    int rc = 0;
    memset(p, 0, sizeof(*p));
    dyn_vec_meta(v, p->meta);
    dyn_persist_w_init(w);
    dyn_persist_w_begin(w, DYN_VEC_PERSIST_TYPE, v->live);
    dyn_persist_w_param(w, 0, v->dim);
    dyn_persist_w_param(w, 1, v->n);
    rc |= dyn_persist_w_ref(w, VK_S_META, 0, 8, 0, p->meta, sizeof p->meta);
    rc |= dyn_persist_w_ref(w, VK_S_DATA, 0, 4, DYN_PERSIST_S_PAGE, v->n && v->keep ? (const void*)v->data : &nil,
        v->keep ? (uint64_t)v->n * v->dim * sizeof(float) : 0);
    if (v->quant == DYN_VEC_SQ8) {
        rc |= dyn_persist_w_open(w, VK_S_QPARAM, 0, 8, 0);
        rc |= dyn_persist_w_put(w, v->lo, (size_t)v->dim * sizeof(double));
        rc |= dyn_persist_w_put(w, v->hi, (size_t)v->dim * sizeof(double));
        rc |= dyn_persist_w_close(w);
    }
    if (v->quant != DYN_VEC_F32)
        rc |= dyn_persist_w_ref(w, VK_S_CODES, 0, v->quant == DYN_VEC_SQ8 ? 1 : 8, DYN_PERSIST_S_PAGE,
            v->n ? (const void*)v->codes : &nil, (uint64_t)v->n * v->cb);
    rc |= dyn_persist_w_ref(w, VK_S_EXT, 0, 8, 0, v->n ? (const void*)v->ext : &nil, (uint64_t)v->n * 8);
    rc |= dyn_persist_w_ref(w, VK_S_DEAD, 0, 1, 0, v->n ? (const void*)v->dead : &nil, v->n);
    if (v->kind == DYN_VEC_HNSW) {
        rc |= dyn_persist_w_ref(w, VK_S_LVL, 0, 1, 0, v->n ? (const void*)v->lvl : &nil, v->n);
        rc |= dyn_persist_w_open(w, VK_S_LINKS, 0, 4, 0);
        for (i = 0; i < v->n && !rc; i++)
            rc |= dyn_persist_w_put(w, v->links[i], (size_t)dyn_vec_block_words(v, i) * sizeof(uint32_t));
        rc |= dyn_persist_w_close(w);
    }
    if (v->kind == DYN_VEC_IVFPQ && !rc)
        rc |= vk_pack_ivf(v, p);
    w->lineage = VK_LINEAGE;
    w->gen = 0;
    return rc ? DYN_VEC_ENOMEM : DYN_VEC_OK;
}

void dyn_vec_pack_free(dyn_vec_pack_t* p)
{
    dyn_persist_w_free(&p->w);
    free(p->model);
    free(p->lens);
    p->model = NULL;
    p->lens = NULL;
}

static const dyn_persist_rsect* vk_sect(const dyn_persist_r* r, uint32_t kind, uint32_t elem, int need,
    const char** why)
{
    const dyn_persist_rsect* s = dyn_persist_find(r, kind, 0);
    if (!s) {
        if (need)
            *why = "a section is missing";
        return NULL;
    }
    if (s->elem != elem || (s->len && ((uintptr_t)s->p % elem))) {
        *why = "a section has the wrong element size";
        return NULL;
    }
    return s;
}

static const void* vk_bytes(const dyn_persist_rsect* s, uint64_t* len)
{
    *len = s ? s->len : 0;
    return s ? s->p : NULL;
}

int dyn_vec_unpack(dyn_vec_t* v, const dyn_persist_r* r, int map, const char** why)
{
    const dyn_persist_rsect *sm, *sd, *se, *sx, *sl = NULL, *sk = NULL, *sq = NULL, *sc = NULL, *iv[6] = { NULL };
    static const uint32_t elem[6] = { 8, 4, 4, 4, 4, 1 };
    dyn_vec_image_t img;
    uint32_t i;
    memset(v, 0, sizeof(*v));
    *why = NULL;
    sm = vk_sect(r, VK_S_META, 8, 1, why);
    sd = vk_sect(r, VK_S_DATA, 4, 1, why);
    se = vk_sect(r, VK_S_EXT, 8, 1, why);
    sx = vk_sect(r, VK_S_DEAD, 1, 1, why);
    if (!sm && !*why)
        *why = "a section is missing";
    if (!*why && sm->len != DYN_VEC_META_WORDS * 8)
        *why = "metadata has the wrong size";
    if (!*why) {
        sl = vk_sect(r, VK_S_LVL, 1, 0, why);
        sk = vk_sect(r, VK_S_LINKS, 4, 0, why);
        sq = vk_sect(r, VK_S_QPARAM, 8, 0, why);
        sc = dyn_persist_find(r, VK_S_CODES, 0);
        if (sc && sm->len == DYN_VEC_META_WORDS * 8)
            sc = vk_sect(r, VK_S_CODES, ((const uint64_t*)(const void*)sm->p)[8] == DYN_VEC_SQ8 ? 1 : 8, 0, why);
        for (i = 0; i < 6; i++)
            iv[i] = vk_sect(r, VK_S_IVF + i, elem[i], 0, why);
    }
    if (!*why && (!sl) != (!sk))
        *why = "graph sections are incomplete";
    if (*why)
        return DYN_VEC_ECORRUPT;
    memset(&img, 0, sizeof img);
    img.meta = (const uint64_t*)(const void*)sm->p;
    img.data = (const float*)(const void*)sd->p;
    img.data_bytes = sd->len;
    img.ext = (const uint64_t*)(const void*)se->p;
    img.ext_bytes = se->len;
    img.dead = sx->p;
    img.dead_bytes = sx->len;
    img.lvl = (const uint8_t*)vk_bytes(sl, &img.lvl_bytes);
    img.links = (const uint32_t*)vk_bytes(sk, &img.links_bytes);
    img.qparam = (const double*)vk_bytes(sq, &img.qparam_bytes);
    img.codes = (const uint8_t*)vk_bytes(sc, &img.codes_bytes);
    img.ivf = (const uint64_t*)vk_bytes(iv[0], &img.ivf_bytes);
    img.cent = (const float*)vk_bytes(iv[1], &img.cent_bytes);
    img.books = (const float*)vk_bytes(iv[2], &img.books_bytes);
    img.list_len = (const uint32_t*)vk_bytes(iv[3], &img.list_len_bytes);
    img.list_slot = (const uint32_t*)vk_bytes(iv[4], &img.list_slot_bytes);
    img.list_code = (const uint8_t*)vk_bytes(iv[5], &img.list_code_bytes);
    img.borrow_data = map && (sd->flags & DYN_PERSIST_S_PAGE);
    img.borrow_codes = map && iv[5] && (iv[5]->flags & DYN_PERSIST_S_PAGE);
    if (img.meta[3] == DYN_VEC_HNSW && !sl) {
        *why = "graph sections are missing";
        return DYN_VEC_ECORRUPT;
    }
    return dyn_vec_restore(v, &img, why);
}

int dyn_vec_borrows(const dyn_vec_t* v)
{
    return v->data_borrowed || vk_ivf_borrows(v);
}
