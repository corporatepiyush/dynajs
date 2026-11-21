#include "tensork-int.h"
#include "tensork-nn.h"

#include <math.h>
#include <string.h>

#define TKO_PFX tk_os_
#define TKO_ATTR
#define TKO_NAME "scalar"
#define TKO_V float
#define TKO_VI int32_t
#define TKO_VL 1
#define TKO_SET1(x) (x)
#define TKO_SETI(x) (x)
#define TKO_LDU(p) tk_ldf32(p)
#define TKO_STU(p, v) tk_stf32(p, v)
#define TKO_ADD(a, b) ((a) + (b))
#define TKO_SUB(a, b) ((a) - (b))
#define TKO_MUL(a, b) ((a) * (b))
#define TKO_DIV(a, b) ((a) / (b))
#define TKO_FMA(a, b, c) ((a) * (b) + (c))
#define TKO_MAX(a, b) ((a) > (b) ? (a) : (b))
#define TKO_MIN(a, b) ((a) < (b) ? (a) : (b))
#define TKO_RINT(a) nearbyintf(a)
#define TKO_TOI(a) ((int32_t)(a))
#define TKO_ADDI(a, b) ((a) + (b))
#define TKO_SUBI(a, b) ((a) - (b))
#define TKO_SRAI1(a) ((a) >> 1)
#define TKO_SLLI23(a) ((int32_t)((uint32_t)(a) << 23))
#define TKO_ASF(a) tk_os_asf(a)
#define TKO_SELLT(a, b, x, y) ((a) < (b) ? (x) : (y))
#define TKO_HSUM(v) (v)
#define TKO_HMAX(v) (v)

static inline float tk_os_asf(int32_t i)
{
    float f;
    memcpy(&f, &i, sizeof f);
    return f;
}

#include "tensork-ops.inc"

#ifndef TK_AT_BR
#define TK_AT_BR 16u
#endif
#ifndef TK_AT_BC
#define TK_AT_BC 128u
#endif

const tk_ops_t* tk_ops_tier(int tier)
{
    if (tier < 0 || tier >= TK_T_COUNT || !tk_kern_tier(tier))
        return NULL;
    if (tier == TK_T_SCALAR)
        return &tk_os_table;
    if (tier == TK_T_NEON || tier == TK_T_NEON_DOTPROD)
        return tk_ops_neon();
    return tk_ops_avx2();
}

const tk_ops_t* tk_ops_best(void)
{
    const tk_ops_t* o = tk_ops_tier(tk_kern_best()->tier);
    return o ? o : &tk_os_table;
}

void tk_softmax_masked(const tk_ops_t* ops, float* out, const float* in, size_t rows, size_t n, const uint8_t* keep)
{
    size_t r, i;
    if (keep) {
        for (r = 0; r < rows; r++)
            for (i = 0; i < n; i++)
                tk_stf32(out + r * n + i, keep[i] ? tk_ldf32(in + r * n + i) : -INFINITY);
        in = out;
    }
    ops->softmax(out, in, rows, n);
}

static void tk_attn_zero(float* o, size_t ldo, size_t rows, size_t dh)
{
    size_t r;
    for (r = 0; r < rows; r++)
        memset((unsigned char*)(void*)(o + r * ldo), 0, dh * sizeof(float));
}

int tk_attention(const tk_kern_t* kern, const tk_ops_t* ops, const tk_attn_t* a)
{
    tk_opts_t opt;
    TK_NOINIT float s[TK_AT_BR * TK_AT_BC];
    size_t i0, j0, r, j;
    int rc;
    if (!kern || !ops || !a)
        return TK_EINVAL;
    if (a->nq == 0 || a->dh == 0)
        return TK_OK;
    if (!a->q || !a->o || a->ldq < a->dh || a->ldo < a->dh)
        return TK_EINVAL;
    if (a->nk && (!a->k || !a->v || a->ldk < a->dh || a->ldv < a->dh))
        return TK_EINVAL;
    memset(&opt, 0, sizeof opt);
    opt.kern = kern;
    tk_attn_zero(a->o, a->ldo, a->nq, a->dh);
    for (i0 = 0; i0 < a->nq; i0 += TK_AT_BR) {
        size_t br = a->nq - i0 < TK_AT_BR ? a->nq - i0 : TK_AT_BR;
        float m[TK_AT_BR], l[TK_AT_BR];
        for (r = 0; r < br; r++) {
            m[r] = -INFINITY;
            l[r] = 0.0f;
        }
        for (j0 = 0; j0 < a->nk; j0 += TK_AT_BC) {
            size_t bc = a->nk - j0 < TK_AT_BC ? a->nk - j0 : TK_AT_BC;
            int any = 0;
            rc = tk_gemm(&opt, 0, 1, br, bc, a->dh, a->scale, a->q + i0 * a->ldq, TK_F32, a->ldq, a->k + j0 * a->ldk, TK_F32, a->ldk, 0.0f, s, TK_AT_BC);
            if (rc != TK_OK)
                return rc;
            if (a->keep)
                for (j = 0; j < bc; j++)
                    if (!a->keep[j0 + j])
                        for (r = 0; r < br; r++)
                            s[r * TK_AT_BC + j] = -INFINITY;
            for (r = 0; r < br; r++) {
                float* row = s + r * TK_AT_BC;
                float mb = ops->rowmax(row, bc), mn, corr = 1.0f, d, ls;
                if (mb == -INFINITY) {
                    for (j = 0; j < bc; j++)
                        row[j] = 0.0f;
                    continue;
                }
                any = 1;
                mn = mb > m[r] ? mb : m[r];
                if (m[r] == -INFINITY) {
                    corr = 0.0f;
                } else if (m[r] != mn) {
                    d = m[r] - mn;
                    ops->vexp(&corr, &d, 1);
                }
                ls = ops->expsum(row, row, bc, mn);
                l[r] = l[r] * corr + ls;
                m[r] = mn;
                if (corr != 1.0f)
                    ops->scale(a->o + (i0 + r) * a->ldo, a->dh, corr);
            }
            if (!any)
                continue;
            rc = tk_gemm(&opt, 0, 0, br, a->dh, bc, 1.0f, s, TK_F32, TK_AT_BC, a->v + j0 * a->ldv, TK_F32, a->ldv, 1.0f, a->o + i0 * a->ldo, a->ldo);
            if (rc != TK_OK)
                return rc;
        }
        for (r = 0; r < br; r++)
            if (l[r] > 0.0f)
                ops->scale(a->o + (i0 + r) * a->ldo, a->dh, 1.0f / l[r]);
    }
    return TK_OK;
}

void tk_pool_mean(const tk_kern_t* kern, float* out, const float* x, size_t ldx, size_t rows, size_t h, const uint8_t* keep)
{
    size_t t, cnt = 0;
    memset(out, 0, h * sizeof(float));
    for (t = 0; t < rows; t++) {
        if (keep && !keep[t])
            continue;
        kern->axpy_f32(out, 1.0f, x + t * ldx, h);
        cnt++;
    }
    if (cnt) {
        float inv = 1.0f / (float)cnt;
        size_t i;
        for (i = 0; i < h; i++)
            tk_stf32(out + i, tk_ldf32(out + i) * inv);
    }
}
