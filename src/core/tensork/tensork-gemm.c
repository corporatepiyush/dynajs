#include "tensork.h"
#include "tensork-int.h"

#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#ifndef TK_KC
#define TK_KC 512u
#endif
#ifndef TK_MC
#define TK_MC 128u
#endif
#ifndef TK_NC
#define TK_NC 1024u
#endif
#define TK_PAR_FLOPS 2000000.0
#define TK_SMALL_M 3u
#define TK_STACK_BYTES (TK_NOINIT_REAL ? 49152u : 0u)
#define TK_CHUNK 64u
#define TK_MAX_TILE 256u

static inline float tk_ldf(const float* p)
{
    float f;
    memcpy(&f, p, sizeof f);
    return f;
}

static inline void tk_stf(float* p, float f)
{
    memcpy(p, &f, sizeof f);
}

static inline float tk_ld_f32(const uint8_t* p)
{
    float f;
    memcpy(&f, p, sizeof f);
    return f;
}

static inline float tk_ld_f16(const uint8_t* p)
{
    uint16_t h;
    memcpy(&h, p, sizeof h);
    return tk_f16_to_f32(h);
}

static inline float tk_ld_bf16(const uint8_t* p)
{
    uint16_t h;
    memcpy(&h, p, sizeof h);
    return tk_bf16_to_f32(h);
}

static size_t tk_round64(size_t n)
{
    return (n + 63u) & ~(size_t)63u;
}

typedef struct {
    void (*body)(void* arg, size_t task, unsigned worker);
    void* arg;
    size_t ntasks;
    atomic_size_t next;
    const tk_opts_t* o;
    pthread_t owner;
    atomic_int* rc;
} tk_pf_t;

static void tk_pf_worker(void* a, unsigned w, unsigned nw)
{
    tk_pf_t* p = (tk_pf_t*)a;
    (void)nw;
    for (;;) {
        size_t t;
        if (p->o && ((p->o->cancel && *p->o->cancel) || (p->o->stop && pthread_equal(pthread_self(), p->owner) && p->o->stop(p->o->stop_ctx)))) {
            atomic_store(p->rc, TK_ECANCEL);
            break;
        }
        if (atomic_load(p->rc) != TK_OK)
            break;
        t = atomic_fetch_add(&p->next, 1);
        if (t >= p->ntasks)
            break;
        p->body(p->arg, t, w);
    }
}

static void tk_par_for(const tk_opts_t* o, unsigned nw, size_t ntasks, void (*body)(void*, size_t, unsigned), void* arg, atomic_int* rc)
{
    tk_pf_t p;
    p.body = body;
    p.arg = arg;
    p.ntasks = ntasks;
    atomic_init(&p.next, 0);
    p.o = o;
    p.owner = pthread_self();
    p.rc = rc;
    if (nw <= 1 || !o || !o->runner || !o->runner->run) {
        tk_pf_worker(&p, 0, 1);
        return;
    }
    if (tk_stopped(o)) {
        atomic_store(rc, TK_ECANCEL);
        return;
    }
    (void)o->runner->run(o->runner->ctx, nw, tk_pf_worker, &p);
}

static unsigned tk_plan_workers(const tk_opts_t* o, double flops, size_t tasks)
{
    unsigned nw;
    if (!o || !o->runner || !o->runner->run)
        return 1;
    nw = o->nthreads ? o->nthreads : o->runner->max_workers;
    if (o->runner->max_workers && nw > o->runner->max_workers)
        nw = o->runner->max_workers;
    if (nw < 1)
        nw = 1;
    if (flops < TK_PAR_FLOPS)
        return 1;
    if ((size_t)nw > tasks)
        nw = (unsigned)tasks;
    return nw < 1 ? 1u : nw;
}

static int tk_dt_float(int dt)
{
    return dt == TK_F32 || dt == TK_F16 || dt == TK_BF16;
}

static inline int tk_ld_small(size_t rows, size_t cols, size_t ld)
{
    return rows <= ((size_t)1 << 24) && ld <= ((size_t)1 << 24) && ld >= cols;
}

static int tk_ld_ok(size_t rows, size_t cols, size_t ld, size_t es)
{
    size_t span, bytes;
    if (rows == 0 || cols == 0)
        return 1;
    if (ld < cols)
        return 0;
    if (tk_mul_size(rows - 1, ld, &span) || span > SIZE_MAX - cols)
        return 0;
    return tk_mul_size(span + cols, es, &bytes) == 0;
}

typedef struct {
    const tk_kern_t* k;
    int ta, tb, adt, bdt;
    size_t m, n, kd, mc, mr, nr;
    float alpha, beta;
    const uint8_t* a;
    const uint8_t* b;
    size_t lda, ldb, ldc;
    float* c;
    size_t jc, nc, pc, kc, npan, cpan, jchunks, ic_blocks;
    int first;
    float* bpack;
    float* apack;
    size_t apack_stride;
} tk_g_t;

static void tk_pack_panel(const tk_kern_t* kern, const uint8_t* src, int dt, size_t sl, size_t sk, size_t valid, size_t kc, unsigned P, float* out)
{
    size_t es = tk_dtype_esize(dt), l, kk;
    if (sk == 1 && dt != TK_F32) {
        TK_NOINIT float tmp[TK_KC];
        for (l = 0; l < valid; l++) {
            const uint8_t* p = src + l * sl * es;
            if (dt == TK_F16) {
                TK_NOINIT uint16_t h[TK_KC];
                memcpy(h, p, kc * 2);
                kern->f16_to_f32(tmp, h, kc);
            } else {
                for (kk = 0; kk < kc; kk++)
                    tmp[kk] = tk_ld_bf16(p + kk * 2);
            }
            for (kk = 0; kk < kc; kk++)
                out[kk * P + l] = tmp[kk];
        }
    } else if (sk == 1) {
        size_t l4 = valid & ~(size_t)3;
        for (l = 0; l < l4; l += 4) {
            const uint8_t* p0 = src + l * sl * 4;
            const uint8_t* p1 = p0 + sl * 4;
            const uint8_t* p2 = p1 + sl * 4;
            const uint8_t* p3 = p2 + sl * 4;
            size_t k4 = kc & ~(size_t)3;
            for (kk = 0; kk < k4; kk += 4) {
                float v0[4], v1[4], v2[4], v3[4];
                unsigned r;
                memcpy(v0, p0 + kk * 4, 16);
                memcpy(v1, p1 + kk * 4, 16);
                memcpy(v2, p2 + kk * 4, 16);
                memcpy(v3, p3 + kk * 4, 16);
                for (r = 0; r < 4; r++) {
                    float* o = out + (kk + r) * P + l;
                    o[0] = v0[r];
                    o[1] = v1[r];
                    o[2] = v2[r];
                    o[3] = v3[r];
                }
            }
            for (; kk < kc; kk++) {
                float* o = out + kk * P + l;
                o[0] = tk_ld_f32(p0 + kk * 4);
                o[1] = tk_ld_f32(p1 + kk * 4);
                o[2] = tk_ld_f32(p2 + kk * 4);
                o[3] = tk_ld_f32(p3 + kk * 4);
            }
        }
        for (; l < valid; l++) {
            const uint8_t* p = src + l * sl * 4;
            for (kk = 0; kk < kc; kk++)
                out[kk * P + l] = tk_ld_f32(p + kk * 4);
        }
    } else {
        for (kk = 0; kk < kc; kk++) {
            const uint8_t* p = src + kk * sk * es;
            if (dt == TK_F32 && sl == 1) {
                memcpy(out + kk * P, p, valid * 4);
            } else if (dt == TK_F32) {
                for (l = 0; l < valid; l++)
                    out[kk * P + l] = tk_ld_f32(p + l * sl * 4);
            } else if (dt == TK_F16) {
                for (l = 0; l < valid; l++)
                    out[kk * P + l] = tk_ld_f16(p + l * sl * 2);
            } else {
                for (l = 0; l < valid; l++)
                    out[kk * P + l] = tk_ld_bf16(p + l * sl * 2);
            }
        }
    }
    if (valid < P)
        for (kk = 0; kk < kc; kk++)
            for (l = valid; l < P; l++)
                out[kk * P + l] = 0.0f;
}

static void tk_pack_b_task(void* arg, size_t p, unsigned worker)
{
    tk_g_t* g = (tk_g_t*)arg;
    size_t lane0 = g->jc + p * g->nr, valid = g->n - lane0, off, es = tk_dtype_esize(g->bdt);
    (void)worker;
    if (valid > g->nr)
        valid = g->nr;
    off = g->tb ? lane0 * g->ldb + g->pc : g->pc * g->ldb + lane0;
    tk_pack_panel(g->k, g->b + off * es, g->bdt, g->tb ? g->ldb : 1, g->tb ? 1 : g->ldb, valid, g->kc, (unsigned)g->nr, g->bpack + p * g->nr * g->kc);
}

static void tk_merge_tile(const tk_g_t* g, const float* tile, size_t i0, size_t j0, size_t mre, size_t nre)
{
    size_t r, c;
    for (r = 0; r < mre; r++) {
        float* row = g->c + (i0 + r) * g->ldc + j0;
        const float* t = tile + r * g->nr;
        if (g->first && g->beta == 0.0f) {
            for (c = 0; c < nre; c++)
                tk_stf(row + c, g->alpha * t[c]);
        } else if (g->first) {
            for (c = 0; c < nre; c++)
                tk_stf(row + c, g->beta * tk_ldf(row + c) + g->alpha * t[c]);
        } else {
            for (c = 0; c < nre; c++)
                tk_stf(row + c, tk_ldf(row + c) + g->alpha * t[c]);
        }
    }
}

static void tk_compute_task(void* arg, size_t task, unsigned worker)
{
    tk_g_t* g = (tk_g_t*)arg;
    size_t ic = (task / g->jchunks) * g->mc, jt = task % g->jchunks;
    size_t mcur = g->m - ic, nap, ip, jp, p0 = jt * g->cpan, p1 = p0 + g->cpan, es = tk_dtype_esize(g->adt);
    float* ap = g->apack + (size_t)worker * g->apack_stride;
    _Alignas(64) TK_NOINIT float tile[TK_MAX_TILE];
    if (mcur > g->mc)
        mcur = g->mc;
    nap = (mcur + g->mr - 1) / g->mr;
    for (ip = 0; ip < nap; ip++) {
        size_t lane0 = ic + ip * g->mr, valid = g->m - lane0, off;
        if (valid > g->mr)
            valid = g->mr;
        off = g->ta ? g->pc * g->lda + lane0 : lane0 * g->lda + g->pc;
        tk_pack_panel(g->k, g->a + off * es, g->adt, g->ta ? 1 : g->lda, g->ta ? g->lda : 1, valid, g->kc, (unsigned)g->mr, ap + ip * g->mr * g->kc);
    }
    if (p1 > g->npan)
        p1 = g->npan;
    for (jp = p0; jp < p1; jp++) {
        size_t j0 = g->jc + jp * g->nr, nre = g->n - j0;
        if (nre > g->nr)
            nre = g->nr;
        for (ip = 0; ip < nap; ip++) {
            size_t i0 = ic + ip * g->mr, mre = g->m - i0;
            if (mre > g->mr)
                mre = g->mr;
            g->k->micro(g->kc, ap + ip * g->mr * g->kc, g->bpack + jp * g->nr * g->kc, tile);
            tk_merge_tile(g, tile, i0, j0, mre, nre);
        }
    }
}

typedef struct {
    const tk_kern_t* k;
    size_t m, n, kd, ldc, lda, ldb;
    float alpha, beta;
    const float* a;
    const float* b;
    float* c;
} tk_small_t;

static void tk_small_task(void* arg, size_t t, unsigned worker)
{
    tk_small_t* s = (tk_small_t*)arg;
    size_t j0 = t * TK_CHUNK, j1 = j0 + TK_CHUNK, j, i;
    (void)worker;
    if (j1 > s->n)
        j1 = s->n;
    for (i = 0; i < s->m; i++) {
        for (j = j0; j < j1; j++) {
            float d = s->alpha * s->k->dot_f32(s->a + i * s->lda, s->b + j * s->ldb, s->kd);
            float* cp = s->c + i * s->ldc + j;
            tk_stf(cp, s->beta == 0.0f ? d : s->beta * tk_ldf(cp) + d);
        }
    }
}

typedef struct {
    size_t kc, mc, npan_max, bbytes, abytes, total;
    unsigned nw;
} tk_plan_t;

static int tk_plan(const tk_kern_t* k, unsigned nw, size_t m, size_t n, size_t kd, tk_plan_t* p)
{
    size_t nc, rn, bf, af, ab, mfit;
    p->kc = kd < TK_KC ? kd : TK_KC;
    p->mc = (TK_MC / k->mr) * k->mr;
    mfit = m > SIZE_MAX - k->mr ? m : ((m + k->mr - 1) / k->mr) * k->mr;
    if (mfit && mfit < p->mc)
        p->mc = mfit;
    nc = (TK_NC / k->nr) * k->nr;
    rn = n < nc ? ((n + k->nr - 1) / k->nr) * k->nr : nc;
    p->npan_max = rn / k->nr;
    p->nw = nw < 1 ? 1 : nw;
    if (tk_mul_size(rn, p->kc, &bf) || tk_mul_size(bf, sizeof(float), &p->bbytes))
        return TK_EOVERFLOW;
    if (tk_mul_size(p->mc, p->kc, &af) || tk_mul_size(af, sizeof(float), &ab))
        return TK_EOVERFLOW;
    p->abytes = tk_round64(ab);
    p->bbytes = tk_round64(p->bbytes);
    if (tk_mul_size(p->abytes, p->nw, &p->total) || p->total > SIZE_MAX - p->bbytes - 256)
        return TK_EOVERFLOW;
    p->total += p->bbytes + 256;
    return TK_OK;
}

size_t tk_gemm_scratch(const tk_kern_t* k, unsigned nthreads, size_t m, size_t n, size_t kdim)
{
    tk_plan_t p;
    if (!k)
        k = tk_kern_best();
    if (tk_plan(k, nthreads, m, n, kdim, &p))
        return 0;
    return p.total;
}

int tk_tiny_fits(const tk_kern_t* k, int ta, int tb, size_t m, size_t n, size_t kd)
{
    if (!k || !k->tiny || kd == 0 || kd > TK_TINY_KD || m == 0 || n == 0)
        return 0;
    if (tb && !ta && k->tier != TK_T_SCALAR && (m < 2 || m * n > (size_t)TK_TINY_DOT_RATIO * kd))
        return 0;
    if (m > k->tiny_macs || n > k->tiny_macs)
        return 0;
    return m * n * kd <= k->tiny_macs;
}

void tk_tiny_scalar(int ta, int tb, size_t m, size_t n, size_t kd, float alpha, const float* a, size_t lda, const float* b, size_t ldb, float beta, float* c, size_t ldc)
{
    size_t i, j, p;
    for (i = 0; i < m; i++)
        for (j = 0; j < n; j++) {
            float acc = 0.0f, v;
            float* cp = c + i * ldc + j;
            for (p = 0; p < kd; p++)
                acc += tk_ldf32(a + (ta ? p * lda + i : i * lda + p)) * tk_ldf32(b + (tb ? j * ldb + p : p * ldb + j));
            v = alpha * acc;
            tk_stf(cp, beta == 0.0f ? v : beta * tk_ldf(cp) + v);
        }
}

static int tk_scale_c(size_t m, size_t n, float beta, float* c, size_t ldc)
{
    size_t i, j;
    for (i = 0; i < m; i++)
        for (j = 0; j < n; j++)
            tk_stf(c + i * ldc + j, beta == 0.0f ? 0.0f : beta * tk_ldf(c + i * ldc + j));
    return TK_OK;
}

static __attribute__((noinline)) int tk_gemm_packed(const tk_opts_t* o, int ta, int tb, size_t m, size_t n, size_t kd, float alpha,
    const void* a, int adt, size_t lda, const void* b, int bdt, size_t ldb, float beta, float* c, size_t ldc)
{
    tk_g_t g;
    tk_plan_t pl;
    _Alignas(64) TK_NOINIT uint8_t stackbuf[TK_STACK_BYTES + 64];
    tk_arena_t tmp, *ar;
    const tk_kern_t* k;
    atomic_int rc;
    size_t mark, jc, pc, ntask, ar_r, ar_c;
    unsigned nw;
    double flops;
    int own = 0, r;
    if (!tk_dt_float(adt) || !tk_dt_float(bdt))
        return TK_EINVAL;
    if (m == 0 || n == 0)
        return TK_OK;
    if (!c)
        return TK_EINVAL;
    ar_r = m;
    ar_c = n;
    if (!tk_ld_ok(ar_r, ar_c, ldc, sizeof(float)))
        return TK_EINVAL;
    if (kd == 0 || alpha == 0.0f)
        return tk_scale_c(m, n, beta, c, ldc);
    if (!a || !b || !tk_ld_ok(ta ? kd : m, ta ? m : kd, lda, tk_dtype_esize(adt)) || !tk_ld_ok(tb ? n : kd, tb ? kd : n, ldb, tk_dtype_esize(bdt)))
        return TK_EINVAL;
    k = o && o->kern ? o->kern : tk_kern_best();
    flops = 2.0 * (double)m * (double)n * (double)kd;
    atomic_init(&rc, TK_OK);
    if (m <= TK_SMALL_M && tb && !ta && adt == TK_F32 && bdt == TK_F32 && (((uintptr_t)a | (uintptr_t)b) & 3u) == 0) {
        tk_small_t s;
        size_t nt = (n + TK_CHUNK - 1) / TK_CHUNK;
        s.k = k;
        s.m = m;
        s.n = n;
        s.kd = kd;
        s.ldc = ldc;
        s.lda = lda;
        s.ldb = ldb;
        s.alpha = alpha;
        s.beta = beta;
        s.a = (const float*)a;
        s.b = (const float*)b;
        s.c = c;
        nw = tk_plan_workers(o, flops, nt);
        tk_par_for(o, nw, nt, tk_small_task, &s, &rc);
        return atomic_load(&rc);
    }
    nw = tk_plan_workers(o, flops, (size_t)(((m + k->mr * 4 - 1) / (k->mr * 4)) * ((n + k->nr * 4 - 1) / (k->nr * 4))));
    r = tk_plan(k, nw, m, n, kd, &pl);
    if (r)
        return r;
    if (o && o->scratch) {
        ar = o->scratch;
    } else if (pl.total <= TK_STACK_BYTES) {
        (void)tk_arena_init(&tmp, stackbuf, sizeof stackbuf);
        ar = &tmp;
    } else {
        r = tk_arena_create(&tmp, pl.total);
        if (r)
            return r;
        ar = &tmp;
        own = 1;
    }
    mark = tk_arena_mark(ar);
    memset(&g, 0, sizeof g);
    g.k = k;
    g.ta = ta;
    g.tb = tb;
    g.adt = adt;
    g.bdt = bdt;
    g.m = m;
    g.n = n;
    g.kd = kd;
    g.mr = k->mr;
    g.nr = k->nr;
    g.mc = pl.mc;
    g.alpha = alpha;
    g.beta = beta;
    g.a = (const uint8_t*)a;
    g.b = (const uint8_t*)b;
    g.lda = lda;
    g.ldb = ldb;
    g.ldc = ldc;
    g.c = c;
    g.bpack = (float*)tk_arena_alloc(ar, pl.bbytes);
    g.apack_stride = pl.abytes / sizeof(float);
    g.apack = (float*)tk_arena_alloc(ar, pl.abytes * pl.nw);
    if (!g.bpack || !g.apack) {
        r = TK_ENOMEM;
        goto out;
    }
    g.ic_blocks = (m + pl.mc - 1) / pl.mc;
    for (jc = 0; jc < n && atomic_load(&rc) == TK_OK; jc += (TK_NC / k->nr) * k->nr) {
        size_t ncw = (TK_NC / k->nr) * k->nr;
        g.jc = jc;
        g.nc = n - jc < ncw ? n - jc : ncw;
        g.npan = (g.nc + k->nr - 1) / k->nr;
        for (pc = 0; pc < kd && atomic_load(&rc) == TK_OK; pc += TK_KC) {
            size_t cp;
            g.pc = pc;
            g.kc = kd - pc < TK_KC ? kd - pc : TK_KC;
            g.first = pc == 0;
            tk_par_for(o, tk_plan_workers(o, flops, g.npan), g.npan, tk_pack_b_task, &g, &rc);
            if (atomic_load(&rc) != TK_OK)
                break;
            cp = g.npan;
            while (cp > 2 && g.ic_blocks * ((g.npan + cp - 1) / cp) < 4u * pl.nw)
                cp = (cp + 1) / 2;
            g.cpan = cp;
            g.jchunks = (g.npan + cp - 1) / cp;
            ntask = g.ic_blocks * g.jchunks;
            tk_par_for(o, pl.nw < ntask ? pl.nw : (unsigned)ntask, ntask, tk_compute_task, &g, &rc);
        }
    }
    r = atomic_load(&rc);
out:
    tk_arena_release(ar, mark);
    if (own)
        tk_arena_destroy(&tmp);
    return r;
}

int tk_gemm(const tk_opts_t* o, int ta, int tb, size_t m, size_t n, size_t kd, float alpha,
    const void* a, int adt, size_t lda, const void* b, int bdt, size_t ldb, float beta, float* c, size_t ldc)
{
    if (adt == TK_F32 && bdt == TK_F32 && m && n && kd && alpha != 0.0f && a && b && c) {
        const tk_kern_t* k = o && o->kern ? o->kern : tk_kern_best();
        if (tk_tiny_fits(k, ta, tb, m, n, kd) && tk_ld_small(m, n, ldc) && tk_ld_small(ta ? kd : m, ta ? m : kd, lda) && tk_ld_small(tb ? n : kd, tb ? kd : n, ldb)) {
            if (tk_stopped(o))
                return TK_ECANCEL;
            k->tiny(ta, tb, m, n, kd, alpha, (const float*)a, lda, (const float*)b, ldb, beta, c, ldc);
            return TK_OK;
        }
    }
    return tk_gemm_packed(o, ta, tb, m, n, kd, alpha, a, adt, lda, b, bdt, ldb, beta, c, ldc);
}

int tk_gemm_ref(int ta, int tb, size_t m, size_t n, size_t kd, float alpha, const float* a, size_t lda,
    const float* b, size_t ldb, float beta, float* c, size_t ldc)
{
    size_t i, j, p;
    for (i = 0; i < m; i++) {
        for (j = 0; j < n; j++) {
            double acc = 0.0;
            float* cp = c + i * ldc + j;
            if (alpha != 0.0f && kd != 0) {
                for (p = 0; p < kd; p++) {
                    double av = (double)tk_ldf(a + (ta ? p * lda + i : i * lda + p));
                    double bv = (double)tk_ldf(b + (tb ? j * ldb + p : p * ldb + j));
                    acc += av * bv;
                }
            }
            if (alpha == 0.0f || kd == 0)
                acc = 0.0;
            tk_stf(cp, beta == 0.0f ? (float)((double)alpha * acc) : (float)((double)beta * (double)tk_ldf(cp) + (double)alpha * acc));
        }
    }
    return TK_OK;
}

typedef struct {
    const float* a;
    size_t lda, kd, nb;
    tk_q8_0_t* aq;
    int rows_ok;
    atomic_int* rc;
} tk_qa_t;

static void tk_quant_rows_task(void* arg, size_t i, unsigned worker)
{
    tk_qa_t* q = (tk_qa_t*)arg;
    int r = tk_quantize_q8_0(q->a + i * q->lda, q->kd, q->aq + i * q->nb);
    (void)worker;
    if (r)
        atomic_store(q->rc, r);
}

typedef struct {
    const tk_kern_t* k;
    size_t m, n, nb, ldc;
    float alpha, beta;
    const tk_q8_0_t* aq;
    const uint8_t* w;
    int wdt;
    size_t wrow;
    float* c;
} tk_qg_t;

static void tk_qgemm_task(void* arg, size_t t, unsigned worker)
{
    tk_qg_t* g = (tk_qg_t*)arg;
    size_t j0 = t * 16, j1 = j0 + 16, i, j;
    size_t m = g->m, nb = g->nb, ldc = g->ldc, wrow = g->wrow;
    float alpha = g->alpha, beta = g->beta;
    const tk_q8_0_t* aq = g->aq;
    const uint8_t* w = g->w;
    float* c = g->c;
    (void)worker;
    if (j1 > g->n)
        j1 = g->n;
#define TK_QGEMM_NEST(QTYPE, DOT_FN, USE_BETA)                                                         \
    do {                                                                                               \
        for (i = 0; i < m; i++) {                                                                      \
            float* row = c + i * ldc;                                                                  \
            const tk_q8_0_t* arow = aq + i * nb;                                                       \
            for (j = j0; j < j1; j++) {                                                                \
                float d = (DOT_FN)(nb, (const QTYPE*)(const void*)(w + j * wrow), arow) * alpha;       \
                tk_stf(row + j, (USE_BETA) ? (beta * tk_ldf(row + j) + d) : d);                        \
            }                                                                                          \
        }                                                                                              \
    } while (0)

    if (g->wdt == TK_Q8_0) {
        float (*dot)(size_t, const tk_q8_0_t*, const tk_q8_0_t*) = g->k->dot_q8_0;
        if (beta == 0.0f)
            TK_QGEMM_NEST(tk_q8_0_t, dot, 0);
        else
            TK_QGEMM_NEST(tk_q8_0_t, dot, 1);
    } else {
        float (*dot)(size_t, const tk_q4_0_t*, const tk_q8_0_t*) = g->k->dot_q4_0;
        if (beta == 0.0f)
            TK_QGEMM_NEST(tk_q4_0_t, dot, 0);
        else
            TK_QGEMM_NEST(tk_q4_0_t, dot, 1);
    }
#undef TK_QGEMM_NEST
}

size_t tk_gemm_q_scratch(size_t m, size_t kdim)
{
    size_t nb = kdim / TK_QBLOCK, tot;
    if (tk_mul_size(m, nb, &tot) || tk_mul_size(tot, sizeof(tk_q8_0_t), &tot) || tot > SIZE_MAX - 128)
        return 0;
    return tk_round64(tot) + 128;
}

int tk_gemm_q(const tk_opts_t* o, size_t m, size_t n, size_t kd, float alpha, const float* a, size_t lda,
    const void* w, int wdt, float beta, float* c, size_t ldc)
{
    tk_qa_t qa;
    tk_qg_t g;
    tk_arena_t tmp, *ar;
    atomic_int rc;
    size_t mark, nb = kd / TK_QBLOCK, need, nt;
    int own = 0, r;
    unsigned nw;
    double flops;
    if ((wdt != TK_Q8_0 && wdt != TK_Q4_0) || kd % TK_QBLOCK != 0)
        return TK_EINVAL;
    if (((uintptr_t)w & 1u) != 0)
        return TK_EINVAL;
    if (m == 0 || n == 0)
        return TK_OK;
    if (!c || !tk_ld_ok(m, n, ldc, sizeof(float)))
        return TK_EINVAL;
    if (kd == 0 || alpha == 0.0f)
        return tk_scale_c(m, n, beta, c, ldc);
    if (!a || !w || !tk_ld_ok(m, kd, lda, sizeof(float)))
        return TK_EINVAL;
    need = tk_gemm_q_scratch(m, kd);
    if (need == 0)
        return TK_EOVERFLOW;
    if (o && o->scratch) {
        ar = o->scratch;
    } else {
        r = tk_arena_create(&tmp, need);
        if (r)
            return r;
        ar = &tmp;
        own = 1;
    }
    mark = tk_arena_mark(ar);
    atomic_init(&rc, TK_OK);
    qa.aq = (tk_q8_0_t*)tk_arena_alloc(ar, need - 64);
    if (!qa.aq) {
        r = TK_ENOMEM;
        goto out;
    }
    qa.a = a;
    qa.lda = lda;
    qa.kd = kd;
    qa.nb = nb;
    qa.rc = &rc;
    qa.rows_ok = 1;
    flops = 2.0 * (double)m * (double)n * (double)kd;
    nw = tk_plan_workers(o, flops, m);
    tk_par_for(o, nw, m, tk_quant_rows_task, &qa, &rc);
    if (atomic_load(&rc) != TK_OK) {
        r = atomic_load(&rc);
        goto out;
    }
    g.k = o && o->kern ? o->kern : tk_kern_best();
    g.m = m;
    g.n = n;
    g.nb = nb;
    g.ldc = ldc;
    g.alpha = alpha;
    g.beta = beta;
    g.aq = qa.aq;
    g.w = (const uint8_t*)w;
    g.wdt = wdt;
    g.wrow = nb * (wdt == TK_Q8_0 ? sizeof(tk_q8_0_t) : sizeof(tk_q4_0_t));
    g.c = c;
    nt = (n + 15) / 16;
    nw = tk_plan_workers(o, flops, nt);
    tk_par_for(o, nw, nt, tk_qgemm_task, &g, &rc);
    r = atomic_load(&rc);
out:
    tk_arena_release(ar, mark);
    if (own)
        tk_arena_destroy(&tmp);
    return r;
}

typedef struct {
    const tk_kern_t* k;
    size_t m, n;
    const float* a;
    const float* x;
    float beta;
    float* y;
} tk_gv_t;

static void tk_gemv_task(void* arg, size_t t, unsigned worker)
{
    tk_gv_t* g = (tk_gv_t*)arg;
    size_t i0 = t * 256, i1 = i0 + 256, i;
    (void)worker;
    if (i1 > g->m)
        i1 = g->m;
    for (i = i0; i < i1; i++) {
        float d = g->k->dot_f32(g->a + i * g->n, g->x, g->n);
        tk_stf(g->y + i, g->beta == 0.0f ? d : g->beta * tk_ldf(g->y + i) + d);
    }
}

static void tk_gemv_t_task(void* arg, size_t t, unsigned worker)
{
    tk_gv_t* g = (tk_gv_t*)arg;
    size_t j0 = t * 4096, j1 = j0 + 4096, i, j;
    (void)worker;
    if (j1 > g->n)
        j1 = g->n;
    for (j = j0; j < j1; j++)
        tk_stf(g->y + j, g->beta == 0.0f ? 0.0f : g->beta * tk_ldf(g->y + j));
    for (i = 0; i < g->m; i++)
        g->k->axpy_f32(g->y + j0, tk_ldf(g->x + i), g->a + i * g->n + j0, j1 - j0);
}

static int tk_gemv_common(const tk_opts_t* o, size_t m, size_t n, const float* a, const float* x, float beta, float* y, int transposed)
{
    tk_gv_t g;
    atomic_int rc;
    size_t tasks, span;
    double flops = 2.0 * (double)m * (double)n;
    if (m == 0 || n == 0) {
        if (transposed && n)
            return (y && ((uintptr_t)y & 3u) == 0) ? tk_scale_c(1, n, beta, y, n) : TK_EINVAL;
        if (!transposed && m)
            return (y && ((uintptr_t)y & 3u) == 0) ? tk_scale_c(1, m, beta, y, m) : TK_EINVAL;
        return TK_OK;
    }
    if (!a || !x || !y || tk_mul_size(m, n, &span) || (((uintptr_t)a | (uintptr_t)x | (uintptr_t)y) & 3u) != 0)
        return TK_EINVAL;
    g.k = o && o->kern ? o->kern : tk_kern_best();
    g.m = m;
    g.n = n;
    g.a = a;
    g.x = x;
    g.beta = beta;
    g.y = y;
    atomic_init(&rc, TK_OK);
    tasks = transposed ? (n + 4095) / 4096 : (m + 255) / 256;
    tk_par_for(o, tk_plan_workers(o, flops * 4.0, tasks), tasks, transposed ? tk_gemv_t_task : tk_gemv_task, &g, &rc);
    return atomic_load(&rc);
}

int tk_gemv(const tk_opts_t* o, size_t m, size_t n, const float* a, const float* x, float beta, float* y)
{
    return tk_gemv_common(o, m, n, a, x, beta, y, 0);
}

int tk_gemv_t(const tk_opts_t* o, size_t m, size_t n, const float* a, const float* x, float beta, float* y)
{
    return tk_gemv_common(o, m, n, a, x, beta, y, 1);
}
