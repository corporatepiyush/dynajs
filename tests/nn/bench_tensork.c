/* tests/nn/bench_tensork.c -- GFLOP/s, peak RSS and plateau for tk_gemm (f32 A*B^T), the q dots and tk_gemm_q.
 * build: clang -O2 -std=gnu17 -Isrc -Isrc/core tests/nn/bench_tensork.c src/core/tensork/*.c src/core/simdk/*.c -lm -lpthread
 * (add -DBENCH_ACCELERATE -framework Accelerate for the cblas_sgemm column; DYN_BENCH_NCPU and DYN_BENCH_PEAK_GFLOPS_CORE set the team size and the per-core peak).
 * usage: bench_tensork [sq|bert|thr|q|mem|all] ; DYN_BENCH_PEAK_GFLOPS_CORE overrides the 102.4 per-core peak. */
#include "core/dyn-tensork.h"
#include "../../src/core/dyn-sat.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/resource.h>
#ifdef BENCH_ACCELERATE
#include <Accelerate/Accelerate.h>
#endif

static double now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static double rss_mb(void)
{
    struct rusage u;
    getrusage(RUSAGE_SELF, &u);
#ifdef __APPLE__
    return (double)u.ru_maxrss / 1048576.0;
#else
    return (double)u.ru_maxrss / 1024.0;
#endif
}

static void fill(float* p, size_t n, unsigned s)
{
    size_t i;
    for (i = 0; i < n; i++) {
        s = s * 1664525u + 1013904223u;
        p[i] = (float)((s >> 8) & 0xFFFF) / 32768.0f - 1.0f;
    }
}

static tk_team_t* team;
static tk_runner_t run;

static double time_gemm(size_t m, size_t n, size_t k, unsigned nth, int reps, const tk_kern_t* kern, tk_arena_t* ar)
{
    float *A = (float*)aligned_alloc(64, dyn_sat_mul3(m, k, 4)), *B = (float*)aligned_alloc(64, dyn_sat_mul3(n, k, 4)), *C = (float*)aligned_alloc(64, dyn_sat_add(dyn_sat_mul3(m, n, 4), 64));
    tk_opts_t o;
    double best = 1e30;
    int i;
    fill(A, m * k, 1);
    fill(B, n * k, 2);
    memset(&o, 0, sizeof o);
    o.kern = kern;
    o.scratch = ar;
    if (nth > 1) {
        o.runner = &run;
        o.nthreads = nth;
    }
    for (i = 0; i < reps + 1; i++) {
        double t0 = now(), t;
        if (tk_gemm(&o, 0, 1, m, n, k, 1.0f, A, TK_F32, k, B, TK_F32, k, 0.0f, C, n) != TK_OK) {
            printf("tk_gemm failed\n");
            exit(1);
        }
        t = now() - t0;
        if (i > 0 && t < best)
            best = t;
    }
    free(A);
    free(B);
    free(C);
    return best;
}

#ifdef BENCH_ACCELERATE
static double time_acc(size_t m, size_t n, size_t k, int reps)
{
    float *A = (float*)aligned_alloc(64, dyn_sat_mul3(m, k, 4)), *B = (float*)aligned_alloc(64, dyn_sat_mul3(n, k, 4)), *C = (float*)aligned_alloc(64, dyn_sat_add(dyn_sat_mul3(m, n, 4), 64));
    double best = 1e30;
    int i;
    fill(A, m * k, 1);
    fill(B, n * k, 2);
    for (i = 0; i < reps + 1; i++) {
        double t0 = now(), t;
        cblas_sgemm(CblasRowMajor, CblasNoTrans, CblasTrans, (int)m, (int)n, (int)k, 1.0f, A, (int)k, B, (int)k, 0.0f, C, (int)n);
        t = now() - t0;
        if (i > 0 && t < best)
            best = t;
    }
    free(A);
    free(B);
    free(C);
    return best;
}
#endif

static void row(const char* tag, size_t m, size_t n, size_t k, unsigned nth, const tk_kern_t* kern, double peak)
{
    tk_arena_t ar;
    size_t need = tk_gemm_scratch(kern, nth, m, n, k);
    double flops = 2.0 * (double)m * (double)n * (double)k, t, g;
    int reps = flops > 1e10 ? 3 : flops > 1e8 ? 8 : 30;
    double r0 = rss_mb();
    (void)tk_arena_create(&ar, need);
    t = time_gemm(m, n, k, nth, reps, kern, &ar);
    g = flops / t / 1e9;
    printf("%-6s %5zu %5zu %5zu thr %2u  %-13s %8.2f ms %8.1f GFLOP/s %5.1f%% of peak %6.1f  scratch %7zu KB rss %.0f MB", tag, m, n, k, nth, kern->name, t * 1e3, g, 100.0 * g / peak, peak, ar.high / 1024, rss_mb());
    (void)r0;
#ifdef BENCH_ACCELERATE
    {
        double ta = time_acc(m, n, k, reps);
        printf("  Accelerate %8.1f GFLOP/s", flops / ta / 1e9);
    }
#endif
    printf("\n");
    tk_arena_destroy(&ar);
}

int main(int argc, char** argv)
{
    const char* mode = argc > 1 ? argv[1] : "all";
    const tk_kern_t* k = tk_kern_best();
    unsigned ncpu = (unsigned)sysconf(_SC_NPROCESSORS_ONLN), nth, i;
    double core = getenv("DYN_BENCH_PEAK_GFLOPS_CORE") ? atof(getenv("DYN_BENCH_PEAK_GFLOPS_CORE")) : 102.4;
    size_t sq[] = { 64, 128, 256, 512, 1024, 2048, 4096 };
    size_t bert[][3] = { { 128, 384, 384 }, { 512, 384, 384 }, { 128, 1536, 384 }, { 512, 1536, 384 }, { 128, 384, 1536 }, { 512, 384, 1536 }, { 128, 768, 768 }, { 512, 3072, 768 }, { 1, 384, 384 }, { 1, 1536, 384 } };
    if (getenv("DYN_BENCH_NCPU"))
        ncpu = (unsigned)atoi(getenv("DYN_BENCH_NCPU"));
    team = tk_team_new(ncpu);
    run = tk_team_runner(team);
    printf("kernel tier %s %ux%u, team %u threads, per-core peak %.1f GFLOP/s\n", k->name, k->mr, k->nr, ncpu, core);
    if (!strcmp(mode, "sq") || !strcmp(mode, "all"))
        for (i = 0; i < sizeof sq / sizeof sq[0]; i++)
            row("sq1", sq[i], sq[i], sq[i], 1, k, core);
    if (!strcmp(mode, "sq") || !strcmp(mode, "all"))
        for (i = 0; i < sizeof sq / sizeof sq[0]; i++)
            row("sqN", sq[i], sq[i], sq[i], ncpu, k, core * ncpu);
    if (!strcmp(mode, "bert") || !strcmp(mode, "all"))
        for (i = 0; i < sizeof bert / sizeof bert[0]; i++) {
            row("bert1", bert[i][0], bert[i][1], bert[i][2], 1, k, core);
            row("bertN", bert[i][0], bert[i][1], bert[i][2], ncpu, k, core * ncpu);
        }
    if (!strcmp(mode, "thr") || !strcmp(mode, "all"))
        for (nth = 1; nth <= ncpu; nth++)
            row("thr", 1024, 1024, 1024, nth, k, core * nth);
    if (!strcmp(mode, "small") || !strcmp(mode, "all")) {
        size_t sizes[] = { 4, 8, 16, 24, 32, 48, 64, 96, 128, 192 };
        size_t s;
        for (s = 0; s < sizeof sizes / sizeof sizes[0]; s++) {
            size_t n = sizes[s], i;
            float *A = (float*)aligned_alloc(64, (dyn_sat_add(dyn_sat_mul3(n, n, 4), 127) / 64 * 64)), *B = (float*)aligned_alloc(64, (dyn_sat_add(dyn_sat_mul3(n, n, 4), 127) / 64 * 64)), *C = (float*)aligned_alloc(64, (dyn_sat_add(dyn_sat_mul3(n, n, 4), 127) / 64 * 64)), *X = (float*)aligned_alloc(64, dyn_sat_add(dyn_sat_mul(n, 4), 127) / 64 * 64), *Y = (float*)aligned_alloc(64, dyn_sat_add(dyn_sat_mul(n, 4), 127) / 64 * 64);
            double tk = 1e30, tv = 1e30, tt = 1e30, flops = 2.0 * (double)n * (double)n * (double)n;
            int it, rep, reps = (int)(2e6 / (double)(n * n * n + 64)) + 3;
            tk_opts_t o;
            memset(&o, 0, sizeof o);
            fill(A, n * n, 1);
            fill(B, n * n, 2);
            fill(X, n, 3);
            for (it = 0; it < 20; it++) {
                double t0 = now(), t;
                for (rep = 0; rep < reps; rep++)
                    (void)tk_gemm(&o, 0, 0, n, n, n, 1.0f, A, TK_F32, n, B, TK_F32, n, 0.0f, C, n);
                t = (now() - t0) / reps;
                if (t < tk)
                    tk = t;
                t0 = now();
                for (rep = 0; rep < reps * 20; rep++)
                    (void)tk_gemv(&o, n, n, A, X, 0.0f, Y);
                t = (now() - t0) / (reps * 20);
                if (t < tv)
                    tv = t;
                t0 = now();
                for (rep = 0; rep < reps * 20; rep++)
                    (void)tk_gemv_t(&o, n, n, A, X, 0.0f, Y);
                t = (now() - t0) / (reps * 20);
                if (t < tt)
                    tt = t;
            }
            (void)i;
            printf("N=%4zu gemm %7.2f | gemv %7.2f | gemvT %7.2f GFLOP/s\n", n, flops / tk / 1e9, 2.0 * (double)n * (double)n / tv / 1e9, 2.0 * (double)n * (double)n / tt / 1e9);
            free(A);
            free(B);
            free(C);
            free(X);
            free(Y);
        }
    }
    if (!strcmp(mode, "q") || !strcmp(mode, "all")) {
        size_t shapes[][3] = { { 1, 4096, 4096 }, { 8, 4096, 4096 }, { 128, 1536, 384 }, { 512, 1536, 384 } };
        int wd, s;
        for (s = 0; s < 4; s++)
            for (wd = TK_Q8_0; wd <= TK_Q4_0; wd++) {
                size_t m = shapes[s][0], n = shapes[s][1], kk = shapes[s][2], nb = kk / 32, es = wd == TK_Q8_0 ? 34 : 18, i;
                float* A = (float*)aligned_alloc(64, dyn_sat_mul3(m, kk, 4));
                float* W = (float*)aligned_alloc(64, dyn_sat_mul3(n, kk, 4));
                float* C = (float*)aligned_alloc(64, dyn_sat_add(dyn_sat_mul3(m, n, 4), 64));
                uint8_t* Wq = (uint8_t*)aligned_alloc(64, (dyn_sat_mul3(n, nb, es) + 63) & ~(size_t)63);
                tk_opts_t o;
                double best = 1e30, flops = 2.0 * (double)m * (double)n * (double)kk;
                int it, th;
                fill(A, m * kk, 5);
                fill(W, n * kk, 6);
                for (i = 0; i < n; i++)
                    (void)(wd == TK_Q8_0 ? tk_quantize_q8_0(W + i * kk, kk, (tk_q8_0_t*)(void*)(Wq + i * nb * es)) : tk_quantize_q4_0(W + i * kk, kk, (tk_q4_0_t*)(void*)(Wq + i * nb * es)));
                for (th = 1; th <= (int)ncpu; th += (int)ncpu - 1) {
                    memset(&o, 0, sizeof o);
                    if (th > 1) {
                        o.runner = &run;
                        o.nthreads = (unsigned)th;
                    }
                    best = 1e30;
                    for (it = 0; it < 6; it++) {
                        double t0 = now(), t;
                        (void)tk_gemm_q(&o, m, n, kk, 1.0f, A, kk, Wq, wd, 0.0f, C, n);
                        t = now() - t0;
                        if (it > 0 && t < best)
                            best = t;
                    }
                    printf("gemm_q %-4s m %4zu n %5zu k %5zu thr %2d  %8.3f ms %8.1f GFLOP/s  weights %6.1f GB/s  vs f32 peak %.0f%%\n", wd == TK_Q8_0 ? "q8_0" : "q4_0", m, n, kk, th, best * 1e3, flops / best / 1e9, (double)(n * nb * es) / best / 1e9, 100.0 * flops / best / 1e9 / (core * th));
                }
                free(A);
                free(W);
                free(C);
                free(Wq);
            }
        {
            static int8_t x[1 << 16], y[1 << 16];
            int t, it;
            for (t = 0; t < TK_T_COUNT; t++) {
                const tk_kern_t* kk = tk_kern_tier(t);
                double best = 1e30;
                volatile int32_t sink = 0;
                if (!kk)
                    continue;
                fill((float*)(void*)x, (1 << 16) / 4, 7);
                fill((float*)(void*)y, (1 << 16) / 4, 8);
                for (it = 0; it < 20; it++) {
                    double t0 = now(), tt;
                    int rep;
                    for (rep = 0; rep < 1000; rep++)
                        sink += kk->dot_i8(x, y, 1 << 16);
                    tt = (now() - t0) / 1000.0;
                    if (tt < best)
                        best = tt;
                }
                printf("dot_i8 %-14s 64 KiB: %6.2f GOP/s (2 ops per MAC)\n", kk->name, 2.0 * (1 << 16) / best / 1e9);
            }
        }
    }
    if (!strcmp(mode, "mem") || !strcmp(mode, "all")) {
        size_t m = 512, n = 1024, kk = 512;
        float *A = (float*)aligned_alloc(64, dyn_sat_mul3(m, kk, 4)), *B = (float*)aligned_alloc(64, dyn_sat_mul3(n, kk, 4)), *C = (float*)aligned_alloc(64, dyn_sat_mul3(m, n, 4));
        tk_arena_t ar;
        tk_opts_t o;
        int it;
        fill(A, m * kk, 3);
        fill(B, n * kk, 4);
        memset(&o, 0, sizeof o);
        o.runner = &run;
        o.nthreads = ncpu;
        printf("plateau (512x1024x512, own arena per call), peak RSS MB after N calls:");
        for (it = 1; it <= 2000; it++) {
            (void)tk_gemm(&o, 0, 1, m, n, kk, 1.0f, A, TK_F32, kk, B, TK_F32, kk, 0.0f, C, n);
            if (it == 1 || it == 10 || it == 100 || it == 500 || it == 2000)
                printf(" %d:%.2f", it, rss_mb());
        }
        printf("\n");
        (void)ar;
        free(A);
        free(B);
        free(C);
    }
    tk_team_free(team);
    return 0;
}
