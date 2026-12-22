/*
 * test_veck_ivf.c -- IVF-PQ index (src/core/vec/veck-ivf.c behind veck.c) as a C library.
 * Oracles: the independent index in src/fuzz/veck_ivf_model.h (same ids and distance bits for any add/remove/search
 * sequence), a flat dyn_vec_t (nprobe = nlist with a full rerank pool is exact search) and the distance to the decoded
 * vector. The .c files are included so every malloc, calloc and realloc can be refused in turn.
 * Probing continues past nprobe until k rows are admitted, so a search returns min(k, matching) rows.
 * With exact_fallback a selective filter scans its ids through the position table: bit-equal to probing every list.
 * Seeded: DYN_FUZZ_SEED / DYN_FUZZ_ITERS.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../lib/dyn-fuzzkit.h"

static long oom_at, oom_calls;
static unsigned t_direct = 32;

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
#define VIVF_CHUNK 64u
#define VIVF_DIRECT_MAX t_direct
#define malloc(n) t_malloc(n)
#define calloc(n, s) t_calloc(n, s)
#define realloc(p, n) t_realloc(p, n)
#include "../../src/core/vec/veck-kmeans.c"
#include "../../src/core/vec/veck-pq.c"
#include "../../src/core/vec/veck-ivf.c"
#include "../../src/core/vec/veck.c"
#include "../../src/core/vec/veck-hnsw.c"
#include "../../src/core/vec/veck-quant.c"
#undef malloc
#undef calloc
#undef realloc

#include "../../src/fuzz/veck_ivf_model.h"

#define NIT 2u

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

static void gen(fk_rng_t* r, float* x, uint32_t n, uint32_t dim, uint32_t metric, int kind)
{
    size_t i;
    uint32_t row, j;
    for (i = 0; i < (size_t)n * dim; i++) {
        if (kind == 1)
            x[i] = (float)((int)fk_below(r, 3) - 1);
        else if (kind == 2)
            x[i] = unit_rand(r) * 1e16f;
        else if (kind == 3)
            x[i] = unit_rand(r) * 1e-20f;
        else
            x[i] = unit_rand(r);
    }
    for (row = 0; metric == DYN_VEC_COSINE && row < n; row++) {
        int any = 0;
        for (j = 0; j < dim; j++)
            any |= x[(size_t)row * dim + j] != 0;
        if (!any)
            x[(size_t)row * dim] = 1.0f;
    }
}

typedef struct {
    uint32_t dim, metric, m, nlist, rerank, factor, n, nprobe, exact;
    uint64_t seed;
    int kind;
} cfg_t;

static dyn_vec_params_t params(const cfg_t* c, uint32_t kind)
{
    dyn_vec_params_t p;
    memset(&p, 0, sizeof p);
    p.dim = c->dim;
    p.metric = c->metric;
    p.kind = kind;
    p.M = 4;
    p.efc = 16;
    p.efs = 16;
    p.seed = c->seed;
    p.quant = DYN_VEC_F32;
    if (kind == DYN_VEC_IVFPQ) {
        p.rerank = (int)c->rerank;
        p.pool = c->rerank ? c->factor : 0;
        p.nlist = c->nlist;
        p.pq_m = c->m;
        p.nprobe = c->nprobe;
        p.exact_fallback = (int)c->exact;
    }
    return p;
}

typedef struct {
    int calls, stop;
} poll_t;

static int poll_fn(void* ud)
{
    poll_t* s = (poll_t*)ud;
    return ++s->calls == s->stop;
}

static dyn_vpq_train_t train_params(uint32_t nlist, unsigned threads, poll_t* s)
{
    dyn_vpq_train_t t;
    memset(&t, 0, sizeof t);
    t.nlist = nlist;
    t.coarse_niter = NIT;
    t.pq_niter = NIT;
    t.threads = threads;
    t.poll = s ? poll_fn : NULL;
    t.ud = s;
    return t;
}

static int train_index(dyn_vec_t* v, const float* x, uint32_t n, unsigned threads, poll_t* s)
{
    float* sample = NULL;
    uint32_t ns = 0, nlist = 0;
    dyn_vpq_train_t t;
    int rc = dyn_vec_ivf_sample(v, x, n, &sample, &ns, &nlist);
    if (rc)
        return rc;
    t = train_params(nlist, threads, s);
    rc = dyn_vec_ivf_train(v, &t, sample, ns);
    free(sample);
    return rc;
}

typedef struct {
    dyn_vec_t v;
    vivf_ref_t ref;
    float* x;
    cfg_t c;
} fix_t;

static void fix_make(fix_t* f, fk_rng_t* r, cfg_t c)
{
    dyn_vec_params_t p = params(&c, DYN_VEC_IVFPQ);
    int rc;
    memset(f, 0, sizeof *f);
    f->c = c;
    f->x = (float*)xm((size_t)c.n * c.dim * sizeof(float));
    gen(r, f->x, c.n, c.dim, c.metric, c.kind);
    FK_CHECK(dyn_vec_init(&f->v, &p) == DYN_VEC_OK, "init dim %u m %u nlist %u", c.dim, c.m, c.nlist);
    rc = train_index(&f->v, f->x, c.n, 1, NULL);
    FK_CHECK(rc == DYN_VEC_OK && dyn_vec_ivf_trained(&f->v), "train rc %d (dim %u m %u nlist %u n %u)", rc, c.dim, c.m, c.nlist, c.n);
    FK_CHECK(f->v.ivf->pq.nlist == (c.nlist ? c.nlist : dyn_vpq_default_nlist(c.n)) && f->v.ivf->pq.m == (c.m ? c.m : (c.dim + 3) / 4),
        "%u lists and %u code bytes for nlist %u, m %u", f->v.ivf->pq.nlist, f->v.ivf->pq.m, c.nlist, c.m);
    f->ref.rerank = (int)c.rerank;
    f->ref.factor = c.factor ? c.factor : 1;
    f->ref.exact = (int)c.exact;
    vivf_ref_train(&f->ref, c.dim, c.metric, f->v.ivf->pq.m, f->v.ivf->pq.nlist, NIT, NIT, c.seed, f->x, c.n);
    FK_CHECK(vpq_ref_same_model(&f->ref.pq, &f->v.ivf->pq), "model differs from the reference (dim %u m %u nlist %u metric %u)", c.dim, c.m, c.nlist, c.metric);
}

static void fix_free(fix_t* f)
{
    dyn_vec_free(&f->v);
    vivf_ref_free(&f->ref);
    free(f->x);
}

static void check_lists(const dyn_vec_t* v, const char* at)
{
    const struct dyn_vivf* f = v->ivf;
    uint8_t* seen = (uint8_t*)xm(v->n);
    uint32_t l, i, total = 0, live = 0, bad = 0;
    for (l = 0; l < f->pq.nlist; l++) {
        const vivf_list* L = &f->lists[l];
        bad |= L->len > L->cap;
        for (i = 0; i < L->len; i++) {
            uint32_t s = L->slot[i];
            bad |= s >= v->n || seen[s]++;
        }
        total += L->len;
    }
    for (i = 0; i < v->n; i++) {
        live += !v->dead[i];
        if (!v->dead[i])
            bad |= dyn_vec_find(v, v->ext[i]) != i;
    }
    FK_CHECK(!bad && total == v->n && live == v->live, "%s: lists broken (total %u n %u live %u/%u)", at, total, v->n, live, v->live);
    free(seen);
}

static void check_search(fix_t* f, const float* q, uint32_t k, uint32_t ef, uint32_t nprobe,
    const dyn_vec_filter_t* flt, const uint64_t* allowed, uint32_t nallowed, const char* at)
{
    dyn_vec_hit_t* out = (dyn_vec_hit_t*)xm((size_t)(k ? k : 1) * sizeof(*out));
    uint64_t* ids = (uint64_t*)xm((size_t)(k ? k : 1) * sizeof(uint64_t));
    double* dist = (double*)xm((size_t)(k ? k : 1) * sizeof(double));
    uint32_t nout = 99999, want, i, bad = 0;
    uint32_t np = nprobe ? nprobe : f->v.ivf->nprobe;
    int rc = dyn_vec_ivf_search(&f->v, q, k, ef, nprobe, flt, out, &nout);
    FK_CHECK(rc == DYN_VEC_OK, "%s: search rc %d", at, rc);
    want = vivf_ref_search(&f->ref, q, k, ef, np, allowed, nallowed, ids, dist);
    FK_CHECK(nout == want, "%s: %u results, model %u (k %u ef %u nprobe %u live %u rerank %u metric %u)", at, nout, want, k, ef, np, f->v.live, f->c.rerank, f->c.metric);
    for (i = 0; !rc && i < nout && i < want; i++)
        bad += out[i].s != ids[i] || memcmp(&out[i].d, &dist[i], sizeof(double)) != 0;
    FK_CHECK(!bad, "%s: %u of %u results differ from the model (dim %u m %u nlist %u metric %u rerank %u factor %u k %u ef %u nprobe %u)", at, bad, nout,
        f->c.dim, f->v.ivf->pq.m, f->v.ivf->pq.nlist, f->c.metric, f->c.rerank, f->c.factor, k, ef, np);
    free(out);
    free(ids);
    free(dist);
}

static uint64_t pick_id(fk_rng_t* r, uint32_t space)
{
    uint64_t id = fk_below(r, space);
    return fk_chance(r, 10) ? ((uint64_t)1 << 40) + id : id;
}

static int u64_cmp(const void* a, const void* b)
{
    uint64_t x = *(const uint64_t*)a, y = *(const uint64_t*)b;
    return x < y ? -1 : x > y;
}

static void random_search(fix_t* f, fk_rng_t* r, uint32_t space, const char* at)
{
    float* q = (float*)xm((size_t)f->c.dim * sizeof(float));
    uint32_t k = fk_chance(r, 5) ? 0 : 1 + fk_below(r, fk_chance(r, 15) ? 200 : 12);
    uint32_t ef = fk_below(r, 40), nprobe = fk_chance(r, 20) ? 0 : 1 + fk_below(r, f->v.ivf->pq.nlist + 2);
    uint32_t kind = fk_below(r, 5), i, na = 0;
    uint64_t allowed[96];
    dyn_vec_filter_t flt;
    dyn_bitset_t bits;
    dyn_roar_t roar;
    memset(&flt, 0, sizeof flt);
    memset(&roar, 0, sizeof roar);
    dyn_bitset_init(&bits);
    if (f->c.n && fk_chance(r, 25))
        memcpy(q, f->x + (size_t)fk_below(r, f->c.n) * f->c.dim, (size_t)f->c.dim * sizeof(float));
    else
        gen(r, q, 1, f->c.dim, f->c.metric, f->c.kind);
    if (kind >= 2) {
        uint32_t want = fk_below(r, 96), idx[96];
        for (i = 0; i < want; i++)
            allowed[i] = kind == 2 ? pick_id(r, space) : fk_below(r, space);
        qsort(allowed, want, sizeof(uint64_t), u64_cmp);
        for (i = 0; i < want; i++)
            if (!na || allowed[na - 1] != allowed[i])
                allowed[na++] = allowed[i];
        for (i = 0; i < na; i++)
            idx[i] = (uint32_t)allowed[i];
        if (kind == 2) {
            flt.ids = allowed;
            flt.nids = na;
        } else if (kind == 3) {
            for (i = 0; i < na; i++)
                FK_CHECK(dyn_roar_add(&roar, idx[i]) >= 0, "roaring add");
            flt.roar = &roar;
        } else {
            FK_CHECK(!na || dyn_bitset_set_many(&bits, idx, na) >= 0, "bitset set");
            flt.bits = &bits;
        }
    }
    check_search(f, q, k, ef, nprobe, kind >= 2 ? &flt : NULL, kind >= 2 ? allowed : NULL, na, at);
    dyn_bitset_free(&bits);
    dyn_roar_clear(&roar);
    free(q);
}

typedef struct {
    uint32_t n, live, *len;
    uint64_t* ids;
    uint8_t* codes;
    uint32_t nlist, m;
} snap_t;

static snap_t snap_take(const dyn_vec_t* v)
{
    const struct dyn_vivf* f = v->ivf;
    snap_t s;
    uint32_t l;
    size_t at = 0;
    s.n = v->n;
    s.live = v->live;
    s.nlist = f->pq.nlist;
    s.m = f->pq.m;
    s.len = (uint32_t*)xm((size_t)s.nlist * sizeof(uint32_t));
    s.codes = (uint8_t*)xm((size_t)v->n * s.m);
    s.ids = (uint64_t*)xm((size_t)v->n * sizeof(uint64_t));
    for (l = 0; l < s.nlist; l++) {
        const vivf_list* L = &f->lists[l];
        uint32_t i;
        s.len[l] = L->len;
        for (i = 0; i < L->len; i++, at++) {
            s.ids[at] = v->ext[L->slot[i]];
            memcpy(s.codes + at * s.m, L->code + (size_t)i * s.m, s.m);
        }
    }
    return s;
}

static int snap_same(const snap_t* a, const snap_t* b)
{
    return a->n == b->n && a->live == b->live && a->nlist == b->nlist && a->m == b->m
        && !memcmp(a->len, b->len, (size_t)a->nlist * sizeof(uint32_t))
        && !memcmp(a->ids, b->ids, (size_t)a->n * sizeof(uint64_t)) && !memcmp(a->codes, b->codes, (size_t)a->n * a->m);
}

static void snap_free(snap_t* s)
{
    free(s->len);
    free(s->codes);
    free(s->ids);
}

static void add_rows(fix_t* f, const uint64_t* ids, const float* x, uint32_t n, unsigned threads, const char* at)
{
    uint32_t i;
    int rc = dyn_vec_ivf_add(&f->v, ids, x, n, threads, NULL, NULL);
    FK_CHECK(rc == DYN_VEC_OK, "%s: add of %u rows rc %d", at, n, rc);
    for (i = 0; !rc && i < n; i++)
        vivf_ref_add(&f->ref, ids[i], x + (size_t)i * f->c.dim);
}

static void fill(fix_t* f, fk_rng_t* r, uint32_t n, uint64_t base)
{
    float* x = (float*)xm((size_t)n * f->c.dim * sizeof(float));
    uint64_t* ids = (uint64_t*)xm((size_t)n * sizeof(uint64_t));
    uint32_t i;
    gen(r, x, n, f->c.dim, f->c.metric, f->c.kind);
    for (i = 0; i < n; i++)
        ids[i] = base + i;
    add_rows(f, ids, x, n, 1, "fill");
    free(x);
    free(ids);
}

static void op_add(fix_t* f, fk_rng_t* r, uint32_t space)
{
    uint32_t n = fk_chance(r, 30) ? 1 : fk_below(r, 90), i, j, dim = f->c.dim;
    float* x = (float*)xm((size_t)n * dim * sizeof(float));
    uint64_t* ids = (uint64_t*)xm((size_t)n * sizeof(uint64_t));
    int want = DYN_VEC_OK, rc, single;
    snap_t before, after;
    gen(r, x, n, dim, f->c.metric, f->c.kind);
    for (i = 0; i < n; i++) {
        ids[i] = pick_id(r, space);
        for (j = 0; !fk_chance(r, 4) && j < 40; j++) {
            uint32_t a;
            int taken = vivf_ref_find(&f->ref, ids[i]) != NULL;
            for (a = 0; a < i; a++)
                taken |= ids[a] == ids[i];
            if (!taken)
                break;
            ids[i] = pick_id(r, space * 4);
        }
    }
    if (n && fk_chance(r, 6))
        ids[fk_below(r, n)] = DYN_VEC_NOID;
    if (n && fk_chance(r, 10)) {
        uint32_t row = fk_below(r, n), col = fk_below(r, dim), what = fk_below(r, 3);
        if (what == 0) {
            x[(size_t)row * dim + col] = NAN;
            want = DYN_VEC_ENONFINITE;
        } else if (what == 1 && f->c.metric == DYN_VEC_COSINE) {
            memset(x + (size_t)row * dim, 0, (size_t)dim * sizeof(float));
            want = DYN_VEC_EZERO;
        } else if (what == 2 && f->c.metric != DYN_VEC_COSINE) {
            x[(size_t)row * dim + col] = -nextafterf(1e16f, INFINITY);
            want = DYN_VEC_ERANGE;
        }
    }
    for (i = 0; i < n; i++) {
        uint32_t a;
        if (ids[i] == DYN_VEC_NOID || vivf_ref_find(&f->ref, ids[i]))
            want = DYN_VEC_EDUP;
        for (a = 0; a < i && want == DYN_VEC_OK; a++)
            if (ids[a] == ids[i])
                want = DYN_VEC_EDUP;
    }
    single = n == 1 && fk_chance(r, 50);
    before = snap_take(&f->v);
    rc = single ? dyn_vec_add(&f->v, ids[0], x) : dyn_vec_ivf_add(&f->v, ids, x, n, 1 + fk_below(r, 3), NULL, NULL);
    FK_CHECK((rc == DYN_VEC_OK) == (want == DYN_VEC_OK) && (!rc || rc == want || want == DYN_VEC_EDUP), "add of %u rows: rc %d, want %d", n, rc, want);
    after = snap_take(&f->v);
    if (rc) {
        FK_CHECK(snap_same(&before, &after), "a failed add (rc %d) changed the index", rc);
        for (i = 0; i < n; i++)
            FK_CHECK((dyn_vec_find(&f->v, ids[i]) != DYN_VEC_NONE) == (vivf_ref_find(&f->ref, ids[i]) != NULL), "a failed add left id %llu findable", (unsigned long long)ids[i]);
    } else {
        for (i = 0; i < n; i++)
            vivf_ref_add(&f->ref, ids[i], x + (size_t)i * dim);
        FK_CHECK(after.n == (before.live + n > before.n ? before.live + n : before.n) && after.live == before.live + n, "counts after add");
    }
    snap_free(&before);
    snap_free(&after);
    free(x);
    free(ids);
}

static void borrow(dyn_vec_t* v)
{
    uint32_t l;
    v->data_borrowed = v->keep;
    for (l = 0; l < v->ivf->pq.nlist; l++)
        if (v->ivf->lists[l].len) {
            v->ivf->lists[l].borrowed = 1;
            v->ivf->lists[l].cap = v->ivf->lists[l].len;
        }
    v->cap = v->n;
}

static void test_churn(void)
{
    fk_rng_t r = fk_stream("churn");
    uint32_t metric, rerank;
    for (metric = 0; metric < 3; metric++)
        for (rerank = 0; rerank < 2; rerank++) {
            enum { N = 400, D = 6, B = 70, ROUNDS = 60 };
            cfg_t c = { 0 };
            fix_t f;
            uint64_t ids[B], next = N, bytes = 0;
            float x[B * D], q[D];
            uint32_t round, i, k, peak, cap;
            c.dim = D;
            c.metric = metric;
            c.m = 3;
            c.nlist = 9;
            c.rerank = rerank;
            c.factor = 1;
            c.n = 300;
            c.seed = 77 + metric;
            fix_make(&f, &r, c);
            fill(&f, &r, N, 0);
            peak = f.v.n;
            cap = f.v.cap;
            for (round = 0; round < ROUNDS; round++) {
                uint32_t drop = 1 + fk_below(&r, B), got = 0;
                float *kept_data = NULL, *old_data = NULL;
                uint8_t* old_code = NULL;
                uint32_t old_len = 0, list = fk_below(&r, f.v.ivf->pq.nlist);
                for (i = 0; got < drop && i < f.ref.n * 4; i++) {
                    uint64_t id = f.ref.rows[fk_below(&r, f.ref.n)].id;
                    if (vivf_ref_remove(&f.ref, id)) {
                        FK_CHECK(dyn_vec_remove(&f.v, id) == 1, "churn remove");
                        got++;
                    }
                }
                k = 1 + fk_below(&r, got ? got : 1);
                gen(&r, x, k, D, metric, 0);
                for (i = 0; i < k; i++)
                    ids[i] = next++;
                if (round % 5 == 4) {
                    vivf_list* L = &f.v.ivf->lists[list];
                    old_data = (float*)xm((size_t)f.v.n * D * sizeof(float));
                    if (f.v.keep) {
                        memcpy(old_data, f.v.data, (size_t)f.v.n * D * sizeof(float));
                        kept_data = f.v.data;
                    }
                    old_len = L->len;
                    old_code = (uint8_t*)xm((size_t)old_len * 3);
                    if (old_len) {
                        memcpy(old_code, L->code, (size_t)old_len * 3);
                        borrow(&f.v);
                        uint8_t* mapped = L->code;
                        uint8_t* all[9];
                        for (i = 0; i < f.v.ivf->pq.nlist; i++)
                            all[i] = f.v.ivf->lists[i].borrowed ? f.v.ivf->lists[i].code : NULL;
                        uint32_t before_n = f.v.n;
                        add_rows(&f, ids, x, k, 1, "borrowed churn");
                        FK_CHECK(!memcmp(mapped, old_code, (size_t)old_len * 3), "a borrowed list was written in place");
                        for (i = 0; i < f.v.ivf->pq.nlist; i++)
                            if (f.v.ivf->lists[i].code != all[i])
                                free(all[i]);
                        if (kept_data && f.v.data != kept_data) {
                            FK_CHECK(!memcmp(kept_data, old_data, (size_t)before_n * D * sizeof(float)), "borrowed f32 rows were written in place");
                            free(kept_data);
                        } else if (kept_data) {
                            FK_CHECK(!f.v.data_borrowed || !memcmp(kept_data, old_data, (size_t)before_n * D * sizeof(float)), "borrowed f32 rows were written in place");
                        }
                        f.v.data_borrowed = 0;
                        for (i = 0; i < f.v.ivf->pq.nlist; i++)
                            f.v.ivf->lists[i].borrowed = 0;
                    } else {
                        add_rows(&f, ids, x, k, 1, "churn");
                    }
                    free(old_data);
                    free(old_code);
                } else {
                    add_rows(&f, ids, x, k, 1 + fk_below(&r, 3), "churn");
                }
                check_lists(&f.v, "churn");
                gen(&r, q, 1, D, metric, 0);
                check_search(&f, q, 7, 0, 3, NULL, NULL, 0, "churn");
                FK_CHECK(f.v.n == peak && f.v.live <= peak, "churn grew the slots: n %u live %u peak %u", f.v.n, f.v.live, peak);
                if (round == ROUNDS / 2)
                    bytes = dyn_vec_ivf_bytes(&f.v);
            }
            FK_CHECK(cap >= peak && dyn_vec_ivf_bytes(&f.v) <= bytes + bytes / 4, "churn grew the heap: %llu after %llu", (unsigned long long)dyn_vec_ivf_bytes(&f.v), (unsigned long long)bytes);
            fix_free(&f);
        }
}

static void test_churn_oom(void)
{
    fk_rng_t r = fk_stream("churn-oom");
    uint32_t metric, rerank;
    for (metric = 0; metric < 2; metric++)
        for (rerank = 0; rerank < 2; rerank++) {
            enum { N = 300, D = 6, K = 80 };
            cfg_t c = { 0 };
            fix_t f;
            uint64_t ids[K];
            float x[K * D], *data;
            uint8_t* code[7];
            snap_t before, after;
            uint32_t i;
            long at, points = 0;
            int rc = -1;
            c.dim = D;
            c.metric = metric;
            c.m = 3;
            c.nlist = 7;
            c.rerank = rerank;
            c.factor = 1;
            c.n = 300;
            c.seed = 5 + metric;
            fix_make(&f, &r, c);
            fill(&f, &r, N, 0);
            for (i = 0; i < 2 * K; i += 2)
                FK_CHECK(dyn_vec_remove(&f.v, i) == 1 && vivf_ref_remove(&f.ref, i) == 1, "remove");
            gen(&r, x, K, D, metric, 0);
            for (i = 0; i < K; i++)
                ids[i] = 1000 + i;
            borrow(&f.v);
            data = f.v.data;
            for (i = 0; i < 7; i++)
                code[i] = f.v.ivf->lists[i].borrowed ? f.v.ivf->lists[i].code : NULL;
            before = snap_take(&f.v);
            for (at = 1; at < 200; at++) {
                oom_calls = 0;
                oom_at = at;
                rc = dyn_vec_ivf_add(&f.v, ids, x, K, 1, NULL, NULL);
                oom_at = 0;
                if (rc == DYN_VEC_OK)
                    break;
                FK_CHECK(rc == DYN_VEC_ENOMEM, "reuse allocation %ld: rc %d", at, rc);
                after = snap_take(&f.v);
                FK_CHECK(snap_same(&before, &after), "reuse allocation %ld changed the index", at);
                snap_free(&after);
                for (i = 0; i < K; i++)
                    FK_CHECK(dyn_vec_find(&f.v, ids[i]) == DYN_VEC_NONE, "reuse allocation %ld left an id", at);
                points++;
            }
            FK_CHECK(rc == DYN_VEC_OK && points > 7 && f.v.n == N, "reuse: %ld allocation points, rc %d, n %u", points, rc, f.v.n);
            for (i = 0; i < K; i++)
                vivf_ref_add(&f.ref, ids[i], x + (size_t)i * D);
            check_lists(&f.v, "after refused reuse");
            check_search(&f, x, 9, 0, 7, NULL, NULL, 0, "after refused reuse");
            for (i = 0; i < 7; i++)
                if (f.v.ivf->lists[i].code != code[i])
                    free(code[i]);
            if (f.v.data != data)
                free(data);
            f.v.data_borrowed = 0;
            for (i = 0; i < 7; i++)
                f.v.ivf->lists[i].borrowed = 0;
            snap_free(&before);
            fix_free(&f);
        }
}

static cfg_t random_cfg(fk_rng_t* r)
{
    cfg_t c;
    memset(&c, 0, sizeof c);
    c.dim = 1 + fk_below(r, fk_chance(r, 15) ? 40 : 8);
    c.metric = fk_below(r, 3);
    c.m = fk_chance(r, 25) ? 0 : 1 + fk_below(r, c.dim < 6 ? c.dim : 6);
    c.nlist = fk_chance(r, 10) ? 0 : 1 + fk_below(r, fk_chance(r, 15) ? 70 : 24);
    c.rerank = fk_below(r, 2);
    c.factor = fk_chance(r, 70) ? 1 : 1 + fk_below(r, 4);
    c.n = 256 + fk_below(r, 120);
    c.nprobe = fk_chance(r, 30) ? 0 : 1 + fk_below(r, 8);
    c.seed = fk_next(r) >> 11;
    c.exact = fk_below(r, 2);
    c.kind = fk_chance(r, 35) ? 1 : fk_chance(r, 15) ? 2 + (int)fk_below(r, 2) : 0;
    return c;
}

static void test_model(void)
{
    fk_rng_t r = fk_stream("model");
    uint32_t it, op;
    for (it = 0; it < fk_iters(14); it++) {
        fix_t f;
        uint32_t space = 60 + fk_below(&r, 400), nops = 14 + fk_below(&r, 14), i;
        t_direct = it % 3 == 0 ? 0 : it % 3 == 1 ? 1 + fk_below(&r, 40) : 0xFFFFFFFFu;
        fix_make(&f, &r, random_cfg(&r));
        random_search(&f, &r, space, "empty");
        for (op = 0; op < nops; op++) {
            uint32_t what = fk_below(&r, 10);
            if (what < 4) {
                op_add(&f, &r, space);
            } else if (what < 6) {
                for (i = 0; i < 1 + fk_below(&r, 30); i++) {
                    uint64_t id = f.ref.n && fk_chance(&r, 80) ? f.ref.rows[fk_below(&r, f.ref.n)].id : pick_id(&r, space);
                    int want = vivf_ref_remove(&f.ref, id);
                    FK_CHECK(dyn_vec_remove(&f.v, id) == want, "remove of %llu", (unsigned long long)id);
                }
            } else {
                random_search(&f, &r, space, "ops");
            }
            check_lists(&f.v, "after op");
        }
        for (i = 0; i < 6; i++)
            random_search(&f, &r, space, "final");
        fix_free(&f);
    }
}

static void test_flat_oracle(void)
{
    fk_rng_t r = fk_stream("flat");
    uint32_t metric, it;
    for (metric = 0; metric < 3; metric++)
        for (it = 0; it < fk_iters(2); it++) {
            enum { N = 600, K = 25 };
            cfg_t c = { 0 };
            dyn_vec_params_t p;
            dyn_vec_t flat;
            fix_t f;
            float *x, q[24];
            uint32_t i, j, nout, nflat;
            dyn_vec_hit_t a[K], b[K];
            c.dim = it % 2 ? 7 : 24;
            c.metric = metric;
            c.nlist = 19;
            c.rerank = 1;
            c.factor = 1;
            c.n = 300;
            c.seed = 77 + it;
            c.kind = it % 2;
            fix_make(&f, &r, c);
            p = params(&c, DYN_VEC_FLAT);
            FK_CHECK(dyn_vec_init(&flat, &p) == DYN_VEC_OK, "flat init");
            x = (float*)xm((size_t)N * c.dim * sizeof(float));
            gen(&r, x, N, c.dim, metric, c.kind);
            for (i = 0; i < N; i++) {
                uint64_t id = (uint64_t)(N - i) * 3;
                add_rows(&f, &id, x + (size_t)i * c.dim, 1, 1, "single");
                FK_CHECK(dyn_vec_add(&flat, id, x + (size_t)i * c.dim) == DYN_VEC_OK, "flat add");
            }
            for (i = 0; i < N; i += 5) {
                uint64_t id = (uint64_t)(N - i) * 3;
                FK_CHECK(dyn_vec_remove(&f.v, id) == 1 && vivf_ref_remove(&f.ref, id) == 1 && dyn_vec_remove(&flat, id) == 1, "remove");
            }
            for (j = 0; j < 40; j++) {
                uint32_t k = 1 + fk_below(&r, K), bad = 0;
                gen(&r, q, 1, c.dim, metric, c.kind);
                FK_CHECK(dyn_vec_ivf_search(&f.v, q, k, N, c.nlist, NULL, a, &nout) == DYN_VEC_OK, "ivf search");
                FK_CHECK(dyn_vec_search(&flat, q, k, N, NULL, b, &nflat) == DYN_VEC_OK, "flat search");
                for (i = 0; i < nout && i < nflat; i++)
                    bad += a[i].s != b[i].s || memcmp(&a[i].d, &b[i].d, sizeof(double)) != 0;
                FK_CHECK(nout == nflat && !bad, "full probe + full rerank differs from flat: %u/%u results, %u wrong (metric %u dim %u kind %d)", nout, nflat, bad, metric, c.dim, c.kind);
            }
            dyn_vec_free(&flat);
            fix_free(&f);
            free(x);
        }
}

static void test_decoded_distance(void)
{
    fk_rng_t r = fk_stream("decoded");
    uint32_t metric;
    for (metric = 0; metric < 3; metric++) {
        enum { N = 400, D = 12 };
        cfg_t c = { 0 };
        fix_t f;
        float q[D], x[D], dec[D];
        dyn_vec_hit_t out[N];
        uint32_t i, j, nout, l, bad = 0;
        c.dim = D;
        c.metric = metric;
        c.m = 3;
        c.nlist = 9;
        c.n = 300;
        c.seed = 5;
        fix_make(&f, &r, c);
        fill(&f, &r, N, 1000);
        gen(&r, q, 1, D, metric, 0);
        FK_CHECK(dyn_vec_ivf_search(&f.v, q, N, 0, 9, NULL, out, &nout) == DYN_VEC_OK && nout == N, "all rows: %u", nout);
        memcpy(x, q, sizeof q);
        if (metric == DYN_VEC_COSINE)
            vpq_ref_normalize(x, D);
        for (i = 0; i < nout; i++) {
            uint32_t slot = dyn_vec_find(&f.v, out[i].s), at = 0;
            double exact = metric == DYN_VEC_COSINE ? 1.0 : 0, scale = 1.0;
            FK_CHECK(!i || out[i - 1].d < out[i].d || (out[i - 1].d == out[i].d && out[i - 1].s < out[i].s), "results out of order at %u", i);
            for (l = 0; l < f.v.ivf->pq.nlist; l++)
                for (j = 0; j < f.v.ivf->lists[l].len; j++)
                    if (f.v.ivf->lists[l].slot[j] == slot) {
                        dyn_vpq_decode(&f.v.ivf->pq, l, f.v.ivf->lists[l].code + (size_t)j * 3, dec);
                        at++;
                    }
            FK_CHECK(at == 1, "slot %u is in %u lists", slot, at);
            for (j = 0; j < D; j++) {
                double a = (double)x[j], b = (double)dec[j];
                exact += metric == DYN_VEC_L2 ? (a - b) * (a - b) : -a * b;
                scale += a * a + b * b;
            }
            bad += fabs(out[i].d - exact) > 1e-5 * scale;
        }
        FK_CHECK(!bad, "%u estimates are not the distance to the decoded vector (metric %u)", bad, metric);
        fix_free(&f);
    }
}

static void test_probe_extension(void)
{
    fk_rng_t r = fk_stream("extension");
    uint32_t metric, rerank;
    for (metric = 0; metric < 3; metric++)
        for (rerank = 0; rerank < 2; rerank++) {
            enum { N = 500 };
            cfg_t c = { 0 };
            fix_t f;
            float q[6];
            dyn_vec_hit_t out[N + 8];
            uint64_t allowed[5];
            dyn_vec_filter_t flt = { 0 };
            uint32_t i, nout, k;
            c.dim = 6;
            c.metric = metric;
            c.nlist = 40;
            c.rerank = rerank;
            c.factor = 1;
            c.n = 300;
            c.nprobe = 1;
            c.seed = 11;
            fix_make(&f, &r, c);
            fill(&f, &r, N, 0);
            for (i = 0; i < 5; i++)
                allowed[i] = 40 + i * 97;
            flt.ids = allowed;
            flt.nids = 5;
            for (i = 0; i < 20; i++) {
                gen(&r, q, 1, 6, metric, 0);
                for (k = 1; k <= N + 8; k = k * 5 + 1) {
                    uint32_t cap = k < N + 8 ? k : N + 8;
                    FK_CHECK(dyn_vec_ivf_search(&f.v, q, cap, 0, 1, NULL, out, &nout) == DYN_VEC_OK && nout == (cap < N ? cap : N), "k %u: %u results", cap, nout);
                }
                FK_CHECK(dyn_vec_ivf_search(&f.v, q, 3, 0, 1, &flt, out, &nout) == DYN_VEC_OK && nout == 3, "filtered k 3: %u", nout);
                FK_CHECK(dyn_vec_ivf_search(&f.v, q, 9, 0, 1, &flt, out, &nout) == DYN_VEC_OK && nout == 5, "filtered k 9: %u of 5", nout);
                check_search(&f, q, 7, 0, 1, NULL, NULL, 0, "nprobe 1");
                check_search(&f, q, 3, 0, 1, &flt, allowed, 5, "filtered");
                check_search(&f, q, 2, 64, 3, NULL, NULL, 0, "nprobe 3");
            }
            for (i = 0; i < N - 4; i++)
                FK_CHECK(dyn_vec_remove(&f.v, i) == 1 && vivf_ref_remove(&f.ref, i) == 1, "remove");
            check_search(&f, q, 10, 0, 1, NULL, NULL, 0, "four live");
            FK_CHECK(dyn_vec_ivf_search(&f.v, q, 10, 0, 1, NULL, out, &nout) == DYN_VEC_OK && nout == 4, "four live: %u", nout);
            for (i = N - 4; i < N; i++)
                FK_CHECK(dyn_vec_remove(&f.v, i) == 1, "remove");
            FK_CHECK(dyn_vec_ivf_search(&f.v, q, 10, 0, 1, NULL, out, &nout) == DYN_VEC_OK && nout == 0, "none live: %u", nout);
            fix_free(&f);
        }
}

static void test_pool(void)
{
    fk_rng_t r = fk_stream("pool");
    uint32_t metric, fi;
    for (metric = 0; metric < 3; metric++)
        for (fi = 0; fi < 3; fi++) {
            enum { N = 300, D = 12, K = 8 };
            cfg_t c = { 0 };
            fix_t f;
            float q[D];
            dyn_vec_hit_t a[K], b[K];
            uint32_t i, na, nb, differ = 0, k;
            c.dim = D;
            c.metric = metric;
            c.m = 1;
            c.nlist = 7;
            c.rerank = 1;
            c.factor = fi == 0 ? 2 : fi == 1 ? 5 : DYN_VEC_MAX_POOL;
            c.n = 300;
            c.seed = 31;
            fix_make(&f, &r, c);
            fill(&f, &r, N, 0);
            for (i = 0; i < 25; i++) {
                gen(&r, q, 1, D, metric, 0);
                k = 1 + fk_below(&r, K);
                check_search(&f, q, k, 0, 7, NULL, NULL, 0, "factor");
                check_search(&f, q, k, k + fk_below(&r, 30), 3, NULL, NULL, 0, "factor and ef");
                FK_CHECK(dyn_vec_ivf_search(&f.v, q, 2, 0, 7, NULL, a, &na) == DYN_VEC_OK, "search");
                f.v.pool = 1;
                FK_CHECK(dyn_vec_ivf_search(&f.v, q, 2, 0, 7, NULL, b, &nb) == DYN_VEC_OK, "search");
                f.v.pool = c.factor;
                differ += na != nb || memcmp(a, b, na * sizeof(a[0])) != 0;
            }
            FK_CHECK(differ > 0, "rerank factor %u changed only %u of 25 results", c.factor, differ);
            fix_free(&f);
        }
}

static void test_sample(void)
{
    fk_rng_t r = fk_stream("sample");
    uint32_t metric;
    for (metric = 0; metric < 2; metric++) {
        enum { N = 70000, D = 2 };
        cfg_t c = { 0 };
        dyn_vec_params_t p;
        dyn_vec_t v;
        float *x = (float*)xm((size_t)N * D * sizeof(float)), *sample = NULL, want[D];
        uint32_t* rows = (uint32_t*)xm((size_t)N * sizeof(uint32_t));
        uint32_t ns = 0, nlist = 0, i, bad = 0;
        uint64_t s, seed, state;
        c.dim = D;
        c.metric = metric;
        c.nlist = 3;
        c.seed = 1234 + metric;
        gen(&r, x, N, D, metric, 0);
        p = params(&c, DYN_VEC_IVFPQ);
        FK_CHECK(dyn_vec_init(&v, &p) == DYN_VEC_OK && dyn_vec_ivf_sample(&v, x, N, &sample, &ns, &nlist) == DYN_VEC_OK, "sample");
        FK_CHECK(ns == 65536 && nlist == 3, "%u rows give %u sample rows, %u lists", N, ns, nlist);
        s = c.seed;
        seed = dyn_splitmix64(&s);
        state = seed ^ 0x53616D706C655253ull;
        vpq_ref_sample(N, 65536, dyn_splitmix64(&state), rows);
        for (i = 0; ns == 65536 && i < ns; i++) {
            vivf_ref_prepare(metric, D, x + (size_t)rows[i] * D, want);
            bad += memcmp(want, sample + (size_t)i * D, sizeof want) != 0;
        }
        FK_CHECK(!bad, "%u sample rows are not the seeded selection (metric %u)", bad, metric);
        free(sample);
        free(rows);
        free(x);
        dyn_vec_free(&v);
    }
}

static void test_ties(void)
{
    fk_rng_t r = fk_stream("ties");
    uint32_t metric, rerank;
    for (metric = 0; metric < 3; metric++)
        for (rerank = 0; rerank < 2; rerank++) {
            cfg_t c = { 0 };
            fix_t f;
            float row[4] = { 1, 1, 0, 0 }, q[4];
            uint32_t i;
            c.dim = 4;
            c.metric = metric;
            c.nlist = 5;
            c.rerank = rerank;
            c.factor = 2;
            c.n = 260;
            c.kind = 1;
            c.seed = 3;
            fix_make(&f, &r, c);
            for (i = 0; i < 90; i++) {
                uint64_t id = (i * 37u) % 91u;
                add_rows(&f, &id, row, 1, 1, "same row");
            }
            gen(&r, q, 1, 4, metric, 1);
            for (i = 1; i < 40; i += 3) {
                check_search(&f, row, i, 0, 5, NULL, NULL, 0, "ties");
                check_search(&f, q, i, i + 2, 1, NULL, NULL, 0, "ties q");
            }
            fix_free(&f);
        }
}

static void test_threads_and_chunks(void)
{
    fk_rng_t r = fk_stream("threads");
    uint32_t metric, rerank;
    for (metric = 0; metric < 3; metric++)
        for (rerank = 0; rerank < 2; rerank++) {
            enum { N = 700, D = 20 };
            cfg_t c = { 0 };
            fix_t f;
            float* x;
            uint64_t ids[N];
            uint32_t i;
            unsigned t;
            snap_t one, other;
            c.dim = D;
            c.metric = metric;
            c.m = 5;
            c.nlist = 50;
            c.rerank = rerank;
            c.n = 300;
            c.seed = 21;
            fix_make(&f, &r, c);
            x = (float*)xm((size_t)N * D * sizeof(float));
            gen(&r, x, N, D, metric, 0);
            for (i = 0; i < N; i++)
                ids[i] = i * 7;
            add_rows(&f, ids, x, N, 1, "one thread");
            check_lists(&f.v, "bulk");
            for (i = 0; i < f.ref.n; i++) {
                const vivf_list* L = &f.v.ivf->lists[f.ref.rows[i].list];
                uint32_t j;
                for (j = 0; j < L->len && L->slot[j] != i; j++)
                    ;
                FK_CHECK(j < L->len && !memcmp(L->code + (size_t)j * 5, f.ref.rows[i].code, 5), "row %u: list or code differs from the reference", i);
                if (rerank)
                    FK_CHECK(!memcmp(f.v.data + (size_t)i * D, f.ref.rows[i].vec, D * sizeof(float)), "row %u: stored f32 copy differs", i);
            }
            FK_CHECK(rerank || !f.v.data, "an index without rerank holds an f32 copy");
            one = snap_take(&f.v);
            for (t = 0; t <= 5; t += t < 2 ? 2 : 3) {
                dyn_vec_params_t p = params(&c, DYN_VEC_IVFPQ);
                dyn_vec_t w;
                dyn_par_stats_t st0, st1;
                FK_CHECK(dyn_vec_init(&w, &p) == DYN_VEC_OK && train_index(&w, f.x, c.n, t, NULL) == DYN_VEC_OK, "train threads %u", t);
                dyn_par_stats(&st0);
                FK_CHECK(dyn_vec_ivf_add(&w, ids, x, N, t, NULL, NULL) == DYN_VEC_OK, "add threads %u", t);
                dyn_par_stats(&st1);
                FK_CHECK(t < 2 || !st1.budget || st1.spawn_failures > st0.spawn_failures || st1.spawned > st0.spawned, "no helper ran: nothing was compared");
                other = snap_take(&w);
                FK_CHECK(snap_same(&one, &other), "threads %u changed the index (metric %u rerank %u)", t, metric, rerank);
                snap_free(&other);
                dyn_vec_free(&w);
            }
            snap_free(&one);
            fix_free(&f);
            free(x);
        }
}

static void test_errors_and_limits(void)
{
    cfg_t c = { 0 };
    dyn_vec_params_t p;
    dyn_vec_t v, flat;
    float x[300 * 2], q[2] = { 1, 2 }, *sample = NULL;
    dyn_vec_hit_t out[4];
    uint32_t i, nout, ns, nlist;
    uint64_t id = 1, noid = DYN_VEC_NOID;
    dyn_vpq_train_t t;
    fk_rng_t r = fk_stream("limits");
    fk_case = "limits";
    c.dim = 2;
    c.seed = 1;
    gen(&r, x, 300, 2, 0, 0);
#define BAD_INIT(edit, what)                                     \
    do {                                                         \
        p = params(&c, DYN_VEC_IVFPQ);                           \
        edit;                                                    \
        FK_CHECK(dyn_vec_init(&v, &p) == DYN_VEC_EARG, what);    \
        FK_CHECK(!v.ivf, what ": left state");                   \
        dyn_vec_free(&v);                                        \
    } while (0)
    BAD_INIT(p.quant = DYN_VEC_SQ8, "sq8 accepted");
    BAD_INIT(p.quant = DYN_VEC_BINARY, "binary accepted");
    BAD_INIT(p.nlist = DYN_VPQ_MAX_NLIST + 1, "nlist max+1");
    BAD_INIT(p.nprobe = DYN_VPQ_MAX_NLIST + 1, "nprobe max+1");
    BAD_INIT(p.pq_m = 3, "pq_m dim+1");
    BAD_INIT(p.pool = DYN_VEC_MAX_POOL + 1, "factor max+1");
    p = params(&c, DYN_VEC_IVFPQ);
    p.nlist = DYN_VPQ_MAX_NLIST;
    p.nprobe = DYN_VPQ_MAX_NLIST;
    p.pq_m = 2;
    p.pool = DYN_VEC_MAX_POOL;
    p.rerank = 1;
    FK_CHECK(dyn_vec_init(&v, &p) == DYN_VEC_OK && v.keep && v.pool == DYN_VEC_MAX_POOL && v.ivf->nprobe == DYN_VPQ_MAX_NLIST, "limits accepted");
    FK_CHECK(dyn_vec_ivf_sample(&v, x, 300, &sample, &ns, &nlist) == DYN_VEC_EFEW, "rows below nlist max");
    dyn_vec_free(&v);

    p = params(&c, DYN_VEC_IVFPQ);
    p.rerank = 0;
    p.pool = 7;
    FK_CHECK(dyn_vec_init(&v, &p) == DYN_VEC_OK && !v.keep && !v.pool && v.ivf->nprobe == DYN_VEC_IVF_NPROBE && v.ivf->pq.m == 1, "defaults");
    FK_CHECK(!dyn_vec_ivf_trained(&v), "trained before train");
    FK_CHECK(dyn_vec_ivf_add(&v, &id, x, 1, 1, NULL, NULL) == DYN_VEC_EUNTRAINED, "add before train");
    FK_CHECK(dyn_vec_add(&v, 1, x) == DYN_VEC_EUNTRAINED, "single add before train");
    FK_CHECK(dyn_vec_ivf_add(&v, NULL, NULL, 0, 1, NULL, NULL) == DYN_VEC_EUNTRAINED, "empty add before train");
    nout = 9;
    FK_CHECK(dyn_vec_search(&v, q, 4, 0, NULL, out, &nout) == DYN_VEC_OK && nout == 0, "search before train");
    FK_CHECK(!dyn_vec_remove(&v, 1) && dyn_vec_find(&v, 1) == DYN_VEC_NONE && !v.n && !v.live, "remove before train");
    FK_CHECK(dyn_vec_ivf_sample(&v, x, 255, &sample, &ns, &nlist) == DYN_VEC_EFEW && !sample, "255 rows");
    FK_CHECK(dyn_vec_ivf_sample(&v, x, 0, &sample, &ns, &nlist) == DYN_VEC_EFEW, "0 rows");
    FK_CHECK(dyn_vec_ivf_sample(&v, NULL, 300, &sample, &ns, &nlist) == DYN_VEC_EARG, "no rows pointer");
    x[2 * 299 + 1] = INFINITY;
    FK_CHECK(dyn_vec_ivf_sample(&v, x, 300, &sample, &ns, &nlist) == DYN_VEC_ENONFINITE && !sample, "infinite last row");
    x[2 * 299 + 1] = nextafterf(1e16f, INFINITY);
    FK_CHECK(dyn_vec_ivf_sample(&v, x, 300, &sample, &ns, &nlist) == DYN_VEC_ERANGE && !sample, "1e16 + 1 ulp");
    x[2 * 299 + 1] = 1e16f;
    FK_CHECK(dyn_vec_ivf_sample(&v, x, 256, &sample, &ns, &nlist) == DYN_VEC_OK && ns == 256 && nlist == 6, "256 rows: ns %u nlist %u", ns, nlist);
    t = train_params(0, 1, NULL);
    FK_CHECK(dyn_vec_ivf_train(&v, &t, sample, ns) == DYN_VEC_EARG, "nlist 0 at train");
    t.nlist = DYN_VPQ_MAX_NLIST + 1;
    FK_CHECK(dyn_vec_ivf_train(&v, &t, sample, ns) == DYN_VEC_EARG, "nlist max+1 at train");
    t.nlist = 257;
    FK_CHECK(dyn_vec_ivf_train(&v, &t, sample, ns) == DYN_VEC_EFEW, "ns below nlist");
    t.nlist = nlist;
    FK_CHECK(dyn_vec_ivf_train(&v, &t, sample, 255) == DYN_VEC_EFEW, "ns 255");
    FK_CHECK(dyn_vec_ivf_train(&v, &t, NULL, ns) == DYN_VEC_EARG, "no sample");
    FK_CHECK(!dyn_vec_ivf_trained(&v), "refused train trained it");
    FK_CHECK(dyn_vec_ivf_train(&v, &t, sample, ns) == DYN_VEC_OK && dyn_vec_ivf_trained(&v), "train");
    FK_CHECK(dyn_vec_ivf_train(&v, &t, sample, ns) == DYN_VEC_ETRAINED, "second train");
    free(sample);
    sample = NULL;
    {
        float* again = NULL;
        uint32_t ns2 = 0, nl2 = 0, sn = 0, sm = 0, sp = 0;
        dyn_vec_ivf_shape(&v, &sn, &sm, &sp);
        FK_CHECK(dyn_vec_ivf_sample(&v, x, 300, &again, &ns2, &nl2) == DYN_VEC_OK && ns2 == 300, "sample after train");
        FK_CHECK(sn == v.ivf->pq.nlist && sm == v.ivf->pq.m && sp == v.ivf->nprobe && sn, "shape of a trained index: %u %u %u", sn, sm, sp);
        free(again);
    }
    FK_CHECK(dyn_vec_ivf_add(&v, NULL, NULL, 0, 1, NULL, NULL) == DYN_VEC_OK && !v.n, "empty add");
    FK_CHECK(dyn_vec_ivf_add(&v, NULL, x, 1, 1, NULL, NULL) == DYN_VEC_EARG, "no ids");
    FK_CHECK(dyn_vec_ivf_add(&v, &noid, x, 1, 1, NULL, NULL) == DYN_VEC_EDUP, "reserved id");
    FK_CHECK(dyn_vec_ivf_add(&v, &id, x + 2 * 299, 1, 1, NULL, NULL) == DYN_VEC_OK, "a 1e16 component");
    FK_CHECK(dyn_vec_ivf_add(&v, &id, x, 1, 1, NULL, NULL) == DYN_VEC_EDUP, "duplicate id");
    v.n = v.live = DYN_VEC_MAX_SIZE;
    id = 2;
    FK_CHECK(dyn_vec_ivf_add(&v, &id, x, 1, 1, NULL, NULL) == DYN_VEC_EFULL, "full index");
    v.n = v.live = 1;
    q[0] = nextafterf(1e16f, INFINITY);
    FK_CHECK(dyn_vec_search(&v, q, 4, 0, NULL, out, &nout) == DYN_VEC_ERANGE && nout == 0, "query above 1e16");
    q[0] = NAN;
    FK_CHECK(dyn_vec_search(&v, q, 4, 0, NULL, out, &nout) == DYN_VEC_ENONFINITE, "NaN query");
    q[0] = -1e16f;
    FK_CHECK(dyn_vec_search(&v, q, 4, 0, NULL, out, &nout) == DYN_VEC_OK && nout == 1 && isfinite(out[0].d), "query at -1e16");
    FK_CHECK(dyn_vec_ivf_search(&v, q, 4, 0, DYN_VPQ_MAX_NLIST + 1, NULL, out, &nout) == DYN_VEC_EARG && !nout, "nprobe max+1 at search");
    FK_CHECK(dyn_vec_ivf_search(&v, q, 4, 0, DYN_VPQ_MAX_NLIST, NULL, out, &nout) == DYN_VEC_OK && nout == 1, "nprobe max at search");
    FK_CHECK(dyn_vec_ivf_search(&v, q, 0, 0, 0, NULL, out, &nout) == DYN_VEC_OK && !nout, "k 0");
    FK_CHECK(dyn_vec_ivf_search(&v, q, 4, 0, 0, NULL, out, NULL) == DYN_VEC_EARG, "no nout");
    FK_CHECK(dyn_vec_ivf_bytes(&v) > 256 * 2 * 4, "bytes");
    dyn_vec_free(&v);
    FK_CHECK(!v.ivf, "free");

    p = params(&c, DYN_VEC_IVFPQ);
    p.nlist = 3;
    FK_CHECK(dyn_vec_init(&v, &p) == DYN_VEC_OK && dyn_vec_ivf_sample(&v, x, 300, &sample, &ns, &nlist) == DYN_VEC_OK && nlist == 3, "own nlist");
    t = train_params(4, 1, NULL);
    FK_CHECK(dyn_vec_ivf_train(&v, &t, sample, ns) == DYN_VEC_EARG, "nlist differs from the index's");
    free(sample);
    dyn_vec_free(&v);

    c.metric = DYN_VEC_COSINE;
    p = params(&c, DYN_VEC_IVFPQ);
    gen(&r, x, 300, 2, 0, 0);
    for (i = 0; i < 600; i++)
        x[i] = x[i] * 1e30f;
    x[0] = 3e38f;
    FK_CHECK(dyn_vec_init(&v, &p) == DYN_VEC_OK && train_index(&v, x, 300, 1, NULL) == DYN_VEC_OK, "cosine takes any finite magnitude");
    id = 1;
    FK_CHECK(dyn_vec_ivf_add(&v, &id, x, 1, 1, NULL, NULL) == DYN_VEC_OK, "huge cosine row");
    q[0] = q[1] = 0;
    FK_CHECK(dyn_vec_search(&v, q, 1, 0, NULL, out, &nout) == DYN_VEC_EZERO, "zero cosine query");
    dyn_vec_free(&v);

    c.metric = DYN_VEC_L2;
    p = params(&c, DYN_VEC_FLAT);
    FK_CHECK(dyn_vec_init(&flat, &p) == DYN_VEC_OK && !flat.ivf, "flat");
    q[0] = 3e38f;
    FK_CHECK(dyn_vec_add(&flat, 1, q) == DYN_VEC_OK, "flat keeps accepting any finite value");
    FK_CHECK(dyn_vec_ivf_add(&flat, &id, q, 1, 1, NULL, NULL) == DYN_VEC_EARG, "ivf add on flat");
    FK_CHECK(dyn_vec_ivf_search(&flat, q, 1, 0, 0, NULL, out, &nout) == DYN_VEC_EARG, "ivf search on flat");
    t = train_params(1, 1, NULL);
    FK_CHECK(dyn_vec_ivf_train(&flat, &t, x, 300) == DYN_VEC_EARG, "ivf train on flat");
    FK_CHECK(dyn_vec_ivf_sample(&flat, x, 300, &sample, &ns, &nlist) == DYN_VEC_EARG && !dyn_vec_ivf_trained(&flat), "ivf sample on flat");
    FK_CHECK(!dyn_vec_ivf_bytes(&flat), "ivf bytes on flat");
    dyn_vec_free(&flat);
}

static void test_poll(void)
{
    fk_rng_t r = fk_stream("poll");
    uint32_t metric;
    for (metric = 0; metric < 2; metric++) {
        enum { N = 900, D = 8 };
        cfg_t c = { 0 };
        dyn_vec_params_t p;
        dyn_vec_t v;
        fix_t f;
        float* x = (float*)xm((size_t)N * D * sizeof(float));
        uint64_t ids[N];
        uint32_t i;
        int stop, rc = -1, total;
        snap_t before, after;
        poll_t s;
        c.dim = D;
        c.metric = metric;
        c.nlist = 64;
        c.rerank = metric;
        c.n = 300;
        c.seed = 9;
        fix_make(&f, &r, c);
        fill(&f, &r, 100, 5000);
        gen(&r, x, N, D, metric, 0);
        for (i = 0; i < N; i++)
            ids[i] = i;
        before = snap_take(&f.v);
        for (stop = 1; stop < 400; stop++) {
            s.calls = 0;
            s.stop = stop;
            rc = dyn_vec_ivf_add(&f.v, ids, x, N, 1, poll_fn, &s);
            if (rc != DYN_VEC_EINTR)
                break;
            FK_CHECK(s.calls == stop, "poll ran on after asking to stop (%d, stop %d)", s.calls, stop);
            after = snap_take(&f.v);
            FK_CHECK(snap_same(&before, &after) && dyn_vec_find(&f.v, 0) == DYN_VEC_NONE, "interrupted add changed the index");
            snap_free(&after);
        }
        total = stop - 1;
        FK_CHECK(rc == DYN_VEC_OK && total > 3 && f.v.n == 100 + N, "add after %d interrupted tries: rc %d", total, rc);
        snap_free(&before);
        fix_free(&f);

        p = params(&c, DYN_VEC_IVFPQ);
        FK_CHECK(dyn_vec_init(&v, &p) == DYN_VEC_OK, "init");
        for (stop = 1; stop < 4000; stop += 1 + stop / 3) {
            s.calls = 0;
            s.stop = stop;
            rc = train_index(&v, x, 300, 1, &s);
            if (rc != DYN_VEC_EINTR)
                break;
            FK_CHECK(s.calls == stop && !dyn_vec_ivf_trained(&v) && !v.ivf->lists, "interrupted train (poll %d) left state", stop);
        }
        FK_CHECK(rc == DYN_VEC_OK && stop > 8 && dyn_vec_ivf_trained(&v), "train after interrupted tries: rc %d stop %d", rc, stop);
        dyn_vec_free(&v);
        free(x);
    }
}

static void test_batch_duplicates(void)
{
    fk_rng_t r = fk_stream("batch-dups");
    uint32_t metric;
    for (metric = 0; metric < 2; metric++) {
        enum { N = 900, D = 8 };
        cfg_t c = { 0 };
        fix_t f;
        float* x = (float*)xm((size_t)N * D * sizeof(float));
        uint64_t ids[N];
        uint32_t i;
        poll_t s = { 0, 1 };
        snap_t before, after;
        c.dim = D;
        c.metric = metric;
        c.nlist = 64;
        c.n = 300;
        c.seed = 17;
        fix_make(&f, &r, c);
        gen(&r, x, N, D, metric, 0);
        for (i = 0; i < N; i++)
            ids[i] = i;
        ids[N - 1] = 0;
        before = snap_take(&f.v);
        FK_CHECK(dyn_vec_ivf_add(&f.v, ids, x, N, 1, poll_fn, &s) == DYN_VEC_EDUP && !s.calls,
            "a batch with a repeated id was encoded before being refused (%d polls)", s.calls);
        after = snap_take(&f.v);
        FK_CHECK(snap_same(&before, &after), "refused batch changed the index");
        for (i = 0; i < N; i++)
            if (dyn_vec_find(&f.v, ids[i]) != DYN_VEC_NONE)
                break;
        FK_CHECK(i == N, "refused batch left id %u findable", i);
        snap_free(&before);
        snap_free(&after);
        fix_free(&f);
        free(x);
    }
}

static void test_oom(void)
{
    fk_rng_t r = fk_stream("oom");
    uint32_t variant;
    for (variant = 0; variant < 3; variant++) {
        enum { N = 300, D = 6 };
        cfg_t c = { 0 };
        dyn_vec_params_t p;
        dyn_vec_t v;
        fix_t f;
        float x[N * D], q[D], *sample = NULL;
        uint64_t ids[N], one = 99999;
        uint32_t i, ns = 0, nlist = 0, nout;
        dyn_vec_hit_t out[8], want[8];
        long at, points_train = 0, points_add = 0, points_init = 0, points_search = 0;
        int rc = -1;
        snap_t before, after, twin;
        dyn_vpq_train_t t;
        c.dim = D;
        c.metric = variant == 2 ? DYN_VEC_L2 : DYN_VEC_COSINE;
        c.nlist = 12;
        c.rerank = variant != 0;
        c.n = 300;
        c.seed = 4 + variant;
        gen(&r, x, N, D, c.metric, 0);
        gen(&r, q, 1, D, c.metric, 0);
        for (i = 0; i < N; i++)
            ids[i] = i;

        p = params(&c, DYN_VEC_IVFPQ);
        for (at = 1; at < 50; at++) {
            oom_calls = 0;
            oom_at = at;
            rc = dyn_vec_init(&v, &p);
            oom_at = 0;
            if (rc == DYN_VEC_OK)
                break;
            FK_CHECK(rc == DYN_VEC_ENOMEM, "init allocation %ld: rc %d", at, rc);
            dyn_vec_free(&v);
            points_init++;
        }
        for (at = 1; at < 50; at++) {
            oom_calls = 0;
            oom_at = at;
            rc = dyn_vec_ivf_sample(&v, x, N, &sample, &ns, &nlist);
            oom_at = 0;
            if (rc == DYN_VEC_OK)
                break;
            FK_CHECK(rc == DYN_VEC_ENOMEM && !sample, "sample allocation %ld: rc %d", at, rc);
            points_train++;
        }
        t = train_params(nlist, 1, NULL);
        for (at = 1; at < 500; at++) {
            oom_calls = 0;
            oom_at = at;
            rc = dyn_vec_ivf_train(&v, &t, sample, ns);
            oom_at = 0;
            if (rc == DYN_VEC_OK)
                break;
            FK_CHECK(rc == DYN_VEC_ENOMEM && !dyn_vec_ivf_trained(&v) && !v.ivf->lists && !v.ivf->s.lut, "train allocation %ld: rc %d", at, rc);
            points_train++;
        }
        free(sample);
        FK_CHECK(rc == DYN_VEC_OK && points_init > 0 && points_train > 20, "init %ld and train %ld allocation points", points_init, points_train);
        dyn_vec_free(&v);

        fix_make(&f, &r, c);
        add_rows(&f, ids, x, 8, 1, "seed rows");
        before = snap_take(&f.v);
        FK_CHECK(dyn_vec_ivf_search(&f.v, q, 8, 0, 12, NULL, want, &nout) == DYN_VEC_OK && nout == 8, "search");
        for (at = 1; at < 2000; at++) {
            oom_calls = 0;
            oom_at = at;
            rc = dyn_vec_ivf_add(&f.v, ids + 8, x + 8 * D, N - 8, 1, NULL, NULL);
            oom_at = 0;
            if (rc == DYN_VEC_OK)
                break;
            FK_CHECK(rc == DYN_VEC_ENOMEM, "add allocation %ld: rc %d", at, rc);
            after = snap_take(&f.v);
            FK_CHECK(snap_same(&before, &after), "add allocation %ld changed the index", at);
            for (i = 8; i < N; i++)
                if (dyn_vec_find(&f.v, ids[i]) != DYN_VEC_NONE)
                    break;
            FK_CHECK(i == N, "add allocation %ld left id %u findable", at, i);
            FK_CHECK(dyn_vec_ivf_search(&f.v, q, 8, 0, 12, NULL, out, &nout) == DYN_VEC_OK && nout == 8 && !memcmp(out, want, sizeof out), "add allocation %ld changed the results", at);
            snap_free(&after);
            points_add++;
        }
        FK_CHECK(rc == DYN_VEC_OK && points_add > 8, "add: %ld allocation points, rc %d", points_add, rc);
        for (i = 8; i < N; i++)
            vivf_ref_add(&f.ref, ids[i], x + (size_t)i * D);
        check_lists(&f.v, "after refused adds");
        after = snap_take(&f.v);
        p = params(&c, DYN_VEC_IVFPQ);
        FK_CHECK(dyn_vec_init(&v, &p) == DYN_VEC_OK && train_index(&v, f.x, c.n, 1, NULL) == DYN_VEC_OK, "twin");
        FK_CHECK(dyn_vec_ivf_add(&v, ids, x, 8, 1, NULL, NULL) == DYN_VEC_OK && dyn_vec_ivf_add(&v, ids + 8, x + 8 * D, N - 8, 1, NULL, NULL) == DYN_VEC_OK, "twin adds");
        twin = snap_take(&v);
        FK_CHECK(snap_same(&after, &twin), "an index that saw refused adds differs from one that did not");
        snap_free(&twin);
        dyn_vec_free(&v);
        snap_free(&after);
        snap_free(&before);

        for (at = 1; at < 20; at++) {
            oom_calls = 0;
            oom_at = at;
            rc = dyn_vec_ivf_search(&f.v, q, 8, 200, 12, NULL, out, &nout);
            oom_at = 0;
            if (rc == DYN_VEC_OK)
                break;
            FK_CHECK(rc == DYN_VEC_ENOMEM && !nout, "search allocation %ld: rc %d", at, rc);
            points_search++;
        }
        FK_CHECK(rc == DYN_VEC_OK && points_search == (c.rerank ? 1 : 0), "search: %ld allocation points", points_search);
        check_search(&f, q, 8, 200, 12, NULL, NULL, 0, "after refused searches");
        {
            long singles = 0;
            for (i = 0; i < 40; i++, one++) {
                for (at = 1; at < 40; at++) {
                    oom_calls = 0;
                    oom_at = at;
                    rc = dyn_vec_add(&f.v, one, x + (size_t)(i % N) * D);
                    oom_at = 0;
                    if (rc == DYN_VEC_OK)
                        break;
                    FK_CHECK(rc == DYN_VEC_ENOMEM && dyn_vec_find(&f.v, one) == DYN_VEC_NONE, "single add allocation %ld: rc %d", at, rc);
                    singles++;
                }
                vivf_ref_add(&f.ref, one, x + (size_t)(i % N) * D);
            }
            FK_CHECK(singles > 80, "single adds: %ld allocation points", singles);
            check_lists(&f.v, "after refused single adds");
            check_search(&f, q, 8, 0, 12, NULL, NULL, 0, "after refused single adds");
        }
        printf("  oom variant %u: init %ld train %ld add %ld search %ld points\n", variant, points_init, points_train, points_add, points_search);
        fix_free(&f);
    }
}

static void filter_ids(fix_t* f, const float* q, uint32_t k, uint32_t ef, uint32_t nprobe, const uint64_t* ids, uint32_t n,
    dyn_vec_hit_t* out, uint32_t* nout, const char* at)
{
    dyn_vec_filter_t flt;
    memset(&flt, 0, sizeof flt);
    flt.ids = ids;
    flt.nids = n;
    FK_CHECK(dyn_vec_ivf_search(&f->v, q, k, ef, nprobe, &flt, out, nout) == DYN_VEC_OK, "%s: filtered search", at);
    check_search(f, q, k, ef, nprobe, &flt, ids, n, at);
}

static void two_clusters(fix_t* f, cfg_t c)
{
    dyn_vec_params_t p = params(&c, DYN_VEC_IVFPQ);
    uint32_t i;
    memset(f, 0, sizeof *f);
    f->c = c;
    f->x = (float*)xm((size_t)c.n * sizeof(float));
    for (i = 0; i < c.n; i++)
        f->x[i] = (i & 1 ? 10.0f : 0.0f) + (float)(i % 64) / 64.0f - 0.5f;
    f->x[0] = -3.0f;
    f->x[1] = 13.0f;
    FK_CHECK(dyn_vec_init(&f->v, &p) == DYN_VEC_OK && train_index(&f->v, f->x, c.n, 1, NULL) == DYN_VEC_OK, "two clusters train");
    f->ref.rerank = (int)c.rerank;
    f->ref.factor = c.factor ? c.factor : 1;
    f->ref.exact = (int)c.exact;
    vivf_ref_train(&f->ref, 1, c.metric, 1, 2, NIT, NIT, c.seed, f->x, c.n);
    FK_CHECK(vpq_ref_same_model(&f->ref.pq, &f->v.ivf->pq), "two clusters model");
}

static void test_filter_switch(void)
{
    const float a = -3.0f, b = 8.0f, q = 4.4f, filler = 0.0f;
    dyn_vec_hit_t out[4];
    uint64_t ids[3] = { 1, 2, 900 }, many[40];
    uint32_t nout, i, live, pass;
    many[0] = 1;
    many[1] = 2;
    for (i = 2; i < 40; i++)
        many[i] = 900 + i;
    for (pass = 0; pass < 3; pass++) {
        cfg_t c = { 0 };
        fix_t f;
        c.dim = 1;
        c.metric = DYN_VEC_L2;
        c.m = 1;
        c.nlist = 2;
        c.n = 256;
        c.seed = 3;
        c.exact = pass != 1;
        c.rerank = pass == 2;
        two_clusters(&f, c);
        add_rows(&f, ids, &a, 1, 1, "far row of the near list");
        add_rows(&f, ids + 1, &b, 1, 1, "near row of the far list");
        for (i = 2; i < 31; i++) {
            uint64_t id = 100 + i;
            add_rows(&f, &id, &filler, 1, 1, "filler");
        }
        filter_ids(&f, &q, 1, 64, 1, many, 40, out, &nout, "card above live, within the pool");
        FK_CHECK(nout == 1 && out[0].s == (c.exact ? 2u : 1u), "card 40 live 31 exact %u rerank %u: id %llu", c.exact, c.rerank, (unsigned long long)out[0].s);
        if (c.rerank) {
            uint64_t five[5] = { 1, 2, 900, 901, 902 };
            filter_ids(&f, &q, 1, 1, 1, ids, 3, out, &nout, "card 3 within the rerank pool");
            FK_CHECK(nout == 1 && out[0].s == 2u, "rerank pool, card 3: id %llu", (unsigned long long)out[0].s);
            filter_ids(&f, &q, 1, 1, 1, five, 5, out, &nout, "card 5 past the rerank pool");
            FK_CHECK(nout == 1 && out[0].s == 1u, "rerank pool, card 5: id %llu", (unsigned long long)out[0].s);
            fix_free(&f);
            continue;
        }
        for (live = 31; live <= 32; live++) {
            filter_ids(&f, &q, 1, 1, 1, ids, 2, out, &nout, "card 2 around live/16");
            FK_CHECK(nout == 1 && out[0].s == (c.exact && live == 32 ? 2u : 1u), "live %u exact %u: id %llu", live, c.exact, (unsigned long long)out[0].s);
            filter_ids(&f, &q, 1, 2, 1, ids, 2, out, &nout, "card 2 at the pool");
            FK_CHECK(nout == 1 && out[0].s == (c.exact ? 2u : 1u), "ef 2 live %u exact %u: id %llu", live, c.exact, (unsigned long long)out[0].s);
            filter_ids(&f, &q, 1, 2, 1, ids, 3, out, &nout, "card 3 past the pool");
            FK_CHECK(nout == 1 && out[0].s == 1u, "card 3 ef 2 live %u: id %llu", live, (unsigned long long)out[0].s);
            if (live == 31) {
                uint64_t id = 500;
                add_rows(&f, &id, &filler, 1, 1, "to 32");
            }
        }
        FK_CHECK((f.v.ivf->at_cap != 0) == (c.exact != 0), "position table built %u with exact %u", f.v.ivf->at_cap, c.exact);
        filter_ids(&f, &q, 1, 2, 1, ids, 0, out, &nout, "empty filter");
        FK_CHECK(nout == 0, "empty filter");
        fix_free(&f);
    }
}

static void test_filter_positions(void)
{
    fk_rng_t r = fk_stream("positions");
    uint32_t it, step, i;
    for (it = 0; it < fk_iters(9); it++) {
        enum { N = 300, D = 5 };
        cfg_t c = { 0 };
        fix_t f;
        float q[D];
        uint64_t next = 1, ids[12];
        dyn_vec_hit_t a[12], b[12];
        c.dim = D;
        c.metric = it % 3;
        c.nlist = it % 2 ? 40 : 3;
        c.rerank = it / 3 % 2;
        c.n = N;
        c.seed = it;
        c.exact = 1;
        t_direct = it % 3 == 0 ? 0 : it % 3 == 1 ? 4 : 0xFFFFFFFFu;
        fix_make(&f, &r, c);
        fill(&f, &r, 3, next);
        next += 3;
        for (step = 0; step < 14; step++) {
            uint32_t grow = step % 3 == 2 ? 90 + fk_below(&r, 120) : 1 + fk_below(&r, 5), na = 0, na_out, nb;
            uint64_t from;
            dyn_vec_filter_t flt;
            fill(&f, &r, grow, next);
            next += grow;
            if (fk_chance(&r, 50)) {
                uint64_t id = 1 + fk_below(&r, (uint32_t)next);
                FK_CHECK(dyn_vec_remove(&f.v, id) == vivf_ref_remove(&f.ref, id), "remove");
            }
            from = next > 40 && fk_chance(&r, 50) ? next - 1 - fk_below(&r, 30) : 1 + fk_below(&r, (uint32_t)next);
            for (i = 0; i < 12; i++) {
                from += 1 + fk_below(&r, 3);
                ids[na++] = from;
            }
            gen(&r, q, 1, D, c.metric, 0);
            filter_ids(&f, q, 8, 40, 1, ids, na, a, &na_out, "after growth");
            memset(&flt, 0, sizeof flt);
            flt.ids = ids;
            flt.nids = na;
            f.v.exact_fallback = 0;
            FK_CHECK(dyn_vec_ivf_search(&f.v, q, 8, 40, f.v.ivf->pq.nlist, &flt, b, &nb) == DYN_VEC_OK, "full probe");
            f.v.exact_fallback = 1;
            FK_CHECK(na_out == nb && !memcmp(a, b, (size_t)nb * sizeof *a), "exact path differs from the full probe (%u vs %u, metric %u)", na_out, nb, c.metric);
        }
        FK_CHECK(f.v.ivf->at_cap >= f.v.n && f.v.ivf->at_cap == f.v.cap, "table %u for cap %u", f.v.ivf->at_cap, f.v.cap);
        check_lists(&f.v, "positions");
        for (i = 0; i < f.v.ivf->pq.nlist; i++) {
            const vivf_list* l = &f.v.ivf->lists[i];
            uint32_t j, bad = 0;
            for (j = 0; j < l->len; j++)
                bad |= f.v.ivf->at_list[l->slot[j]] != i || f.v.ivf->at_pos[l->slot[j]] != j;
            FK_CHECK(!bad, "list %u: stale positions", i);
        }
        fix_free(&f);
    }
    t_direct = 32;
}

static void test_filter_direct_bits(void)
{
    fk_rng_t r = fk_stream("direct");
    uint32_t it;
    for (it = 0; it < fk_iters(60); it++) {
        enum { N = 256 };
        cfg_t c = { 0 };
        fix_t f;
        float *q, *tmp, *lut;
        uint8_t* code;
        uint32_t s, i, list, bad = 0;
        const float* from = NULL;
        c.dim = 1 + fk_below(&r, it % 7 == 0 ? 90 : 12);
        c.metric = it % 3;
        c.m = fk_below(&r, c.dim + 1);
        c.nlist = 1 + fk_below(&r, 40);
        c.n = N;
        c.seed = it;
        c.kind = it % 5 == 0 ? 2 : 0;
        fix_make(&f, &r, c);
        q = (float*)xm((size_t)c.dim * sizeof(float));
        tmp = (float*)xm((size_t)c.dim * sizeof(float));
        lut = (float*)xm((size_t)f.v.ivf->pq.m * 256 * sizeof(float));
        code = (uint8_t*)xm(f.v.ivf->pq.m);
        gen(&r, q, 1, c.dim, c.metric, c.kind);
        FK_CHECK(dyn_vpq_prepare(&f.v.ivf->pq, q, q) == DYN_VPQ_OK, "prepare");
        for (s = 0; s < 40; s++) {
            double tb, fb, x, y;
            list = fk_below(&r, f.v.ivf->pq.nlist);
            for (i = 0; i < f.v.ivf->pq.m; i++)
                code[i] = (uint8_t)fk_next(&r);
            tb = dyn_vpq_lut(&f.v.ivf->pq, q, list, tmp, lut);
            x = dyn_vpq_adc(lut, f.v.ivf->pq.m, code, tb);
            fb = dyn_vpq_from(&f.v.ivf->pq, q, list, tmp, &from);
            y = dyn_vpq_direct(&f.v.ivf->pq, from, code, fb);
            bad += memcmp(&x, &y, sizeof x) != 0 || memcmp(&tb, &fb, sizeof tb) != 0;
            {
                uint8_t* many = (uint8_t*)xm((size_t)f.v.ivf->pq.m * DYN_VPQ_LANES);
                const uint8_t* lane[DYN_VPQ_LANES];
                double got[DYN_VPQ_LANES], one;
                uint32_t k;
                for (i = 0; i < f.v.ivf->pq.m * DYN_VPQ_LANES; i++)
                    many[i] = (uint8_t)fk_next(&r);
                for (k = 0; k < DYN_VPQ_LANES; k++)
                    lane[k] = many + (size_t)k * f.v.ivf->pq.m;
                dyn_vpq_direct_lanes(&f.v.ivf->pq, from, lane, fb, got);
                for (k = 0; k < DYN_VPQ_LANES; k++) {
                    one = dyn_vpq_adc(lut, f.v.ivf->pq.m, lane[k], tb);
                    bad += memcmp(&one, &got[k], sizeof one) != 0;
                }
                free(many);
            }
        }
        FK_CHECK(!bad, "%u direct estimates differ from the table (dim %u m %u metric %u)", bad, c.dim, f.v.ivf->pq.m, c.metric);
        free(q);
        free(tmp);
        free(lut);
        free(code);
        fix_free(&f);
    }
}

static void test_filter_oom(void)
{
    fk_rng_t r = fk_stream("filter-oom");
    uint32_t metric, kind;
    for (metric = 0; metric < 3; metric++) {
        enum { N = 300, D = 6 };
        cfg_t c = { 0 };
        float q[D], x[200 * D];
        uint64_t allowed[5] = { 1, 3, 4, 200, 9000 }, more[200];
        uint32_t i;
        c.dim = D;
        c.metric = metric;
        c.nlist = 12;
        c.rerank = metric == 1;
        c.n = N;
        c.seed = metric;
        c.exact = 1;
        gen(&r, q, 1, D, metric, 0);
        gen(&r, x, 200, D, metric, 0);
        for (i = 0; i < 200; i++)
            more[i] = 5000 + i;
        for (kind = 0; kind < 3; kind++) {
            dyn_vec_filter_t flt;
            dyn_roar_t roar;
            dyn_bitset_t bits;
            dyn_vec_hit_t out[8];
            fix_t f;
            uint32_t nout, idx[5] = { 1, 3, 4, 200, 9000 };
            long at, points = 0, adds = 0;
            int rc = -1;
            snap_t before, after;
            fix_make(&f, &r, c);
            fill(&f, &r, 120, 0);
            memset(&flt, 0, sizeof flt);
            memset(&roar, 0, sizeof roar);
            dyn_bitset_init(&bits);
            for (i = 0; i < 5; i++)
                FK_CHECK(dyn_roar_add(&roar, idx[i]) >= 0, "roar");
            FK_CHECK(dyn_bitset_set_many(&bits, idx, 5) >= 0, "bits");
            if (kind == 0) {
                flt.ids = allowed;
                flt.nids = 5;
            } else if (kind == 1) {
                flt.roar = &roar;
            } else {
                flt.bits = &bits;
            }
            for (at = 1; at < 30; at++) {
                oom_calls = 0;
                oom_at = at;
                rc = dyn_vec_ivf_search(&f.v, q, 8, 40, 1, &flt, out, &nout);
                oom_at = 0;
                if (rc == DYN_VEC_OK)
                    break;
                FK_CHECK(rc == DYN_VEC_ENOMEM && !nout, "filtered search allocation %ld: rc %d", at, rc);
                points++;
            }
            FK_CHECK(rc == DYN_VEC_OK && points >= 3, "filter kind %u: %ld allocation points, rc %d", kind, points, rc);
            check_search(&f, q, 8, 40, 1, &flt, allowed, 5, "after refused filtered searches");
            before = snap_take(&f.v);
            for (at = 1; at < 200; at++) {
                oom_calls = 0;
                oom_at = at;
                rc = dyn_vec_ivf_add(&f.v, more, x, 200, 1, NULL, NULL);
                oom_at = 0;
                if (rc == DYN_VEC_OK)
                    break;
                FK_CHECK(rc == DYN_VEC_ENOMEM, "add with a position table, allocation %ld: rc %d", at, rc);
                after = snap_take(&f.v);
                FK_CHECK(snap_same(&before, &after), "add allocation %ld changed the index", at);
                snap_free(&after);
                check_search(&f, q, 8, 40, 1, &flt, allowed, 5, "after a refused add");
                adds++;
            }
            FK_CHECK(rc == DYN_VEC_OK && adds > 8, "add: %ld allocation points", adds);
            for (i = 0; i < 200; i++)
                vivf_ref_add(&f.ref, more[i], x + (size_t)i * D);
            check_search(&f, q, 8, 400, 1, NULL, NULL, 0, "after the add");
            allowed[4] = 5199;
            if (kind == 0)
                check_search(&f, q, 8, 40, 1, &flt, allowed, 5, "new id after the add");
            allowed[4] = 9000;
            snap_free(&before);
            dyn_roar_clear(&roar);
            dyn_bitset_free(&bits);
            fix_free(&f);
        }
    }
}

int main(void)
{
    fk_init("test_veck_ivf");
    if (fk_only("model"))
        test_model();
    if (fk_only("churn"))
        test_churn();
    if (fk_only("churn-oom"))
        test_churn_oom();
    if (fk_only("flat"))
        test_flat_oracle();
    if (fk_only("decoded"))
        test_decoded_distance();
    if (fk_only("extension"))
        test_probe_extension();
    if (fk_only("pool"))
        test_pool();
    if (fk_only("sample"))
        test_sample();
    if (fk_only("ties"))
        test_ties();
    if (fk_only("threads"))
        test_threads_and_chunks();
    if (fk_only("limits"))
        test_errors_and_limits();
    if (fk_only("poll"))
        test_poll();
    if (fk_only("batch-dups"))
        test_batch_duplicates();
    if (fk_only("oom"))
        test_oom();
    if (fk_only("filter-switch"))
        test_filter_switch();
    if (fk_only("filter-positions"))
        test_filter_positions();
    if (fk_only("filter-direct"))
        test_filter_direct_bits();
    if (fk_only("filter-oom"))
        test_filter_oom();
    return fk_done("test_veck_ivf");
}
