#include "core/tensork/tensork-nn.h"
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int stop_calls = 0;
static int stop_after = 0;
static int stop_now(void* p) { (void)p; return 1; }
static int stop_on_n(void* p) { (void)p; return ++stop_calls >= stop_after; }

static float ref_sig(float x)
{
    if (x >= 0.0f) { float e = expf(-x); return 1.0f / (1.0f + e); }
    float e = expf(x); return e / (1.0f + e);
}

static void ref_conv1d(const tk_conv1d_t* p, float* y, size_t lout)
{
    size_t ci_g = p->c_in / p->groups, co_g = p->c_out / p->groups;
    for (size_t g = 0; g < p->groups; g++)
        for (size_t oc = 0; oc < co_g; oc++)
            for (size_t ox = 0; ox < lout; ox++) {
                float acc = p->bias ? p->bias[g * co_g + oc] : 0.0f;
                for (size_t ic = 0; ic < ci_g; ic++)
                    for (size_t kk = 0; kk < p->k; kk++) {
                        size_t rx = ox * p->stride + kk * p->dilation;
                        if (rx >= p->pad && rx - p->pad < p->len_in)
                            acc += p->in[(g * ci_g + ic) * p->len_in + (rx - p->pad)]
                                * p->weight[((g * co_g + oc) * ci_g + ic) * p->k + kk];
                    }
                y[(g * co_g + oc) * lout + ox] = acc;
            }
}

static void ref_conv2d(const tk_conv2d_t* p, float* y, size_t oh, size_t ow)
{
    size_t ci_g = p->c_in / p->groups, co_g = p->c_out / p->groups;
    for (size_t g = 0; g < p->groups; g++)
        for (size_t oc = 0; oc < co_g; oc++)
            for (size_t oy = 0; oy < oh; oy++)
                for (size_t ox = 0; ox < ow; ox++) {
                    float acc = p->bias ? p->bias[g * co_g + oc] : 0.0f;
                    for (size_t ic = 0; ic < ci_g; ic++)
                        for (size_t ky = 0; ky < p->kh; ky++)
                            for (size_t kx = 0; kx < p->kw; kx++) {
                                size_t ry = oy * p->sh + ky * p->dh;
                                size_t rx = ox * p->sw + kx * p->dw;
                                if (ry >= p->ph && rx >= p->pw && ry - p->ph < p->h_in && rx - p->pw < p->w_in)
                                    acc += p->in[((g * ci_g + ic) * p->h_in + (ry - p->ph)) * p->w_in + (rx - p->pw)]
                                        * p->weight[(((g * co_g + oc) * ci_g + ic) * p->kh + ky) * p->kw + kx];
                            }
                    y[((g * co_g + oc) * oh + oy) * ow + ox] = acc;
                }
}

static void test_conv1d_all_paths(void)
{
    const tk_kern_t* k = tk_kern_best();
    float x[6] = { 1, 2, 3, 4, 5, 6 }, w[6] = { 1, 0, -1, 1, 1, 1 }, y[4] = { 0 };
    size_t lout = 99;
    tk_conv1d_t p = { x, w, NULL, y, 2, 3, 1, 3, 1, 0, 1, 1, NULL, NULL };
    assert(tk_conv1d(k, &p, &lout) == TK_OK && lout == 1 && fabsf(y[0] - 13.0f) < 1e-5f);
    p.stop = stop_now; lout = 99;
    assert(tk_conv1d(k, &p, &lout) == TK_ECANCEL && lout == 99);
    p.stop = NULL; p.groups = 5;
    assert(tk_conv1d(k, &p, &lout) == TK_EINVAL);
    p.groups = 1; p.k = 0; assert(tk_conv1d(k, &p, &lout) == TK_EINVAL);
    p.k = 3; p.stride = 0; assert(tk_conv1d(k, &p, &lout) == TK_EINVAL);
    p.stride = 1; p.dilation = 0; assert(tk_conv1d(k, &p, &lout) == TK_EINVAL);
    p.dilation = SIZE_MAX; p.k = 3; assert(tk_conv1d(k, &p, &lout) == TK_EOVERFLOW);
    p.dilation = 1; p.pad = SIZE_MAX; assert(tk_conv1d(k, &p, &lout) == TK_EOVERFLOW);
    p.pad = 0; p.len_in = 1; p.k = 3; assert(tk_conv1d(k, &p, &lout) == TK_ERANGE);
    assert(tk_conv1d(NULL, &p, &lout) == TK_EINVAL);
    p.c_in = 4; p.c_out = 3; p.groups = 2; p.len_in = 4;
    assert(tk_conv1d(k, &p, &lout) == TK_EINVAL);
    p.c_in = (size_t)1u << 30; p.k = (size_t)1u << 31; p.len_in = p.k + 1u; p.c_out = 1; p.groups = 1;
    assert(tk_conv1d(k, &p, &lout) == TK_EOVERFLOW);

    /* Multi-tile (65) + groups=2 + bias + dilation=2 + pad=2 vs reference */
    float mx[260], mw[24], mb[4] = { 0.5f, -0.25f, 1.0f, -1.5f }, my[260], ry[260];
    for (size_t i = 0; i < 260; i++) mx[i] = sinf((float)i * 0.13f);
    for (size_t i = 0; i < 24; i++) mw[i] = cosf((float)i * 0.37f);
    tk_conv1d_t mp = { mx, mw, mb, my, 4, 65, 4, 3, 1, 2, 2, 2, NULL, NULL };
    assert(tk_conv1d(k, &mp, &lout) == TK_OK && lout == 65);
    ref_conv1d(&mp, ry, lout);
    for (size_t i = 0; i < 4 * lout; i++) assert(fabsf(my[i] - ry[i]) < 1e-4f);
    mp.stop = stop_now; assert(tk_conv1d(k, &mp, &lout) == TK_ECANCEL);

    /* 1x1 grouped fast path + stop */
    tk_conv1d_t p1 = { mx, mw, mb, my, 4, 16, 4, 1, 1, 0, 1, 2, NULL, NULL };
    assert(tk_conv1d(k, &p1, &lout) == TK_OK && lout == 16);
    ref_conv1d(&p1, ry, lout);
    for (size_t i = 0; i < 4 * lout; i++) assert(fabsf(my[i] - ry[i]) < 1e-4f);
    p1.stop = stop_now; assert(tk_conv1d(k, &p1, &lout) == TK_ECANCEL);

    /* Depthwise conv1d + stop */
    tk_conv1d_t dw = { mx, mw, mb, my, 4, 65, 4, 3, 1, 1, 1, 4, NULL, NULL };
    assert(tk_conv1d(k, &dw, &lout) == TK_OK && lout == 65);
    ref_conv1d(&dw, ry, lout);
    for (size_t i = 0; i < 4 * lout; i++) assert(fabsf(my[i] - ry[i]) < 1e-4f);
    stop_calls = 0; stop_after = 2; dw.stop = stop_on_n;
    assert(tk_conv1d(k, &dw, &lout) == TK_ECANCEL);
}

static void test_conv2d_and_pool2d(void)
{
    const tk_kern_t* k = tk_kern_best();
    float x[9] = { 1, 2, 3, 4, 5, 6, 7, 8, 9 }, w[4] = { 1, 0, 0, 1 }, y[4] = { 0 };
    size_t oh = 99, ow = 99;
    tk_conv2d_t p = { x, w, NULL, y, 1, 3, 3, 1, 2, 2, 1, 1, 0, 0, 1, 1, 1, NULL, NULL };
    assert(tk_conv2d(k, &p, &oh, &ow) == TK_OK && oh == 2 && ow == 2);
    assert(fabsf(y[0] - 6.0f) < 1e-5f && fabsf(y[1] - 8.0f) < 1e-5f
        && fabsf(y[2] - 12.0f) < 1e-5f && fabsf(y[3] - 14.0f) < 1e-5f);
    p.stop = stop_now; oh = 99; ow = 99;
    assert(tk_conv2d(k, &p, &oh, &ow) == TK_ECANCEL && oh == 99 && ow == 99);
    p.stop = NULL; p.ph = SIZE_MAX; assert(tk_conv2d(k, &p, &oh, &ow) == TK_EOVERFLOW);
    p.ph = 0; p.c_in = 4; p.c_out = 3; p.groups = 2; assert(tk_conv2d(k, &p, &oh, &ow) == TK_EINVAL);

    /* Multi-tile (65 out_hw) asymmetric conv2d + groups=2 + bias vs reference */
    float mx[4 * 9 * 9], mw[4 * 2 * 2 * 3], mb[4] = { 0.1f, -0.2f, 0.3f, -0.4f };
    float my[4 * 10 * 9], ry[4 * 10 * 9];
    for (size_t i = 0; i < 324; i++) mx[i] = sinf((float)i * 0.2f);
    for (size_t i = 0; i < 48; i++) mw[i] = cosf((float)i * 0.3f);
    tk_conv2d_t mp = { mx, mw, mb, my, 4, 9, 9, 4, 2, 3, 1, 1, 1, 1, 1, 1, 2, NULL, NULL };
    assert(tk_conv2d(k, &mp, &oh, &ow) == TK_OK && oh == 10 && ow == 9);
    assert(oh * ow == 90);
    ref_conv2d(&mp, ry, oh, ow);
    for (size_t i = 0; i < 4 * oh * ow; i++) assert(fabsf(my[i] - ry[i]) < 1e-4f);
    stop_calls = 0; stop_after = 2; mp.stop = stop_on_n;
    assert(tk_conv2d(k, &mp, &oh, &ow) == TK_ECANCEL);

    /* 1x1 grouped fast path + stop, and depthwise 1x1 + stop */
    tk_conv2d_t p1 = { mx, mw, mb, my, 4, 5, 5, 4, 1, 1, 1, 1, 0, 0, 1, 1, 2, NULL, NULL };
    assert(tk_conv2d(k, &p1, &oh, &ow) == TK_OK && oh == 5 && ow == 5);
    ref_conv2d(&p1, ry, oh, ow);
    for (size_t i = 0; i < 4 * 25; i++) assert(fabsf(my[i] - ry[i]) < 1e-4f);
    p1.stop = stop_now; assert(tk_conv2d(k, &p1, &oh, &ow) == TK_ECANCEL);

    tk_conv2d_t dw = { mx, mw, mb, my, 4, 5, 5, 4, 3, 3, 1, 1, 1, 1, 1, 1, 4, NULL, NULL };
    assert(tk_conv2d(k, &dw, &oh, &ow) == TK_OK && oh == 5 && ow == 5);
    ref_conv2d(&dw, ry, oh, ow);
    for (size_t i = 0; i < 4 * 25; i++) assert(fabsf(my[i] - ry[i]) < 1e-4f);
    dw.bias = NULL;
    assert(tk_conv2d(k, &dw, &oh, &ow) == TK_OK);
    ref_conv2d(&dw, ry, oh, ow);
    for (size_t i = 0; i < 4 * 25; i++) assert(fabsf(my[i] - ry[i]) < 1e-4f);
    /* c=1 mid-row stop inside fast3 */
    tk_conv2d_t dw1 = { mx, mw, NULL, my, 1, 5, 5, 1, 3, 3, 1, 1, 1, 1, 1, 1, 1, stop_on_n, NULL };
    stop_calls = 0; stop_after = 2;
    assert(tk_conv2d(k, &dw1, &oh, &ow) == TK_ECANCEL);
    /* im2col with sh != sw */
    tk_conv2d_t asym_s = { mx, mw, mb, my, 2, 7, 7, 2, 3, 3, 2, 1, 1, 1, 1, 1, 1, NULL, NULL };
    assert(tk_conv2d(k, &asym_s, &oh, &ow) == TK_OK && oh == 4 && ow == 7);
    ref_conv2d(&asym_s, ry, oh, ow);
    for (size_t i = 0; i < 2 * oh * ow; i++) assert(fabsf(my[i] - ry[i]) < 1e-4f);

    /* pool2d including true pad_area overflow (sh=sw=kh) and fully-padded OOB window */
    tk_pool2d_t pp = { x, y, 1, 3, 3, 2, 2, 1, 1, 0, 0, 1, 0 };
    assert(tk_pool2d(&pp, &oh, &ow) == TK_OK && oh == 2 && ow == 2);
    assert(fabsf(y[0] - 5.0f) < 1e-5f && fabsf(y[3] - 9.0f) < 1e-5f);
    assert(tk_pool2d(NULL, &oh, &ow) == TK_EINVAL);
    pp.is_max = 0; pp.count_include_pad = 1;
    pp.kh = (size_t)1u << 32; pp.kw = (size_t)1u << 32;
    pp.sh = pp.kh; pp.sw = pp.kw; pp.ph = 0; pp.pw = 0;
    assert(tk_pool2d(&pp, &oh, &ow) == TK_ERANGE || tk_pool2d(&pp, &oh, &ow) == TK_EOVERFLOW);
    pp.h_in = pp.kh; pp.w_in = pp.kw;
    assert(tk_pool2d(&pp, &oh, &ow) == TK_EOVERFLOW);

    float o1[1] = { 1.0f }, po[49] = { 0 };
    tk_pool2d_t oob = { o1, po, 1, 1, 1, 3, 3, 1, 1, 4, 4, 1, 0 };
    assert(tk_pool2d(&oob, &oh, &ow) == TK_OK && oh == 7 && ow == 7);
    assert(isinf(po[0]) && po[0] < 0.0f);
    oob.is_max = 0; oob.count_include_pad = 0;
    assert(tk_pool2d(&oob, &oh, &ow) == TK_OK && po[0] == 0.0f);
}

static void test_groupnorm_rnn_and_ctc(void)
{
    const tk_kern_t* k = tk_kern_best();
    const tk_ops_t* ops = tk_ops_best();
    float x[4] = { 1, 2, 3, 4 }, y[4] = { 0 }, g[2] = { 2, 0.5f }, b[2] = { 1, -1 };
    assert(tk_groupnorm(y, x, NULL, NULL, 1, 2, 2, 1, 1e-5f) == TK_OK);
    float inv = 1.0f / sqrtf(1.25f + 1e-5f);
    assert(fabsf(y[0] - (-1.5f * inv)) < 1e-5f && fabsf(y[3] - (1.5f * inv)) < 1e-5f);
    assert(tk_groupnorm(y, x, g, NULL, 1, 2, 2, 1, 1e-5f) == TK_OK);
    assert(fabsf(y[0] - (-3.0f * inv)) < 1e-5f);
    assert(tk_groupnorm(y, x, NULL, b, 1, 2, 2, 1, 1e-5f) == TK_OK);
    assert(fabsf(y[0] - (-1.5f * inv + 1.0f)) < 1e-5f && fabsf(y[3] - (1.5f * inv - 1.0f)) < 1e-5f);
    assert(tk_groupnorm(y, x, NULL, NULL, 0, 2, 2, 1, 1e-5f) == TK_OK);
    assert(tk_groupnorm(y, x, NULL, NULL, 1, 2, 0, 1, 1e-5f) == TK_OK);
    assert(tk_groupnorm(y, x, NULL, NULL, 1, 2, 2, 3, 1e-5f) == TK_EINVAL);
    assert(tk_groupnorm(y, x, NULL, NULL, 1, 2, 2, 0, 1e-5f) == TK_EINVAL);
    assert(tk_groupnorm(y, x, NULL, NULL, 1, 0, 2, 1, 1e-5f) == TK_EINVAL);
    assert(tk_groupnorm(NULL, x, NULL, NULL, 1, 2, 2, 1, 1e-5f) == TK_EINVAL);
    assert(tk_groupnorm(y, x, NULL, NULL, 1, 2, 2, 1, 0.0f) == TK_EINVAL);
    assert(tk_groupnorm(y, x, NULL, NULL, 1, 2, 2, 1, (float)NAN) == TK_EINVAL);
    assert(tk_groupnorm(y, x, NULL, NULL, 1, 2, 2, 1, (float)INFINITY) == TK_EINVAL);
    assert(tk_groupnorm(y, x, NULL, NULL, (size_t)1u << 32, 2, (size_t)1u << 32, 1, 1e-5f) == TK_EOVERFLOW);

    float dummy = 0.0f;
    assert(tk_gru_step(k, ops, &dummy, &dummy, &dummy, &dummy, &dummy, NULL, NULL, 1, (SIZE_MAX / 24u) + 1u) == TK_EOVERFLOW);
    assert(tk_lstm_step(k, ops, &dummy, &dummy, &dummy, &dummy, &dummy, &dummy, &dummy, NULL, NULL, 1, (SIZE_MAX / 32u) + 1u) == TK_EOVERFLOW);
    assert(tk_gru_step(k, ops, y, x, y, x, y, NULL, NULL, 1, 0) == TK_EINVAL);

    /* Non-zero GRU across stack boundary (85) and heap scratch (86, 128) + extreme sigmoid stability */
    static float gx[4], gp[128], go[128], ho[128], co[128], cp[128];
    static float wih[512 * 4], whh[512 * 128], bih[512], bhh[512];
    const size_t gh_sizes[3] = { 85u, 86u, 128u };
    for (size_t s = 0; s < 3; s++) {
        size_t H = gh_sizes[s], I = 4u, g3 = 3u * H;
        memset(gx, 0, sizeof gx); memset(gp, 0, sizeof gp); memset(go, 0, sizeof go);
        memset(wih, 0, sizeof wih); memset(whh, 0, sizeof whh);
        memset(bih, 0, sizeof bih); memset(bhh, 0, sizeof bhh);
        for (size_t i = 0; i < I; i++) gx[i] = 0.3f * (float)(i + 1u);
        for (size_t j = 0; j < H; j++) { gp[j] = sinf((float)j * 0.1f); bih[j] = 0.2f; bhh[j] = -0.1f; }
        bih[0] = 1000.0f; bih[H] = -1000.0f; /* stability branches */
        bih[2u * H] = 0.049f; bih[2u * H + 1u] = 0.05f; bih[2u * H + 2u] = 1e-3f;
        for (size_t r = 0; r < g3; r++) wih[r * I + (r % I)] = 0.1f;
        assert(tk_gru_step(k, ops, go, gx, gp, wih, whh, bih, bhh, I, H) == TK_OK);
        for (size_t j = 0; j < H; j++) {
            float gi0 = 0.1f * gx[j % I] + bih[j] + bhh[j];
            float gi1 = 0.1f * gx[(H + j) % I] + bih[H + j] + bhh[H + j];
            float gi2 = 0.1f * gx[(2u * H + j) % I] + bih[2u * H + j] + bhh[2u * H + j];
            float rz = ref_sig(gi0), zz = ref_sig(gi1);
            (void)rz;
            float exp_h = (1.0f - zz) * tanhf(gi2) + zz * gp[j];
            assert(isfinite(go[j]) && fabsf(go[j] - exp_h) < 1e-4f);
        }
        /* Exact zero check for sigmoid(-1000): 6e-39 * 1e10 would be nonzero (~6e-29) */
        gp[0] = 1e10f;
        assert(tk_gru_step(k, ops, go, gx, gp, wih, whh, bih, NULL, I, H) == TK_OK);
        assert(fabsf(go[0] - tanhf(0.1f * gx[(2u * H) % I] + bih[2u * H])) < 1e-6f);
        gp[0] = 0.0f;
        assert(tk_gru_step(k, NULL, go, gx, gp, wih, whh, bih, bhh, I, H) == TK_OK);
        if (ops) {
            tk_ops_t no_vexp = *ops;
            no_vexp.vexp = NULL;
            assert(tk_gru_step(k, &no_vexp, go, gx, gp, wih, whh, bih, bhh, I, H) == TK_OK);
        }
        bih[0] = (float)INFINITY; bih[H] = -(float)INFINITY; bih[2u * H] = (float)NAN;
        assert(tk_gru_step(k, ops, go, gx, gp, wih, whh, bih, NULL, I, H) == TK_OK);
        assert(isnan(go[0]));
        bih[0] = 1000.0f; bih[H] = -1000.0f; bih[2u * H] = 0.049f;
        assert(tk_gru_step(k, ops, go, gx, gp, wih, whh, NULL, bhh, I, H) == TK_OK);
        /* In-place h_out == h_prev + nonzero w_hh */
        for (size_t r = 0; r < H; r++) whh[r * H + r] = 0.05f;
        assert(tk_gru_step(k, ops, gp, gx, gp, wih, whh, bih, bhh, I, H) == TK_OK);
    }

    /* Non-zero LSTM across stack boundary (64) and heap scratch (65, 128) + extreme sigmoid stability */
    const size_t lh_sizes[3] = { 64u, 65u, 128u };
    for (size_t s = 0; s < 3; s++) {
        size_t H = lh_sizes[s], I = 4u, g4 = 4u * H;
        memset(gx, 0, sizeof gx); memset(gp, 0, sizeof gp); memset(cp, 0, sizeof cp);
        memset(ho, 0, sizeof ho); memset(co, 0, sizeof co);
        memset(wih, 0, sizeof wih); memset(whh, 0, sizeof whh);
        memset(bih, 0, sizeof bih); memset(bhh, 0, sizeof bhh);
        for (size_t i = 0; i < I; i++) gx[i] = 0.25f * (float)(i + 1u);
        for (size_t j = 0; j < H; j++) { cp[j] = cosf((float)j * 0.1f); bih[j] = 0.15f; }
        bih[0] = 1000.0f; bih[H] = -1000.0f;
        for (size_t r = 0; r < g4; r++) wih[r * I + (r % I)] = 0.1f;
        assert(tk_lstm_step(k, ops, ho, co, gx, gp, cp, wih, whh, bih, bhh, I, H) == TK_OK);
        for (size_t j = 0; j < H; j++) {
            float gi = ref_sig(0.1f * gx[j % I] + bih[j]);
            float gf = ref_sig(0.1f * gx[(H + j) % I] + bih[H + j]);
            float gg = tanhf(0.1f * gx[(2u * H + j) % I] + bih[2u * H + j]);
            float go_g = ref_sig(0.1f * gx[(3u * H + j) % I] + bih[3u * H + j]);
            float exp_c = gf * cp[j] + gi * gg;
            float exp_h = go_g * tanhf(exp_c);
            assert(isfinite(ho[j]) && isfinite(co[j]));
            assert(fabsf(co[j] - exp_c) < 1e-4f && fabsf(ho[j] - exp_h) < 1e-4f);
        }
        assert(tk_lstm_step(k, ops, ho, co, gx, gp, cp, wih, whh, bih, NULL, I, H) == TK_OK);
        assert(tk_lstm_step(k, ops, ho, co, gx, gp, cp, wih, whh, NULL, bhh, I, H) == TK_OK);
    }

    /* CTC greedy: leading NaN + finite value, NaN row breaking repeat, vocab=1, blank=vocab-1, NULL checks */
    float pr_nan[9] = { 0.1f, 0.9f, 0.0f, (float)NAN, (float)NAN, (float)NAN, 0.1f, 0.8f, 0.1f };
    uint32_t ids[4] = { 0 };
    size_t len = 0;
    assert(tk_ctc_greedy(pr_nan, 3, 3, 0, ids, 4, &len) == TK_OK && len == 2 && ids[0] == 1 && ids[1] == 1);
    float pr_lead_nan[3] = { (float)NAN, 0.5f, 0.1f };
    assert(tk_ctc_greedy(pr_lead_nan, 1, 3, 0, ids, 4, &len) == TK_OK && len == 1 && ids[0] == 1);
    float pr_v1[2] = { 0.5f, 0.5f };
    assert(tk_ctc_greedy(pr_v1, 2, 1, 0, ids, 4, &len) == TK_OK && len == 0);
    float pr_last_b[6] = { 0.9f, 0.1f, 0.0f, 0.0f, 0.1f, 0.9f };
    assert(tk_ctc_greedy(pr_last_b, 2, 3, 2, ids, 4, &len) == TK_OK && len == 1 && ids[0] == 0);
    assert(tk_ctc_greedy(pr_nan, 2, 3, 0, ids, 2, NULL) == TK_EINVAL);
    assert(tk_ctc_greedy(NULL, 0, 3, 0, ids, 2, &len) == TK_OK && len == 0);
    assert(tk_ctc_greedy(NULL, 2, 3, 0, ids, 2, &len) == TK_EINVAL);
    assert(tk_ctc_greedy(pr_nan, 2, 3, 0, NULL, 2, &len) == TK_EINVAL);
    assert(tk_ctc_greedy(pr_nan, 2, 3, 0, ids, 0, &len) == TK_ERANGE && len == 0);
    assert(tk_ctc_greedy(pr_nan, 2, 3, 3, ids, 2, &len) == TK_ERANGE);
    assert(tk_ctc_greedy(pr_nan, 2, (size_t)UINT32_MAX + 2u, 0, ids, 2, &len) == TK_ERANGE);
    assert(tk_ctc_greedy(pr_nan, (size_t)1u << 33, (size_t)1u << 31, 0, ids, 2, &len) == TK_EOVERFLOW);
}

int main(void)
{
    test_conv1d_all_paths();
    test_conv2d_and_pool2d();
    test_groupnorm_rnn_and_ctc();
    puts("test_tensork_conv_rnn: OK");
    return 0;
}
