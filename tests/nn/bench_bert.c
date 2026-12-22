/* tests/nn/bench_bert.c -- tk_bert_embed throughput on MiniLM-L6 shapes (6 layers, 384 hidden, 12 heads, 1536 inter) with random weights.
 * build: clang -O2 -std=gnu17 -ffp-contract=off -ftrivial-auto-var-init=zero -Isrc -Isrc/core tests/nn/bench_bert.c plus the .c files of src/core/tensork and src/core/simdk -lm -lpthread
 * usage: bench_bert [sweep|plateau|dtype|all] ; DYN_BENCH_NCPU = team size (default all), DYN_BENCH_PEAK_GFLOPS_CORE = per-core f32 peak (default 102.4). */
#include "core/dyn-tensork.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/resource.h>

static void* amal(size_t n, size_t sz)
{
    size_t t;
    if (__builtin_mul_overflow(n, sz, &t) || t > SIZE_MAX - 64)
        abort();
    return malloc(t + 64);
}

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

static unsigned rs = 12345;
static float* rvec(size_t n, float lo, float hi)
{
    float* p = (float*)amal(n, 4);
    size_t i;
    for (i = 0; i < n; i++) {
        rs = rs * 1664525u + 1013904223u;
        p[i] = lo + (hi - lo) * (float)(rs >> 8) / 16777216.0f;
    }
    return p;
}

static void* conv(const float* w, size_t n, int dt)
{
    size_t i;
    if (dt == TK_F32) {
        void* p = amal(n, 4);
        memcpy(p, w, n * 4);
        return p;
    }
    if (dt == TK_F16) {
        uint16_t* h = (uint16_t*)amal(n, 2);
        for (i = 0; i < n; i++)
            h[i] = tk_f32_to_f16(w[i]);
        return h;
    }
    if (dt == TK_Q8_0) {
        tk_q8_0_t* q = (tk_q8_0_t*)amal(n / 32, sizeof *q);
        (void)tk_quantize_q8_0(w, n, q);
        return q;
    }
    {
        tk_q4_0_t* q = (tk_q4_0_t*)amal(n / 32, sizeof *q);
        (void)tk_quantize_q4_0(w, n, q);
        return q;
    }
}

static tk_bert_t* make(int dt, tk_bert_weights_t* w, tk_bert_layer_t** lyp)
{
    unsigned H = 384, I = 1536, L = 6, l;
    tk_bert_t* b = NULL;
    tk_bert_layer_t* ly = (tk_bert_layer_t*)calloc(L, sizeof *ly);
    float* t;
    memset(w, 0, sizeof *w);
    w->cfg.layers = L;
    w->cfg.hidden = H;
    w->cfg.heads = 12;
    w->cfg.inter = I;
    w->cfg.vocab = 30522;
    w->cfg.max_pos = 512;
    w->cfg.type_vocab = 2;
    w->cfg.eps = 1e-12f;
    t = rvec((size_t)30522 * H, -0.1f, 0.1f);
    w->word.data = conv(t, (size_t)30522 * H, TK_F32);
    w->word.dtype = TK_F32;
    free(t);
    t = rvec((size_t)512 * H, -0.1f, 0.1f);
    w->pos.data = t;
    w->pos.dtype = TK_F32;
    t = rvec((size_t)2 * H, -0.1f, 0.1f);
    w->type.data = t;
    w->type.dtype = TK_F32;
    w->emb_g = rvec(H, 0.9f, 1.1f);
    w->emb_b = rvec(H, -0.1f, 0.1f);
    for (l = 0; l < L; l++) {
        tk_bert_layer_t* y = &ly[l];
        size_t hh = (size_t)H * H, hi = (size_t)H * I;
        tk_bert_mat_t* ms[6] = { &y->q, &y->k, &y->v, &y->o, &y->up, &y->down };
        size_t ns[6] = { hh, hh, hh, hh, hi, hi };
        int i;
        for (i = 0; i < 6; i++) {
            t = rvec(ns[i], -0.1f, 0.1f);
            ms[i]->data = conv(t, ns[i], dt);
            ms[i]->dtype = dt;
            free(t);
        }
        y->bq = rvec(H, -0.1f, 0.1f);
        y->bk = rvec(H, -0.1f, 0.1f);
        y->bv = rvec(H, -0.1f, 0.1f);
        y->bo = rvec(H, -0.1f, 0.1f);
        y->bup = rvec(I, -0.1f, 0.1f);
        y->bdown = rvec(H, -0.1f, 0.1f);
        y->ln1_g = rvec(H, 0.9f, 1.1f);
        y->ln1_b = rvec(H, -0.1f, 0.1f);
        y->ln2_g = rvec(H, 0.9f, 1.1f);
        y->ln2_b = rvec(H, -0.1f, 0.1f);
    }
    w->layer = ly;
    *lyp = ly;
    if (tk_bert_new(w, &b)) {
        fprintf(stderr, "tk_bert_new failed\n");
        exit(1);
    }
    return b;
}

static double flops(size_t B, size_t S)
{
    double T = (double)(B * S), H = 384, I = 1536;
    return 6.0 * (2.0 * T * (4.0 * H * H + 2.0 * H * I) + 4.0 * (double)B * (double)S * (double)S * H);
}

int main(int argc, char** argv)
{
    const char* mode = argc > 1 ? argv[1] : "sweep";
    unsigned ncpu = (unsigned)sysconf(_SC_NPROCESSORS_ONLN);
    double core = getenv("DYN_BENCH_PEAK_GFLOPS_CORE") ? atof(getenv("DYN_BENCH_PEAK_GFLOPS_CORE")) : 102.4;
    tk_bert_weights_t w;
    tk_bert_layer_t* ly;
    tk_bert_t* b;
    tk_team_t* team;
    tk_runner_t run;
    tk_opts_t o;
    uint32_t* ids = (uint32_t*)amal(64 * 512, 4);
    uint8_t* mask = (uint8_t*)amal(64, 512);
    float* out = (float*)amal(64 * 384, 4);
    size_t i;
    if (getenv("DYN_BENCH_NCPU"))
        ncpu = (unsigned)atoi(getenv("DYN_BENCH_NCPU"));
    team = tk_team_new(ncpu);
    run = tk_team_runner(team);
    for (i = 0; i < 64 * 512; i++) {
        rs = rs * 1664525u + 1013904223u;
        ids[i] = (rs >> 8) % 30522;
        mask[i] = 1;
    }
    printf("kernel %s, ops %s, team %u, per-core peak %.1f GFLOP/s\n", tk_kern_best()->name, tk_ops_best()->name, ncpu, core);
    b = make(TK_F32, &w, &ly);
    memset(&o, 0, sizeof o);
    if (!strcmp(mode, "sweep") || !strcmp(mode, "all")) {
        static const size_t bs[] = { 1, 8, 32, 64 }, ss[] = { 16, 32, 64, 128, 256, 512 };
        int th;
        for (th = 0; th < 2; th++) {
            size_t a, c;
            o.runner = th ? &run : NULL;
            o.nthreads = th ? ncpu : 1;
            for (a = 0; a < 4; a++)
                for (c = 0; c < 6; c++) {
                    size_t B = bs[a], S = ss[c];
                    double best = 1e30;
                    int it, reps = B * S >= 4096 ? 3 : 6;
                    if (B * S > 4096 && !th)
                        continue;
                    (void)tk_bert_embed(b, &o, ids, NULL, mask, B, S, 0, 1, out);
                    for (it = 0; it < reps; it++) {
                        double t0 = now(), t;
                        (void)tk_bert_embed(b, &o, ids, NULL, mask, B, S, 0, 1, out);
                        t = now() - t0;
                        if (t < best)
                            best = t;
                    }
                    printf("thr %2u B %2zu S %3zu : %9.3f ms/call %8.3f ms/emb %9.1f emb/s %7.1f tok/s(k) %6.1f GFLOP/s %5.1f%% peak work %.1f MB\n", o.nthreads, B, S, best * 1e3, best * 1e3 / (double)B, (double)B / best, (double)(B * S) / best / 1e3, flops(B, S) / best / 1e9, 100.0 * flops(B, S) / best / 1e9 / (core * o.nthreads), (double)tk_bert_work_bytes(b) / 1048576.0);
                }
        }
        printf("peak RSS after sweep %.1f MB\n", rss_mb());
    }
    if (!strcmp(mode, "plateau") || !strcmp(mode, "all")) {
        int it;
        double r0 = 0;
        o.runner = &run;
        o.nthreads = ncpu;
        for (it = 1; it <= 1000; it++) {
            (void)tk_bert_embed(b, &o, ids, NULL, mask, 8, 32, 0, 1, out);
            if (it == 1 || it == 10 || it == 100 || it == 500 || it == 1000) {
                printf("call %4d: peak RSS %.2f MB work %.2f MB\n", it, rss_mb(), (double)tk_bert_work_bytes(b) / 1048576.0);
                if (it == 1)
                    r0 = rss_mb();
            }
        }
        printf("growth over 1000 calls: %.3f MB\n", rss_mb() - r0);
    }
    if (!strcmp(mode, "dtype") || !strcmp(mode, "all")) {
        int dts[4] = { TK_F32, TK_F16, TK_Q8_0, TK_Q4_0 }, d;
        for (d = 0; d < 4; d++) {
            tk_bert_weights_t w2;
            tk_bert_layer_t* ly2;
            tk_bert_t* b2 = make(dts[d], &w2, &ly2);
            size_t shapes[3][2] = { { 1, 128 }, { 8, 128 }, { 32, 128 } }, s;
            for (s = 0; s < 3; s++) {
                double best = 1e30;
                int it;
                o.runner = &run;
                o.nthreads = ncpu;
                (void)tk_bert_embed(b2, &o, ids, NULL, mask, shapes[s][0], shapes[s][1], 0, 1, out);
                for (it = 0; it < 5; it++) {
                    double t0 = now(), t;
                    (void)tk_bert_embed(b2, &o, ids, NULL, mask, shapes[s][0], shapes[s][1], 0, 1, out);
                    t = now() - t0;
                    if (t < best)
                        best = t;
                }
                printf("weights %-4s B %2zu S %zu thr %u: %8.3f ms/call %8.3f ms/emb\n", dts[d] == TK_F32 ? "f32" : dts[d] == TK_F16 ? "f16" : dts[d] == TK_Q8_0 ? "q8_0" : "q4_0", shapes[s][0], shapes[s][1], ncpu, best * 1e3, best * 1e3 / (double)shapes[s][0]);
            }
            tk_bert_free(b2);
        }
        printf("peak RSS %.1f MB\n", rss_mb());
    }
    tk_bert_free(b);
    tk_team_free(team);
    return 0;
}
