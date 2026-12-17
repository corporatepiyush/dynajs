#include <math.h>
#include "veck-int.h"
#include "veck-ivf.h"
#include "veck-kern.h"
#include "../dyn-prng.h"
#include "../dyn-sat.h"

#ifndef VIVF_CHUNK
#define VIVF_CHUNK 4096u
#endif

#ifndef VIVF_DIRECT_MAX
#define VIVF_DIRECT_MAX 64u
#endif

#define VIVF_SAMPLE_STREAM 0x53616D706C655253ull

typedef struct {
    uint32_t* slot;
    uint8_t* code;
    uint32_t len, cap;
    uint8_t borrowed;
} vivf_list;

typedef struct {
    float *query, *tmp, *lut, *dist;
    uint64_t* order;
    dyn_vec_hit_t* hits;
    uint32_t* start;
    uint32_t* cand;
    uint32_t hcap;
    size_t ccap;
} vivf_scratch;

struct dyn_vivf {
    dyn_vpq_t pq;
    vivf_list* lists;
    uint32_t want, nprobe;
    uint8_t borrows;
    uint16_t* at_list;
    uint32_t* at_pos;
    uint32_t at_cap;
    vivf_scratch s;
};

typedef struct {
    dyn_vec_hit_t* h;
    uint32_t n, cap;
} vivf_top;

DYN_MUST_USE static int vivf_error(int rc)
{
    switch (rc) {
    case DYN_VPQ_OK:
        return DYN_VEC_OK;
    case DYN_VPQ_ERANGE:
        return DYN_VEC_ERANGE;
    case DYN_VPQ_EINTR:
        return DYN_VEC_EINTR;
    case DYN_VPQ_ETRAINED:
        return DYN_VEC_ETRAINED;
    case DYN_VPQ_EZERO:
        return DYN_VEC_EZERO;
    case DYN_VPQ_EARG:
        return DYN_VEC_EARG;
    default:
        return DYN_VEC_ENOMEM;
    }
}

int vk_ivf_new(dyn_vec_t* v, const dyn_vec_params_t* p)
{
    struct dyn_vivf* f;
    if (p->quant != DYN_VEC_F32 || p->nlist > DYN_VPQ_MAX_NLIST || p->nprobe > DYN_VPQ_MAX_NLIST
        || p->pool > DYN_VEC_MAX_POOL || p->efs < 1 || p->efs > DYN_VEC_MAX_EF)
        return DYN_VEC_EARG;
    f = (struct dyn_vivf*)calloc(1, sizeof(*f));
    if (!f)
        return DYN_VEC_ENOMEM;
    if (dyn_vpq_init(&f->pq, p->dim, p->metric, p->pq_m)) {
        free(f);
        return DYN_VEC_EARG;
    }
    f->want = p->nlist;
    f->nprobe = p->nprobe ? p->nprobe : DYN_VEC_IVF_NPROBE;
    v->ivf = f;
    return DYN_VEC_OK;
}

static void vivf_scratch_free(vivf_scratch* s)
{
    free(s->query);
    free(s->tmp);
    free(s->lut);
    free(s->dist);
    free(s->order);
    free(s->hits);
    free(s->start);
    free(s->cand);
    memset(s, 0, sizeof(*s));
}

void vk_ivf_free(dyn_vec_t* v)
{
    struct dyn_vivf* f = v->ivf;
    uint32_t l;
    if (!f)
        return;
    for (l = 0; l < f->pq.nlist; l++) {
        free(f->lists[l].slot);
        if (!f->lists[l].borrowed)
            free(f->lists[l].code);
    }
    free(f->lists);
    free(f->at_list);
    free(f->at_pos);
    vivf_scratch_free(&f->s);
    dyn_vpq_free(&f->pq);
    free(f);
    v->ivf = NULL;
}

int dyn_vec_ivf_trained(const dyn_vec_t* v)
{
    return v->ivf && v->ivf->pq.cent;
}

int dyn_vec_ivf_sample(const dyn_vec_t* v, const float* x, uint32_t n, float** sample, uint32_t* ns, uint32_t* nlist)
{
    const struct dyn_vivf* f = v->ivf;
    uint32_t i, lists, take, dim = v->dim, *rows;
    uint64_t seed;
    size_t cells, bytes;
    float* out;
    int rc = DYN_VEC_OK;
    if (!f || !sample || !ns || !nlist || (!x && n))
        return DYN_VEC_EARG;
    if (n > DYN_VEC_MAX_SIZE)
        return DYN_VEC_EFULL;
    lists = f->want ? f->want : dyn_vpq_default_nlist(n);
    if (n < dyn_vpq_min_rows(lists))
        return DYN_VEC_EFEW;
    for (i = 0; i < n; i++) {
        rc = dyn_vec_check(v, x + (size_t)i * dim);
        if (rc)
            return rc;
    }
    take = dyn_vpq_sample_size(n, lists);
    if (DYN_CKD_MUL(&cells, (size_t)take, (size_t)dim) || DYN_CKD_MUL(&bytes, cells, sizeof(float)))
        return DYN_VEC_ENOMEM;
    rows = (uint32_t*)malloc((size_t)take * sizeof(uint32_t));
    out = (float*)malloc(bytes);
    if (!rows || !out) {
        free(rows);
        free(out);
        return DYN_VEC_ENOMEM;
    }
    seed = v->rng ^ VIVF_SAMPLE_STREAM;
    dyn_vpq_sample_rows(n, take, dyn_splitmix64(&seed), rows);
    for (i = 0; i < take && !rc; i++)
        rc = vivf_error(dyn_vpq_prepare(&f->pq, x + (size_t)rows[i] * dim, out + (size_t)i * dim));
    free(rows);
    if (rc) {
        free(out);
        return rc;
    }
    *sample = out;
    *ns = take;
    *nlist = lists;
    return DYN_VEC_OK;
}

DYN_MUST_USE static int vivf_ready(const dyn_vec_t* v, uint32_t nlist, vivf_list** lists, vivf_scratch* s)
{
    size_t lanes = ((size_t)nlist + VK_BLOCK - 1) / VK_BLOCK * VK_BLOCK;
    memset(s, 0, sizeof(*s));
    *lists = (vivf_list*)calloc(nlist, sizeof(**lists));
    s->query = (float*)malloc((size_t)v->dim * sizeof(float));
    s->tmp = (float*)malloc((size_t)v->dim * sizeof(float));
    s->lut = (float*)malloc((size_t)v->ivf->pq.m * DYN_VPQ_KSUB * sizeof(float));
    s->dist = (float*)malloc(lanes * sizeof(float));
    s->order = (uint64_t*)malloc((size_t)nlist * sizeof(uint64_t));
    s->start = (uint32_t*)malloc(((size_t)nlist + 1) * sizeof(uint32_t));
    if (*lists && s->query && s->tmp && s->lut && s->dist && s->order && s->start)
        return 0;
    free(*lists);
    *lists = NULL;
    vivf_scratch_free(s);
    return -1;
}

int dyn_vec_ivf_train(dyn_vec_t* v, const dyn_vpq_train_t* t, const float* sample, uint32_t ns)
{
    struct dyn_vivf* f = v->ivf;
    dyn_vpq_train_t u;
    vivf_scratch s;
    vivf_list* lists;
    int rc;
    if (!f || !t || !sample)
        return DYN_VEC_EARG;
    if (f->pq.cent)
        return DYN_VEC_ETRAINED;
    if (t->nlist < 1 || t->nlist > DYN_VPQ_MAX_NLIST || (f->want && t->nlist != f->want))
        return DYN_VEC_EARG;
    if (ns < dyn_vpq_min_rows(t->nlist))
        return DYN_VEC_EFEW;
    if (vivf_ready(v, t->nlist, &lists, &s))
        return DYN_VEC_ENOMEM;
    u = *t;
    u.seed = v->rng;
    rc = vivf_error(dyn_vpq_train(&f->pq, &u, sample, ns));
    if (rc) {
        free(lists);
        vivf_scratch_free(&s);
        return rc;
    }
    f->lists = lists;
    f->s = s;
    return DYN_VEC_OK;
}

DYN_MUST_USE static int vivf_own(vivf_list* l, uint32_t m)
{
    uint8_t* code;
    if (!l->borrowed)
        return 0;
    code = (uint8_t*)malloc(dyn_sat_mul(l->cap, m));
    if (!code)
        return -1;
    memcpy(code, l->code, (size_t)l->len * m);
    l->code = code;
    l->borrowed = 0;
    return 0;
}

DYN_MUST_USE static int vivf_data_own(dyn_vec_t* v)
{
    float* data;
    if (!v->data_borrowed)
        return 0;
    data = (float*)malloc(dyn_sat_mul3(v->cap, v->dim, sizeof(float)));
    if (!data)
        return -1;
    memcpy(data, v->data, (size_t)v->n * v->dim * sizeof(float));
    v->data = data;
    v->data_borrowed = 0;
    return 0;
}

DYN_MUST_USE static int vivf_grow(vivf_list* l, uint32_t m, uint32_t need)
{
    uint32_t nc, *slot;
    uint8_t* code;
    size_t sb, cb;
    if (need <= l->cap)
        return 0;
    nc = l->cap + l->cap / 4 + 4;
    if (nc < need)
        nc = need;
    if (DYN_CKD_MUL(&sb, (size_t)nc, sizeof(uint32_t)) || DYN_CKD_MUL(&cb, (size_t)nc, (size_t)m))
        return -1;
    slot = (uint32_t*)realloc(l->slot, sb);
    if (!slot)
        return -1;
    l->slot = slot;
    code = (uint8_t*)(l->borrowed ? malloc(cb) : realloc(l->code, cb));
    if (!code)
        return -1;
    if (l->borrowed) {
        memcpy(code, l->code, (size_t)l->len * m);
        l->borrowed = 0;
    }
    l->code = code;
    l->cap = nc;
    return 0;
}

DYN_MUST_USE static int vivf_map_grow(struct dyn_vivf* f, uint32_t cap)
{
    uint16_t* list;
    uint32_t* pos;
    if (cap <= f->at_cap)
        return 0;
    list = (uint16_t*)(f->at_list ? realloc(f->at_list, (size_t)cap * sizeof(uint16_t)) : malloc((size_t)cap * sizeof(uint16_t)));
    if (!list)
        return -1;
    f->at_list = list;
    pos = (uint32_t*)(f->at_pos ? realloc(f->at_pos, (size_t)cap * sizeof(uint32_t)) : malloc((size_t)cap * sizeof(uint32_t)));
    if (!pos)
        return -1;
    f->at_pos = pos;
    f->at_cap = cap;
    return 0;
}

DYN_MUST_USE static int vivf_map_build(const dyn_vec_t* v)
{
    struct dyn_vivf* f = v->ivf;
    uint32_t l, i, nlist = f->pq.nlist, *pos;
    uint16_t* where;
    if (f->at_cap)
        return 0;
    if (vivf_map_grow(f, v->cap))
        return -1;
    where = f->at_list;
    pos = f->at_pos;
    for (l = 0; l < nlist; l++) {
        const uint32_t* slot = f->lists[l].slot;
        uint32_t len = f->lists[l].len;
        for (i = 0; i < len; i++) {
            where[slot[i]] = (uint16_t)l;
            pos[slot[i]] = i;
        }
    }
    return 0;
}

DYN_MUST_USE static int vivf_encode(dyn_vec_t* v, const float* x, uint32_t n, uint32_t r, uint32_t* lists,
    uint8_t* codes, unsigned threads, int (*poll)(void* ud), void* ud)
{
    const dyn_vpq_t* q = &v->ivf->pq;
    uint32_t dim = v->dim, at, i, k;
    float *own = NULL, *dst;
    int rc = DYN_VEC_OK;
    if (v->metric != DYN_VEC_COSINE) {
        rc = vivf_error(dyn_vpq_encode(q, x, n, lists, codes, threads, poll, ud));
        if (!rc && v->keep && n > r)
            memcpy(v->data + (size_t)v->n * dim, x + (size_t)r * dim, (size_t)(n - r) * dim * sizeof(float));
        return rc;
    }
    if (!v->keep || r) {
        own = (float*)malloc(dyn_sat_mul3(n < VIVF_CHUNK ? n : VIVF_CHUNK, dim, sizeof(float)));
        if (!own)
            return DYN_VEC_ENOMEM;
    }
    for (at = 0; at < n && !rc; at += k) {
        k = n - at < VIVF_CHUNK ? n - at : VIVF_CHUNK;
        dst = own ? own : v->data + (size_t)(v->n + at) * dim;
        for (i = 0; i < k && !rc; i++)
            rc = vivf_error(dyn_vpq_prepare(q, x + (size_t)(at + i) * dim, dst + (size_t)i * dim));
        if (!rc)
            rc = vivf_error(dyn_vpq_encode(q, dst, k, lists + at, codes + (size_t)at * q->m, threads, poll, ud));
        i = r > at ? r - at : 0;
        if (!rc && own && v->keep && i < k)
            memcpy(v->data + (size_t)(v->n + at + i - r) * dim, own + (size_t)i * dim, (size_t)(k - i) * dim * sizeof(float));
    }
    free(own);
    return rc;
}

static void vivf_holes(const dyn_vec_t* v, uint32_t* hole, uint32_t r)
{
    const uint8_t* at = v->dead + v->hole;
    uint32_t i;
    for (i = 0; i < r; i++, at++) {
        at = (const uint8_t*)memchr(at, 1, (size_t)(v->dead + v->n - at));
        hole[i] = (uint32_t)(at - v->dead);
    }
}

static void vivf_unlist(struct dyn_vivf* f, uint32_t slot)
{
    vivf_list* l = &f->lists[f->at_list[slot]];
    uint32_t p = f->at_pos[slot], last = --l->len, m = f->pq.m;
    if (p == last)
        return;
    l->slot[p] = l->slot[last];
    memcpy(l->code + (size_t)p * m, l->code + (size_t)last * m, m);
    f->at_pos[l->slot[p]] = p;
}

DYN_MUST_USE static int vivf_commit(dyn_vec_t* v, const uint64_t* ids, const float* x, uint32_t n,
    const uint32_t* hole, uint32_t r, const uint32_t* lists, const uint8_t* codes, uint32_t* count)
{
    struct dyn_vivf* f = v->ivf;
    uint32_t i, m = f->pq.m, *drop = count + f->pq.nlist;
    if (f->at_cap && vivf_map_grow(f, v->cap))
        return DYN_VEC_ENOMEM;
    for (i = 0; i < r; i++) {
        uint32_t c = f->at_list[hole[i]];
        if (vivf_own(&f->lists[c], m))
            return DYN_VEC_ENOMEM;
        drop[c]++;
    }
    for (i = 0; i < n; i++)
        count[lists[i]]++;
    for (i = 0; i < n; i++) {
        uint32_t c = lists[i];
        if (count[c] > drop[c] && vivf_grow(&f->lists[c], m, f->lists[c].len + (count[c] - drop[c])))
            return DYN_VEC_ENOMEM;
        count[c] = 0;
    }
    for (i = 0; i < r && v->keep; i++)
        if (dyn_vpq_prepare(&f->pq, x + (size_t)i * v->dim, v->data + (size_t)hole[i] * v->dim))
            return DYN_VEC_EARG;
    for (i = 0; i < r; i++)
        vivf_unlist(f, hole[i]);
    for (i = 0; i < n; i++) {
        vivf_list* l = &f->lists[lists[i]];
        uint32_t slot = i < r ? hole[i] : v->n + (i - r);
        v->ext[slot] = ids[i];
        v->dead[slot] = 0;
        l->slot[l->len] = slot;
        memcpy(l->code + (size_t)l->len * m, codes + (size_t)i * m, m);
        if (f->at_cap) {
            f->at_list[slot] = (uint16_t)lists[i];
            f->at_pos[slot] = l->len;
        }
        l->len++;
    }
    v->n += n - r;
    v->live += n;
    if (v->n == v->live)
        v->hole = v->n;
    else if (r)
        v->hole = hole[r - 1] + 1;
    return DYN_VEC_OK;
}

int dyn_vec_ivf_add(dyn_vec_t* v, const uint64_t* ids, const float* x, uint32_t n, unsigned threads,
    int (*poll)(void* ud), void* ud)
{
    struct dyn_vivf* f = v->ivf;
    uint32_t i, r, *lists, *count, *hole;
    uint8_t* codes;
    size_t cb;
    int rc;
    if (!f)
        return DYN_VEC_EARG;
    if (!f->pq.cent)
        return DYN_VEC_EUNTRAINED;
    if (!n)
        return DYN_VEC_OK;
    if (!ids || !x)
        return DYN_VEC_EARG;
    r = v->n - v->live < n ? v->n - v->live : n;
    if ((uint64_t)v->n + (n - r) > DYN_VEC_MAX_SIZE)
        return DYN_VEC_EFULL;
    for (i = 0; i < n; i++)
        if (ids[i] == DYN_VEC_NOID || dyn_vec_find(v, ids[i]) != DYN_VEC_NONE)
            return DYN_VEC_EDUP;
    for (i = 0; i < n; i++) {
        rc = dyn_vec_check(v, x + (size_t)i * v->dim);
        if (rc)
            return rc;
    }
    rc = dyn_vec_reserve(v, n - r);
    if (rc)
        return rc;
    if (DYN_CKD_MUL(&cb, (size_t)n, (size_t)f->pq.m))
        return DYN_VEC_ENOMEM;
    lists = (uint32_t*)malloc((size_t)n * sizeof(uint32_t));
    codes = (uint8_t*)malloc(cb);
    count = (uint32_t*)calloc(f->pq.nlist, 2 * sizeof(uint32_t));
    hole = r ? (uint32_t*)malloc((size_t)r * sizeof(uint32_t)) : NULL;
    rc = DYN_VEC_ENOMEM;
    if (lists && codes && count && (!r || (hole && !vivf_map_build(v) && !(v->keep && vivf_data_own(v))))) {
        if (r)
            vivf_holes(v, hole, r);
        rc = vk_ids_claim(v, ids, n, hole, r);
    }
    if (!rc) {
        rc = vivf_encode(v, x, n, r, lists, codes, threads, poll, ud);
        if (!rc)
            rc = vivf_commit(v, ids, x, n, hole, r, lists, codes, count);
        if (rc)
            vk_ids_release(v, ids, n);
    }
    free(hole);
    free(lists);
    free(codes);
    free(count);
    return rc;
}

static inline uint64_t vivf_key(float d, uint32_t list)
{
    float z = d + 0.0f;
    uint32_t u;
    memcpy(&u, &z, sizeof(u));
    u = u & 0x80000000u ? ~u : u | 0x80000000u;
    return ((uint64_t)u << 32) | list;
}

static void vivf_order_down(uint64_t* h, uint32_t n, uint32_t i)
{
    uint64_t x = h[i];
    uint32_t c;
    for (; (c = 2 * i + 1) < n; i = c) {
        if (c + 1 < n && h[c + 1] < h[c])
            c++;
        if (h[c] >= x)
            break;
        h[i] = h[c];
    }
    h[i] = x;
}

static void vivf_max_down(uint64_t* h, uint32_t n, uint32_t i)
{
    uint64_t x = h[i];
    uint32_t c;
    for (; (c = 2 * i + 1) < n; i = c) {
        if (c + 1 < n && h[c + 1] > h[c])
            c++;
        if (h[c] <= x)
            break;
        h[i] = h[c];
    }
    h[i] = x;
}

static void vivf_select(uint64_t* h, uint32_t n, uint32_t take)
{
    uint32_t i;
    for (i = take / 2; i-- > 0;)
        vivf_max_down(h, take, i);
    for (i = take; i < n; i++)
        if (h[i] < h[0]) {
            uint64_t out = h[0];
            h[0] = h[i];
            h[i] = out;
            vivf_max_down(h, take, 0);
        }
}

static void vivf_replace(dyn_vec_hit_t* h, uint32_t n, dyn_vec_hit_t x)
{
    uint32_t i = 0, c;
    for (; (c = 2 * i + 1) < n; i = c) {
        if (c + 1 < n && vk_lt(h[c], h[c + 1]))
            c++;
        if (!vk_lt(x, h[c]))
            break;
        h[i] = h[c];
    }
    h[i] = x;
}

static inline double vivf_worst(const vivf_top* t)
{
    return t->n < t->cap ? HUGE_VAL : t->h[0].d;
}

static inline void vivf_keep(const dyn_vec_t* v, vivf_top* t, double d, uint32_t slot)
{
    dyn_vec_hit_t x;
    x.d = d;
    x.s = v->ext[slot];
    if (t->n < t->cap)
        vk_maxpush(t->h, &t->n, x);
    else if (vk_lt(x, t->h[0]))
        vivf_replace(t->h, t->n, x);
}

static double vivf_offer(const dyn_vec_t* v, const dyn_vec_filter_t* f, vivf_top* t, double d, uint32_t slot)
{
    if (vk_admit(v, f, slot))
        vivf_keep(v, t, d, slot);
    return vivf_worst(t);
}

static void vivf_scan(const dyn_vec_t* v, const dyn_vec_filter_t* f, const vivf_list* l, const float* restrict lut,
    double bias, vivf_top* t)
{
    uint32_t i, j, m = v->ivf->pq.m, len = l->len;
    double worst = vivf_worst(t);
    for (i = 0; len - i >= 4; i += 4) {
        const uint8_t* restrict c = l->code + (size_t)i * m;
        const float* row = lut;
        double a = bias, b = bias, e = bias, g = bias;
        for (j = 0; j < m; j++, row += DYN_VPQ_KSUB) {
            a += (double)row[c[j]];
            b += (double)row[c[(size_t)m + j]];
            e += (double)row[c[2 * (size_t)m + j]];
            g += (double)row[c[3 * (size_t)m + j]];
        }
        if (a <= worst)
            worst = vivf_offer(v, f, t, a, l->slot[i]);
        if (b <= worst)
            worst = vivf_offer(v, f, t, b, l->slot[i + 1]);
        if (e <= worst)
            worst = vivf_offer(v, f, t, e, l->slot[i + 2]);
        if (g <= worst)
            worst = vivf_offer(v, f, t, g, l->slot[i + 3]);
    }
    for (; i < len; i++) {
        double d = dyn_vpq_adc(lut, m, l->code + (size_t)i * m, bias);
        if (d <= worst)
            worst = vivf_offer(v, f, t, d, l->slot[i]);
    }
}

static void vivf_probe(const dyn_vec_t* v, const dyn_vec_filter_t* f, uint64_t goal, uint32_t nprobe, vivf_top* t)
{
    struct dyn_vivf* iv = v->ivf;
    vivf_scratch* s = &iv->s;
    uint32_t i, p, nlist = iv->pq.nlist, first = nprobe < nlist ? nprobe : nlist, left = nlist - first;
    uint64_t* rest = s->order + first;
    int l2 = v->metric == DYN_VEC_L2, have = 0;
    double bias = 0;
    dyn_vpq_coarse(&iv->pq, s->query, s->dist);
    for (i = 0; i < nlist; i++)
        s->order[i] = vivf_key(s->dist[i], i);
    vivf_select(s->order, nlist, first);
    for (p = 0; p < nlist && (p < first || t->n < goal); p++) {
        uint32_t list;
        const vivf_list* l;
        if (p < first) {
            list = (uint32_t)s->order[p];
        } else {
            if (p == first)
                for (i = left / 2; i-- > 0;)
                    vivf_order_down(rest, left, i);
            list = (uint32_t)rest[0];
            rest[0] = rest[--left];
            if (left)
                vivf_order_down(rest, left, 0);
        }
        l = &iv->lists[list];
        if (!l->len)
            continue;
        if (l2) {
            bias = dyn_vpq_lut(&iv->pq, s->query, list, s->tmp, s->lut);
        } else {
            if (!have)
                (void)dyn_vpq_lut(&iv->pq, s->query, list, s->tmp, s->lut);
            have = 1;
            bias = (double)s->dist[list];
            if (v->metric == DYN_VEC_COSINE)
                bias = 1.0 + bias;
        }
        vivf_scan(v, f, l, s->lut, bias, t);
    }
}

typedef struct {
    uint32_t* out;
    uint32_t n;
} vivf_collect;

static void vivf_take(void* ud, uint32_t slot)
{
    vivf_collect* c = (vivf_collect*)ud;
    c->out[c->n++] = slot;
}

DYN_MUST_USE static int vivf_exact(const dyn_vec_t* v, const dyn_vec_filter_t* flt, uint32_t card, vivf_top* t)
{
    struct dyn_vivf* iv = v->ivf;
    vivf_scratch* s = &iv->s;
    uint32_t i, l, n, at, m = iv->pq.m, nlist = iv->pq.nlist, *slots, *grouped, *start;
    const uint16_t* where;
    const uint32_t* pos;
    const uint8_t* codes;
    int l2 = v->metric == DYN_VEC_L2, table;
    const float* from = NULL;
    vivf_collect c;
    if (!card)
        return DYN_VEC_OK;
    if (vivf_map_build(v))
        return DYN_VEC_ENOMEM;
    if ((size_t)card * 2 > s->ccap) {
        uint32_t* p = (uint32_t*)(s->cand ? realloc(s->cand, (size_t)card * 2 * sizeof(uint32_t)) : malloc((size_t)card * 2 * sizeof(uint32_t)));
        if (!p)
            return DYN_VEC_ENOMEM;
        s->cand = p;
        s->ccap = (size_t)card * 2;
    }
    slots = s->cand;
    grouped = s->cand + card;
    c.out = slots;
    c.n = 0;
    if (vk_each_allowed(v, flt, card, vivf_take, &c))
        return DYN_VEC_ENOMEM;
    n = c.n;
    start = s->start;
    where = iv->at_list;
    pos = iv->at_pos;
    memset(start, 0, ((size_t)nlist + 1) * sizeof(uint32_t));
    for (i = 0; i < n; i++)
        start[where[slots[i]] + 1]++;
    for (l = 0; l < nlist; l++)
        start[l + 1] += start[l];
    for (i = 0; i < n; i++)
        grouped[start[where[slots[i]]]++] = slots[i];
    table = !l2 && n >= VIVF_DIRECT_MAX;
    if (table)
        (void)dyn_vpq_lut(&iv->pq, s->query, 0, s->tmp, s->lut);
    for (at = 0, l = 0; at < n; l++) {
        uint32_t end = start[l];
        double bias;
        int use;
        if (end == at)
            continue;
        use = l2 ? end - at >= VIVF_DIRECT_MAX : table;
        bias = l2 && use ? dyn_vpq_lut(&iv->pq, s->query, l, s->tmp, s->lut)
                         : dyn_vpq_from(&iv->pq, s->query, l, s->tmp, &from);
        codes = iv->lists[l].code;
        while (!use && end - at >= DYN_VPQ_LANES / 2) {
            const uint8_t* lane[DYN_VPQ_LANES];
            double got[DYN_VPQ_LANES];
            uint32_t k = end - at < DYN_VPQ_LANES ? end - at : DYN_VPQ_LANES;
            for (i = 0; i < DYN_VPQ_LANES; i++)
                lane[i] = codes + (size_t)pos[grouped[at + (i < k ? i : 0)]] * m;
            dyn_vpq_direct_lanes(&iv->pq, from, lane, bias, got);
            for (i = 0; i < k; i++)
                if (got[i] <= vivf_worst(t))
                    vivf_keep(v, t, got[i], grouped[at + i]);
            at += k;
        }
        for (; at < end; at++) {
            uint32_t slot = grouped[at];
            const uint8_t* code = codes + (size_t)pos[slot] * m;
            double d = use ? dyn_vpq_adc(s->lut, m, code, bias) : dyn_vpq_direct(&iv->pq, from, code, bias);
            if (d <= vivf_worst(t))
                vivf_keep(v, t, d, slot);
        }
    }
    return DYN_VEC_OK;
}

DYN_MUST_USE static int vivf_cmp(const void* a, const void* b)
{
    const dyn_vec_hit_t* x = (const dyn_vec_hit_t*)a;
    const dyn_vec_hit_t* y = (const dyn_vec_hit_t*)b;
    return vk_lt(*x, *y) ? -1 : vk_lt(*y, *x) ? 1 : 0;
}

static void vivf_dist4(const dyn_vec_t* v, const float* restrict q, const uint32_t* slot, double* restrict out)
{
    const float* restrict a = vk_vec(v, slot[0]);
    const float* restrict b = vk_vec(v, slot[1]);
    const float* restrict c = vk_vec(v, slot[2]);
    const float* restrict e = vk_vec(v, slot[3]);
    uint32_t i, j, dim = v->dim;
    double s[4] = { 0, 0, 0, 0 };
    if (v->metric == DYN_VEC_L2) {
        for (i = 0; i < dim; i++) {
            double x = (double)q[i];
            double d[4] = { x - (double)a[i], x - (double)b[i], x - (double)c[i], x - (double)e[i] };
            for (j = 0; j < 4; j++) {
                double sq = d[j] * d[j];
                s[j] = s[j] + sq;
            }
        }
    } else {
        for (i = 0; i < dim; i++) {
            double x = (double)q[i];
            double y[4] = { (double)a[i], (double)b[i], (double)c[i], (double)e[i] };
            for (j = 0; j < 4; j++) {
                double p = x * y[j];
                s[j] = s[j] + p;
            }
        }
    }
    for (j = 0; j < 4; j++)
        out[j] = v->metric == DYN_VEC_L2 ? s[j] : v->metric == DYN_VEC_COSINE ? 1.0 - s[j] : -s[j];
}

static void vivf_rerank(const dyn_vec_t* v, const float* q, dyn_vec_hit_t* h, uint32_t n)
{
    uint32_t i, j, slot[4];
    double d[4];
    for (i = 0; i < n; i++) {
        uint32_t at = dyn_vec_find(v, h[i].s);
        __builtin_prefetch(vk_vec(v, at));
        h[i].s = at;
    }
    for (i = 0; n - i >= 4; i += 4) {
        for (j = 0; j < 4; j++)
            slot[j] = (uint32_t)h[i + j].s;
        vivf_dist4(v, q, slot, d);
        for (j = 0; j < 4; j++) {
            h[i + j].d = d[j];
            h[i + j].s = v->ext[slot[j]];
        }
    }
    for (; i < n; i++) {
        uint32_t at = (uint32_t)h[i].s;
        h[i].d = vk_dist(v, q, vk_vec(v, at));
        h[i].s = v->ext[at];
    }
}

static inline uint32_t vivf_floor(uint32_t ef, uint32_t k)
{
    uint64_t least = (uint64_t)k * DYN_VEC_IVF_POOL_PER_K;
    return ef >= least ? ef : least > DYN_VEC_MAX_SIZE ? DYN_VEC_MAX_SIZE : (uint32_t)least;
}

int dyn_vec_ivf_search(dyn_vec_t* v, const float* q, uint32_t k, uint32_t ef, uint32_t nprobe,
    const dyn_vec_filter_t* f, dyn_vec_hit_t* out, uint32_t* nout)
{
    struct dyn_vivf* iv = v->ivf;
    vivf_scratch* s;
    vivf_top t;
    uint32_t i, want, n, reach;
    uint64_t goal, card = 0;
    int rc, exact = 0;
    if (!iv || !nout)
        return DYN_VEC_EARG;
    *nout = 0;
    if (nprobe > DYN_VPQ_MAX_NLIST)
        return DYN_VEC_EARG;
    rc = dyn_vec_check(v, q);
    if (rc)
        return rc;
    if (!iv->pq.cent || !v->live || !k)
        return DYN_VEC_OK;
    s = &iv->s;
    rc = vivf_error(dyn_vpq_prepare(&iv->pq, q, s->query));
    if (rc)
        return rc;
    want = v->keep ? vk_pool(v, vivf_floor(ef, k)) : k;
    reach = v->keep ? want : ef > k ? ef : k;
    if (want > v->live)
        want = v->live;
    if (vk_grow(&s->hits, &s->hcap, want))
        return DYN_VEC_ENOMEM;
    t.h = s->hits;
    t.n = 0;
    t.cap = want;
    goal = v->live < k ? v->live : k;
    if (f) {
        card = dyn_vec_filter_card(f);
        if (card < goal)
            goal = card;
        exact = v->exact_fallback && (card <= reach || card <= v->live / 16);
    }
    if (exact && card < v->live) {
        rc = vivf_exact(v, f, (uint32_t)card, &t);
        if (rc)
            return rc;
    } else {
        vivf_probe(v, f, goal, exact ? iv->pq.nlist : nprobe ? nprobe : iv->nprobe, &t);
    }
    n = t.n;
    if (!v->keep) {
        *nout = n;
        for (i = n; i;)
            out[--i] = vk_maxpop(t.h, &t.n);
        return DYN_VEC_OK;
    }
    vivf_rerank(v, s->query, t.h, n);
    qsort(t.h, n, sizeof(dyn_vec_hit_t), vivf_cmp);
    if (n > k)
        n = k;
    if (n)
        memcpy(out, t.h, (size_t)n * sizeof(dyn_vec_hit_t));
    *nout = n;
    return DYN_VEC_OK;
}

void vk_ivf_meta(const dyn_vec_t* v, uint64_t* words)
{
    const struct dyn_vivf* f = v->ivf;
    words[0] = f->pq.cent != NULL;
    words[1] = f->pq.cent ? f->pq.nlist : f->want;
    words[2] = f->pq.m;
    words[3] = 8;
    words[4] = f->nprobe;
    words[5] = v->pool;
}

void vk_ivf_export(const dyn_vec_t* v, float* cent, float* books)
{
    dyn_vpq_export(&v->ivf->pq, cent, books);
}

const uint32_t* vk_ivf_list(const dyn_vec_t* v, uint32_t list, const uint8_t** code, uint32_t* len)
{
    const vivf_list* l = &v->ivf->lists[list];
    *code = l->code;
    *len = l->len;
    return l->slot;
}

DYN_MUST_USE static int vivf_slots_ok(const uint32_t* len, const uint32_t* slot, uint32_t nlist, uint32_t n,
    uint8_t* seen)
{
    uint64_t total = 0;
    uint32_t i;
    for (i = 0; i < nlist; i++)
        total += len[i];
    if (total != n)
        return 0;
    for (i = 0; i < n; i++) {
        uint32_t s = slot[i];
        if (s >= n || (seen[s >> 3] & (1u << (s & 7))))
            return 0;
        seen[s >> 3] |= (uint8_t)(1u << (s & 7));
    }
    return 1;
}

int vk_ivf_import(dyn_vec_t* v, const dyn_vec_image_t* img, uint32_t nlist, const char** why)
{
    struct dyn_vivf* f = v->ivf;
    const uint32_t* slot = img->list_slot;
    const uint8_t* code = img->list_code;
    vivf_scratch s;
    vivf_list* lists;
    uint8_t* seen;
    uint32_t i, m = f->pq.m;
    int rc, ok;
    seen = (uint8_t*)calloc((size_t)v->n / 8 + 1, 1);
    if (!seen)
        return DYN_VEC_ENOMEM;
    ok = vivf_slots_ok(img->list_len, slot, nlist, v->n, seen);
    free(seen);
    if (!ok) {
        *why = "inverted lists do not hold every slot exactly once";
        return DYN_VEC_ECORRUPT;
    }
    if (vivf_ready(v, nlist, &lists, &s))
        return DYN_VEC_ENOMEM;
    rc = dyn_vpq_import(&f->pq, nlist, img->cent, img->books);
    if (rc) {
        free(lists);
        vivf_scratch_free(&s);
        if (rc != DYN_VPQ_ERANGE)
            return DYN_VEC_ENOMEM;
        *why = "centroid or codeword out of range";
        return DYN_VEC_ECORRUPT;
    }
    f->lists = lists;
    f->s = s;
    for (i = 0; i < nlist; i++) {
        vivf_list* l = &lists[i];
        uint32_t len = img->list_len[i];
        if (!len)
            continue;
        l->slot = (uint32_t*)malloc((size_t)len * sizeof(uint32_t));
        l->borrowed = img->borrow_codes ? 1 : 0;
        l->code = l->borrowed ? (uint8_t*)(uintptr_t)code : (uint8_t*)malloc((size_t)len * m);
        if (!l->slot || !l->code)
            return DYN_VEC_ENOMEM;
        memcpy(l->slot, slot, (size_t)len * sizeof(uint32_t));
        if (!l->borrowed)
            memcpy(l->code, code, (size_t)len * m);
        f->borrows |= l->borrowed;
        l->len = l->cap = len;
        slot += len;
        code += (size_t)len * m;
    }
    return DYN_VEC_OK;
}

int vk_ivf_borrows(const dyn_vec_t* v)
{
    return v->ivf && v->ivf->borrows;
}

void dyn_vec_ivf_shape(const dyn_vec_t* v, uint32_t* nlist, uint32_t* pq_m, uint32_t* nprobe)
{
    const struct dyn_vivf* f = v->ivf;
    *nlist = f->pq.cent ? f->pq.nlist : f->want;
    *pq_m = f->pq.m;
    *nprobe = f->nprobe;
}

uint64_t dyn_vec_ivf_bytes(const dyn_vec_t* v)
{
    const struct dyn_vivf* f = v->ivf;
    uint64_t b, lanes;
    uint32_t l;
    if (!f)
        return 0;
    b = sizeof(*f) + (uint64_t)f->s.hcap * sizeof(dyn_vec_hit_t) + (uint64_t)f->s.ccap * sizeof(uint32_t)
        + (uint64_t)f->at_cap * (sizeof(uint16_t) + sizeof(uint32_t));
    if (!f->pq.cent)
        return b;
    lanes = ((uint64_t)f->pq.nlist + VK_BLOCK - 1) / VK_BLOCK * VK_BLOCK;
    b += (lanes + DYN_VPQ_KSUB) * v->dim * sizeof(float);
    b += (uint64_t)2 * v->dim * sizeof(float) + (uint64_t)f->pq.m * DYN_VPQ_KSUB * sizeof(float)
        + lanes * sizeof(float) + (uint64_t)f->pq.nlist * (sizeof(uint64_t) + sizeof(vivf_list))
        + ((uint64_t)f->pq.nlist + 1) * sizeof(uint32_t);
    for (l = 0; l < f->pq.nlist; l++)
        b += (uint64_t)f->lists[l].cap * (sizeof(uint32_t) + (f->lists[l].borrowed ? 0 : f->pq.m));
    return b;
}
