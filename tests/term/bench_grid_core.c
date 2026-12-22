/*
 * bench_grid_core.c -- CPU and memory of src/core/cellgrid (frame diff, grid) and src/core/layout against the hardware floor and naive models.
 * Build and run: dash tests/term/bench.sh grid   (clang -O2, no sanitizers; one process per kind so RSS is attributable).
 * Floor: memcpy of the cell array (what any buffer-to-buffer commit must at least do). Naive repaint: every cell, CUP per row, SGR on a style
 * change. Ratatui model: Buffer::diff as published (flat scan of every cell against the previous frame, CUP + SGR + text per changed run,
 * no relative cursor moves, no REP or ECH); ratatui and notcurses themselves are not measurable here (no crates or libraries are
 * installed and a download needs the owner's approval), the model is the same algorithm over the same data.
 * Modes: frame W H (1, 10, 100 and all cells changed per frame: ns per frame, bytes per frame, ours vs the models),
 *        sweep N (grid of N cells: bytes per cell by the allocator hook, first frame, peak RSS),
 *        growth (200000 one-cell frames at 80x24: peak RSS at checkpoints, plateau),
 *        layout N (a tree of N nodes: ns per solve, scratch bytes per node, peak RSS), lsweep (layout over N = 64 .. 1M).
 */
#include "dyn-cellgrid.h"
#include "dyn-layout.h"

#include <stdint.h>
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

static long rss_kb(void)
{
    struct rusage r;
    getrusage(RUSAGE_SELF, &r);
#ifdef __APPLE__
    return r.ru_maxrss / 1024;
#else
    return r.ru_maxrss;
#endif
}

static uint64_t rs = 88172645463325252ull;

static uint32_t rnd(uint32_t n)
{
    rs ^= rs << 13;
    rs ^= rs >> 7;
    rs ^= rs << 17;
    return (uint32_t)((rs >> 11) % n);
}

static size_t tracked, tracked_peak;

static void* counting_alloc(void* p, size_t n)
{
    if (!n) {
        free(p);
        return NULL;
    }
    tracked += n;
    if (tracked > tracked_peak)
        tracked_peak = tracked;
    return realloc(p, n);
}

static void* bx_calloc(size_t n, size_t sz)
{
    void* p;
    if (sz && n > (size_t)-1 / sz)
        abort();
    p = calloc(n ? n : 1, sz ? sz : 1);
    if (!p)
        abort();
    return p;
}

static const char WORDS[] = "the quick brown fox jumps over a lazy dog and then some more text 0123456789 ";

static ansi_style_t style_of(unsigned k)
{
    ansi_style_t s;
    memset(&s, 0, sizeof s);
    s.fg.kind = 1;
    s.fg.a = (uint8_t)(k & 15);
    if (k & 16)
        s.attrs |= ANSI_BOLD;
    return s;
}

static void fill_frame(cg_grid_t* g, int w, int h)
{
    int x, y;
    for (y = 0; y < h; y++)
        for (x = 0; x < w;) {
            int run = 3 + (int)rnd(10), k;
            ansi_style_t st = style_of(rnd(32));
            for (k = 0; k < run && x < w; k++, x++) {
                uint8_t c = (uint8_t)WORDS[rnd(sizeof WORDS - 1)];
                int nx;
                if (rnd(40) == 0 && x + 1 < w) {
                    static const uint8_t wide[] = "\xe6\x97\xa5";
                    (void)cg_put(g, x, y, wide, 3, &st, 0, NULL, &nx);
                    x++;
                    k++;
                } else
                    (void)cg_put(g, x, y, &c, 1, &st, 0, NULL, &nx);
            }
        }
}

static void change(cg_grid_t* g, int w, int h, int n, unsigned salt)
{
    int i, nx;
    for (i = 0; i < n; i++) {
        int x = (int)rnd((uint32_t)w), y = (int)rnd((uint32_t)h);
        uint8_t c = (uint8_t)('A' + (salt + (unsigned)i) % 26);
        ansi_style_t st = style_of(salt + (unsigned)i);
        (void)cg_put(g, x, y, &c, 1, &st, 0, NULL, &nx);
    }
}

typedef struct {
    uint32_t cp;
    uint32_t sty;
    uint8_t wd;
} flat_t;

static void flatten(const cg_grid_t* g, flat_t* f, int w, int h)
{
    int x, y;
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++) {
            cg_view_t v;
            (void)cg_get(g, x, y, &v);
            f[(size_t)y * (size_t)w + (size_t)x].cp = v.len ? v.text[0] | (uint32_t)v.len << 24 : 0;
            f[(size_t)y * (size_t)w + (size_t)x].sty = (uint32_t)v.style.fg.a | (v.style.attrs << 8) | (uint32_t)v.style.fg.kind << 24;
            f[(size_t)y * (size_t)w + (size_t)x].wd = (uint8_t)v.width;
        }
}

static size_t model_naive(const flat_t* f, int w, int h, char* out)
{
    size_t n = 0;
    int x, y;
    uint32_t last = 0xffffffffu;
    for (y = 0; y < h; y++) {
        n += (size_t)sprintf(out + n, "\x1b[%d;1H", y + 1);
        for (x = 0; x < w; x++) {
            const flat_t* c = &f[(size_t)y * (size_t)w + (size_t)x];
            if (!c->wd)
                continue;
            if (c->sty != last) {
                n += (size_t)sprintf(out + n, "\x1b[0;%u;%um", 30 + (c->sty & 7), (c->sty >> 8) & 1);
                last = c->sty;
            }
            out[n++] = c->cp ? (char)(c->cp & 0xff) : ' ';
        }
    }
    return n;
}

static size_t model_ratatui(const flat_t* a, const flat_t* b, int w, int h, char* out)
{
    size_t n = 0, i, total = (size_t)w * (size_t)h;
    uint32_t last = 0xffffffffu;
    size_t invalid = 0;
    int px = -2, py = -2;
    for (i = 0; i < total; i++) {
        const flat_t *x = &a[i], *y = &b[i];
        if ((y->cp != x->cp || y->sty != x->sty || y->wd != x->wd) && !(invalid > 0)) {
            int cx = (int)(i % (size_t)w), cy = (int)(i / (size_t)w);
            if (cx != px + 1 || cy != py) {
                n += (size_t)sprintf(out + n, "\x1b[%d;%dH", cy + 1, cx + 1);
            }
            if (y->sty != last) {
                n += (size_t)sprintf(out + n, "\x1b[0;%u;%um", 30 + (y->sty & 7), (y->sty >> 8) & 1);
                last = y->sty;
            }
            out[n++] = y->cp ? (char)(y->cp & 0xff) : ' ';
            px = cx;
            py = cy;
        }
        invalid = invalid > 0 ? invalid - 1 : 0;
        if (y->wd == 2)
            invalid = 1;
    }
    return n;
}

static int cmp_d(const void* a, const void* b)
{
    double x = *(const double*)a, y = *(const double*)b;
    return x < y ? -1 : x > y;
}

static void frame_bench(int w, int h)
{
    static const int counts[] = { 1, 10, 100, 0 };
    cg_grid_t *g = NULL, *first = NULL;
    cg_screen_t* s = NULL;
    cg_render_opts_t o;
    size_t cap = (size_t)w * (size_t)h * 40 + 4096, cells = (size_t)w * (size_t)h;
    char* out = bx_calloc(cap, 1);
    flat_t *fa = bx_calloc(cells, sizeof *fa), *fb = bx_calloc(cells, sizeof *fb);
    int ci;
    memset(&o, 0, sizeof o);
    o.flags = CG_R_REPEAT | CG_R_ERASE | CG_R_GRAPHEMES | CG_R_SYNC;
    o.profile.depth = ANSI_DEPTH_TRUE;
    o.profile.caps = ANSI_CAP_MODERN;
    o.cursor = CG_CUR_KEEP;
    if (cg_grid_new(&g, NULL, w, h) || cg_screen_new(&s, NULL, w, h))
        exit(1);
    fill_frame(g, w, h);
    (void)cg_render(s, g, &o, out, cap);
    for (ci = 0; ci < 4; ci++) {
        int k = counts[ci] ? counts[ci] : w * h, reps = k > 1000 ? 30 : 400, r;
        double t[400], tn = 0, tr = 0, tm = 0;
        size_t bytes = 0, nb = 0, rb = 0;
        char* tmp = bx_calloc(cap, 1);
        void* mem = bx_calloc(cells + 3, 24);
        for (r = 0; r < reps; r++) {
            ptrdiff_t n;
            double t0;
            int i;
            if (counts[ci])
                change(g, w, h, k, (unsigned)r * 7u);
            else {
                for (i = 0; i < h; i++) {
                    int xx, nx;
                    for (xx = 0; xx < w; xx++) {
                        uint8_t c = (uint8_t)('A' + (unsigned)(r + xx + i) % 26);
                        ansi_style_t st = style_of((unsigned)(r + xx) / 3u);
                        (void)cg_put(g, xx, i, &c, 1, &st, 0, NULL, &nx);
                    }
                }
            }
            (void)cg_grid_copy(&first, cg_screen_front(s));
            flatten(first, fa, w, h);
            flatten(g, fb, w, h);
            cg_grid_free(first);
            first = NULL;
            t0 = now();
            n = cg_render(s, g, &o, out, cap);
            t[r] = now() - t0;
            bytes = (size_t)n;
            t0 = now();
            nb = model_naive(fb, w, h, tmp);
            tn += now() - t0;
            t0 = now();
            rb = model_ratatui(fa, fb, w, h, tmp);
            tr += now() - t0;
            t0 = now();
            memcpy(mem, fb, cells * 24 < cells * sizeof *fb ? cells * 24 : cells * sizeof *fb);
            tm += now() - t0;
        }
        qsort(t, (size_t)reps, sizeof t[0], cmp_d);
        printf("frame\t%dx%d\tchanged=%d\tours_ns=%.0f\tours_bytes=%zu\tratatui_model_ns=%.0f\tratatui_model_bytes=%zu\tnaive_repaint_ns=%.0f\tnaive_repaint_bytes=%zu\tmemcpy_floor_ns=%.0f\n", w, h, k, t[reps / 2] * 1e9, bytes, tr / reps * 1e9, rb, tn / reps * 1e9, nb, tm / reps * 1e9);
        free(tmp);
        free(mem);
    }
    printf("frame\t%dx%d\tpeak_rss_kb=%ld\n", w, h, rss_kb());
    cg_screen_free(s);
    cg_grid_free(g);
    free(out);
    free(fa);
    free(fb);
}

static void sweep(long n)
{
    int w = (int)(n < 256 ? n : 256), h = (int)((n + w - 1) / w);
    cg_cfg_t cfg;
    cg_grid_t* g = NULL;
    cg_screen_t* s = NULL;
    size_t cap;
    char* out;
    double t0, t1;
    ptrdiff_t fb;
    cg_render_opts_t o;
    memset(&cfg, 0, sizeof cfg);
    cfg.ambiguous = 1;
    cfg.alloc = counting_alloc;
    memset(&o, 0, sizeof o);
    o.flags = CG_R_REPEAT | CG_R_ERASE;
    o.profile.depth = ANSI_DEPTH_TRUE;
    o.profile.caps = ANSI_CAP_MODERN;
    if (cg_grid_new(&g, &cfg, w, h) || cg_screen_new(&s, &cfg, w, h))
        exit(1);
    t0 = now();
    fill_frame(g, w, h);
    t1 = now();
    cap = (size_t)w * (size_t)h * 30 + 4096;
    out = bx_calloc(cap, 1);
    fb = cg_render(s, g, &o, out, cap);
    printf("sweep\tcells=%ld\ttracked_bytes=%zu\tbytes_per_cell=%.1f\tfill_ns_per_cell=%.1f\tfirst_frame_bytes=%td\tfirst_frame_ns_per_cell=%.1f\tpeak_rss_kb=%ld\n", (long)w * h, tracked_peak, (double)tracked_peak / ((double)w * h), (t1 - t0) * 1e9 / ((double)w * h), fb, (now() - t1) * 1e9 / ((double)w * h), rss_kb());
    free(out);
    cg_screen_free(s);
    cg_grid_free(g);
}

static void growth(void)
{
    int w = 80, h = 24, i;
    cg_grid_t* g = NULL;
    cg_screen_t* s = NULL;
    char out[8192];
    cg_render_opts_t o;
    long marks[] = { 1000, 10000, 100000, 200000 };
    size_t mi = 0;
    memset(&o, 0, sizeof o);
    o.flags = CG_R_REPEAT | CG_R_ERASE;
    o.profile.depth = ANSI_DEPTH_TRUE;
    o.profile.caps = ANSI_CAP_MODERN;
    if (cg_grid_new(&g, NULL, w, h) || cg_screen_new(&s, NULL, w, h))
        exit(1);
    fill_frame(g, w, h);
    (void)cg_render(s, g, &o, out, sizeof out > 80 * 24 * 30 ? sizeof out : sizeof out);
    for (i = 1; i <= 200000; i++) {
        change(g, w, h, 1, (unsigned)i);
        (void)cg_render(s, g, &o, out, sizeof out);
        if (mi < sizeof marks / sizeof marks[0] && i == marks[mi]) {
            printf("growth\tframes=%ld\tpeak_rss_kb=%ld\n", marks[mi], rss_kb());
            mi++;
        }
    }
    cg_screen_free(s);
    cg_grid_free(g);
}

static void layout_bench(long n)
{
    ly_node_t* nd = bx_calloc((size_t)n, sizeof *nd);
    ly_box_t* out = bx_calloc((size_t)n, sizeof *out);
    size_t sc = ly_scratch_size((size_t)n), i;
    void* mem = bx_calloc(sc, 1);
    int reps = n > 100000 ? 3 : n > 10000 ? 20 : 200, r;
    double t0, best = 1e9;
    long fanout = 8;
    for (i = 0; i < (size_t)n; i++) {
        ly_node_t* p = &nd[i];
        p->parent = i ? (int32_t)((i - 1) / (size_t)fanout) : -1;
        p->main.kind = (uint8_t)(i % 3 == 0 ? LY_FIXED : i % 3 == 1 ? LY_FILL : LY_PERCENT);
        p->main.a = p->main.kind == LY_FIXED ? 3 : p->main.kind == LY_FILL ? 1 + (int32_t)(i % 4) : 10;
        p->main.max = LY_NO_MAX;
        p->cross.kind = LY_FILL;
        p->cross.a = 1;
        p->cross.max = LY_NO_MAX;
        p->dir = (uint8_t)(i & 1);
        p->align_self = LY_INHERIT;
        p->gap = 1;
    }
    for (r = 0; r < reps; r++) {
        int rc;
        t0 = now();
        rc = ly_solve(nd, (size_t)n, (ly_rect_t) { 0, 0, 1000000, 1000000 }, out, mem, sc);
        t0 = now() - t0;
        if (rc)
            exit(1);
        if (t0 < best)
            best = t0;
    }
    printf("layout\tnodes=%ld\tbest_ns_per_solve=%.0f\tns_per_node=%.1f\tscratch_bytes_per_node=%.1f\tout_bytes_per_node=%zu\tpeak_rss_kb=%ld\n", n, best * 1e9, best * 1e9 / (double)n, (double)sc / (double)n, sizeof *out, rss_kb());
    free(nd);
    free(out);
    free(mem);
}

static void hot(int w, int h, int k, int secs)
{
    cg_grid_t* g = NULL;
    cg_screen_t* s = NULL;
    cg_render_opts_t o;
    size_t cap = (size_t)w * (size_t)h * 40 + 4096;
    char* out = bx_calloc(cap, 1);
    double end = now() + secs, spent = 0;
    long frames = 0;
    memset(&o, 0, sizeof o);
    o.flags = CG_R_REPEAT | CG_R_ERASE | CG_R_GRAPHEMES;
    o.profile.depth = ANSI_DEPTH_TRUE;
    o.profile.caps = ANSI_CAP_MODERN;
    if (cg_grid_new(&g, NULL, w, h) || cg_screen_new(&s, NULL, w, h))
        exit(1);
    fill_frame(g, w, h);
    (void)cg_render(s, g, &o, out, cap);
    while (now() < end) {
        double t0;
        change(g, w, h, k, (unsigned)frames);
        t0 = now();
        (void)cg_render(s, g, &o, out, cap);
        spent += now() - t0;
        frames++;
    }
    printf("hot\t%dx%d\tchanged=%d\tframes=%ld\tns_per_frame=%.0f\n", w, h, k, frames, spent / (double)frames * 1e9);
}

int main(int argc, char** argv)
{
    if (argc >= 4 && !strcmp(argv[1], "frame"))
        frame_bench(atoi(argv[2]), atoi(argv[3]));
    else if (argc >= 3 && !strcmp(argv[1], "sweep"))
        sweep(atol(argv[2]));
    else if (argc >= 6 && !strcmp(argv[1], "hot"))
        hot(atoi(argv[2]), atoi(argv[3]), atoi(argv[4]), atoi(argv[5]));
    else if (argc >= 2 && !strcmp(argv[1], "growth"))
        growth();
    else if (argc >= 3 && !strcmp(argv[1], "layout"))
        layout_bench(atol(argv[2]));
    else {
        fprintf(stderr, "usage: bench_grid_core frame W H | sweep N | growth | layout N\n");
        return 2;
    }
    return 0;
}
