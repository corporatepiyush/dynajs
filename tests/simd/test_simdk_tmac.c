#include "core/simdk/simdk.h"
#include "../lib/dyn-fuzzkit.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

static int stop_after_n(void* arg)
{
    int* left = (int*)arg;
    if (*left <= 0) return 1;
    (*left)--;
    return 0;
}

static void test_lut_gemm(void)
{
    const size_t m = 33, n = 3, k = 32;
    uint8_t w1[33 * 4], w2[33 * 8], w4[33 * 16];
    float act[3 * 32], scales[33], out[33 * 3];
    for (size_t i = 0; i < sizeof w1; i++) w1[i] = (uint8_t)(i * 37u + 13u);
    for (size_t i = 0; i < sizeof w2; i++) w2[i] = (uint8_t)(i * 53u + 7u);
    for (size_t i = 0; i < sizeof w4; i++) w4[i] = (uint8_t)(i * 71u + 19u);
    for (size_t i = 0; i < n * k; i++) act[i] = (float)((int)(i % 17) - 8) * 0.25f;
    for (size_t i = 0; i < m; i++) scales[i] = 0.5f + 0.03f * (float)i;

    FK_CHECK(simd_lut_gemm_f32(out, w1, act, scales, m, n, k, 1, NULL, NULL) == 0, "lutGemm bits=1 rc");
    for (size_t r = 0; r < m; r++) {
        for (size_t c = 0; c < n; c++) {
            double ref = 0.0;
            for (size_t j = 0; j < k; j++) {
                uint8_t b = w1[r * (k / 8) + j / 8];
                double wv = ((b >> (j & 7)) & 1u) ? 1.0 : -1.0;
                ref += wv * (double)act[c * k + j];
            }
            ref *= (double)scales[r];
            FK_CHECK(fabs((double)out[r * n + c] - ref) <= 0.02 * fabs(ref) + 0.05, "bits=1 r%zu c%zu got %g want %g", r, c, (double)out[r * n + c], ref);
        }
    }

    FK_CHECK(simd_lut_gemm_f32(out, w2, act, NULL, m, n, k, 2, NULL, NULL) == 0, "lutGemm bits=2 rc");
    for (size_t r = 0; r < m; r++) {
        for (size_t c = 0; c < n; c++) {
            double ref = 0.0;
            for (size_t j = 0; j < k; j++) {
                uint8_t b = w2[r * (k / 4) + j / 4];
                unsigned code = (b >> ((j & 3) * 2)) & 3u;
                double wv = code == 1u ? 1.0 : (code == 2u ? -1.0 : 0.0);
                ref += wv * (double)act[c * k + j];
            }
            FK_CHECK(fabs((double)out[r * n + c] - ref) <= 0.02 * fabs(ref) + 0.05, "bits=2 r%zu c%zu got %g want %g", r, c, (double)out[r * n + c], ref);
        }
    }

    FK_CHECK(simd_lut_gemm_f32(out, w4, act, scales, m, n, k, 4, NULL, NULL) == 0, "lutGemm bits=4 rc");
    for (size_t r = 0; r < m; r++) {
        for (size_t c = 0; c < n; c++) {
            double ref = 0.0, l1 = 0.0;
            for (size_t j = 0; j < k; j++) {
                uint8_t b = w4[r * (k / 2) + j / 2];
                int nib = (j & 1) ? (b >> 4) : (b & 0x0f);
                if (nib >= 8) nib -= 16;
                double term = (double)nib * (double)act[c * k + j];
                ref += term;
                l1 += fabs(term);
            }
            ref *= (double)scales[r];
            l1 *= (double)scales[r];
            FK_CHECK(fabs((double)out[r * n + c] - ref) <= 0.02 * l1 + 1e-5, "bits=4 r%zu c%zu got %g want %g l1 %g", r, c, (double)out[r * n + c], ref, l1);
        }
    }

    /* Regression: bits=1 FLT_MAX cancellation, tiny normal/subnormal inv overflow, bits=4 Inf & overshoot */
    {
        float fm[8] = { FLT_MAX, FLT_MAX, FLT_MAX, FLT_MAX, 0, 0, 0, 0 };
        uint8_t wm[1] = { 0x03 }; /* w = +1,+1,-1,-1 */
        float fo[1];
        FK_CHECK(simd_lut_gemm_f32(fo, wm, fm, NULL, 1, 1, 8, 1, NULL, NULL) == 0 && fo[0] == 0.0f, "bits=1 FLT_MAX cancellation");

        float tiny[8] = { 1e-37f, 2e-37f, 1e-38f, 0, 0, 0, 0, 0 };
        uint8_t wt[1] = { 0x03 };
        FK_CHECK(simd_lut_gemm_f32(fo, wt, tiny, NULL, 1, 1, 8, 1, NULL, NULL) == 0 && isfinite(fo[0]) && fabsf(fo[0] - 2.9e-37f) < 1e-38f, "bits=1 tiny normal/subnormal");

        float infa[4] = { INFINITY, 1.0f, 0.0f, 0.0f };
        uint8_t w4i[2] = { 0x01, 0x00 }; /* w0 = +1, w1 = 0 -> +Inf (no 0*Inf NaN!) */
        FK_CHECK(simd_lut_gemm_f32(fo, w4i, infa, NULL, 1, 1, 4, 4, NULL, NULL) == 0 && isinf(fo[0]) && fo[0] > 0.0f, "bits=4 +Inf no NaN poison");

        float big4[4] = { 0.15f * FLT_MAX, 0.0f, 0.0f, 0.0f };
        uint8_t w4b[2] = { 0x0b, 0x00 }; /* w0 = -5 -> -0.75*FLT_MAX (finite, no hi=-8 overshoot) */
        FK_CHECK(simd_lut_gemm_f32(fo, w4b, big4, NULL, 1, 1, 4, 4, NULL, NULL) == 0 && isfinite(fo[0]) && fo[0] < 0.0f, "bits=4 -5*0.15*FLT_MAX finite");
    }

    /* Non-finite fallback & stop polling */
    float act_nf[32];
    memcpy(act_nf, act, sizeof act_nf);
    act_nf[0] = NAN;
    FK_CHECK(simd_lut_gemm_f32(out, w2, act_nf, NULL, 4, 1, 32, 2, NULL, NULL) == 0, "lutGemm NaN fallback rc");
    FK_CHECK(isnan(out[1]), "lutGemm NaN propagates when weight!=0");
    int left = 0;
    FK_CHECK(simd_lut_gemm_f32(out, w2, act, NULL, m, n, k, 2, stop_after_n, &left) == -2, "lutGemm stop rc");
    FK_CHECK(simd_lut_gemm_f32(out, w1, act, NULL, m, n, 4, 1, NULL, NULL) == -1, "lutGemm bits=1 bad k");
    FK_CHECK(simd_lut_gemm_f32(out, w2, act, NULL, m, n, k, 3, NULL, NULL) == -1, "lutGemm bad bits");
}

static void test_token_merge(void)
{
    const size_t n = 6, d = 4, r = 2;
    float tok[24] = {
        1, 0, 0, 0,
        1, 0, 0, 0,
        0, 1, 0, 0,
        0, 1, 0, 0,
        0, 0, 1, 0,
        0, 0, 0, 1,
    };
    float sz[6] = { 1, 3, 2, 2, 1, 1 };
    float out[16], osz[4];
    FK_CHECK(simd_token_merge_f32(out, osz, tok, sz, n, d, r, NULL, NULL) == 0, "tokenMerge rc");
    double tot = 0.0;
    for (size_t i = 0; i < n - r; i++) tot += (double)osz[i];
    FK_CHECK(fabs(tot - 10.0) < 1e-6, "tokenMerge mass conservation");
    FK_CHECK(osz[0] == 1.0f && osz[1] == 4.0f && osz[2] == 4.0f && osz[3] == 1.0f, "tokenMerge merged sizes");
    FK_CHECK(out[0] == 0.0f && out[2] == 1.0f && out[4] == 1.0f && out[9] == 1.0f && out[15] == 1.0f, "tokenMerge out rows");

    /* Extreme sizes: 2e38f overflow and 1e-39f subnormal must stay exact via double accumulation */
    {
        float et[4] = { 1.0f, 2.0f, 1.0f, 2.0f }, eo[2], eosz[1];
        float esBig[2] = { 2e38f, 2e38f };
        FK_CHECK(simd_token_merge_f32(eo, eosz, et, esBig, 2, 2, 1, NULL, NULL) == 0, "tokenMerge huge sizes rc");
        FK_CHECK(isfinite(eo[0]) && fabsf(eo[0] - 1.0f) < 1e-5f && fabsf(eo[1] - 2.0f) < 1e-5f, "tokenMerge huge sizes values");
        float esTiny[2] = { 1e-39f, 1e-39f };
        FK_CHECK(simd_token_merge_f32(eo, eosz, et, esTiny, 2, 2, 1, NULL, NULL) == 0, "tokenMerge tiny sizes rc");
        FK_CHECK(isfinite(eo[0]) && fabsf(eo[0] - 1.0f) < 1e-5f && fabsf(eo[1] - 2.0f) < 1e-5f, "tokenMerge tiny sizes values");
    }

    FK_CHECK(simd_token_merge_f32(out, osz, tok, sz, 1, d, 0, NULL, NULL) == -1, "tokenMerge n<2");
    FK_CHECK(simd_token_merge_f32(out, osz, tok, sz, n, d, 4, NULL, NULL) == -1, "tokenMerge r>n/2");
    float bad_sz[6] = { 1, 0, 1, 1, 1, 1 };
    FK_CHECK(simd_token_merge_f32(out, osz, tok, bad_sz, n, d, r, NULL, NULL) == -1, "tokenMerge zero size");
    int left = 0;
    FK_CHECK(simd_token_merge_f32(out, osz, tok, sz, n, d, r, stop_after_n, &left) == -2, "tokenMerge stop rc");
}

int main(void)
{
    fk_init("test_simdk_tmac");
    simd_init();
    test_lut_gemm();
    test_token_merge();
    return fk_done("test_simdk_tmac");
}
