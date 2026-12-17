/*
 * test_veck_persist.c -- VectorIndex files (src/core/vec/veck-persist.c) for flat, hnsw and ivfpq as a C library.
 * Oracles: a restored index against the saved one (same ids and distance bits, same bytes on repack, same bytes after the
 * same further adds), and forged images with their checksums resealed, each of which must be refused for its reason.
 * ivfpq: an untrained index holds no rows; centroids up to 1e16 and codewords up to 2e16 are accepted; every slot is
 * listed exactly once; mapped list codes are borrowed and copied before the first append.
 * Seeded: DYN_FUZZ_SEED / DYN_FUZZ_ITERS.
 */
#include <float.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../lib/dyn-fuzzkit.h"

static long oom_at, oom_calls;

static int oom_hit(void)
{
    return oom_at && ++oom_calls == oom_at;
}

static void* t_malloc(size_t n)
{
    return oom_hit() ? NULL : malloc(n);
}

static void* t_calloc(size_t n, size_t s)
{
    return oom_hit() ? NULL : calloc(n, s);
}

static void* t_realloc(void* p, size_t n)
{
    return oom_hit() ? NULL : realloc(p, n);
}

#define VKM_SLAB_WORK ((uint64_t)1 << 14)
#define VPQ_SLAB_WORK ((uint64_t)1 << 14)
#define malloc(n) t_malloc(n)
#define calloc(n, s) t_calloc(n, s)
#define realloc(p, n) t_realloc(p, n)
#include "../../src/core/vec/veck-kmeans.c"
#include "../../src/core/vec/veck-pq.c"
#include "../../src/core/vec/veck-ivf.c"
#include "../../src/core/vec/veck.c"
#include "../../src/core/vec/veck-hnsw.c"
#include "../../src/core/vec/veck-quant.c"
#include "../../src/core/vec/veck-persist.c"
#undef malloc
#undef calloc
#undef realloc

#include "../../src/fuzz/veck_persist_model.h"

typedef struct {
    uint32_t kind, metric, dim, quant, rerank, nlist, m, n, exact;
    uint64_t seed;
} cfg_t;

typedef struct {
    uint8_t* b;
    size_t n;
} img_t;

static void* xm(size_t n)
{
    void* p = calloc(n ? n : 1, 1);
    if (!p) {
        printf("test out of memory\n");
        exit(2);
    }
    return p;
}

static float unit_rand(fk_rng_t* r)
{
    return (float)((double)(fk_next(r) >> 11) * 0x1p-53 * 2.0 - 1.0);
}

static void gen(fk_rng_t* r, float* x, size_t cells, uint32_t dim)
{
    size_t i;
    for (i = 0; i < cells; i++)
        x[i] = unit_rand(r) + (i % dim == 0 ? 2.0f : 0.0f);
}

static dyn_vec_params_t params(const cfg_t* c)
{
    dyn_vec_params_t p;
    memset(&p, 0, sizeof p);
    p.dim = c->dim;
    p.metric = c->metric;
    p.kind = c->kind;
    p.M = 4;
    p.efc = 16;
    p.efs = 24;
    p.heuristic = 1;
    p.exact_fallback = (int)c->exact;
    p.seed = c->seed;
    p.quant = c->quant;
    p.rerank = (int)c->rerank;
    p.pool = c->rerank && (c->kind == DYN_VEC_IVFPQ || c->quant != DYN_VEC_F32) ? 2 : 0;
    p.nlist = c->nlist;
    p.pq_m = c->m;
    p.nprobe = 3;
    return p;
}

static int train(dyn_vec_t* v, fk_rng_t* r)
{
    uint32_t n = 300, ns = 0, nlist = 0;
    float *x = (float*)xm((size_t)n * v->dim * sizeof(float)), *sample = NULL;
    dyn_vpq_train_t t;
    int rc;
    gen(r, x, (size_t)n * v->dim, v->dim);
    rc = dyn_vec_ivf_sample(v, x, n, &sample, &ns, &nlist);
    if (!rc) {
        memset(&t, 0, sizeof t);
        t.nlist = nlist;
        t.coarse_niter = 2;
        t.pq_niter = 2;
        t.threads = 1;
        rc = dyn_vec_ivf_train(v, &t, sample, ns);
    }
    free(sample);
    free(x);
    return rc;
}

static void add(dyn_vec_t* v, fk_rng_t* r, uint32_t n, uint64_t base)
{
    float* x = (float*)xm((size_t)(n ? n : 1) * v->dim * sizeof(float));
    uint32_t i;
    gen(r, x, (size_t)n * v->dim, v->dim);
    if (v->kind != DYN_VEC_IVFPQ)
        FK_CHECK(dyn_vec_reserve(v, n) == DYN_VEC_OK && dyn_vec_train(v, x, n) == DYN_VEC_OK, "reserve");
    for (i = 0; i < n; i++)
        FK_CHECK(dyn_vec_add(v, base + i, x + (size_t)i * v->dim) == DYN_VEC_OK, "add %u", i);
    free(x);
}

static void build(dyn_vec_t* v, const cfg_t* c, fk_rng_t* r, int trained)
{
    dyn_vec_params_t p = params(c);
    uint32_t i;
    FK_CHECK(dyn_vec_init(v, &p) == DYN_VEC_OK, "init");
    if (c->kind == DYN_VEC_IVFPQ) {
        if (!trained)
            return;
        FK_CHECK(train(v, r) == DYN_VEC_OK, "train");
    }
    add(v, r, c->n, 100);
    for (i = 0; i < c->n / 5; i++)
        (void)dyn_vec_remove(v, 100 + fk_below(r, c->n));
}

static img_t pack(const dyn_vec_t* v)
{
    dyn_vec_pack_t pk;
    img_t im = { NULL, 0 };
    FK_CHECK(dyn_vec_pack(v, &pk) == DYN_VEC_OK && dyn_persist_w_image(&pk.w, &im.b, &im.n) == 0, "pack");
    dyn_vec_pack_free(&pk);
    return im;
}

static int load(const uint8_t* b, size_t n, int map, dyn_vec_t* v, dyn_persist_r** r, const char** why)
{
    dyn_persist_err e;
    memset(v, 0, sizeof *v);
    *why = NULL;
    *r = NULL;
    if (dyn_persist_from_bytes(b, n, 1, DYN_VEC_PERSIST_TYPE, r, &e)) {
        *why = "persist layer";
        return DYN_VEC_ECORRUPT;
    }
    return dyn_vec_unpack(v, *r, map, why);
}

static int same_img(const img_t* a, const img_t* b)
{
    return a->n == b->n && !memcmp(a->b, b->b, a->n);
}

static void same_results(dyn_vec_t* a, dyn_vec_t* b, fk_rng_t* r, const char* at)
{
    float* q = (float*)xm((size_t)a->dim * sizeof(float));
    dyn_vec_hit_t x[16], y[16];
    uint64_t ids[8];
    dyn_vec_filter_t flt;
    uint32_t i, j, nx, ny, bad = 0;
    memset(&flt, 0, sizeof flt);
    for (i = 0; i < 12; i++) {
        const dyn_vec_filter_t* f = NULL;
        gen(r, q, a->dim, a->dim);
        if (i % 3 == 2) {
            for (j = 0; j < 8; j++)
                ids[j] = 100 + (uint64_t)j * 7 + i;
            flt.ids = ids;
            flt.nids = 8;
            f = &flt;
        }
        FK_CHECK(dyn_vec_search(a, q, 10, 24, f, x, &nx) == DYN_VEC_OK && dyn_vec_search(b, q, 10, 24, f, y, &ny) == DYN_VEC_OK, "%s: search", at);
        bad += nx != ny;
        for (j = 0; j < nx && j < ny; j++)
            bad += x[j].s != y[j].s || memcmp(&x[j].d, &y[j].d, sizeof(double)) != 0;
    }
    FK_CHECK(!bad && a->n == b->n && a->live == b->live, "%s: %u differences (kind %u metric %u)", at, bad, a->kind, a->metric);
    free(q);
}

static cfg_t random_cfg(fk_rng_t* r, uint32_t kind)
{
    cfg_t c;
    memset(&c, 0, sizeof c);
    c.kind = kind;
    c.metric = fk_below(r, 3);
    c.dim = 1 + fk_below(r, 6);
    c.quant = kind == DYN_VEC_IVFPQ ? DYN_VEC_F32 : fk_below(r, 3);
    c.rerank = c.quant == DYN_VEC_F32 && kind != DYN_VEC_IVFPQ ? 1 : fk_below(r, 2);
    c.nlist = kind == DYN_VEC_IVFPQ ? 1 + fk_below(r, 40) : 0;
    c.m = kind == DYN_VEC_IVFPQ ? 1 + fk_below(r, c.dim) : 0;
    c.n = fk_chance(r, 15) ? 0 : 1 + fk_below(r, 200);
    c.exact = fk_below(r, 2);
    c.seed = fk_next(r) >> 12;
    return c;
}

static void test_roundtrip(void)
{
    fk_rng_t r = fk_stream("roundtrip");
    uint32_t it;
    for (it = 0; it < fk_iters(60); it++) {
        cfg_t c = random_cfg(&r, it % 3);
        int trained = c.kind != DYN_VEC_IVFPQ || it % 12 != 2, map = (it / 3) % 2;
        dyn_vec_t v, u;
        dyn_persist_r* rd = NULL;
        img_t a, b;
        const char* why;
        fk_rng_t q1, q2;
        int rc;
        build(&v, &c, &r, trained);
        a = pack(&v);
        rc = load(a.b, a.n, map, &u, &rd, &why);
        FK_CHECK(rc == DYN_VEC_OK, "load rc %d: %s (kind %u metric %u quant %u rerank %u n %u)", rc, why ? why : "-", c.kind, c.metric, c.quant, c.rerank, c.n);
        if (rc == DYN_VEC_OK) {
            b = pack(&u);
            FK_CHECK(same_img(&a, &b), "repack differs (kind %u metric %u)", c.kind, c.metric);
            free(b.b);
            FK_CHECK(!!dyn_vec_borrows(&u) == (map && u.n && (u.keep || u.kind == DYN_VEC_IVFPQ)), "borrows %d map %d n %u keep %u", dyn_vec_borrows(&u), map, u.n, u.keep);
            q1 = r;
            q2 = r;
            same_results(&v, &u, &q1, "loaded");
            if (c.kind == DYN_VEC_IVFPQ && !trained) {
                fk_rng_t t1 = r, t2 = r;
                FK_CHECK(!dyn_vec_ivf_trained(&u) && u.live == 0, "untrained stays untrained");
                FK_CHECK(train(&v, &t1) == DYN_VEC_OK && train(&u, &t2) == DYN_VEC_OK, "train after load");
            }
            q1 = q2;
            {
                uint32_t more = 1 + fk_below(&r, 40);
                add(&v, &q1, more, 5000);
                q1 = q2;
                add(&u, &q1, more, 5000);
            }
            (void)dyn_vec_remove(&v, 5000);
            (void)dyn_vec_remove(&u, 5000);
            q1 = r;
            q2 = r;
            same_results(&v, &u, &q1, "after more adds");
            {
                img_t x = pack(&v), y = pack(&u);
                FK_CHECK(same_img(&x, &y), "files diverge after the same adds (kind %u quant %u)", c.kind, c.quant);
                free(x.b);
                free(y.b);
            }
        }
        dyn_vec_free(&u);
        if (rd)
            dyn_persist_release(rd);
        dyn_vec_free(&v);
        free(a.b);
    }
}

static void test_mapped_file(void)
{
    fk_rng_t r = fk_stream("mapped");
    char path[512];
    const char* dir = getenv("TMPDIR");
    uint32_t pass;
    snprintf(path, sizeof path, "%s/veck-persist-%ld.vec", dir ? dir : ".obj", (long)getpid());
    for (pass = 0; pass < 2; pass++) {
        cfg_t c = random_cfg(&r, DYN_VEC_IVFPQ);
        dyn_vec_t v, u;
        dyn_vec_pack_t pk;
        dyn_persist_save_opt o;
        dyn_persist_err e;
        dyn_persist_r *rd = NULL, *again = NULL;
        const char* why = NULL;
        uint64_t before, after;
        c.rerank = pass;
        c.n = 400;
        c.nlist = 3;
        build(&v, &c, &r, 1);
        memset(&o, 0, sizeof o);
        FK_CHECK(dyn_vec_pack(&v, &pk) == DYN_VEC_OK && dyn_persist_save(&pk.w, path, &o, &e) == 0, "save");
        dyn_vec_pack_free(&pk);
        FK_CHECK(dyn_persist_open(path, DYN_PERSIST_MODE_MMAP, 1, DYN_VEC_PERSIST_TYPE, &rd, &e) == 0, "open");
        FK_CHECK(dyn_vec_unpack(&u, rd, 1, &why) == DYN_VEC_OK, "unpack: %s", why ? why : "-");
        FK_CHECK(dyn_vec_borrows(&u) && u.ivf->lists[0].borrowed && (!pass || u.data_borrowed), "mapped codes are borrowed");
        before = dyn_vec_ivf_bytes(&u);
        FK_CHECK(before < dyn_vec_ivf_bytes(&v), "borrowed codes are not heap bytes");
        add(&u, &r, 200, 9000);
        after = dyn_vec_ivf_bytes(&u);
        FK_CHECK(!u.ivf->lists[0].borrowed && after > before, "an appended list owns its codes");
        {
            fk_rng_t q = r;
            dyn_vec_t w;
            FK_CHECK(dyn_persist_open(path, DYN_PERSIST_MODE_COPY, 1, DYN_VEC_PERSIST_TYPE, &again, &e) == 0, "the file is unchanged");
            FK_CHECK(dyn_vec_unpack(&w, again, 0, &why) == DYN_VEC_OK && !dyn_vec_borrows(&w), "copy load");
            FK_CHECK(before + (uint64_t)w.n * c.m == dyn_vec_ivf_bytes(&w), "mapped %llu copy %llu bytes", (unsigned long long)before, (unsigned long long)dyn_vec_ivf_bytes(&w));
            same_results(&v, &w, &q, "file after appends");
            dyn_vec_free(&w);
        }
        dyn_vec_free(&u);
        dyn_persist_release(rd);
        dyn_persist_release(again);
        dyn_vec_free(&v);
        unlink(path);
    }
}

static void refused(const img_t* a, uint32_t sec, uint64_t at, const void* value, uint32_t width, const char* reason, const char* what)
{
    uint8_t* b = (uint8_t*)xm(a->n);
    vp_sec s;
    dyn_vec_t v;
    dyn_persist_r* r = NULL;
    const char* why = NULL;
    int rc;
    memcpy(b, a->b, a->n);
    FK_CHECK(vp_find(b, a->n, sec, &s) && at + width <= s.len, "%s: no section %u", what, sec);
    memcpy(b + s.off + at, value, width);
    vp_reseal(b, a->n);
    rc = load(b, a->n, 0, &v, &r, &why);
    if (reason)
        FK_CHECK(rc == DYN_VEC_ECORRUPT && why && strstr(why, reason), "%s: rc %d (%s), want '%s'", what, rc, why ? why : "-", reason);
    else
        FK_CHECK(rc == DYN_VEC_OK, "%s: refused (%s)", what, why ? why : "-");
    if (rc == DYN_VEC_OK) {
        float q[8] = { 1, 1, 1, 1, 1, 1, 1, 1 };
        dyn_vec_hit_t out[4];
        uint32_t nout;
        FK_CHECK(dyn_vec_search(&v, q, 4, 8, NULL, out, &nout) == DYN_VEC_OK, "%s: search", what);
        dyn_vec_free(&v);
    }
    if (r)
        dyn_persist_release(r);
    free(b);
}

static void resized(const img_t* a, uint32_t sec, uint64_t drop, uint32_t rename, const char* reason, const char* what)
{
    uint8_t* b = (uint8_t*)xm(a->n);
    vp_sec s;
    dyn_vec_t v;
    dyn_persist_r* r = NULL;
    const char* why = NULL;
    int rc;
    memcpy(b, a->b, a->n);
    FK_CHECK(vp_find(b, a->n, sec, &s) && s.len >= drop, "%s: no section %u", what, sec);
    vp_set64(b + s.entry + 24, s.len - drop);
    if (rename)
        vp_set32(b + s.entry, rename);
    vp_reseal(b, a->n);
    rc = load(b, a->n, 0, &v, &r, &why);
    FK_CHECK(rc == DYN_VEC_ECORRUPT && why && strstr(why, reason), "%s: rc %d (%s), want '%s'", what, rc, why ? why : "-", reason);
    if (rc == DYN_VEC_OK)
        dyn_vec_free(&v);
    if (r)
        dyn_persist_release(r);
    free(b);
}

#define U64(sec, word, val, reason, what)                      \
    do {                                                       \
        uint64_t x_ = (uint64_t)(val);                         \
        refused(&a, sec, (uint64_t)(word) * 8, &x_, 8, reason, what); \
    } while (0)
#define U32(sec, word, val, reason, what)                      \
    do {                                                       \
        uint32_t x_ = (uint32_t)(val);                         \
        refused(&a, sec, (uint64_t)(word) * 4, &x_, 4, reason, what); \
    } while (0)
#define F32(sec, word, val, reason, what)                      \
    do {                                                       \
        float x_ = (val);                                      \
        refused(&a, sec, (uint64_t)(word) * 4, &x_, 4, reason, what); \
    } while (0)

static void test_forged(void)
{
    fk_rng_t r = fk_stream("forged");
    uint32_t rerank;
    for (rerank = 0; rerank < 2; rerank++) {
        cfg_t c;
        dyn_vec_t v;
        img_t a;
        vp_sec s;
        uint32_t slot0, len0;
        const char* meta = "ivfpq metadata";
        const char* par = "model parameter";
        const char* size = "section size";
        const char* once = "exactly once";
        const char* range = "codeword out of range";
        memset(&c, 0, sizeof c);
        c.kind = DYN_VEC_IVFPQ;
        c.metric = DYN_VEC_L2;
        c.dim = 6;
        c.nlist = 5;
        c.m = 3;
        c.n = 90;
        c.rerank = rerank;
        c.seed = 11 + rerank;
        build(&v, &c, &r, 1);
        a = pack(&v);
        refused(&a, 48, 0, a.b + (vp_find(a.b, a.n, 48, &s) ? s.off : 0), 8, NULL, "unchanged image");
        U64(48, 3, 3, "parameter out of range", "kind 3");
        U64(48, 4, 15, meta, "M");
        U64(48, 5, 201, meta, "efc");
        U64(48, 6, 0, "parameter out of range", "efs 0");
        U64(48, 7, (rerank ? 0 : 4) | 1, meta, "heuristic flag");
        U64(48, 7, (rerank ? 0 : 4) | 8, "flags do not fit", "trained flag");
        U64(48, 8, 1, "", "sq8 with ivfpq");
        U64(48, 12, 0, meta, "entry");
        U64(48, 13, 0, meta, "top");
        U64(48, 14, 1, meta, "link words");
        U64(48, 15, 1, "rerank factor", "meta pool");
        U64(56, 0, 2, par, "trained 2");
        U64(56, 1, 0, par, "trained with no lists");
        U64(56, 1, 65537, par, "nlist 65537");
        U64(56, 1, 6, size, "nlist 6");
        U64(56, 2, 0, par, "pq_m 0");
        U64(56, 2, 7, par, "pq_m above dims");
        U64(56, 2, 2, size, "pq_m 2");
        U64(56, 3, 4, par, "pq bits 4");
        U64(56, 4, 0, par, "nprobe 0");
        U64(56, 4, 65537, par, "nprobe 65537");
        U64(56, 4, 65536, NULL, "nprobe 65536");
        U64(56, 5, rerank ? 0 : 1, par, "factor against rerank");
        U64(56, 5, 65, par, "factor 65");
        U64(56, 0, 0, "untrained ivfpq index holds", "untrained with a model and rows");
        F32(57, 0, NAN, range, "NaN centroid");
        F32(57, 29, nextafterf(1e16f, INFINITY), range, "centroid above 1e16");
        F32(57, 29, -1e16f, NULL, "centroid at 1e16");
        F32(58, 7, 2e16f, NULL, "codeword at 2e16");
        F32(58, 256 * 6 - 1, -2e16f, NULL, "last codeword at -2e16");
        F32(58, 256 * 6 - 1, nextafterf(2e16f, INFINITY), range, "codeword above 2e16");
        F32(58, 0, NAN, range, "NaN codeword");
        FK_CHECK(vp_find(a.b, a.n, 59, &s), "list lengths");
        len0 = vp_get32(a.b + s.off);
        FK_CHECK(vp_find(a.b, a.n, 60, &s), "list slots");
        slot0 = vp_get32(a.b + s.off);
        U32(59, 0, len0 + 1, once, "a list one longer");
        {
            uint32_t l, len;
            FK_CHECK(vp_find(a.b, a.n, 59, &s), "list lengths");
            for (l = 0; l < c.nlist && !vp_get32(a.b + s.off + 4 * l); l++)
                ;
            len = vp_get32(a.b + s.off + 4 * l);
            U32(59, l, len - 1, once, "a list one shorter");
        }
        {
            uint8_t* b = (uint8_t*)xm(a.n);
            dyn_vec_t u;
            dyn_persist_r* rd = NULL;
            const char* why = NULL;
            int rc;
            memcpy(b, a.b, a.n);
            FK_CHECK(vp_find(b, a.n, 57, &s), "centroids");
            vp_set32(b + s.entry + 8, 1);
            vp_reseal(b, a.n);
            rc = load(b, a.n, 0, &u, &rd, &why);
            FK_CHECK(rc == DYN_VEC_ECORRUPT && why && strstr(why, "element size"), "centroids as bytes: rc %d (%s)", rc, why ? why : "-");
            if (rc == DYN_VEC_OK)
                dyn_vec_free(&u);
            if (rd)
                dyn_persist_release(rd);
            free(b);
        }
        U32(59, 4, 0xFFFFFFFFu, once, "a huge list");
        U32(60, 1, slot0, once, "a slot listed twice");
        U32(60, 0, 90, once, "a slot equal to n");
        U32(60, 5, 0xFFFFFFFFu, once, "a huge slot");
        U32(61, 0, 0xFFFFFFFFu, NULL, "any code byte is a codeword");
        if (rerank) {
            F32(49, 3, nextafterf(1e16f, INFINITY), "out of the ivfpq range", "stored value above 1e16");
            F32(49, 3, NAN, "NaN or Infinity", "stored NaN");
            F32(49, 3, 1e16f, NULL, "stored value at 1e16");
            U64(48, 3, 0, "ivfpq sections on another", "a flat file with ivfpq sections");
        }
        resized(&a, 56, 8, 0, "model metadata is missing", "short ivf metadata");
        resized(&a, 56, 0, 99, "model metadata is missing", "no ivf metadata");
        resized(&a, 57, 4, 0, size, "short centroids");
        resized(&a, 57, 0, 99, size, "no centroids");
        resized(&a, 58, 4, 0, size, "short codebooks");
        resized(&a, 59, 4, 0, size, "short list lengths");
        resized(&a, 60, 4, 0, size, "short slot lists");
        resized(&a, 61, 1, 0, size, "short code lists");
        resized(&a, 61, 0, 99, size, "no code lists");
        dyn_vec_free(&v);
        free(a.b);
    }
    {
        cfg_t c;
        dyn_vec_t v;
        img_t a;
        memset(&c, 0, sizeof c);
        c.kind = DYN_VEC_IVFPQ;
        c.dim = 4;
        c.nlist = 3;
        c.m = 2;
        c.rerank = 1;
        build(&v, &c, &r, 1);
        a = pack(&v);
        refused(&a, 56, 8, a.b + 0, 0, NULL, "trained and empty");
        U64(56, 0, 0, "untrained ivfpq index holds", "untrained with a model and no rows");
        dyn_vec_free(&v);
        free(a.b);
        memset(&c, 0, sizeof c);
        c.kind = DYN_VEC_IVFPQ;
        c.dim = 4;
        c.nlist = 0;
        c.m = 2;
        c.rerank = 1;
        build(&v, &c, &r, 0);
        a = pack(&v);
        U64(48, 10, 1, "section size", "untrained with a slot");
        U64(56, 0, 1, "model parameter", "trained without a model, no lists");
        U64(56, 1, 65537, "model parameter", "untrained nlist 65537");
        U64(56, 1, 65536, NULL, "untrained nlist 65536");
        dyn_vec_free(&v);
        free(a.b);
        c.kind = DYN_VEC_FLAT;
        c.quant = DYN_VEC_SQ8;
        c.m = 0;
        c.n = 20;
        build(&v, &c, &r, 0);
        a = pack(&v);
        {
            double big = -4.5 * (double)FLT_MAX, fits = -3.5 * (double)FLT_MAX;
            refused(&a, 54, 0, &big, 8, "sq8 range", "sq8 low bound beyond float");
            refused(&a, 54, 0, &fits, 8, NULL, "sq8 low bound within the limit");
        }
        dyn_vec_free(&v);
        free(a.b);
    }
}

static void test_oom(void)
{
    fk_rng_t r = fk_stream("oom");
    uint32_t kind, map;
    for (kind = 0; kind < 3; kind++)
        for (map = 0; map < 2; map++) {
            cfg_t c = random_cfg(&r, kind);
            dyn_vec_t v, u;
            dyn_vec_pack_t pk;
            dyn_persist_r* rd = NULL;
            dyn_persist_err e;
            const char* why;
            img_t a;
            long at, np = 0, nu = 0;
            int rc = -1;
            c.n = 70;
            c.nlist = kind == 2 ? 4 : 0;
            build(&v, &c, &r, 1);
            a = pack(&v);
            for (at = 1; at < 50; at++) {
                oom_calls = 0;
                oom_at = at;
                rc = dyn_vec_pack(&v, &pk);
                oom_at = 0;
                dyn_vec_pack_free(&pk);
                if (rc == DYN_VEC_OK)
                    break;
                FK_CHECK(rc == DYN_VEC_ENOMEM, "pack allocation %ld: rc %d", at, rc);
                np++;
            }
            FK_CHECK(rc == DYN_VEC_OK && np == (kind == 2 ? 2 : 0), "pack: %ld allocation points", np);
            FK_CHECK(dyn_persist_from_bytes(a.b, a.n, 1, DYN_VEC_PERSIST_TYPE, &rd, &e) == 0, "open");
            for (at = 1; at < 200; at++) {
                oom_calls = 0;
                oom_at = at;
                rc = dyn_vec_unpack(&u, rd, (int)map, &why);
                oom_at = 0;
                if (rc == DYN_VEC_OK)
                    break;
                FK_CHECK(rc == DYN_VEC_ENOMEM && !why && !u.n && !u.ext, "unpack allocation %ld: rc %d (%s)", at, rc, why ? why : "-");
                nu++;
            }
            FK_CHECK(rc == DYN_VEC_OK && nu > (kind == 2 ? 14 : 3), "unpack kind %u: %ld allocation points, rc %d", kind, nu, rc);
            dyn_vec_free(&u);
            dyn_persist_release(rd);
            dyn_vec_free(&v);
            free(a.b);
        }
}

int main(void)
{
    fk_init("test_veck_persist");
    if (fk_only("roundtrip"))
        test_roundtrip();
    if (fk_only("mapped"))
        test_mapped_file();
    if (fk_only("forged"))
        test_forged();
    if (fk_only("oom"))
        test_oom();
    return fk_done("test_veck_persist");
}
