#include "core/vec/veck-rerank.h"
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

static int stop_calls = 0;
static int stop_after = 0;
static int stop_now(void* p) { (void)p; return 1; }
static int stop_on_n(void* p) { (void)p; return ++stop_calls >= stop_after; }

int main(void)
{
    /* maxSim: basic, stop, empty, dim=0, all-negative, NaN in SIMD tail (dim=37), nd>256 stop */
    float q[4] = { 1, 0, 0, 1 };
    float d[6] = { 0.5f, 0, 0.2f, 0.8f, 0, 2.0f };
    double sc = 0.0;
    assert(dyn_vec_maxsim(q, 2, d, 3, 2, &sc, NULL, NULL) == DYN_VEC_OK);
    assert(fabs(sc - 2.5) < 1e-6);
    assert(dyn_vec_maxsim(q, 2, d, 3, 2, &sc, stop_now, NULL) == DYN_VEC_EINTR);
    assert(dyn_vec_maxsim(q, 0, d, 3, 2, &sc, NULL, NULL) == DYN_VEC_OK && sc == 0.0);
    assert(dyn_vec_maxsim(q, 2, d, 0, 2, &sc, NULL, NULL) == DYN_VEC_OK && sc == 0.0);
    assert(dyn_vec_maxsim(q, 2, d, 3, 0, &sc, NULL, NULL) == DYN_VEC_OK && sc == 0.0);
    assert(dyn_vec_maxsim(q, 2, d, 3, 2, NULL, NULL, NULL) == DYN_VEC_EARG);
    assert(dyn_vec_maxsim(NULL, 2, d, 3, 2, &sc, NULL, NULL) == DYN_VEC_EARG);

    float qneg[2] = { 1, 1 }, dneg[4] = { -5, -5, -2, -3 };
    assert(dyn_vec_maxsim(qneg, 1, dneg, 2, 2, &sc, NULL, NULL) == DYN_VEC_OK && fabs(sc + 5.0) < 1e-6);

    float q37[37], d37[74];
    for (int i = 0; i < 37; i++) { q37[i] = 1.0f; d37[i] = 0.5f; d37[37 + i] = 0.25f; }
    d37[37 + 36] = (float)NAN;
    assert(dyn_vec_maxsim(q37, 1, d37, 2, 37, &sc, NULL, NULL) == DYN_VEC_OK && isnan(sc));

    float big_d[300];
    for (int i = 0; i < 300; i++) big_d[i] = 1.0f;
    stop_calls = 0; stop_after = 2;
    assert(dyn_vec_maxsim(q, 1, big_d, 300, 1, &sc, stop_on_n, NULL) == DYN_VEC_EINTR);

    /* maxSimBatch full C coverage */
    uint32_t lens[3] = { 1, 0, 2 };
    float bs[3] = { 9, 9, 9 };
    assert(dyn_vec_maxsim_batch(q, 2, d, lens, 3, 2, bs, NULL, NULL) == DYN_VEC_OK);
    assert(fabsf(bs[0] - 0.5f) < 1e-5f && bs[1] == 0.0f && fabsf(bs[2] - 2.2f) < 1e-5f);
    assert(dyn_vec_maxsim_batch(q, 2, d, lens, 0, 2, NULL, NULL, NULL) == DYN_VEC_OK);
    assert(dyn_vec_maxsim_batch(q, 2, d, NULL, 3, 2, bs, NULL, NULL) == DYN_VEC_EARG);
    assert(dyn_vec_maxsim_batch(q, 2, d, lens, 3, 2, NULL, NULL, NULL) == DYN_VEC_EARG);
    assert(dyn_vec_maxsim_batch(q, 0, d, lens, 3, 2, bs, NULL, NULL) == DYN_VEC_OK && bs[0] == 0.0f && bs[2] == 0.0f);
    assert(dyn_vec_maxsim_batch(NULL, 2, d, lens, 3, 2, bs, NULL, NULL) == DYN_VEC_EARG);
    assert(dyn_vec_maxsim_batch(q, 2, NULL, lens, 3, 2, bs, NULL, NULL) == DYN_VEC_EARG);
    assert(dyn_vec_maxsim_batch(q, 2, d, lens, 3, 2, bs, stop_now, NULL) == DYN_VEC_EINTR);
    uint32_t ov_l[1] = { 1u << 31 };
    assert(dyn_vec_maxsim_batch(q, 1, d, ov_l, 1, (size_t)1u << 34, bs, NULL, NULL) == DYN_VEC_ERANGE);

    /* RRF: basic dedup + UINT64_MAX + forced rrf_grow (8 lists x 25 disjoint = 200 unique, max_len=25 -> cap=64->128->256->512) */
    uint64_t l0[3] = { 10, UINT64_MAX, 10 };
    uint64_t l1[2] = { UINT64_MAX, 20 };
    const uint64_t* lists[2] = { l0, l1 };
    size_t slens[2] = { 3, 2 };
    dyn_vec_rrf_hit_t* hits = NULL;
    size_t hlen = 0;
    assert(dyn_vec_rrf(lists, slens, 2, NULL, 60.0, 0, &hits, &hlen, NULL, NULL) == DYN_VEC_OK);
    assert(hlen == 3 && hits[0].id == UINT64_MAX && hits[1].id == 10 && hits[2].id == 20);
    assert(fabs(hits[0].score - (1.0 / 62.0 + 1.0 / 61.0)) < 1e-12);
    free(hits);
    assert(dyn_vec_rrf(lists, slens, 2, NULL, 0.0, 0, &hits, &hlen, NULL, NULL) == DYN_VEC_EARG);
    assert(dyn_vec_rrf(lists, slens, 2, NULL, (double)NAN, 0, &hits, &hlen, NULL, NULL) == DYN_VEC_EARG);
    assert(dyn_vec_rrf(NULL, slens, 0, NULL, 60.0, 0, &hits, &hlen, NULL, NULL) == DYN_VEC_OK && hlen == 0);
    assert(dyn_vec_rrf(lists, slens, 2, NULL, 60.0, 0, NULL, &hlen, NULL, NULL) == DYN_VEC_EARG);
    double bad_w[2] = { -1.0, 1.0 };
    assert(dyn_vec_rrf(lists, slens, 2, bad_w, 60.0, 0, &hits, &hlen, NULL, NULL) == DYN_VEC_EARG);
    double zero_w[2] = { 0.0, 1.0 };
    assert(dyn_vec_rrf(lists, slens, 2, zero_w, 60.0, 0, &hits, &hlen, NULL, NULL) == DYN_VEC_OK && hlen == 3);
    free(hits);
    assert(dyn_vec_rrf(lists, slens, 2, NULL, 60.0, 0, &hits, &hlen, stop_now, NULL) == DYN_VEC_EINTR);

    uint64_t gbuf[8][25];
    const uint64_t* glists[8];
    size_t glens[8];
    for (int l = 0; l < 8; l++) {
        glists[l] = gbuf[l];
        glens[l] = 25;
        for (int r = 0; r < 25; r++) gbuf[l][r] = (uint64_t)(l * 25 + r);
    }
    assert(dyn_vec_rrf(glists, glens, 8, NULL, 60.0, 0, &hits, &hlen, NULL, NULL) == DYN_VEC_OK);
    assert(hlen == 200);
    /* Rank 0 across all 8 lists must tie at top in ascending ID order: 0, 25, 50, ..., 175 */
    for (int l = 0; l < 8; l++) {
        assert(hits[l].id == (uint64_t)(l * 25));
        assert(fabs(hits[l].score - 1.0 / 61.0) < 1e-12);
    }
    free(hits);
    /* Trigger stop during table extraction loop (second stop site) */
    stop_calls = 0; stop_after = 9;
    assert(dyn_vec_rrf(glists, glens, 8, NULL, 60.0, 0, &hits, &hlen, stop_on_n, NULL) == DYN_VEC_EINTR);

    /* Empty inner lists */
    const uint64_t* elists[2] = { NULL, NULL };
    size_t elens[2] = { 0, 0 };
    assert(dyn_vec_rrf(elists, elens, 2, NULL, 60.0, 0, &hits, &hlen, NULL, NULL) == DYN_VEC_OK && hlen == 0);
    puts("test_veck_rerank: OK");
    return 0;
}
