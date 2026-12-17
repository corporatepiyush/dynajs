/* tests/nn/bench_tiny.c -- ns per call of tk_gemm on small shapes: the unpacked tiny path against the packed path, all transposes.
 * build: clang -O2 -std=gnu17 -ffp-contract=off -ftrivial-auto-var-init=zero -Isrc -Isrc/core tests/nn/bench_tiny.c the .c files of src/core/tensork and src/core/simdk -lm -lpthread
 * usage: bench_tiny [cube|odd|skinny|all] [tier] ; prints M N K ta tb tiny_ns packed_ns and the max error against tk_gemm_ref. */
#include "core/dyn-tensork.h"
#include "../../src/core/dyn-sat.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static double now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e9 + (double)ts.tv_nsec;
}

static void fill(float* p, size_t n, unsigned s)
{
    size_t i;
    for (i = 0; i < n; i++) {
        s = s * 1664525u + 1013904223u;
        p[i] = (float)((s >> 8) & 0xFFFF) / 32768.0f - 1.0f;
    }
}

static double bench(const tk_kern_t* k, int ta, int tb, size_t m, size_t n, size_t kd, const float* A, const float* B, float* C, size_t lda, size_t ldb)
{
    tk_opts_t o;
    double best = 1e30;
    int rep, it, reps = (int)(4e5 / (double)(m * n * kd + 64)) + 8;
    memset(&o, 0, sizeof o);
    o.kern = k;
    for (it = 0; it < 25; it++) {
        double t0 = now(), t;
        for (rep = 0; rep < reps; rep++)
            (void)tk_gemm(&o, ta, tb, m, n, kd, 1.0f, A, TK_F32, lda, B, TK_F32, ldb, 0.0f, C, n);
        t = (now() - t0) / reps;
        if (t < best)
            best = t;
    }
    return best;
}

static void row(const tk_kern_t* k, int ta, int tb, size_t m, size_t n, size_t kd)
{
    tk_kern_t pk = *k, tk = *k;
    size_t lda = ta ? m : kd, ldb = tb ? kd : n, i;
    float *A = (float*)aligned_alloc(64, dyn_sat_add(dyn_sat_mul3(m, kd, 4), 127) / 64 * 64), *B = (float*)aligned_alloc(64, dyn_sat_add(dyn_sat_mul3(n, kd, 4), 127) / 64 * 64);
    float *C = (float*)aligned_alloc(64, dyn_sat_add(dyn_sat_mul3(m, n, 4), 127) / 64 * 64), *R = (float*)aligned_alloc(64, dyn_sat_add(dyn_sat_mul3(m, n, 4), 127) / 64 * 64);
    double ti, tp, err = 0;
    tk_opts_t o;
    pk.tiny = NULL;
    tk.tiny_macs = (size_t)1 << 40;
    fill(A, m * kd, 1);
    fill(B, n * kd, 2);
    memset(&o, 0, sizeof o);
    o.kern = &tk;
    (void)tk_gemm(&o, ta, tb, m, n, kd, 1.0f, A, TK_F32, lda, B, TK_F32, ldb, 0.0f, C, n);
    (void)tk_gemm_ref(ta, tb, m, n, kd, 1.0f, A, lda, B, ldb, 0.0f, R, n);
    for (i = 0; i < m * n; i++)
        if (fabs((double)C[i] - (double)R[i]) > err)
            err = fabs((double)C[i] - (double)R[i]);
    ti = bench(&tk, ta, tb, m, n, kd, A, B, C, lda, ldb);
    tp = bench(&pk, ta, tb, m, n, kd, A, B, C, lda, ldb);
    printf("%4zu %4zu %4zu ta%d tb%d tiny %9.1f ns (%6.1f GF) packed %9.1f ns (%6.1f GF) ratio %.2f err %.2g%s\n", m, n, kd, ta, tb, ti, 2.0 * (double)(m * n * kd) / ti, tp, 2.0 * (double)(m * n * kd) / tp, ti / tp, err, tk_tiny_fits(k, ta, tb, m, n, kd) ? "" : " (outside)");
    free(A);
    free(B);
    free(C);
    free(R);
}

int main(int argc, char** argv)
{
    const char* mode = argc > 1 ? argv[1] : "cube";
    int tier = argc > 2 ? atoi(argv[2]) : -1, ta, tb;
    const tk_kern_t* k = tier >= 0 ? tk_kern_tier(tier) : tk_kern_best();
    size_t cube[] = { 4, 8, 16, 32, 48, 64, 80, 96, 112, 128, 160, 192, 256 };
    size_t odd[] = { 3, 5, 7, 9, 13, 17, 23, 31, 33, 47, 63, 65 };
    size_t skinny[][3] = { { 1, 64, 64 }, { 1, 256, 128 }, { 2, 128, 64 }, { 4, 256, 64 }, { 8, 512, 32 }, { 64, 1, 64 }, { 64, 8, 64 }, { 128, 4, 64 }, { 256, 8, 32 }, { 32, 32, 1 }, { 64, 64, 2 }, { 64, 64, 4 }, { 128, 128, 3 }, { 16, 16, 256 }, { 8, 8, 256 } };
    size_t i;
    if (!k) {
        printf("tier %d unavailable\n", tier);
        return 1;
    }
    printf("tier %s tiny_macs %zu\n", k->name, k->tiny_macs);
    for (ta = 0; ta < 2; ta++)
        for (tb = 0; tb < 2; tb++) {
            if (!strcmp(mode, "cube") || !strcmp(mode, "all"))
                for (i = 0; i < sizeof cube / sizeof cube[0]; i++)
                    row(k, ta, tb, cube[i], cube[i], cube[i]);
            if (!strcmp(mode, "odd") || !strcmp(mode, "all"))
                for (i = 0; i < sizeof odd / sizeof odd[0]; i++)
                    row(k, ta, tb, odd[i], odd[(i * 5 + 2) % 12], odd[(i * 7 + 1) % 12]);
            if (!strcmp(mode, "skinny") || !strcmp(mode, "all"))
                for (i = 0; i < sizeof skinny / sizeof skinny[0]; i++)
                    row(k, ta, tb, skinny[i][0], skinny[i][1], skinny[i][2]);
        }
    return 0;
}
