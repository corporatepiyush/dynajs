// Not a suite: bench for the tokenizer.json pipeline and UAX #15 normalization in src/core/textk (rule 11).
// Usage: bench_textk_hf TOKENIZER.json CORPUS [reps]
// Prints load time, trie nodes' share of RSS, normalizer MB/s (NFC/NFD/NFKC/NFKD, BertNormalizer with and without alignment), end-to-end encode MB/s and ns/token with and without offsets,
// a size sweep (N = 64 .. 1M words of the corpus) with time and peak RSS per run, and repeated runs for the plateau check.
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
#include <malloc/malloc.h>
#endif

static long inuse_kb(void)
{
#ifdef __APPLE__
    malloc_statistics_t st;
    malloc_zone_statistics(NULL, &st);
    return (long)(st.size_in_use / 1024);
#else
    return -1;
#endif
}

static void relief(void)
{
#ifdef __APPLE__
    malloc_zone_pressure_relief(NULL, 0);
#endif
}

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

static size_t words_prefix(const uint8_t* s, size_t n, size_t words)
{
    size_t i = 0, w = 0;
    while (i < n && w < words) {
        while (i < n && s[i] == ' ')
            i++;
        while (i < n && s[i] != ' ' && s[i] != '\n')
            i++;
        w++;
        while (i < n && (s[i] == ' ' || s[i] == '\n'))
            i++;
    }
    return i;
}

int main(int argc, char** argv)
{
    size_t jn, cn, reps = argc > 3 ? (size_t)atoi(argv[3]) : 5, r, i, ntok = 0, bad;
    uint8_t *json, *corpus;
    dyn_tk_hf_t* h;
    dyn_tk_hferr_t e;
    dyn_tk_hfopt_t o;
    dyn_tk_hfout_t out;
    double t0, best;
    long rss0, rss1;
    if (argc < 3) {
        fprintf(stderr, "usage: bench_textk_hf TOKENIZER.json CORPUS [reps]\n");
        return 2;
    }
    json = slurp(argv[1], &jn);
    corpus = slurp(argv[2], &cn);
    if (!json || !corpus)
        return 2;
    if (!dyn_tk_utf8_valid(corpus, cn, &bad)) {
        fprintf(stderr, "corpus is not UTF-8 at %zu\n", bad);
        return 2;
    }
    rss0 = rss_kb();
    t0 = now();
    h = dyn_tk_hf_load(json, jn, &e);
    printf("load %.1f ms (file %zu KB), rss +%ld KB, %s\n", (now() - t0) * 1e3, jn / 1024, rss_kb() - rss0, h ? "ok" : e.what);
    printf("load peak rss +%ld KB (transient parse and build arrays)\n", peak_kb() - rss0);
    relief();
    printf("after pressure relief rss +%ld KB\n", rss_kb() - rss0);
    if (!h)
        return 1;
    printf("vocab ids %u; model structures %.1f MB = %.1f B per id; load rss delta per id %.1f B (includes parse transients the allocator keeps)\n", dyn_tk_hf_vocab_size(h), (double)dyn_tk_hf_bytes(h) / 1048576.0,
        (double)dyn_tk_hf_bytes(h) / (double)dyn_tk_hf_vocab_size(h), (double)(rss_kb() - rss0) * 1024.0 / (double)dyn_tk_hf_vocab_size(h));
    {
        static const char* const NAMES[4] = { "NFC", "NFD", "NFKC", "NFKD" };
        int f;
        for (f = 0; f < 4; f++) {
            uint8_t* ob = NULL;
            size_t on = 0, changed = 0;
            best = 1e9;
            for (r = 0; r < reps; r++) {
                t0 = now();
                if (dyn_tk_normalize(f, corpus, cn, &ob, &on) == 0)
                    changed = on;
                if (now() - t0 < best)
                    best = now() - t0;
                dyn_tk_free_buf(ob);
                ob = NULL;
            }
            printf("normalize %-4s %.0f MB/s (%s)\n", NAMES[f], (double)cn / 1e6 / best, changed ? "text changed" : "already normalized: input returned untouched");
        }
        for (f = 0; f < 2; f++) {
            dyn_tk_bert_t cfg = { 1, 1, 1, 1 };
            dyn_tk_nstr_t ns;
            best = 1e9;
            for (r = 0; r < reps; r++) {
                t0 = now();
                if (dyn_tk_bert_normalize(&cfg, corpus, cn, f, &ns) == 0)
                    dyn_tk_nstr_free(&ns);
                if (now() - t0 < best)
                    best = now() - t0;
            }
            printf("BertNormalizer %s %.0f MB/s\n", f ? "with alignment" : "plain         ", (double)cn / 1e6 / best);
        }
    }
    memset(&o, 0, sizeof o);
    o.add_special = 1;
    for (i = 0; i < 2; i++) {
        o.want_off = (int)i;
        best = 1e9;
        for (r = 0; r < reps; r++) {
            t0 = now();
            if (dyn_tk_hf_encode(h, corpus, cn, &o, &out) != 0)
                return 1;
            if (now() - t0 < best)
                best = now() - t0;
            ntok = out.n;
            dyn_tk_hfout_free(&out);
        }
        printf("encode %s: %zu tokens, %.1f MB/s, %.0f ns/token, %.2f tokens/byte\n", i ? "with offsets" : "ids only    ", ntok, (double)cn / 1e6 / best, best * 1e9 / (double)ntok, (double)ntok / (double)cn);
    }
    {
        size_t N;
        printf("size sweep (words, bytes, tokens, ms, MB/s, ns/token, peak RSS MB, result bytes/token):\n");
        for (N = 64; N <= (1u << 20); N *= 4) {
            size_t pre = words_prefix(corpus, cn, N);
            best = 1e9;
            for (r = 0; r < reps; r++) {
                t0 = now();
                if (dyn_tk_hf_encode(h, corpus, pre, &o, &out) != 0)
                    return 1;
                if (now() - t0 < best)
                    best = now() - t0;
                ntok = out.n;
                dyn_tk_hfout_free(&out);
            }
            printf("  N=%-8zu %9zu B %9zu tok %9.3f ms %7.1f MB/s %7.0f ns/tok  rss %ld MB  %.1f B/tok\n", N, pre, ntok, best * 1e3, (double)pre / 1e6 / best, best * 1e9 / (double)(ntok ? ntok : 1), peak_kb() / 1024,
                o.want_off ? 12.0 : 4.0);
        }
    }
    {
        long first = 0, last = 0, use0 = 0, use1 = 0;
        for (r = 0; r < 30; r++) {
            if (dyn_tk_hf_encode(h, corpus, cn, &o, &out) != 0)
                return 1;
            dyn_tk_hfout_free(&out);
            if (r == 4) {
                first = rss_kb();
                use0 = inuse_kb();
            }
            last = rss_kb();
            use1 = inuse_kb();
        }
        printf("repeated runs: rss after 5 runs %ld KB, after 30 runs %ld KB (growth %ld KB); malloc bytes in use %ld KB -> %ld KB (a leak would raise it)\n", first, last, last - first, use0, use1);
        relief();
        printf("rss after malloc_zone_pressure_relief: %ld KB\n", rss_kb());
    }
    dyn_tk_hf_free(h);
    rss1 = rss_kb();
    printf("rss after free %ld KB (start %ld KB), peak %ld KB\n", rss1, rss0, peak_kb());
    return 0;
}
