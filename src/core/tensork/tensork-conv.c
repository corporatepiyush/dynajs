#include "tensork-int.h"
#include "tensork-nn.h"
#include "../dyn-harden.h"

#include <assert.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define TKC_TILE 64u

static int tkc_out_dim(size_t in, size_t k, size_t stride, size_t pad, size_t dil, size_t* out)
{
    size_t span = 0, eff = 0, p2 = 0, num = 0;
    if (k == 0 || stride == 0 || dil == 0)
        return TK_EINVAL;
    if (DYN_CKD_MUL(&span, k - 1u, dil) || DYN_CKD_ADD(&eff, span, 1u))
        return TK_EOVERFLOW;
    if (DYN_CKD_MUL(&p2, pad, 2u) || DYN_CKD_ADD(&num, in, p2))
        return TK_EOVERFLOW;
    if (num < eff)
        return TK_ERANGE;
    *out = (num - eff) / stride + 1u;
    return TK_OK;
}

static void tkc_add_bias_row(float* out_ch, float b, size_t n)
{
    for (size_t i = 0; i < n; i++)
        out_ch[i] += b;
}

static void tkc_add_bias_tile(float* yg, size_t o_base, size_t out_stride, const float* bias, size_t co_g, size_t nt)
{
    if (!bias)
        return;
    for (size_t oc = 0; oc < co_g; oc++)
        tkc_add_bias_row(yg + oc * out_stride + o_base, bias[oc], nt);
}

static int tkc_conv1d_dw(const tk_conv1d_t* p, size_t l_out)
{
    size_t c = p->c_in, li = p->len_in, k = p->k, s = p->stride, pad = p->pad, dil = p->dilation;
    for (size_t ch = 0; ch < c; ch++) {
        if (p->stop && p->stop(p->stop_arg))
            return TK_ECANCEL;
        const float* x = p->in + ch * li;
        const float* w = p->weight + ch * k;
        float* y = p->out + ch * l_out;
        float b = p->bias ? p->bias[ch] : 0.0f;
        for (size_t ox = 0; ox < l_out; ox++) {
            float acc = b;
            size_t base = ox * s;
            for (size_t ki = 0; ki < k; ki++) {
                size_t raw = base + ki * dil;
                if (raw >= pad && raw - pad < li)
                    acc += x[raw - pad] * w[ki];
            }
            y[ox] = acc;
        }
    }
    return TK_OK;
}

int tk_conv1d(const tk_kern_t* kern, const tk_conv1d_t* p, size_t* out_len)
{
    size_t l_out = 0, x_n = 0, o_n = 0, w_n = 0, kdim = 0;
    if (!kern || !p || !p->in || !p->weight || !p->out || !out_len)
        return TK_EINVAL;
    if (p->c_in == 0 || p->c_out == 0 || p->len_in == 0 || p->groups == 0)
        return TK_EINVAL;
    if (p->c_in % p->groups != 0 || p->c_out % p->groups != 0)
        return TK_EINVAL;
    int rc = tkc_out_dim(p->len_in, p->k, p->stride, p->pad, p->dilation, &l_out);
    if (rc != TK_OK)
        return rc;
    size_t ci_g = p->c_in / p->groups;
    size_t co_g = p->c_out / p->groups;
    if (DYN_CKD_MUL(&x_n, p->c_in, p->len_in)
        || DYN_CKD_MUL(&o_n, p->c_out, l_out)
        || DYN_CKD_MUL(&kdim, ci_g, p->k)
        || DYN_CKD_MUL(&w_n, p->c_out, kdim))
        return TK_EOVERFLOW;

    if (p->groups == p->c_in && p->c_out == p->c_in) {
        rc = tkc_conv1d_dw(p, l_out);
        if (rc == TK_OK)
            *out_len = l_out;
        return rc;
    }

    tk_opts_t opt;
    memset(&opt, 0, sizeof opt);
    opt.kern = kern;
    opt.stop = p->stop;
    opt.stop_ctx = p->stop_arg;

    if (p->k == 1u && p->stride == 1u && p->pad == 0u) {
        for (size_t g = 0; g < p->groups; g++) {
            if (p->stop && p->stop(p->stop_arg))
                return TK_ECANCEL;
            const float* xg = p->in + g * ci_g * p->len_in;
            const float* wg = p->weight + g * co_g * kdim;
            float* yg = p->out + g * co_g * l_out;
            rc = tk_gemm(&opt, 0, 0, co_g, l_out, kdim, 1.0f, wg, TK_F32, kdim, xg, TK_F32, p->len_in, 0.0f, yg, l_out);
            if (rc != TK_OK)
                return rc;
            tkc_add_bias_tile(yg, 0u, l_out, p->bias ? p->bias + g * co_g : NULL, co_g, l_out);
        }
        *out_len = l_out;
        return TK_OK;
    }

    size_t tile = l_out < TKC_TILE ? l_out : TKC_TILE;
    size_t col_n = 0, col_bytes = 0;
    if (DYN_CKD_MUL(&col_n, kdim, tile) || DYN_CKD_MUL(&col_bytes, col_n, sizeof(float)))
        return TK_EOVERFLOW;
    float* col = (float*)malloc(col_bytes);
    if (!col)
        return TK_ENOMEM;

    for (size_t g = 0; g < p->groups; g++) {
        const float* xg = p->in + g * ci_g * p->len_in;
        const float* wg = p->weight + g * co_g * kdim;
        float* yg = p->out + g * co_g * l_out;
        const float* bg = p->bias ? p->bias + g * co_g : NULL;
        for (size_t ox0 = 0; ox0 < l_out; ox0 += tile) {
            if (p->stop && p->stop(p->stop_arg)) {
                free(col);
                return TK_ECANCEL;
            }
            size_t nt = l_out - ox0 < tile ? l_out - ox0 : tile;
            for (size_t ic = 0; ic < ci_g; ic++) {
                const float* xc = xg + ic * p->len_in;
                for (size_t ki = 0; ki < p->k; ki++) {
                    size_t k_off = ki * p->dilation;
                    float* dst = col + (ic * p->k + ki) * nt;
                    for (size_t t = 0; t < nt; t++) {
                        size_t raw = (ox0 + t) * p->stride + k_off;
                        dst[t] = (raw >= p->pad && raw - p->pad < p->len_in) ? xc[raw - p->pad] : 0.0f;
                    }
                }
            }
            rc = tk_gemm(&opt, 0, 0, co_g, nt, kdim, 1.0f, wg, TK_F32, kdim, col, TK_F32, nt, 0.0f, yg + ox0, l_out);
            if (rc != TK_OK) {
                free(col);
                return rc;
            }
            tkc_add_bias_tile(yg, ox0, l_out, bg, co_g, nt);
        }
    }
    free(col);
    *out_len = l_out;
    return TK_OK;
}

static void tkc_dw3x3_border_row(const float* restrict r0, const float* restrict r1, const float* restrict r2,
    float* restrict yo, float b, float w00, float w01, float w02, float w10, float w11, float w12,
    float w20, float w21, float w22, size_t wi)
{
    for (size_t ox = 0; ox < wi; ox++) {
        float a0 = 0.0f, a1 = 0.0f, a2 = 0.0f;
        if (r0) {
            a0 = r0[ox] * w01;
            if (ox > 0) a0 += r0[ox - 1u] * w00;
            if (ox + 1u < wi) a0 += r0[ox + 1u] * w02;
        }
        a1 = r1[ox] * w11;
        if (ox > 0) a1 += r1[ox - 1u] * w10;
        if (ox + 1u < wi) a1 += r1[ox + 1u] * w12;
        if (r2) {
            a2 = r2[ox] * w21;
            if (ox > 0) a2 += r2[ox - 1u] * w20;
            if (ox + 1u < wi) a2 += r2[ox + 1u] * w22;
        }
        yo[ox] = b + (a0 + a1 + a2);
    }
}

static int tkc_dw3x3_s1p1(const float* restrict x, const float* restrict w, float* restrict y,
    float b, size_t hi, size_t wi, int (*stop)(void*), void* stop_arg)
{
    const float w00 = w[0], w01 = w[1], w02 = w[2];
    const float w10 = w[3], w11 = w[4], w12 = w[5];
    const float w20 = w[6], w21 = w[7], w22 = w[8];

    if (stop && stop(stop_arg))
        return TK_ECANCEL;
    tkc_dw3x3_border_row(NULL, x, x + wi, y, b, w00, w01, w02, w10, w11, w12, w20, w21, w22, wi);

    for (size_t oy = 1u; oy + 1u < hi; oy++) {
        if (stop && stop(stop_arg))
            return TK_ECANCEL;
        const float* r0 = x + (oy - 1u) * wi;
        const float* r1 = x + oy * wi;
        const float* r2 = x + (oy + 1u) * wi;
        float* yo = y + oy * wi;

        yo[0] = b + (r0[0] * w01 + r0[1] * w02)
            + (r1[0] * w11 + r1[1] * w12)
            + (r2[0] * w21 + r2[1] * w22);
        for (size_t ox = 1u; ox + 1u < wi; ox++) {
            float s0 = r0[ox - 1u] * w00 + r0[ox] * w01 + r0[ox + 1u] * w02;
            float s1 = r1[ox - 1u] * w10 + r1[ox] * w11 + r1[ox + 1u] * w12;
            float s2 = r2[ox - 1u] * w20 + r2[ox] * w21 + r2[ox + 1u] * w22;
            yo[ox] = b + (s0 + s1 + s2);
        }
        size_t e = wi - 1u;
        yo[e] = b + (r0[e - 1u] * w00 + r0[e] * w01)
            + (r1[e - 1u] * w10 + r1[e] * w11)
            + (r2[e - 1u] * w20 + r2[e] * w21);
    }

    if (stop && stop(stop_arg))
        return TK_ECANCEL;
    tkc_dw3x3_border_row(x + (hi - 2u) * wi, x + (hi - 1u) * wi, NULL, y + (hi - 1u) * wi,
        b, w00, w01, w02, w10, w11, w12, w20, w21, w22, wi);
    return TK_OK;
}

static int tkc_conv2d_dw(const tk_conv2d_t* p, size_t h_out, size_t w_out)
{
    size_t c = p->c_in, hi = p->h_in, wi = p->w_in, kh = p->kh, kw = p->kw;
    size_t in_hw = hi * wi, out_hw = h_out * w_out, k_hw = kh * kw;
    int fast3 = (kh == 3u && kw == 3u && p->sh == 1u && p->sw == 1u
        && p->dh == 1u && p->dw == 1u && p->ph == 1u && p->pw == 1u
        && h_out == hi && w_out == wi && hi >= 3u && wi >= 3u);
    for (size_t ch = 0; ch < c; ch++) {
        if (fast3) {
            int rc = tkc_dw3x3_s1p1(p->in + ch * in_hw, p->weight + ch * k_hw,
                p->out + ch * out_hw, p->bias ? p->bias[ch] : 0.0f, hi, wi, p->stop, p->stop_arg);
            if (rc != TK_OK)
                return rc;
            continue;
        }
        const float* x = p->in + ch * in_hw;
        const float* w = p->weight + ch * k_hw;
        float* y = p->out + ch * out_hw;
        float b = p->bias ? p->bias[ch] : 0.0f;
        for (size_t oy = 0; oy < h_out; oy++) {
            float* yrow = y + oy * w_out;
            if (p->stop && p->stop(p->stop_arg))
                return TK_ECANCEL;
            size_t by = oy * p->sh;
            for (size_t ox = 0; ox < w_out; ox++) {
                size_t bx = ox * p->sw;
                float acc = b;
                for (size_t ky = 0; ky < kh; ky++) {
                    size_t ry = by + ky * p->dh;
                    if (ry < p->ph || ry - p->ph >= hi)
                        continue;
                    const float* xr = x + (ry - p->ph) * wi;
                    const float* wr = w + ky * kw;
                    for (size_t kx = 0; kx < kw; kx++) {
                        size_t rx = bx + kx * p->dw;
                        if (rx >= p->pw && rx - p->pw < wi)
                            acc += xr[rx - p->pw] * wr[kx];
                    }
                }
                yrow[ox] = acc;
            }
        }
    }
    return TK_OK;
}

int tk_conv2d(const tk_kern_t* kern, const tk_conv2d_t* p, size_t* out_h, size_t* out_w)
{
    size_t h_out = 0, w_out = 0, in_hw = 0, out_hw = 0, k_hw = 0;
    size_t x_n = 0, o_n = 0, w_n = 0, kdim = 0;
    if (!kern || !p || !p->in || !p->weight || !p->out || !out_h || !out_w)
        return TK_EINVAL;
    if (p->c_in == 0 || p->c_out == 0 || p->h_in == 0 || p->w_in == 0 || p->groups == 0)
        return TK_EINVAL;
    if (p->c_in % p->groups != 0 || p->c_out % p->groups != 0)
        return TK_EINVAL;
    int rc = tkc_out_dim(p->h_in, p->kh, p->sh, p->ph, p->dh, &h_out);
    if (rc != TK_OK)
        return rc;
    rc = tkc_out_dim(p->w_in, p->kw, p->sw, p->pw, p->dw, &w_out);
    if (rc != TK_OK)
        return rc;
    size_t ci_g = p->c_in / p->groups;
    size_t co_g = p->c_out / p->groups;
    if (DYN_CKD_MUL(&in_hw, p->h_in, p->w_in)
        || DYN_CKD_MUL(&out_hw, h_out, w_out)
        || DYN_CKD_MUL(&k_hw, p->kh, p->kw)
        || DYN_CKD_MUL(&x_n, p->c_in, in_hw)
        || DYN_CKD_MUL(&o_n, p->c_out, out_hw)
        || DYN_CKD_MUL(&kdim, ci_g, k_hw)
        || DYN_CKD_MUL(&w_n, p->c_out, kdim))
        return TK_EOVERFLOW;

    if (p->groups == p->c_in && p->c_out == p->c_in) {
        rc = tkc_conv2d_dw(p, h_out, w_out);
        if (rc == TK_OK) {
            *out_h = h_out;
            *out_w = w_out;
        }
        return rc;
    }

    tk_opts_t opt;
    memset(&opt, 0, sizeof opt);
    opt.kern = kern;
    opt.stop = p->stop;
    opt.stop_ctx = p->stop_arg;

    if (p->kh == 1u && p->kw == 1u && p->sh == 1u && p->sw == 1u && p->ph == 0u && p->pw == 0u) {
        for (size_t g = 0; g < p->groups; g++) {
            if (p->stop && p->stop(p->stop_arg))
                return TK_ECANCEL;
            const float* xg = p->in + g * ci_g * in_hw;
            const float* wg = p->weight + g * co_g * kdim;
            float* yg = p->out + g * co_g * out_hw;
            rc = tk_gemm(&opt, 0, 0, co_g, out_hw, kdim, 1.0f, wg, TK_F32, kdim, xg, TK_F32, in_hw, 0.0f, yg, out_hw);
            if (rc != TK_OK)
                return rc;
            tkc_add_bias_tile(yg, 0u, out_hw, p->bias ? p->bias + g * co_g : NULL, co_g, out_hw);
        }
        *out_h = h_out;
        *out_w = w_out;
        return TK_OK;
    }

    size_t tile = out_hw < TKC_TILE ? out_hw : TKC_TILE;
    size_t col_n = 0, col_bytes = 0;
    if (DYN_CKD_MUL(&col_n, kdim, tile) || DYN_CKD_MUL(&col_bytes, col_n, sizeof(float)))
        return TK_EOVERFLOW;
    float* col = (float*)malloc(col_bytes);
    if (!col)
        return TK_ENOMEM;

    size_t oy_base[TKC_TILE], ox_base[TKC_TILE];
    for (size_t g = 0; g < p->groups; g++) {
        const float* xg = p->in + g * ci_g * in_hw;
        const float* wg = p->weight + g * co_g * kdim;
        float* yg = p->out + g * co_g * out_hw;
        const float* bg = p->bias ? p->bias + g * co_g : NULL;
        size_t oy = 0u, ox = 0u;
        for (size_t o0 = 0; o0 < out_hw; o0 += tile) {
            if (p->stop && p->stop(p->stop_arg)) {
                free(col);
                return TK_ECANCEL;
            }
            size_t nt = out_hw - o0 < tile ? out_hw - o0 : tile;
            for (size_t t = 0; t < nt; t++) {
                oy_base[t] = oy * p->sh;
                ox_base[t] = ox * p->sw;
                if (++ox == w_out) {
                    ox = 0;
                    oy++;
                }
            }
            for (size_t ic = 0; ic < ci_g; ic++) {
                const float* xc = xg + ic * in_hw;
                for (size_t ky = 0; ky < p->kh; ky++) {
                    size_t ky_off = ky * p->dh;
                    for (size_t kx = 0; kx < p->kw; kx++) {
                        size_t kx_off = kx * p->dw;
                        float* dst = col + ((ic * p->kh + ky) * p->kw + kx) * nt;
                        for (size_t t = 0; t < nt; t++) {
                            size_t ry = oy_base[t] + ky_off;
                            size_t rx = ox_base[t] + kx_off;
                            dst[t] = (ry >= p->ph && rx >= p->pw && ry - p->ph < p->h_in && rx - p->pw < p->w_in)
                                ? xc[(ry - p->ph) * p->w_in + (rx - p->pw)]
                                : 0.0f;
                        }
                    }
                }
            }
            rc = tk_gemm(&opt, 0, 0, co_g, nt, kdim, 1.0f, wg, TK_F32, kdim, col, TK_F32, nt, 0.0f, yg + o0, out_hw);
            if (rc != TK_OK) {
                free(col);
                return rc;
            }
            tkc_add_bias_tile(yg, o0, out_hw, bg, co_g, nt);
        }
    }
    free(col);
    *out_h = h_out;
    *out_w = w_out;
    return TK_OK;
}

int tk_pool2d(const tk_pool2d_t* p, size_t* out_h, size_t* out_w)
{
    size_t h_out = 0, w_out = 0, in_hw = 0, out_hw = 0, x_n = 0, o_n = 0, pad_area = 0;
    if (!p || !p->in || !p->out || !out_h || !out_w || p->c == 0 || p->h_in == 0 || p->w_in == 0)
        return TK_EINVAL;
    int rc = tkc_out_dim(p->h_in, p->kh, p->sh, p->ph, 1u, &h_out);
    if (rc != TK_OK)
        return rc;
    rc = tkc_out_dim(p->w_in, p->kw, p->sw, p->pw, 1u, &w_out);
    if (rc != TK_OK)
        return rc;
    if (DYN_CKD_MUL(&in_hw, p->h_in, p->w_in)
        || DYN_CKD_MUL(&out_hw, h_out, w_out)
        || DYN_CKD_MUL(&x_n, p->c, in_hw)
        || DYN_CKD_MUL(&o_n, p->c, out_hw))
        return TK_EOVERFLOW;
    if (!p->is_max && p->count_include_pad && DYN_CKD_MUL(&pad_area, p->kh, p->kw))
        return TK_EOVERFLOW;
    for (size_t ch = 0; ch < p->c; ch++) {
        const float* x = p->in + ch * in_hw;
        float* y = p->out + ch * out_hw;
        for (size_t oy = 0; oy < h_out; oy++) {
            float* yrow = y + oy * w_out;
            size_t uy0 = oy * p->sh;
            size_t sy0 = uy0 > p->ph ? uy0 - p->ph : 0u;
            size_t uy1 = uy0 + p->kh;
            size_t sy1 = uy1 <= p->ph ? 0u : (uy1 - p->ph > p->h_in ? p->h_in : uy1 - p->ph);
            for (size_t ox = 0; ox < w_out; ox++) {
                size_t ux0 = ox * p->sw;
                size_t sx0 = ux0 > p->pw ? ux0 - p->pw : 0u;
                size_t ux1 = ux0 + p->kw;
                size_t sx1 = ux1 <= p->pw ? 0u : (ux1 - p->pw > p->w_in ? p->w_in : ux1 - p->pw);
                if (p->is_max) {
                    float m = -INFINITY;
                    int has_nan = 0;
                    for (size_t iy = sy0; iy < sy1; iy++) {
                        const float* xr = x + iy * p->w_in;
                        for (size_t ix = sx0; ix < sx1; ix++) {
                            float v = xr[ix];
                            if (v != v) has_nan = 1;
                            else if (v > m) m = v;
                        }
                    }
                    yrow[ox] = has_nan ? NAN : m;
                } else {
                    double sum = 0.0;
                    size_t cnt = 0;
                    for (size_t iy = sy0; iy < sy1; iy++) {
                        const float* xr = x + iy * p->w_in;
                        for (size_t ix = sx0; ix < sx1; ix++) {
                            sum += (double)xr[ix];
                            cnt++;
                        }
                    }
                    size_t den = p->count_include_pad ? pad_area : cnt;
                    yrow[ox] = den ? (float)(sum / (double)den) : 0.0f;
                }
            }
        }
    }
    *out_h = h_out;
    *out_w = w_out;
    return TK_OK;
}

int tk_groupnorm(float* out, const float* x, const float* gamma, const float* beta,
    size_t n, size_t c, size_t spatial, size_t groups, float eps)
{
    if (!out || !x || groups == 0 || c == 0 || c % groups != 0 || !(eps > 0.0f) || !isfinite(eps))
        return TK_EINVAL;
    if (n == 0 || spatial == 0)
        return TK_OK;
    size_t c_per_g = c / groups;
    size_t g_sz = 0, total = 0;
    if (DYN_CKD_MUL(&g_sz, c_per_g, spatial)
        || DYN_CKD_MUL(&total, n, c)
        || DYN_CKD_MUL(&total, total, spatial))
        return TK_EOVERFLOW;
    for (size_t b = 0; b < n; b++) {
        for (size_t g = 0; g < groups; g++) {
            size_t base = (b * c + g * c_per_g) * spatial;
            double s0 = 0.0, s1 = 0.0, s2 = 0.0, s3 = 0.0;
            size_t i = 0;
            for (; i + 4u <= g_sz; i += 4u) {
                s0 += (double)x[base + i];
                s1 += (double)x[base + i + 1u];
                s2 += (double)x[base + i + 2u];
                s3 += (double)x[base + i + 3u];
            }
            double sum = (s0 + s1) + (s2 + s3);
            for (; i < g_sz; i++)
                sum += (double)x[base + i];
            double inv_gsz = 1.0 / (double)g_sz;
            double mean = sum * inv_gsz;
            double v0 = 0.0, v1 = 0.0, v2 = 0.0, v3 = 0.0;
            i = 0;
            for (; i + 4u <= g_sz; i += 4u) {
                double d0 = (double)x[base + i] - mean;
                double d1 = (double)x[base + i + 1u] - mean;
                double d2 = (double)x[base + i + 2u] - mean;
                double d3 = (double)x[base + i + 3u] - mean;
                v0 += d0 * d0;
                v1 += d1 * d1;
                v2 += d2 * d2;
                v3 += d3 * d3;
            }
            double var = (v0 + v1) + (v2 + v3);
            for (; i < g_sz; i++) {
                double d = (double)x[base + i] - mean;
                var += d * d;
            }
            double inv = 1.0 / sqrt(var * inv_gsz + (double)eps);
            for (size_t lc = 0; lc < c_per_g; lc++) {
                size_t ch = g * c_per_g + lc;
                float gv = gamma ? gamma[ch] : 1.0f;
                float bv = beta ? beta[ch] : 0.0f;
                size_t off = base + lc * spatial;
                for (size_t s = 0; s < spatial; s++)
                    out[off + s] = (float)(((double)x[off + s] - mean) * inv * (double)gv + (double)bv);
            }
        }
    }
    return TK_OK;
}
