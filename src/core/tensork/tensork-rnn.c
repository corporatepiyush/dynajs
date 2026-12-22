#include "tensork-int.h"
#include "tensork-nn.h"
#include "../dyn-harden.h"

#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define TKR_STK 512u

static float tkr_sigmoid(float x)
{
    if (x >= 0.0f) {
        float e = expf(-x);
        return 1.0f / (1.0f + e);
    }
    float e = expf(x);
    return e / (1.0f + e);
}

/* src may equal dst, dst may equal tmp; src must not alias tmp. */
static void tkr_sigmoid_vec(const tk_ops_t* ops, float* dst, const float* src, size_t n, float* tmp)
{
    if (ops && ops->vexp) {
        for (size_t j = 0; j < n; j++)
            tmp[j] = -fabsf(src[j]);
        ops->vexp(tmp, tmp, n);
        for (size_t j = 0; j < n; j++) {
            float e = tmp[j];
            float inv = 1.0f / (1.0f + e);
            dst[j] = src[j] >= 0.0f ? inv : e * inv;
        }
        return;
    }
    for (size_t j = 0; j < n; j++)
        dst[j] = tkr_sigmoid(src[j]);
}

/* src may equal dst, dst may equal tmp; src must not alias tmp. */
static void tkr_tanh_vec(const tk_ops_t* ops, float* dst, const float* src, size_t n, float* tmp)
{
    if (ops && ops->vexp) {
        for (size_t j = 0; j < n; j++)
            tmp[j] = -2.0f * fabsf(src[j]);
        ops->vexp(tmp, tmp, n);
        for (size_t j = 0; j < n; j++) {
            float u = src[j];
            float au = fabsf(u);
            float u2 = u * u;
            float poly = u * (1.0f - u2 * ((1.0f / 3.0f) - u2 * (2.0f / 15.0f)));
            float e = tmp[j];
            float ex = copysignf((1.0f - e) / (1.0f + e), u);
            dst[j] = au < 0.05f ? poly : ex;
        }
        return;
    }
    for (size_t j = 0; j < n; j++)
        dst[j] = tanhf(src[j]);
}

int tk_gru_step(const tk_kern_t* kern, const tk_ops_t* ops, float* h_out,
    const float* x, const float* h_prev, const float* w_ih, const float* w_hh,
    const float* b_ih, const float* b_hh, size_t input_dim, size_t hidden_dim)
{
    if (!kern || !h_out || !x || !h_prev || !w_ih || !w_hh || hidden_dim == 0)
        return TK_EINVAL;
    size_t g3 = 0, scratch_n = 0, scratch_bytes = 0;
    if (DYN_CKD_MUL(&g3, hidden_dim, 3u)
        || DYN_CKD_MUL(&scratch_n, g3, 2u)
        || DYN_CKD_MUL(&scratch_bytes, scratch_n, sizeof(float)))
        return TK_EOVERFLOW;
    float stk[TKR_STK];
    float* buf = scratch_n <= TKR_STK ? stk : (float*)malloc(scratch_bytes);
    if (!buf)
        return TK_ENOMEM;
    float* gi = buf;
    float* gh = buf + g3;
    tk_opts_t opt;
    memset(&opt, 0, sizeof opt);
    opt.kern = kern;

    int rc = tk_gemv(&opt, g3, input_dim, w_ih, x, 0.0f, gi);
    if (rc == TK_OK)
        rc = tk_gemv(&opt, g3, hidden_dim, w_hh, h_prev, 0.0f, gh);
    if (rc == TK_OK) {
        size_t h2 = 2u * hidden_dim;
        if (b_ih) {
            for (size_t j = 0; j < g3; j++)
                gi[j] += b_ih[j];
        }
        if (b_hh) {
            for (size_t j = 0; j < g3; j++)
                gh[j] += b_hh[j];
        }
        for (size_t j = 0; j < h2; j++)
            gi[j] += gh[j];
        tkr_sigmoid_vec(ops, gi, gi, h2, gh);
        for (size_t j = 0; j < hidden_dim; j++)
            gi[h2 + j] += gi[j] * gh[h2 + j];
        tkr_tanh_vec(ops, gi + h2, gi + h2, hidden_dim, gh);
        for (size_t j = 0; j < hidden_dim; j++) {
            float z = gi[hidden_dim + j];
            h_out[j] = (1.0f - z) * gi[h2 + j] + z * h_prev[j];
        }
    }
    if (buf != stk)
        free(buf);
    return rc;
}

int tk_lstm_step(const tk_kern_t* kern, const tk_ops_t* ops, float* h_out, float* c_out,
    const float* x, const float* h_prev, const float* c_prev, const float* w_ih, const float* w_hh,
    const float* b_ih, const float* b_hh, size_t input_dim, size_t hidden_dim)
{
    if (!kern || !h_out || !c_out || !x || !h_prev || !c_prev || !w_ih || !w_hh || hidden_dim == 0)
        return TK_EINVAL;
    size_t g4 = 0, scratch_n = 0, scratch_bytes = 0;
    if (DYN_CKD_MUL(&g4, hidden_dim, 4u)
        || DYN_CKD_MUL(&scratch_n, g4, 2u)
        || DYN_CKD_MUL(&scratch_bytes, scratch_n, sizeof(float)))
        return TK_EOVERFLOW;
    float stk[TKR_STK];
    float* buf = scratch_n <= TKR_STK ? stk : (float*)malloc(scratch_bytes);
    if (!buf)
        return TK_ENOMEM;
    float* gi = buf;
    float* gh = buf + g4;
    tk_opts_t opt;
    memset(&opt, 0, sizeof opt);
    opt.kern = kern;

    int rc = tk_gemv(&opt, g4, input_dim, w_ih, x, 0.0f, gi);
    if (rc == TK_OK)
        rc = tk_gemv(&opt, g4, hidden_dim, w_hh, h_prev, 0.0f, gh);
    if (rc == TK_OK) {
        size_t h2 = 2u * hidden_dim;
        size_t h3 = 3u * hidden_dim;
        for (size_t j = 0; j < g4; j++)
            gi[j] += gh[j];
        if (b_ih) {
            for (size_t j = 0; j < g4; j++)
                gi[j] += b_ih[j];
        }
        if (b_hh) {
            for (size_t j = 0; j < g4; j++)
                gi[j] += b_hh[j];
        }
        tkr_sigmoid_vec(ops, gi, gi, h2, gh);
        tkr_tanh_vec(ops, gi + h2, gi + h2, hidden_dim, gh);
        tkr_sigmoid_vec(ops, gi + h3, gi + h3, hidden_dim, gh);
        for (size_t j = 0; j < hidden_dim; j++)
            c_out[j] = gi[hidden_dim + j] * c_prev[j] + gi[j] * gi[h2 + j];
        tkr_tanh_vec(ops, gh, c_out, hidden_dim, gh);
        for (size_t j = 0; j < hidden_dim; j++)
            h_out[j] = gi[h3 + j] * gh[j];
    }
    if (buf != stk)
        free(buf);
    return rc;
}

int tk_ctc_greedy(const float* probs, size_t steps, size_t vocab, uint32_t blank,
    uint32_t* out_ids, size_t out_cap, size_t* out_len)
{
    size_t total = 0;
    if (!out_len)
        return TK_EINVAL;
    *out_len = 0;
    if (steps == 0 || vocab == 0)
        return TK_OK;
    if (!probs || (out_cap > 0 && !out_ids))
        return TK_EINVAL;
    if (vocab > (size_t)UINT32_MAX + 1u || blank >= vocab)
        return TK_ERANGE;
    if (DYN_CKD_MUL(&total, steps, vocab))
        return TK_EOVERFLOW;
    size_t written = 0;
    uint32_t prev = blank;
    int has_prev = 0;
    for (size_t t = 0; t < steps; t++) {
        const float* row = probs + t * vocab;
        uint32_t best = 0;
        float bv = row[0];
        for (size_t v = 1; v < vocab; v++) {
            float x = row[v];
            if (x == x && (bv != bv || x > bv)) {
                bv = x;
                best = (uint32_t)v;
            }
        }
        if (bv != bv)
            best = blank;
        if (best != blank && (!has_prev || best != prev)) {
            if (written >= out_cap) {
                *out_len = written;
                return TK_ERANGE;
            }
            out_ids[written++] = best;
        }
        prev = best;
        has_prev = 1;
    }
    *out_len = written;
    return TK_OK;
}
