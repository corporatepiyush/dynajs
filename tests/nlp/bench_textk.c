// Not a suite: bench for src/core/textk (rule 11). Usage: bench_textk VOCAB.tiktoken cl100k|o200k CORPUS [reps]
// Prints split-only, encode (cold/warm cache), count and decode MB/s, vocabulary load time and peak RSS, then a size sweep
// (N = 64 .. 1M tokens of the corpus) with bytes and RSS per run, then repeated runs for the plateau check.
#include "dyn-textk.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <time.h>

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec * 1e-9;
}

#ifdef __APPLE__
#include <mach/mach.h>
#endif

static long rss_kb(void)
{
#ifdef __APPLE__
    mach_task_basic_info_data_t i;
    mach_msg_type_number_t c = MACH_TASK_BASIC_INFO_COUNT;
    if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO, (task_info_t)&i, &c) == KERN_SUCCESS)
        return (long)(i.resident_size / 1024);
    return 0;
#else
    FILE* f = fopen("/proc/self/statm", "r");
    long a = 0, b = 0;
    if (f) {
        if (fscanf(f, "%ld %ld", &a, &b) != 2)
            b = 0;
        fclose(f);
    }
    return b * 4;
#endif
}

static long peak_kb(void)
{
    struct rusage u;
    getrusage(RUSAGE_SELF, &u);
#ifdef __APPLE__
    return u.ru_maxrss / 1024;
#else
    return u.ru_maxrss;
#endif
}

static uint8_t* slurp(const char* p, size_t* n)
{
    FILE* f = fopen(p, "rb");
    uint8_t* b;
    long l;
    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    l = ftell(f);
    fseek(f, 0, SEEK_SET);
    b = (uint8_t*)malloc((size_t)l + 1);
    if (b && fread(b, 1, (size_t)l, f) != (size_t)l) {
        free(b);
        b = NULL;
    }
    fclose(f);
    *n = (size_t)l;
    return b;
}

int main(int argc, char** argv)
{
    size_t vn, cn, i, reps = argc > 4 ? (size_t)atoi(argv[4]) : 5;
    uint8_t *vd, *corpus;
    int pat;
    dyn_tk_vocab_t* v;
    dyn_tk_err_t err;
    double t0;
    static const dyn_tk_special_t SP[] = { { (const uint8_t*)"<|endoftext|>", 13, 100257 } };
    static const dyn_tk_special_t SP2[] = { { (const uint8_t*)"<|endoftext|>", 13, 199999 } };
    if (argc < 4) {
        fprintf(stderr, "usage: bench_textk VOCAB cl100k|o200k CORPUS [reps]\n");
        return 2;
    }
    pat = strcmp(argv[2], "o200k") == 0 ? DYN_TK_PAT_O200K : DYN_TK_PAT_CL100K;
    vd = slurp(argv[1], &vn);
    corpus = slurp(argv[3], &cn);
    if (!vd || !corpus)
        return 2;
    if (!dyn_tk_utf8_valid(corpus, cn, &i)) {
        fprintf(stderr, "corpus is not UTF-8 at %zu\n", i);
        return 2;
    }
    t0 = now();
    v = dyn_tk_vocab_parse(vd, vn, pat, pat ? SP2 : SP, 1, &err);
    printf("load %.1f ms (%u ranks, rss %ld MB)\n", (now() - t0) * 1e3, v ? dyn_tk_vocab_ranks(v) : 0, rss_kb() / 1024);
    printf("vocab bytes/token: %.1f (rss delta over the file buffers)\n", v ? (double)(rss_kb() - 0) * 1024.0 / (double)dyn_tk_vocab_ranks(v) : 0.0);
    if (!v)
        return 1;
    {
        size_t r, pieces = 0;
        double best = 1e9;
        for (r = 0; r < reps; r++) {
            size_t pos = 0;
            pieces = 0;
            t0 = now();
            while (pos < cn) {
                pos = dyn_tk_split_next(pat, corpus, cn, pos);
                pieces++;
            }
            if (now() - t0 < best)
                best = now() - t0;
        }
        printf("split only: %zu pieces, %.1f MB/s, %.1f ns/piece\n", pieces, (double)cn / 1e6 / best, best * 1e9 / (double)pieces);
    }
    {
        size_t cache_cfg[2] = { 0, getenv("TK_CACHE") ? (size_t)atoi(getenv("TK_CACHE")) : 16384 }, k, r;
        for (k = 0; k < 2; k++) {
            double best = 1e9;
            size_t ntok = 0;
            for (r = 0; r < reps; r++) {
                dyn_tk_enc_t* e = dyn_tk_enc_new(v, cache_cfg[k]);
                dyn_tk_out_t out;
                size_t rd;
                memset(&out, 0, sizeof out);
                out.grow = 1;
                t0 = now();
                dyn_tk_encode(e, corpus, cn, NULL, &out, &rd);
                if (now() - t0 < best)
                    best = now() - t0;
                ntok = out.n;
                free(out.ids);
                dyn_tk_enc_free(e);
            }
            printf("encode cache=%zu: %zu tokens, %.1f MB/s, %.1f ns/token\n", cache_cfg[k], ntok, (double)cn / 1e6 / best, best * 1e9 / (double)ntok);
        }
    }
    {
        dyn_tk_enc_t* e = dyn_tk_enc_new(v, 16384);
        dyn_tk_out_t out;
        size_t rd, total = 0, r;
        double best = 1e9;
        memset(&out, 0, sizeof out);
        out.grow = 1;
        dyn_tk_encode(e, corpus, cn, NULL, &out, &rd);
        for (r = 0; r < reps; r++) {
            uint8_t* back;
            t0 = now();
            dyn_tk_decode_size(v, out.ids, out.n, &total, NULL);
            back = (uint8_t*)malloc(total);
            dyn_tk_decode_into(v, out.ids, out.n, back);
            if (now() - t0 < best)
                best = now() - t0;
            if (total != cn || memcmp(back, corpus, cn) != 0)
                printf("DECODE MISMATCH\n");
            free(back);
        }
        printf("decode: %.1f MB/s out\n", (double)total / 1e6 / best);
        free(out.ids);
        dyn_tk_enc_free(e);
    }
    printf("sweep (fresh encoder, cache 2048): tokens bytes ms MB/s rssMB bytes/token(out)\n");
    {
        size_t target;
        for (target = 64; target <= ((size_t)1 << 20); target *= 4) {
            dyn_tk_enc_t* e = dyn_tk_enc_new(v, 16384);
            dyn_tk_out_t out;
            size_t take = target * 4 < cn ? target * 4 : cn, rd, r;
            double best = 1e9;
            while (take < cn && (corpus[take] & 0xC0) == 0x80)
                take++;
            for (r = 0; r < reps; r++) {
                memset(&out, 0, sizeof out);
                out.grow = 1;
                t0 = now();
                dyn_tk_encode(e, corpus, take, NULL, &out, &rd);
                if (now() - t0 < best)
                    best = now() - t0;
                if (r + 1 < reps) {
                    free(out.ids);
                    out.ids = NULL;
                }
            }
            printf("  %zu tok  %zu B  %.3f ms  %.1f MB/s  rss %ld MB (peak %ld)  %.2f B/tok\n", out.n, take, best * 1e3, (double)take / 1e6 / best, rss_kb() / 1024, peak_kb() / 1024, (double)(out.n * 4) / (double)out.n);
            free(out.ids);
            dyn_tk_enc_free(e);
        }
    }
    {
        size_t r;
        long first = 0, last = 0;
        printf("repeat plateau (full corpus, fresh encoder each run): rss MB per run:");
        for (r = 0; r < 12; r++) {
            dyn_tk_enc_t* e = dyn_tk_enc_new(v, 16384);
            dyn_tk_out_t out;
            size_t rd;
            memset(&out, 0, sizeof out);
            out.grow = 1;
            dyn_tk_encode(e, corpus, cn, NULL, &out, &rd);
            free(out.ids);
            dyn_tk_enc_free(e);
            last = rss_kb();
            if (r == 1)
                first = last;
            printf(" %ld", last / 1024);
        }
        printf("  (growth after run 2: %ld KB)\n", last - first);
    }
    dyn_tk_vocab_unref(v);
    free(vd);
    free(corpus);
    return 0;
}
