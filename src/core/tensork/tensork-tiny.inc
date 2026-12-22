#define TKT_CAT2(a, b) a##b
#define TKT_CAT(a, b) TKT_CAT2(a, b)
#define TKT_N(x) TKT_CAT(TKT_PFX, x)
#define TKT_AI __attribute__((always_inline)) inline
#if defined(__clang__)
#define TKT_UNROLL4 _Pragma("clang loop unroll_count(4)")
#else
#define TKT_UNROLL4 _Pragma("GCC unroll 4")
#endif

typedef struct {
    size_t ars, acs, ldb, kd, crs, ccs;
    float alpha, beta;
} TKT_N(args_t);

static TKT_ATTR void TKT_N(merge)(const float* t, size_t tld, size_t mre, size_t nre, float* c, size_t crs, size_t ccs, float alpha, float beta)
{
    size_t r, q;
    for (r = 0; r < mre; r++)
        for (q = 0; q < nre; q++) {
            float* p = c + r * crs + q * ccs;
            float v = alpha * t[r * tld + q];
            tk_stf32(p, beta == 0.0f ? v : beta * tk_ldf32(p) + v);
        }
}

#define TKT_DEFTILE(MR, NV) \
    static TKT_ATTR TKT_AI void TKT_N(tile_##MR##_##NV)(const TKT_N(args_t) * g, const float* a, const float* b, float* c, size_t nre, int direct) \
    { \
        TKT_V acc[MR][NV]; \
        size_t p, kd = g->kd, ars = g->ars, acs = g->acs, ldb = g->ldb; \
        unsigned r, v; \
        for (r = 0; r < MR; r++) \
            for (v = 0; v < NV; v++) \
                acc[r][v] = TKT_ZERO(); \
        TKT_UNROLL4 \
        for (p = 0; p < kd; p++) { \
            TKT_V bv[NV]; \
            const float* bp = b + p * ldb; \
            const float* ap = a + p * acs; \
            for (v = 0; v < NV; v++) \
                bv[v] = TKT_LDU(bp + v * TKT_VL); \
            for (r = 0; r < MR; r++) { \
                float s = tk_ldf32(ap + r * ars); \
                for (v = 0; v < NV; v++) \
                    acc[r][v] = TKT_FMA(acc[r][v], s, bv[v]); \
            } \
        } \
        if (direct) { \
            TKT_V va = TKT_SET1(g->alpha), vb = TKT_SET1(g->beta); \
            if (g->beta == 0.0f && g->alpha == 1.0f) { \
                for (r = 0; r < MR; r++) \
                    for (v = 0; v < NV; v++) \
                        TKT_STU(c + r * g->crs + v * TKT_VL, acc[r][v]); \
            } else if (g->beta == 0.0f) { \
                for (r = 0; r < MR; r++) \
                    for (v = 0; v < NV; v++) \
                        TKT_STU(c + r * g->crs + v * TKT_VL, TKT_MUL(acc[r][v], va)); \
            } else { \
                for (r = 0; r < MR; r++) \
                    for (v = 0; v < NV; v++) { \
                        float* cp = c + r * g->crs + v * TKT_VL; \
                        TKT_STU(cp, TKT_FMADD(TKT_MUL(TKT_LDU(cp), vb), acc[r][v], va)); \
                    } \
            } \
        } else { \
            TK_NOINIT float t[MR * NV * TKT_VL]; \
            for (r = 0; r < MR; r++) \
                for (v = 0; v < NV; v++) \
                    TKT_STU(t + (r * NV + v) * TKT_VL, acc[r][v]); \
            TKT_N(merge)(t, NV * TKT_VL, MR, nre, c, g->crs, g->ccs, g->alpha, g->beta); \
        } \
    }

TKT_DEFTILE(TKT_MR, 1)
TKT_DEFTILE(TKT_MR, 2)
TKT_DEFTILE(4, 1)
TKT_DEFTILE(4, 2)
TKT_DEFTILE(2, 1)
TKT_DEFTILE(2, 2)
TKT_DEFTILE(1, 1)
TKT_DEFTILE(1, 2)
#if TKT_NV >= 3
TKT_DEFTILE(TKT_MR, 3)
TKT_DEFTILE(4, 3)
TKT_DEFTILE(2, 3)
TKT_DEFTILE(1, 3)
#endif

#if TKT_NV >= 3
#define TKT_SWITCH_NV(MR, g, a, b, c, nre, direct) \
    switch (nv) { \
    case 1: TKT_N(tile_##MR##_1)(g, a, b, c, nre, direct); break; \
    case 2: TKT_N(tile_##MR##_2)(g, a, b, c, nre, direct); break; \
    default: TKT_N(tile_##MR##_3)(g, a, b, c, nre, direct); break; \
    }
#else
#define TKT_SWITCH_NV(MR, g, a, b, c, nre, direct) \
    switch (nv) { \
    case 1: TKT_N(tile_##MR##_1)(g, a, b, c, nre, direct); break; \
    default: TKT_N(tile_##MR##_2)(g, a, b, c, nre, direct); break; \
    }
#endif

static TKT_ATTR void TKT_N(run_tile)(const TKT_N(args_t) * g, unsigned mr, unsigned nv, const float* a, const float* b, float* c, size_t nre, int direct)
{
    if (mr == TKT_MR) {
        TKT_SWITCH_NV(TKT_MR, g, a, b, c, nre, direct)
    } else if (mr == 4) {
        TKT_SWITCH_NV(4, g, a, b, c, nre, direct)
    } else if (mr == 2) {
        TKT_SWITCH_NV(2, g, a, b, c, nre, direct)
    } else {
        TKT_SWITCH_NV(1, g, a, b, c, nre, direct)
    }
}

static TKT_ATTR void TKT_N(nn)(const float* a, size_t ars, size_t acs, const float* b, size_t ldb, size_t kd, size_t m, size_t n, float* c, size_t crs, size_t ccs, float alpha, float beta)
{
    TKT_N(args_t) g;
    TK_NOINIT float bt[TK_TINY_KD * TKT_VL];
    size_t full = n - n % TKT_VL, i, j, rem = n - full;
    int direct = ccs == 1;
    g.ars = ars;
    g.acs = acs;
    g.ldb = ldb;
    g.kd = kd;
    g.crs = crs;
    g.ccs = ccs;
    g.alpha = alpha;
    g.beta = beta;
    if (rem) {
        size_t p;
        for (p = 0; p < kd; p++) {
            float* d = bt + p * TKT_VL;
            memcpy(d, (const unsigned char*)(const void*)(b + p * ldb + full), rem * sizeof(float));
            memset(d + rem, 0, (TKT_VL - rem) * sizeof(float));
        }
    }
    for (i = 0; i < m;) {
        size_t left = m - i;
        unsigned mr = left >= TKT_MR ? TKT_MR : left >= 4 ? 4u : left >= 2 ? 2u : 1u;
        for (j = 0; j < full;) {
            size_t avail = (full - j) / TKT_VL;
            unsigned nv = avail >= TKT_NV ? TKT_NV : (unsigned)avail;
            TKT_N(run_tile)(&g, mr, nv, a + i * ars, b + j, c + i * crs + j * ccs, nv * TKT_VL, direct);
            j += (size_t)nv * TKT_VL;
        }
        if (rem) {
            TKT_N(args_t) h = g;
            h.ldb = TKT_VL;
            TKT_N(run_tile)(&h, mr, 1, a + i * ars, bt, c + i * crs + full * ccs, rem, 0);
        }
        i += mr;
    }
}

static TKT_ATTR void TKT_N(nt)(const float* a, size_t lda, const float* b, size_t ldb, size_t kd, size_t m, size_t n, float* c, size_t ldc, float alpha, float beta)
{
    size_t i0, j0;
    for (i0 = 0; i0 < m; i0 += TKT_DR) {
        size_t mre = m - i0 < TKT_DR ? m - i0 : TKT_DR;
        const float* ap[TKT_DR];
        unsigned r, q;
        for (r = 0; r < TKT_DR; r++)
            ap[r] = a + (i0 + (r < mre ? r : mre - 1)) * lda;
        for (j0 = 0; j0 < n; j0 += TKT_DC) {
            size_t nre = n - j0 < TKT_DC ? n - j0 : TKT_DC, p = 0;
            const float* bp[TKT_DC];
            TKT_V acc[TKT_DR][TKT_DC];
            float s[TKT_DR * TKT_DC];
            for (q = 0; q < TKT_DC; q++)
                bp[q] = b + (j0 + (q < nre ? q : nre - 1)) * ldb;
            for (r = 0; r < TKT_DR; r++)
                for (q = 0; q < TKT_DC; q++)
                    acc[r][q] = TKT_ZERO();
            for (; p + TKT_VL <= kd; p += TKT_VL) {
                TKT_V av[TKT_DR], bv[TKT_DC];
                for (r = 0; r < TKT_DR; r++)
                    av[r] = TKT_LDU(ap[r] + p);
                for (q = 0; q < TKT_DC; q++)
                    bv[q] = TKT_LDU(bp[q] + p);
                for (r = 0; r < TKT_DR; r++)
                    for (q = 0; q < TKT_DC; q++)
                        acc[r][q] = TKT_FMADD(acc[r][q], av[r], bv[q]);
            }
            for (r = 0; r < TKT_DR; r++)
                TKT_HROW(s + r * TKT_DC, acc[r]);
            for (; p < kd; p++)
                for (r = 0; r < TKT_DR; r++)
                    for (q = 0; q < TKT_DC; q++)
                        s[r * TKT_DC + q] += tk_ldf32(ap[r] + p) * tk_ldf32(bp[q] + p);
            TKT_N(merge)(s, TKT_DC, mre, nre, c + i0 * ldc + j0, ldc, 1, alpha, beta);
        }
    }
}

static TKT_ATTR void TKT_N(tiny)(int ta, int tb, size_t m, size_t n, size_t kd, float alpha, const float* a, size_t lda, const float* b, size_t ldb, float beta, float* c, size_t ldc)
{
    if (!tb)
        TKT_N(nn)(a, ta ? 1 : lda, ta ? lda : 1, b, ldb, kd, m, n, c, ldc, 1, alpha, beta);
    else if (!ta)
        TKT_N(nt)(a, lda, b, ldb, kd, m, n, c, ldc, alpha, beta);
    else
        TKT_N(nn)(b, ldb, 1, a, lda, kd, n, m, c, 1, ldc, alpha, beta);
}

#undef TKT_DEFTILE
#undef TKT_SWITCH_NV
