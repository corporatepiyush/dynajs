#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "veck_persist_model.h"
#include "../core/dyn-prng.h"
#include "../core/vec/veck-ivf.h"
#include "../core/vec/veck-persist.h"

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

#define FZ_DIM 4u
#define FZ_NS 256u
#define FZ_ROWS 8u
#define FZ_MAX_K 24u
#define FZ_MAX_DIM 4096u
#define FZ_CACHE 4096u

typedef struct {
    const uint8_t* p;
    size_t n, at;
} fz_in;

static unsigned fz_byte(fz_in* in)
{
    return in->at < in->n ? in->p[in->at++] : 0;
}

static float fz_value(fz_in* in, unsigned mode)
{
    unsigned b = fz_byte(in);
    if (mode == 1)
        return (float)((int)(b % 3) - 1);
    if (mode == 2 && b > 200)
        return (float)((int)b - 228) * 3e14f;
    return (float)(int8_t)b / 16.0f;
}

static void fz_rows(const dyn_vec_t* v, fz_in* in, float* x, uint32_t n, unsigned mode)
{
    uint32_t i, j;
    for (i = 0; i < n; i++) {
        for (j = 0; j < v->dim; j++)
            x[i * v->dim + j] = fz_value(in, mode);
        if (v->metric == DYN_VEC_COSINE && x[i * v->dim] == 0)
            x[i * v->dim] = 0.5f;
    }
}

static void fz_add(dyn_vec_t* v, uint64_t base, const float* x, uint32_t n)
{
    uint32_t i;
    if (v->kind != DYN_VEC_IVFPQ && (dyn_vec_reserve(v, n) || dyn_vec_train(v, x, n)))
        abort();
    for (i = 0; i < n; i++) {
        int rc = dyn_vec_add(v, base + i, x + i * v->dim);
        if (rc != DYN_VEC_OK && rc != DYN_VEC_EDUP)
            abort();
    }
}

static void fz_train(dyn_vec_t* v, uint64_t seed)
{
    static float x[FZ_NS * FZ_DIM];
    float* sample = NULL;
    uint32_t i, ns = 0, nlist = 0;
    dyn_vpq_train_t t;
    for (i = 0; i < FZ_NS * v->dim; i++)
        x[i] = (float)((int)(dyn_splitmix64(&seed) % 257) - 128) / 32.0f + (i % v->dim ? 0.0f : 9.0f);
    if (dyn_vec_ivf_sample(v, x, FZ_NS, &sample, &ns, &nlist))
        abort();
    memset(&t, 0, sizeof t);
    t.nlist = nlist;
    t.coarse_niter = 1;
    t.pq_niter = 1;
    t.threads = 1;
    if (dyn_vec_ivf_train(v, &t, sample, ns))
        abort();
    free(sample);
}

static void fz_pack(const dyn_vec_t* v, uint8_t** b, size_t* n)
{
    dyn_vec_pack_t pk;
    if (dyn_vec_pack(v, &pk) || dyn_persist_w_image(&pk.w, b, n))
        abort();
    dyn_vec_pack_free(&pk);
}

static void fz_trained(dyn_vec_t* v, const dyn_vec_params_t* p)
{
    static struct {
        dyn_vec_params_t p;
        uint8_t* b;
        size_t n;
    } cache[FZ_CACHE];
    const uint8_t* raw = (const uint8_t*)p;
    uint32_t i, h = 2166136261u;
    for (i = 0; i < sizeof *p; i++)
        h = (h ^ raw[i]) * 16777619u;
    h %= FZ_CACHE;
    if (cache[h].b && !memcmp(&cache[h].p, p, sizeof *p)) {
        dyn_persist_r* r = NULL;
        dyn_persist_err e;
        const char* why = NULL;
        uint8_t* c = NULL;
        size_t cn = 0;
        dyn_vec_free(v);
        if (dyn_persist_from_bytes(cache[h].b, cache[h].n, 1, DYN_VEC_PERSIST_TYPE, &r, &e)
            || dyn_vec_unpack(v, r, 0, &why))
            abort();
        dyn_persist_release(r);
        fz_pack(v, &c, &cn);
        if (cn != cache[h].n || memcmp(c, cache[h].b, cn))
            abort();
        free(c);
        return;
    }
    fz_train(v, p->seed);
    free(cache[h].b);
    memcpy(&cache[h].p, p, sizeof *p);
    fz_pack(v, &cache[h].b, &cache[h].n);
}

static int fz_remove(dyn_vec_t* v, uint64_t id)
{
    int had = dyn_vec_find(v, id) != DYN_VEC_NONE;
    int did = dyn_vec_remove(v, id);
    if (did != had || dyn_vec_find(v, id) != DYN_VEC_NONE)
        abort();
    return did;
}

static void fz_check_index(dyn_vec_t* v)
{
    uint32_t i, live = 0;
    for (i = 0; i < v->n; i++)
        if (!v->dead[i]) {
            live++;
            if (dyn_vec_find(v, v->ext[i]) != i)
                abort();
        }
    if (live != v->live)
        abort();
}

static uint32_t fz_search(dyn_vec_t* v, const float* q, uint32_t k, uint32_t ef, const dyn_vec_filter_t* f,
    dyn_vec_hit_t* out)
{
    uint32_t n = 777, i, j;
    int rc = dyn_vec_search(v, q, k, ef, f, out, &n);
    if (rc != DYN_VEC_OK && rc != dyn_vec_check(v, q))
        abort();
    if (rc)
        return 0;
    if (n > k || n > v->live)
        abort();
    for (i = 0; i < n; i++) {
        if (isnan(out[i].d) || dyn_vec_find(v, out[i].s) == DYN_VEC_NONE)
            abort();
        if (i && (out[i - 1].d > out[i].d || (out[i - 1].d == out[i].d && out[i - 1].s >= out[i].s)))
            abort();
        for (j = 0; j < i; j++)
            if (out[j].s == out[i].s)
                abort();
        if (f && f->ids) {
            for (j = 0; j < f->nids && f->ids[j] != out[i].s; j++)
                ;
            if (j == f->nids)
                abort();
        }
    }
    return n;
}

static float* fz_floats(size_t n)
{
    float* x = (float*)malloc(n * sizeof(float));
    if (!x)
        abort();
    return x;
}

static void fz_queries(dyn_vec_t* a, dyn_vec_t* b, fz_in* in)
{
    float* q = fz_floats(a->dim);
    dyn_vec_hit_t x[FZ_MAX_K], y[FZ_MAX_K];
    uint64_t ids[5];
    dyn_vec_filter_t f;
    uint32_t round, j, k, ef, nx, ny;
    memset(&f, 0, sizeof f);
    for (round = 0; round < 3; round++) {
        k = 1 + fz_byte(in) % FZ_MAX_K;
        ef = 1 + fz_byte(in) % 40;
        fz_rows(a, in, q, 1, fz_byte(in) % 3);
        for (j = 0; j < 5; j++)
            ids[j] = (uint64_t)j * (1 + round * 3);
        f.ids = ids;
        f.nids = 5;
        nx = fz_search(a, q, k, ef, round == 2 ? &f : NULL, x);
        if (!b)
            continue;
        ny = fz_search(b, q, k, ef, round == 2 ? &f : NULL, y);
        if (nx != ny)
            abort();
        for (j = 0; j < nx; j++)
            if (x[j].s != y[j].s || memcmp(&x[j].d, &y[j].d, sizeof(double)))
                abort();
    }
    free(q);
}

static uint64_t fz_interesting(fz_in* in, uint32_t n, uint32_t nlist, uint32_t dim)
{
    static const uint32_t bits[] = { 0x7F800000u, 0x7FC00000u, 0x5A0E1BCAu, 0x5A0E1BCBu, 0x5A8E1BCAu, 0x5A8E1BCBu,
        0xDA8E1BCAu, 0x7F7FFFFFu };
    unsigned pick = fz_byte(in) % 20;
    switch (pick) {
    case 0:
        return 0;
    case 1:
        return 1;
    case 2:
        return n;
    case 3:
        return (uint64_t)n - 1;
    case 4:
        return (uint64_t)n + 1;
    case 5:
        return nlist;
    case 6:
        return (uint64_t)nlist + 1;
    case 7:
        return dim;
    case 8:
        return (uint64_t)dim + 1;
    case 9:
        return 0xFFFFFFFFu;
    case 10:
        return 65537;
    case 11:
        return UINT64_MAX;
    default:
        return bits[pick - 12];
    }
}

static void fz_forge(uint8_t* b, size_t n, fz_in* in, uint32_t rows, uint32_t nlist, uint32_t dim)
{
    uint32_t i, edits = 1 + fz_byte(in) % 4;
    for (i = 0; i < edits; i++) {
        unsigned how = fz_byte(in);
        uint32_t count = vp_count(b, n), width = how % 3 == 0 ? 1 : how % 3 == 1 ? 4 : 8;
        vp_sec s;
        uint64_t value, at;
        if (!count)
            return;
        if (!vp_at(b, n, fz_byte(in) % count, &s))
            continue;
        at = fz_byte(in);
        at |= (uint64_t)fz_byte(in) << 8;
        value = how & 8 ? fz_interesting(in, rows, nlist, dim) : (uint64_t)fz_byte(in) * 0x0101010101010101ull;
        if (how >= 232) {
            uint64_t len = how & 1 ? s.len - (s.len < value % 9 ? s.len : value % 9) : s.len + value % 9;
            vp_set64(b + s.entry + 24, len);
        } else if (how >= 216) {
            vp_set32(b + s.entry, 48 + (uint32_t)(value % 16));
        } else if (how >= 208) {
            vp_set64(b + VP_HEAD + 32 + 8 * (at % 10), value);
        } else if (s.len >= width) {
            at = (at % (s.len / width)) * width;
            memcpy(b + s.off + at, &value, width);
        }
    }
}

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    fz_in in = { data, size, 0 };
    dyn_vec_params_t p;
    dyn_vec_t v, u;
    dyn_persist_r* r = NULL;
    dyn_persist_err e;
    const char* why = NULL;
    uint8_t *a = NULL, *b = NULL;
    size_t an = 0, bn = 0;
    float x[FZ_ROWS * FZ_DIM], *y = NULL;
    unsigned flags, mode, ops, op;
    uint32_t n, nlist = 0;
    uint64_t next = 0;
    int forge, map, rc, gone;
    if (size < 6)
        return 0;
    memset(&p, 0, sizeof p);
    p.kind = fz_byte(&in) % 3;
    p.metric = fz_byte(&in) % 3;
    p.dim = 1 + fz_byte(&in) % FZ_DIM;
    flags = fz_byte(&in);
    p.quant = p.kind == DYN_VEC_IVFPQ ? DYN_VEC_F32 : (flags & 3) % 3;
    p.rerank = (flags >> 2) & 1;
    if (p.quant == DYN_VEC_F32 && p.kind != DYN_VEC_IVFPQ)
        p.rerank = 1;
    p.exact_fallback = (flags >> 3) & 1;
    p.heuristic = 1;
    forge = (flags >> 4) & 1;
    map = (flags >> 5) & 1;
    p.M = 2 + fz_byte(&in) % 4;
    p.efc = 8;
    p.efs = 8;
    p.pool = p.rerank && (p.kind == DYN_VEC_IVFPQ || p.quant != DYN_VEC_F32) ? 1 + p.M % 3 : 0;
    p.seed = p.M;
    if (p.kind == DYN_VEC_IVFPQ) {
        unsigned c = fz_byte(&in);
        p.nlist = 1 + c % 6;
        p.pq_m = 1 + (c >> 3) % p.dim;
        p.nprobe = 1 + c % 4;
        p.M = 2;
        p.seed = 1 + (flags >> 7);
        nlist = p.nlist;
    }
    if (dyn_vec_init(&v, &p))
        abort();
    if (p.kind == DYN_VEC_IVFPQ && !(flags & 64))
        fz_trained(&v, &p);
    ops = fz_byte(&in) % 7;
    for (op = 0; op < ops; op++) {
        unsigned what = fz_byte(&in);
        if (what % 4 == 0) {
            gone = fz_remove(&v, fz_byte(&in) % (next + 1));
        } else if (p.kind != DYN_VEC_IVFPQ || dyn_vec_ivf_trained(&v)) {
            n = 1 + (what >> 2) % FZ_ROWS;
            mode = fz_byte(&in) % 3;
            fz_rows(&v, &in, x, n, mode);
            fz_add(&v, next, x, n);
            next += n;
        }
    }
    fz_pack(&v, &a, &an);
    if (forge) {
        fz_forge(a, an, &in, v.n, nlist, v.dim);
        vp_reseal(a, an);
    }
    memset(&u, 0, sizeof u);
    if (dyn_persist_from_bytes(a, an, 1, DYN_VEC_PERSIST_TYPE, &r, &e)) {
        if (!forge)
            abort();
        goto done;
    }
    rc = dyn_vec_unpack(&u, r, map, &why);
    if (rc) {
        if (!forge || rc != DYN_VEC_ECORRUPT || !why || u.n || u.ext || u.ivf)
            abort();
        goto done;
    }
    fz_check_index(&u);
    if (u.dim > FZ_MAX_DIM)
        goto done;
    if (!forge) {
        fz_pack(&u, &b, &bn);
        if (bn != an || memcmp(a, b, an))
            abort();
        free(b);
        fz_queries(&v, &u, &in);
    } else {
        fz_queries(&u, NULL, &in);
    }
    n = 1 + fz_byte(&in) % FZ_ROWS;
    y = fz_floats((size_t)FZ_ROWS * u.dim);
    fz_rows(&u, &in, y, n, fz_byte(&in) % 3);
    if (u.kind != DYN_VEC_IVFPQ || dyn_vec_ivf_trained(&u)) {
        if (!forge)
            fz_add(&v, 1000, y, n);
        fz_add(&u, 1000, y, n);
    }
    gone = fz_remove(&u, 1000);
    if (!forge && fz_remove(&v, 1000) != gone)
        abort();
    fz_check_index(&u);
    fz_queries(&u, forge ? NULL : &v, &in);
    fz_pack(&u, &b, &bn);
    if (!forge) {
        uint8_t* c = NULL;
        size_t cn = 0;
        fz_pack(&v, &c, &cn);
        if (cn != bn || memcmp(b, c, bn))
            abort();
        free(c);
    }
    {
        dyn_vec_t w;
        dyn_persist_r* r2 = NULL;
        uint8_t* c = NULL;
        size_t cn = 0;
        if (dyn_persist_from_bytes(b, bn, 1, DYN_VEC_PERSIST_TYPE, &r2, &e) || dyn_vec_unpack(&w, r2, 0, &why))
            abort();
        fz_pack(&w, &c, &cn);
        if (cn != bn || memcmp(b, c, bn))
            abort();
        free(c);
        dyn_vec_free(&w);
        dyn_persist_release(r2);
    }
    free(b);
done:
    free(y);
    dyn_vec_free(&u);
    if (r)
        dyn_persist_release(r);
    dyn_vec_free(&v);
    free(a);
    return 0;
}
