#include "core/vec/veck-muvera.h"
#include "../lib/dyn-fuzzkit.h"
#include <float.h>
#include <math.h>
#include <stdlib.h>

static int stop_now(void* arg)
{
    (void)arg;
    return 1;
}

static int stop_after(void* arg)
{
    int* left = (int*)arg;
    if (*left <= 0)
        return 1;
    (*left)--;
    return 0;
}

int main(void)
{
    fk_init("test_veck_muvera");

    /* 1. Exact k_sim=0, reps=1 and reps=4 (1/sqrt(reps) scaling): dot(Q, D) == dot(sum(Q), mean(D)) */
    {
        float q[6] = { 1, 2, 3, -1, 0, 2 };
        float d[9] = { 2, 0, 1, 0, 4, -1, 1, 2, 3 };
        float qf[12], df[12];
        dyn_muvera_opts_t oq = { 3, 1, 0, 0, 42, 1, 0 };
        dyn_muvera_opts_t od = { 3, 1, 0, 0, 42, 0, 0 };
        FK_CHECK(dyn_vec_muvera_out_dim(&oq) == 3, "mv out_dim k=0");
        FK_CHECK(dyn_vec_muvera_encode(q, 2, &oq, qf, NULL, NULL) == DYN_VEC_OK, "mv encode q");
        FK_CHECK(dyn_vec_muvera_encode(d, 3, &od, df, NULL, NULL) == DYN_VEC_OK, "mv encode d");
        double dot = 0.0;
        for (int i = 0; i < 3; i++) dot += (double)qf[i] * (double)df[i];
        FK_CHECK(fabs(dot - 9.0) < 1e-5, "mv k=0 exact dot=%f", dot);

        oq.reps = 4; od.reps = 4;
        FK_CHECK(dyn_vec_muvera_encode(q, 2, &oq, qf, NULL, NULL) == DYN_VEC_OK, "mv reps=4 q");
        FK_CHECK(dyn_vec_muvera_encode(d, 3, &od, df, NULL, NULL) == DYN_VEC_OK, "mv reps=4 d");
        dot = 0.0;
        for (int i = 0; i < 12; i++) dot += (double)qf[i] * (double)df[i];
        FK_CHECK(fabs(dot - 9.0) < 1e-4, "mv reps=4 exact dot=%f", dot);
        /* Query ignores fill_empty */
        oq.fill_empty = 1;
        float qf2[12];
        FK_CHECK(dyn_vec_muvera_encode(q, 2, &oq, qf2, NULL, NULL) == DYN_VEC_OK, "mv q ignores fill_empty");
        for (int i = 0; i < 12; i++) FK_CHECK(qf[i] == qf2[i], "mv q fill_empty noop[%d]", i);
    }

    /* 2. Determinism, seed sensitivity, odd k_sim*dim, retrieval ranking, fill_empty */
    {
        const size_t dim = 15;
        float q[30], d_good[30], d_bad[30];
        for (size_t i = 0; i < 30; i++) {
            q[i] = (float)((i % 7) + 1) * 0.2f;
            d_good[i] = q[i] * 0.95f + 0.05f;
            d_bad[i] = (i & 1) ? -q[i] : q[i] * -0.5f;
        }
        dyn_muvera_opts_t oq = { dim, 8, 3, 0, 12345ULL, 1, 0 };
        dyn_muvera_opts_t od = { dim, 8, 3, 0, 12345ULL, 0, 1 };
        size_t odim = dyn_vec_muvera_out_dim(&oq);
        FK_CHECK(odim == 8 * 8 * 15, "mv odim odd");
        float* fq = (float*)malloc(odim * sizeof(float));
        float* fg = (float*)malloc(odim * sizeof(float));
        float* fb = (float*)malloc(odim * sizeof(float));
        float* fg2 = (float*)malloc(odim * sizeof(float));
        FK_CHECK(fq && fg && fb && fg2, "mv alloc");
        FK_CHECK(dyn_vec_muvera_encode(q, 2, &oq, fq, NULL, NULL) == DYN_VEC_OK, "mv q");
        FK_CHECK(dyn_vec_muvera_encode(d_good, 2, &od, fg, NULL, NULL) == DYN_VEC_OK, "mv good");
        FK_CHECK(dyn_vec_muvera_encode(d_good, 2, &od, fg2, NULL, NULL) == DYN_VEC_OK, "mv good2");
        FK_CHECK(dyn_vec_muvera_encode(d_bad, 2, &od, fb, NULL, NULL) == DYN_VEC_OK, "mv bad");
        for (size_t i = 0; i < odim; i++) FK_CHECK(fg[i] == fg2[i], "mv deterministic[%zu]", i);
        double sg = 0.0, sb = 0.0;
        for (size_t i = 0; i < odim; i++) {
            sg += (double)fq[i] * (double)fg[i];
            sb += (double)fq[i] * (double)fb[i];
        }
        FK_CHECK(sg > sb, "mv good (%f) > bad (%f)", sg, sb);
        /* proj_dim == dim matches proj_dim == 0 */
        od.proj_dim = (uint32_t)dim;
        FK_CHECK(dyn_vec_muvera_encode(d_good, 2, &od, fg2, NULL, NULL) == DYN_VEC_OK, "mv proj==dim");
        for (size_t i = 0; i < odim; i++) FK_CHECK(fg[i] == fg2[i], "mv proj==dim identical[%zu]", i);
        /* UINT64_MAX seed works */
        od.seed = UINT64_MAX;
        FK_CHECK(dyn_vec_muvera_encode(d_good, 2, &od, fg2, NULL, NULL) == DYN_VEC_OK, "mv u64max seed");
        free(fq); free(fg); free(fb); free(fg2);
    }

    /* 3. CountSketch norm preservation, empty n_vecs=0 full zero, edge floats, mid-stop, invalid matrix */
    {
        float v[8] = { 1, -2, 3, -4, 5, -6, 7, -8 };
        dyn_muvera_opts_t oc = { 8, 2, 2, 4, 7ULL, 0, 1 };
        size_t odim = dyn_vec_muvera_out_dim(&oc);
        float out[64];
        for (size_t i = 0; i < odim; i++) out[i] = 99.0f;
        FK_CHECK(dyn_vec_muvera_encode(NULL, 0, &oc, out, NULL, NULL) == DYN_VEC_OK, "mv empty ok");
        for (size_t i = 0; i < odim; i++) FK_CHECK(out[i] == 0.0f, "mv empty zero[%zu]", i);
        /* CountSketch preserves L2 norm squared exactly across buckets (no collisions here -> reps=1 k=0) */
        dyn_muvera_opts_t ocs = { 8, 1, 0, 8, 11ULL, 0, 0 };
        float ocs_out[8], v_out[8];
        FK_CHECK(dyn_vec_muvera_encode(v, 1, &ocs, ocs_out, NULL, NULL) == DYN_VEC_OK, "mv cs");
        ocs.proj_dim = 0;
        FK_CHECK(dyn_vec_muvera_encode(v, 1, &ocs, v_out, NULL, NULL) == DYN_VEC_OK, "mv id");
        double n_id = 0.0;
        for (int i = 0; i < 8; i++) n_id += (double)v_out[i] * (double)v_out[i];
        FK_CHECK(fabs(n_id - 204.0) < 1e-4, "mv id norm=%f", n_id);

        /* FLT_MAX single doc succeeds; two FLT_MAX query sum overflows float32 -> DYN_VEC_ERANGE */
        float fm[4] = { FLT_MAX, 0, 0, 0, };
        float fmo[4];
        dyn_muvera_opts_t ofm = { 2, 1, 0, 0, 1ULL, 0, 0 };
        FK_CHECK(dyn_vec_muvera_encode(fm, 1, &ofm, fmo, NULL, NULL) == DYN_VEC_OK && isfinite(fmo[0]), "mv FLT_MAX single");
        float fm2[4] = { FLT_MAX, 0, FLT_MAX, 0 };
        ofm.is_query = 1;
        FK_CHECK(dyn_vec_muvera_encode(fm2, 2, &ofm, fmo, NULL, NULL) == DYN_VEC_ERANGE, "mv float32 sum overflow");

        /* FLT_TRUE_MIN SimHash fallback handles subnormals cleanly */
        float sub[2] = { FLT_TRUE_MIN, -FLT_TRUE_MIN };
        dyn_muvera_opts_t osb = { 2, 1, 2, 0, 5ULL, 0, 0 };
        float sbo[8];
        FK_CHECK(dyn_vec_muvera_encode(sub, 1, &osb, sbo, NULL, NULL) == DYN_VEC_OK, "mv subnormal ok");

        /* Stop immediate & mid-execution */
        FK_CHECK(dyn_vec_muvera_encode(v, 1, &oc, out, stop_now, NULL) == DYN_VEC_EINTR, "mv stop");
        int left = 3;
        FK_CHECK(dyn_vec_muvera_encode(v, 1, &oc, out, stop_after, &left) == DYN_VEC_EINTR, "mv mid stop");

        v[2] = (float)NAN;
        FK_CHECK(dyn_vec_muvera_encode(v, 1, &oc, out, NULL, NULL) == DYN_VEC_ERANGE, "mv NaN rejected");
        v[2] = -(float)INFINITY;
        FK_CHECK(dyn_vec_muvera_encode(v, 1, &oc, out, NULL, NULL) == DYN_VEC_ERANGE, "mv -Inf rejected");

        /* Invalid opts matrix */
        FK_CHECK(dyn_vec_muvera_out_dim(NULL) == 0u, "mv null opts");
        dyn_muvera_opts_t bad = { 0, 1, 0, 0, 0, 0, 0 };
        FK_CHECK(dyn_vec_muvera_out_dim(&bad) == 0u, "mv dim=0");
        bad = (dyn_muvera_opts_t){ 65537, 1, 0, 0, 0, 0, 0 };
        FK_CHECK(dyn_vec_muvera_out_dim(&bad) == 0u, "mv dim>max");
        bad = (dyn_muvera_opts_t){ 4, 0, 0, 0, 0, 0, 0 };
        FK_CHECK(dyn_vec_muvera_out_dim(&bad) == 0u, "mv reps=0");
        bad = (dyn_muvera_opts_t){ 4, 65, 0, 0, 0, 0, 0 };
        FK_CHECK(dyn_vec_muvera_out_dim(&bad) == 0u, "mv reps>max");
        bad = (dyn_muvera_opts_t){ 4, 1, 11, 0, 0, 0, 0 };
        FK_CHECK(dyn_vec_muvera_out_dim(&bad) == 0u, "mv k_sim>max");
        bad = (dyn_muvera_opts_t){ 4, 1, 0, 5, 0, 0, 0 };
        FK_CHECK(dyn_vec_muvera_out_dim(&bad) == 0u, "mv proj>dim");
        bad = (dyn_muvera_opts_t){ 4096, 16, 4, 0, 0, 0, 0 };
        FK_CHECK(dyn_vec_muvera_out_dim(&bad) == 0u, "mv out_dim > 65536");
        FK_CHECK(dyn_vec_muvera_encode(v, 1, &oc, NULL, NULL, NULL) == DYN_VEC_EARG, "mv null out");
        FK_CHECK(dyn_vec_muvera_encode(NULL, 1, &oc, out, NULL, NULL) == DYN_VEC_EARG, "mv null vecs");
    }

    return fk_done("test_veck_muvera");
}
