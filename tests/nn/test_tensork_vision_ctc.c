#include "core/tensork/tensork-nn.h"
#include "../lib/dyn-fuzzkit.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

static int stop_now(void* arg)
{
    int* left = (int*)arg;
    if (*left <= 0) return 1;
    (*left)--;
    return 0;
}

static void test_pixel_shuffle(void)
{
    float in[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };
    float out[8];
    /* n=1, c_out=1, h=1, w=2, r=2 -> [1, 4, 1, 2] -> [1, 1, 2, 4] */
    FK_CHECK(tk_pixel_shuffle(out, in, 1, 1, 1, 2, 2) == TK_OK, "pixelShuffle rc");
    float want[8] = { 1, 3, 2, 4, 5, 7, 6, 8 };
    for (size_t i = 0; i < 8; i++)
        FK_CHECK(out[i] == want[i], "pixelShuffle[%zu] got %g want %g", i, (double)out[i], (double)want[i]);
    FK_CHECK(tk_pixel_shuffle(out, in, 1, 4, 1, 2, 1) == TK_OK && memcmp(out, in, sizeof out) == 0, "pixelShuffle r=1");
    FK_CHECK(tk_pixel_shuffle(NULL, NULL, 0, 1, 1, 1, 2) == TK_OK, "pixelShuffle empty");
    FK_CHECK(tk_pixel_shuffle(out, in, 1, 1, 1, 2, 0) == TK_EINVAL, "pixelShuffle r=0");
}

static void test_upsample2d(void)
{
    float in[4] = { 1, 2, 3, 4 };
    float out[16];
    FK_CHECK(tk_upsample2d(out, in, 1, 1, 2, 2, 4, 4, 0, 0, NULL, NULL) == TK_OK, "upsample nearest rc");
    FK_CHECK(out[0] == 1 && out[1] == 1 && out[2] == 2 && out[3] == 2 && out[8] == 3 && out[15] == 4, "upsample nearest vals");
    FK_CHECK(tk_upsample2d(out, in, 1, 1, 2, 2, 3, 3, 1, 1, NULL, NULL) == TK_OK, "upsample bilinear align rc");
    float want_ac[9] = { 1.0f, 1.5f, 2.0f, 2.0f, 2.5f, 3.0f, 3.0f, 3.5f, 4.0f };
    for (size_t i = 0; i < 9; i++)
        FK_CHECK(fabsf(out[i] - want_ac[i]) < 1e-5f, "upsample bilinear ac[%zu]", i);
    FK_CHECK(tk_upsample2d(out, in, 1, 1, 2, 2, 4, 4, 1, 0, NULL, NULL) == TK_OK, "upsample bilinear half-pixel rc");
    FK_CHECK(out[0] == 1.0f && out[3] == 2.0f && fabsf(out[5] - 1.75f) < 1e-5f && out[15] == 4.0f, "upsample bilinear half-pixel vals");
    /* Inf preservation on exact border / 1x1 bilinear (HIGH #3) */
    {
        float inf1[1] = { INFINITY }, o4[4];
        FK_CHECK(tk_upsample2d(o4, inf1, 1, 1, 1, 1, 2, 2, 1, 0, NULL, NULL) == TK_OK, "upsample 1x1 inf rc");
        for (size_t i = 0; i < 4; i++) FK_CHECK(isinf(o4[i]) && o4[i] > 0.0f, "upsample 1x1 inf[%zu]", i);
        float inf2[4] = { 1, 2, 3, INFINITY }, o9[9];
        FK_CHECK(tk_upsample2d(o9, inf2, 1, 1, 2, 2, 3, 3, 1, 1, NULL, NULL) == TK_OK, "upsample 2x2 corner inf rc");
        FK_CHECK(o9[0] == 1.0f && isinf(o9[8]) && o9[8] > 0.0f, "upsample 2x2 corner inf no NaN");
    }
    int left = 0;
    FK_CHECK(tk_upsample2d(out, in, 2, 1, 2, 2, 4, 4, 0, 0, stop_now, &left) == TK_ECANCEL, "upsample stop");
    FK_CHECK(tk_upsample2d(out, in, 1, 1, 0, 2, 4, 4, 0, 0, NULL, NULL) == TK_EINVAL, "upsample zero in");
}

static void test_ctc_beam(void)
{
    /* Classic case where beam search beats greedy:
     * step 0: blank=0.5, A=0.5; step 1: blank=0.5, A=0.5 -> P([A]) = 0.25+0.25+0.25 = 0.75 vs P([]) = 0.25 */
    float p = logf(0.5f), z = -INFINITY;
    float lp[6] = { p, p, z, p, p, z };
    uint32_t ids[2];
    size_t len = 0;
    double score = 0.0;
    FK_CHECK(tk_ctc_beam(lp, 2, 3, 0, 4, ids, 2, &len, &score, NULL, NULL) == TK_OK, "ctc beam rc");
    FK_CHECK(len == 1 && ids[0] == 1 && fabs(exp(score) - 0.75) < 1e-5, "ctc beam collapses blank+repeat probability");

    /* Repeat separated by blank: [1, 0, 1] -> [1, 1] */
    float lp2[9] = { -10, 0, -10, 0, -10, -10, -10, 0, -10 };
    FK_CHECK(tk_ctc_beam(lp2, 3, 3, 0, 4, ids, 2, &len, &score, NULL, NULL) == TK_OK, "ctc beam repeat rc");
    FK_CHECK(len == 2 && ids[0] == 1 && ids[1] == 1, "ctc beam repeat ids");

    /* All -Inf row followed by +Inf must not yield NaN (HIGH #5); +Inf,+Inf logaddexp (HIGH #4) */
    {
        float lpi[6] = { -INFINITY, -INFINITY, -INFINITY, INFINITY, INFINITY, -INFINITY };
        FK_CHECK(tk_ctc_beam(lpi, 2, 3, 0, 4, ids, 2, &len, &score, NULL, NULL) == TK_OK && len == 0 && score == -HUGE_VAL, "ctc beam -Inf then +Inf");
        float lpp[6] = { INFINITY, INFINITY, -INFINITY, INFINITY, INFINITY, -INFINITY };
        FK_CHECK(tk_ctc_beam(lpp, 2, 3, 0, 4, ids, 2, &len, &score, NULL, NULL) == TK_OK && isinf(score) && score > 0.0, "ctc beam +Inf,+Inf");
    }
    /* Overflow check on (steps + 1) * sizeof(uint32_t) (HIGH #6) */
    FK_CHECK(tk_ctc_beam(lp, SIZE_MAX / 4u, 1, 0, 4, ids, 2, &len, &score, NULL, NULL) == TK_EOVERFLOW, "ctc beam steps overflow");
    /* All-NaN row skipped; invalid beamWidth / blank */
    float lpn[3] = { NAN, 0.0f, 0.0f };
    FK_CHECK(tk_ctc_beam(lpn, 1, 3, 0, 4, ids, 2, &len, &score, NULL, NULL) == TK_OK && len == 0, "ctc beam NaN skip");
    FK_CHECK(tk_ctc_beam(lp, 2, 3, 0, 0, ids, 2, &len, &score, NULL, NULL) == TK_ERANGE, "ctc beam width 0");
    FK_CHECK(tk_ctc_beam(lp, 2, 3, 3, 4, ids, 2, &len, &score, NULL, NULL) == TK_ERANGE, "ctc beam blank oob");
    int left = 0;
    FK_CHECK(tk_ctc_beam(lp, 2, 3, 0, 4, ids, 2, &len, &score, stop_now, &left) == TK_ECANCEL, "ctc beam stop");
}

int main(void)
{
    fk_init("test_tensork_vision_ctc");
    test_pixel_shuffle();
    test_upsample2d();
    test_ctc_beam();
    return fk_done("test_tensork_vision_ctc");
}
