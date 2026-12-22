#include "core/tensork/tensork-nn.h"
#include "../lib/dyn-fuzzkit.h"
#include <math.h>
#include <stdlib.h>

static int stop_zero(void* arg)
{
    (void)arg;
    return 1;
}

int main(void)
{
    fk_init("test_tensork_rope");
    float x[8] = { 1, 2, 3, 4, 5, 6, 7, 8 }, out[8];
    /* pos=0 is exact identity */
    FK_CHECK(tk_rope(out, x, 1, 2, 4, 0, 10000.0, 1.0, 0, NULL, NULL) == TK_OK, "rope pos=0 rc");
    for (size_t i = 0; i < 8; i++) FK_CHECK(out[i] == x[i], "rope pos=0 identity[%zu]", i);

    /* Norm preservation & exact angle at pos=1, interleaved=0 vs interleaved=1 */
    FK_CHECK(tk_rope(out, x, 1, 2, 4, 1, 10000.0, 1.0, 0, NULL, NULL) == TK_OK, "rope half rc");
    double n0 = 0.0, n1 = 0.0;
    for (size_t i = 0; i < 4; i++) { n0 += (double)x[i] * x[i]; n1 += (double)out[i] * out[i]; }
    FK_CHECK(fabs(n0 - n1) < 1e-5, "rope half preserves head norm");
    FK_CHECK(fabsf(out[0] - (float)(1.0 * cos(1.0) - 3.0 * sin(1.0))) < 1e-6f, "rope half d=0 cos/sin");
    FK_CHECK(fabsf(out[2] - (float)(1.0 * sin(1.0) + 3.0 * cos(1.0))) < 1e-6f, "rope half d=0 sin/cos");

    FK_CHECK(tk_rope(out, x, 1, 2, 4, 1, 10000.0, 1.0, 1, NULL, NULL) == TK_OK, "rope inter rc");
    FK_CHECK(fabsf(out[0] - (float)(1.0 * cos(1.0) - 2.0 * sin(1.0))) < 1e-6f, "rope inter d=0");

    /* In-place and heap-scratch (head_dim = 512 > 2 * TK_ROPE_STK) */
    float* big = (float*)malloc(512 * sizeof(float));
    FK_CHECK(big != NULL, "alloc big");
    for (size_t i = 0; i < 512; i++) big[i] = 1.0f;
    FK_CHECK(tk_rope(big, big, 1, 1, 512, 3, 10000.0, 2.0, 0, NULL, NULL) == TK_OK, "rope heap in-place rc");
    double bn = 0.0;
    for (size_t i = 0; i < 512; i++) bn += (double)big[i] * big[i];
    FK_CHECK(fabs(bn - 512.0) < 1e-3, "rope heap preserves norm");
    free(big);

    /* pos=0 is exact identity incl. -0.0f, +/-Inf, NaN */
    float sp[4] = { -0.0f, INFINITY, -INFINITY, NAN }, spo[4];
    FK_CHECK(tk_rope(spo, sp, 1, 1, 4, 0, 10000.0, 1.0, 0, NULL, NULL) == TK_OK, "rope pos=0 special rc");
    FK_CHECK(signbit(spo[0]) && isinf(spo[1]) && spo[1] > 0.0f && isinf(spo[2]) && spo[2] < 0.0f && isnan(spo[3]), "rope pos=0 special verbatim");

    /* Multi-token seq_len=2, head 1 check */
    float x2[16];
    float o2[16];
    for (size_t i = 0; i < 16; i++) x2[i] = (float)(i + 1);
    FK_CHECK(tk_rope(o2, x2, 2, 2, 4, 1, 10000.0, 1.0, 0, NULL, NULL) == TK_OK, "rope multi-token rc");
    FK_CHECK(fabsf(o2[8 + 4] - (float)(13.0 * cos(2.0) - 15.0 * sin(2.0))) < 1e-5f, "rope t=1 head=1");

    /* Overflowing pos/scale -> NaN; pos_offset > 2^53 -> TK_EOVERFLOW */
    FK_CHECK(tk_rope(out, x, 1, 2, 4, 1, 10000.0, 1e-320, 0, NULL, NULL) == TK_OK && isnan(out[0]), "rope tiny scale NaN");
    FK_CHECK(tk_rope(out, x, 3, 1, 4, (size_t)9007199254740991ull, 10000.0, 1.0, 0, NULL, NULL) == TK_EOVERFLOW, "rope pos > 2^53 overflow");
    FK_CHECK(tk_rope(NULL, NULL, 0, 2, 4, 0, 10000.0, 1.0, 0, NULL, NULL) == TK_OK, "rope empty null");

    /* Rejections & stop */
    FK_CHECK(tk_rope(out, x, 1, 2, 3, 0, 10000.0, 1.0, 0, NULL, NULL) == TK_EINVAL, "rope odd head_dim");
    FK_CHECK(tk_rope(out, x, 1, 2, 4, 0, 0.5, 1.0, 0, NULL, NULL) == TK_EINVAL, "rope theta < 1");
    FK_CHECK(tk_rope(out, x, 1, 2, 4, 0, 10000.0, 0.0, 0, NULL, NULL) == TK_EINVAL, "rope scale <= 0");
    FK_CHECK(tk_rope(out, x, 1, 2, 4, 0, 10000.0, 1.0, 0, stop_zero, NULL) == TK_ECANCEL, "rope stop pos=0");
    FK_CHECK(tk_rope(out, x, 1, 2, 4, 1, 10000.0, 1.0, 0, stop_zero, NULL) == TK_ECANCEL, "rope stop pos=1");
    return fk_done("test_tensork_rope");
}
