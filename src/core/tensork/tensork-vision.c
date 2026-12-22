#include "tensork-int.h"
#include "tensork-nn.h"
#include "../dyn-harden.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

int tk_pixel_shuffle(float* out, const float* in, size_t n, size_t c_out, size_t h, size_t w, size_t r)
{
    if (r == 0u)
        return TK_EINVAL;
    size_t r2 = 0, c_in = 0, hw_in = 0, h_out = 0, w_out = 0, hw_out = 0, total = 0, bytes = 0;
    if (DYN_CKD_MUL(&r2, r, r)
        || DYN_CKD_MUL(&c_in, c_out, r2)
        || DYN_CKD_MUL(&hw_in, h, w)
        || DYN_CKD_MUL(&h_out, h, r)
        || DYN_CKD_MUL(&w_out, w, r)
        || DYN_CKD_MUL(&hw_out, h_out, w_out)
        || DYN_CKD_MUL(&total, n, c_in)
        || DYN_CKD_MUL(&total, total, hw_in)
        || DYN_CKD_MUL(&bytes, total, sizeof(float)))
        return TK_EOVERFLOW;
    if (total == 0u)
        return TK_OK;
    if (!out || !in)
        return TK_EINVAL;
    if (r == 1u) {
        memcpy(out, in, bytes);
        return TK_OK;
    }
    size_t batch_in = c_in * hw_in;
    size_t batch_out = c_out * hw_out;
    for (size_t b = 0u; b < n; b++) {
        const float* bin = in + b * batch_in;
        float* bout = out + b * batch_out;
        for (size_t c = 0u; c < c_out; c++) {
            float* cp_out = bout + c * hw_out;
            for (size_t ry = 0u; ry < r; ry++) {
                for (size_t rx = 0u; rx < r; rx++) {
                    const float* cp_in = bin + ((c * r + ry) * r + rx) * hw_in;
                    for (size_t y = 0u; y < h; y++) {
                        const float* row_in = cp_in + y * w;
                        float* row_out = cp_out + (y * r + ry) * w_out + rx;
                        for (size_t x = 0u; x < w; x++)
                            row_out[x * r] = row_in[x];
                    }
                }
            }
        }
    }
    return TK_OK;
}

int tk_upsample2d(float* out, const float* in, size_t n, size_t c, size_t h_in, size_t w_in,
    size_t h_out, size_t w_out, int bilinear, int align_corners, int (*stop)(void*), void* stop_arg)
{
    size_t nc = 0, hw_in = 0, hw_out = 0, in_n = 0, out_n = 0, b_tmp = 0;
    if (DYN_CKD_MUL(&nc, n, c)
        || DYN_CKD_MUL(&hw_in, h_in, w_in)
        || DYN_CKD_MUL(&hw_out, h_out, w_out)
        || DYN_CKD_MUL(&in_n, nc, hw_in)
        || DYN_CKD_MUL(&out_n, nc, hw_out)
        || DYN_CKD_MUL(&b_tmp, in_n, sizeof(float))
        || DYN_CKD_MUL(&b_tmp, out_n, sizeof(float)))
        return TK_EOVERFLOW;
    if (nc == 0u || h_out == 0u || w_out == 0u)
        return TK_OK;
    if (h_in == 0u || w_in == 0u || !out || !in)
        return TK_EINVAL;
    if (h_in == h_out && w_in == w_out) {
        memcpy(out, in, out_n * sizeof(float));
        return TK_OK;
    }

    size_t *y0 = NULL, *y1 = NULL, *x0 = NULL, *x1 = NULL;
    float *wy = NULL, *wx = NULL;
    size_t h_sz = 0, w_sz = 0, hf_sz = 0, wf_sz = 0;
    if (DYN_CKD_MUL(&h_sz, h_out, sizeof(size_t))
        || DYN_CKD_MUL(&w_sz, w_out, sizeof(size_t))
        || DYN_CKD_MUL(&hf_sz, h_out, sizeof(float))
        || DYN_CKD_MUL(&wf_sz, w_out, sizeof(float)))
        return TK_EOVERFLOW;

    y0 = (size_t*)malloc(h_sz);
    x0 = (size_t*)malloc(w_sz);
    if (bilinear) {
        y1 = (size_t*)malloc(h_sz);
        x1 = (size_t*)malloc(w_sz);
        wy = (float*)malloc(hf_sz);
        wx = (float*)malloc(wf_sz);
    }
    if (!y0 || !x0 || (bilinear && (!y1 || !x1 || !wy || !wx))) {
        free(y0); free(y1); free(x0); free(x1); free(wy); free(wx);
        return TK_ENOMEM;
    }

    if (!bilinear) {
        double sy_scale = (double)h_in / (double)h_out;
        double sx_scale = (double)w_in / (double)w_out;
        for (size_t oy = 0u; oy < h_out; oy++) {
            size_t yi = (size_t)floor((double)oy * sy_scale);
            y0[oy] = yi < h_in ? yi : h_in - 1u;
        }
        for (size_t ox = 0u; ox < w_out; ox++) {
            size_t xi = (size_t)floor((double)ox * sx_scale);
            x0[ox] = xi < w_in ? xi : w_in - 1u;
        }
    } else {
        double sy_scale = align_corners
            ? (h_out > 1u ? (double)(h_in - 1u) / (double)(h_out - 1u) : 0.0)
            : ((double)h_in / (double)h_out);
        double sx_scale = align_corners
            ? (w_out > 1u ? (double)(w_in - 1u) / (double)(w_out - 1u) : 0.0)
            : ((double)w_in / (double)w_out);
        for (size_t oy = 0u; oy < h_out; oy++) {
            double fy = align_corners ? ((double)oy * sy_scale) : (((double)oy + 0.5) * sy_scale - 0.5);
            if (fy < 0.0) fy = 0.0;
            size_t a = (size_t)fy;
            if (a >= h_in - 1u) {
                y0[oy] = y1[oy] = h_in - 1u;
                wy[oy] = 0.0f;
            } else {
                y0[oy] = a;
                y1[oy] = a + 1u;
                wy[oy] = (float)(fy - (double)a);
            }
        }
        for (size_t ox = 0u; ox < w_out; ox++) {
            double fx = align_corners ? ((double)ox * sx_scale) : (((double)ox + 0.5) * sx_scale - 0.5);
            if (fx < 0.0) fx = 0.0;
            size_t a = (size_t)fx;
            if (a >= w_in - 1u) {
                x0[ox] = x1[ox] = w_in - 1u;
                wx[ox] = 0.0f;
            } else {
                x0[ox] = a;
                x1[ox] = a + 1u;
                wx[ox] = (float)(fx - (double)a);
            }
        }
    }

    int rc = TK_OK;
    for (size_t p = 0u; p < nc; p++) {
        if (p > 0u && stop && stop(stop_arg)) {
            rc = TK_ECANCEL;
            break;
        }
        const float* pin = in + p * hw_in;
        float* pout = out + p * hw_out;
        if (!bilinear) {
            for (size_t oy = 0u; oy < h_out; oy++) {
                if (oy > 0u && (oy & 255u) == 0u && stop && stop(stop_arg)) {
                    rc = TK_ECANCEL;
                    goto done;
                }
                const float* row_in = pin + y0[oy] * w_in;
                float* row_out = pout + oy * w_out;
                for (size_t ox = 0u; ox < w_out; ox++)
                    row_out[ox] = row_in[x0[ox]];
            }
        } else {
            for (size_t oy = 0u; oy < h_out; oy++) {
                if (oy > 0u && (oy & 255u) == 0u && stop && stop(stop_arg)) {
                    rc = TK_ECANCEL;
                    goto done;
                }
                const float* r0 = pin + y0[oy] * w_in;
                const float* r1 = pin + y1[oy] * w_in;
                float* row_out = pout + oy * w_out;
                float fwy = wy[oy], fwy0 = 1.0f - fwy;
                int same_y = (y0[oy] == y1[oy]) || (fwy == 0.0f);
                int only_bot = (fwy0 == 0.0f);
                for (size_t ox = 0u; ox < w_out; ox++) {
                    if (w_out >= 16384u && ox > 0u && (ox & 16383u) == 0u && stop && stop(stop_arg)) {
                        rc = TK_ECANCEL;
                        goto done;
                    }
                    float fwx = wx[ox], fwx0 = 1.0f - fwx;
                    size_t xa = x0[ox], xb = x1[ox];
                    int same_x = (xa == xb) || (fwx == 0.0f);
                    int only_r = (fwx0 == 0.0f);
                    float top = same_x ? r0[xa] : (only_r ? r0[xb] : (r0[xa] * fwx0 + r0[xb] * fwx));
                    if (same_y) {
                        row_out[ox] = top;
                    } else {
                        float bot = same_x ? r1[xa] : (only_r ? r1[xb] : (r1[xa] * fwx0 + r1[xb] * fwx));
                        row_out[ox] = only_bot ? bot : (top * fwy0 + bot * fwy);
                    }
                }
            }
        }
    }

done:
    free(y0); free(y1); free(x0); free(x1); free(wy); free(wx);
    return rc;
}
