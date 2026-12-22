#include "tensork-int.h"
#include "tensork-nn.h"
#include "../dyn-harden.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define TK_ROPE_STK 128u
#define TK_ROPE_MAX_POS ((size_t)9007199254740992ull)

int tk_rope(float* out, const float* in, size_t seq_len, size_t n_heads, size_t head_dim,
    size_t pos_offset, double theta, double scale, int interleaved, int (*stop)(void*), void* stop_arg)
{
    if ((head_dim & 1u) != 0u)
        return TK_EINVAL;
    if (!isfinite(theta) || theta < 1.0 || !isfinite(scale) || !(scale > 0.0))
        return TK_EINVAL;
    size_t total = 0, bytes = 0;
    if (DYN_CKD_MUL(&total, seq_len, n_heads)
        || DYN_CKD_MUL(&total, total, head_dim)
        || DYN_CKD_MUL(&bytes, total, sizeof(float)))
        return TK_EOVERFLOW;
    if (total == 0u)
        return TK_OK;
    if (!out || !in)
        return TK_EINVAL;
    if (pos_offset > SIZE_MAX - (seq_len - 1u))
        return TK_EOVERFLOW;
    if (pos_offset + (seq_len - 1u) > TK_ROPE_MAX_POS)
        return TK_EOVERFLOW;

    size_t half = head_dim / 2u;
    size_t row_stride = n_heads * head_dim;
    if (seq_len == 1u && pos_offset == 0u) {
        if (stop && stop(stop_arg))
            return TK_ECANCEL;
        if (out != in)
            memcpy(out, in, row_stride * sizeof(float));
        return TK_OK;
    }

    size_t freq_bytes = 0, scratch_bytes = 0;
    if (DYN_CKD_MUL(&freq_bytes, half, sizeof(double))
        || DYN_CKD_MUL(&scratch_bytes, freq_bytes, 3u))
        return TK_EOVERFLOW;

    double stk_buf[3u * TK_ROPE_STK];
    double* buf = half <= TK_ROPE_STK ? stk_buf : (double*)malloc(scratch_bytes);
    if (!buf)
        return TK_ENOMEM;
    double* inv_freq = buf;
    double* cos_buf = buf + half;
    double* sin_buf = buf + 2u * half;

    int rc = TK_OK;
    for (size_t d = 0u; d < half; d++) {
        if ((d & 4095u) == 0u && d > 0u && stop && stop(stop_arg)) {
            rc = TK_ECANCEL;
            goto cleanup;
        }
        inv_freq[d] = pow(theta, -(2.0 * (double)d) / (double)head_dim);
    }

    for (size_t t = 0u; t < seq_len; t++) {
        if (stop && stop(stop_arg)) {
            rc = TK_ECANCEL;
            break;
        }
        const float* tin = in + t * row_stride;
        float* tout = out + t * row_stride;
        double pos = (double)(pos_offset + t) / scale;
        if (pos == 0.0) {
            if (tout != tin)
                memcpy(tout, tin, row_stride * sizeof(float));
            continue;
        }
        for (size_t d = 0u; d < half; d++) {
            if ((d & 4095u) == 0u && d > 0u && stop && stop(stop_arg)) {
                rc = TK_ECANCEL;
                goto cleanup;
            }
            double ang = pos * inv_freq[d];
            if (!isfinite(ang)) {
                cos_buf[d] = (double)NAN;
                sin_buf[d] = (double)NAN;
            } else {
                cos_buf[d] = cos(ang);
                sin_buf[d] = sin(ang);
            }
        }
        for (size_t h = 0u; h < n_heads; h++) {
            if (h > 0u && (h & 63u) == 0u && stop && stop(stop_arg)) {
                rc = TK_ECANCEL;
                goto cleanup;
            }
            const float* hi = tin + h * head_dim;
            float* ho = tout + h * head_dim;
            if (!interleaved) {
                for (size_t d = 0u; d < half; d++) {
                    if ((d & 4095u) == 0u && d > 0u && stop && stop(stop_arg)) {
                        rc = TK_ECANCEL;
                        goto cleanup;
                    }
                    double x0 = (double)hi[d];
                    double x1 = (double)hi[d + half];
                    double c = cos_buf[d], s = sin_buf[d];
                    ho[d] = (float)(x0 * c - x1 * s);
                    ho[d + half] = (float)(x0 * s + x1 * c);
                }
            } else {
                for (size_t d = 0u; d < half; d++) {
                    if ((d & 4095u) == 0u && d > 0u && stop && stop(stop_arg)) {
                        rc = TK_ECANCEL;
                        goto cleanup;
                    }
                    size_t i0 = d * 2u;
                    double x0 = (double)hi[i0];
                    double x1 = (double)hi[i0 + 1u];
                    double c = cos_buf[d], s = sin_buf[d];
                    ho[i0] = (float)(x0 * c - x1 * s);
                    ho[i0 + 1u] = (float)(x0 * s + x1 * c);
                }
            }
        }
    }

cleanup:
    if (buf != stk_buf)
        free(buf);
    return rc;
}
