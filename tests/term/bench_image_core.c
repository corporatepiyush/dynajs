/*
 * bench_image_core.c -- CPU and memory of src/core/image-cells against the hardware floor and naive models (rule 11).
 * Build and run: dash tests/term/bench.sh img   (clang -O2, no sanitizers; one process per measurement so peak RSS is attributable).
 * Floors: memcpy of the RGBA input (the cheapest buffer-to-buffer pass), a read-only checksum pass (what any one-pass encoder pays) and the core base64
 * codec over the same bytes (the floor of the kitty and iTerm2 encoders). Models: libsixel's band emitter (per band, per colour, a full scan of the band
 * for that colour, no counting sort) over the same indexed image; a per-pixel nearest search over the palette (no 5-6-5 histogram cache) as the quantiser
 * mapping. libsixel, chafa, kitty's and notcurses' encoders are not installed here and a download needs the owner's approval, so they are not measured.
 * Modes: sweep OP N   one operation on an N pixel photo-like RGBA image: ms per call (best of reps), Mpixel/s, output bytes, peak bytes allocated by the
 *                     library through the allocator hook, peak RSS of the process;
 *        growth OP    40 calls on a 1M pixel image: peak RSS after calls 1, 2, 5, 10, 20, 40 (plateau);
 *        floor N      the three floors above and the two models for an N pixel image.
 * OP: sixel-median sixel-median-floyd sixel-fixed-ordered sixel-fixed cells-half cells-quad cells-braille kitty iterm2.
 */
#include "img-alloc.h"
#include "dyn-codec.h"
#include "dyn-image-cells.h"
#include "dyn-simdk.h"

#include <math.h>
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

static double rss_mb(void)
{
    struct rusage r;
    getrusage(RUSAGE_SELF, &r);
#ifdef __APPLE__
    return (double)r.ru_maxrss / 1048576.0;
#else
    return (double)r.ru_maxrss / 1024.0;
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

static size_t live, peak;

static void* tracked_alloc(void* p, size_t n)
{
    size_t* h;
    if (!n) {
        if (p) {
            h = (size_t*)p - 2;
            live -= h[0];
            free(h);
        }
        return NULL;
    }
    if (p) {
        h = (size_t*)p - 2;
        live -= h[0];
        h = (size_t*)realloc(h, n + 16);
    } else
        h = (size_t*)malloc(n + 16);
    if (!h)
        return NULL;
    h[0] = n;
    live += n;
    if (live > peak)
        peak = live;
    return h + 2;
}

static uint8_t* photo(int w, int h)
{
    uint8_t* p = (uint8_t*)ima_malloc(ima_mul3((size_t)w, (size_t)h, 4));
    int x, y;
    for (y = 0; y < h; y++)
        for (x = 0; x < w; x++) {
            uint8_t* q = p + ((size_t)y * (size_t)w + (size_t)x) * 4;
            double fx = (double)x / (double)w, fy = (double)y / (double)h;
            int r = (int)(127.5 + 127.5 * sin(6.0 * fx + 2.0 * fy)), g = (int)(255.0 * fy * (1.0 - fx)), b = (int)(255.0 * fx * fy);
            r += (int)rnd(24) - 12;
            g += (int)rnd(24) - 12;
            b += (int)rnd(24) - 12;
            q[0] = (uint8_t)(r < 0 ? 0 : r > 255 ? 255
                                                 : r);
            q[1] = (uint8_t)(g < 0 ? 0 : g > 255 ? 255
                                                 : g);
            q[2] = (uint8_t)(b < 0 ? 0 : b > 255 ? 255
                                                 : b);
            q[3] = 255;
        }
    return p;
}

static void dims_of(long n, int* w, int* h)
{
    int s = (int)sqrt((double)n);
    if (s < 1)
        s = 1;
    *w = s;
    *h = (int)(n / s);
    if (*h < 1)
        *h = 1;
}

static uint8_t* mk_png(size_t len)
{
    uint8_t* p = (uint8_t*)ima_calloc(len < 33 ? 33 : len, 1);
    static const uint8_t sig[8] = { 0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a };
    size_t i;
    memcpy(p, sig, 8);
    p[11] = 13;
    memcpy(p + 12, "IHDR", 4);
    p[19] = 64;
    p[23] = 64;
    p[24] = 8;
    p[25] = 6;
    for (i = 33; i < len; i++)
        p[i] = (uint8_t)rnd(256);
    return p;
}

static long run_op(const char* op, const ic_img_t* im, const uint8_t* png, size_t pn, char** keep)
{
    ptrdiff_t n = 0;
    char* out = NULL;
    if (!strncmp(op, "sixel", 5)) {
        ic_quant_t q;
        ic_indexed_t ix;
        memset(&q, 0, sizeof q);
        q.alloc = tracked_alloc;
        q.method = !strncmp(op, "sixel-fixed", 11) ? IC_Q_FIXED : IC_Q_MEDIAN;
        q.dither = strstr(op, "floyd") ? IC_D_FLOYD : strstr(op, "ordered") ? IC_D_ORDERED
                                                                            : IC_D_NONE;
        if (ic_quantize(&ix, im, &q))
            return -1;
        {
            size_t cap = ima_mul((size_t)ix.w, (size_t)ix.h) + 4096;
            out = (char*)ima_malloc(cap);
            n = ic_sixel(out, cap, &ix, tracked_alloc);
            if (n > 0 && (size_t)n > cap) {
                free(out);
                out = (char*)ima_malloc((size_t)n);
                n = ic_sixel(out, (size_t)n, &ix, tracked_alloc);
            }
        }
        ic_indexed_free(&ix, tracked_alloc);
    } else if (!strncmp(op, "cells", 5)) {
        ic_cells_t o;
        memset(&o, 0, sizeof o);
        o.mode = !strcmp(op, "cells-half") ? IC_C_HALF : !strcmp(op, "cells-quad") ? IC_C_QUAD
                                                                                   : IC_C_BRAILLE;
        o.profile.depth = ANSI_DEPTH_TRUE;
        o.cols = (long)im->w * im->h > 1048576 ? 1000 : 0;
        n = ic_cells(NULL, 0, im, &o, tracked_alloc);
        if (n > 0) {
            out = (char*)ima_malloc((size_t)n);
            n = ic_cells(out, (size_t)n, im, &o, tracked_alloc);
        }
    } else if (!strcmp(op, "kitty")) {
        ic_ksend_t s;
        memset(&s, 0, sizeof s);
        s.action = IC_KA_DISPLAY;
        s.format = IC_FMT_RGBA;
        s.medium = IC_KM_DIRECT;
        s.width = im->w;
        s.height = im->h;
        n = ic_kitty_send(NULL, 0, &s, im->px, (size_t)im->w * (size_t)im->h * 4);
        if (n > 0) {
            out = (char*)ima_malloc((size_t)n);
            n = ic_kitty_send(out, (size_t)n, &s, im->px, (size_t)im->w * (size_t)im->h * 4);
        }
    } else if (!strcmp(op, "iterm2")) {
        ic_iterm_t o;
        memset(&o, 0, sizeof o);
        n = ic_iterm(NULL, 0, &o, png, pn);
        if (n > 0) {
            out = (char*)ima_malloc((size_t)n);
            n = ic_iterm(out, (size_t)n, &o, png, pn);
        }
    } else
        return -2;
    if (keep)
        *keep = out;
    else
        free(out);
    return (long)n;
}

static int cmd_sweep(const char* op, long npx)
{
    int w, h, reps, r;
    uint8_t *px, *png = NULL;
    ic_img_t im;
    size_t pn = 0;
    double best = 1e30, t0, t1, total = 0;
    long outn = 0;
    dims_of(npx, &w, &h);
    px = photo(w, h);
    im.px = px;
    im.w = w;
    im.h = h;
    im.channels = 4;
    im.stride = 0;
    if (!strcmp(op, "iterm2")) {
        pn = (size_t)w * (size_t)h / 2 + 33;
        png = mk_png(pn);
    }
    outn = run_op(op, &im, png, pn, NULL);
    if (outn < 0) {
        printf("%s N=%ld failed %ld\n", op, npx, outn);
        return 1;
    }
    peak = 0;
    {
        long burst = 1, k;
        t0 = now();
        outn = run_op(op, &im, png, pn, NULL);
        t1 = now();
        while ((double)burst * (t1 - t0) < 50e-6 && burst < (1L << 20))
            burst *= 2;
        for (reps = 0; reps < 200 && total < 0.3; reps++) {
            t0 = now();
            for (k = 0; k < burst; k++)
                outn = run_op(op, &im, png, pn, NULL);
            t1 = now();
            total += t1 - t0;
            if ((t1 - t0) / (double)burst < best)
                best = (t1 - t0) / (double)burst;
            if (reps >= 2 && total > 0.3)
                break;
        }
    }
    r = reps;
    printf("%-18s N=%-9ld %dx%-5d %10.2f us  %9.1f Mpx/s  out %11ld B (%6.2f B/px)  lib-peak %11zu B (%6.2f B/px)  rss %8.1f MB  reps %d\n", op, npx, w, h, best * 1e6, (double)w * h / best / 1e6, outn,
        (double)outn / ((double)w * h), peak, (double)peak / ((double)w * h), rss_mb(), r);
    free(px);
    free(png);
    return 0;
}

static int cmd_growth(const char* op)
{
    int w, h, k;
    uint8_t *px, *png = NULL;
    ic_img_t im;
    size_t pn = 0;
    dims_of(1048576, &w, &h);
    px = photo(w, h);
    im.px = px;
    im.w = w;
    im.h = h;
    im.channels = 4;
    im.stride = 0;
    if (!strcmp(op, "iterm2")) {
        pn = (size_t)w * (size_t)h / 2 + 33;
        png = mk_png(pn);
    }
    printf("%-18s growth 1M px:", op);
    for (k = 1; k <= 40; k++) {
        if (run_op(op, &im, png, pn, NULL) < 0) {
            printf(" failed\n");
            return 1;
        }
        if (k == 1 || k == 2 || k == 5 || k == 10 || k == 20 || k == 40)
            printf("  call %d: %.1f MB", k, rss_mb());
    }
    printf("  live-after %zu B\n", live);
    free(px);
    free(png);
    return 0;
}

static int cmd_floor(long npx)
{
    int w, h, rep, x, y;
    uint8_t *px, *dst, *idx;
    char* b64;
    size_t n;
    double t0, best_cp = 1e30, best_sum = 1e30, best_b64 = 1e30, best_nbd = 1e30, best_naive = 1e30, best_ours = 1e30;
    uint64_t sum = 0;
    ic_img_t im;
    ic_quant_t q;
    ic_indexed_t ix;
    dims_of(npx, &w, &h);
    n = (size_t)w * (size_t)h * 4;
    px = photo(w, h);
    dst = (uint8_t*)ima_malloc(n);
    b64 = (char*)ima_malloc(n / 3 * 4 + 16);
    idx = (uint8_t*)ima_malloc((size_t)w * (size_t)h);
    simd_init();
    im.px = px;
    im.w = w;
    im.h = h;
    im.channels = 4;
    im.stride = 0;
    memset(&q, 0, sizeof q);
    q.alloc = tracked_alloc;
    if (ic_quantize(&ix, &im, &q))
        return 1;
    for (rep = 0; rep < 5; rep++) {
        size_t i;
        long R = (long)(((size_t)64 << 20) / n) + 1, k;
        double a;
        t0 = now();
        for (k = 0; k < R; k++) {
            memcpy(dst, px, n);
            __asm__ volatile("" : : "r"(dst) : "memory");
        }
        a = (now() - t0) / (double)R;
        if (a < best_cp)
            best_cp = a;
        t0 = now();
        for (k = 0; k < R; k++)
            for (i = 0; i < n; i += 8)
                sum += *(const uint64_t*)(px + i);
        a = (now() - t0) / (double)R;
        if (a < best_sum)
            best_sum = a;
        t0 = now();
        for (k = 0; k < R; k++) {
            dyn_codec_base64_encode(px, n, b64);
            __asm__ volatile("" : : "r"(b64) : "memory");
        }
        a = (now() - t0) / (double)R;
        if (a < best_b64)
            best_b64 = a;
        t0 = now();
        if (npx <= 1048576)
            for (y = 0; y < (h + 5) / 6; y++) {
                int c, cnt = 0;
                size_t emitted = 0;
                for (c = 0; c < ix.ncol; c++) {
                    int any = 0;
                    for (x = 0; x < w; x++) {
                        int r;
                        unsigned bits = 0;
                        for (r = 0; r < 6 && y * 6 + r < h; r++)
                            if (ix.idx[(size_t)(y * 6 + r) * (size_t)w + (size_t)x] == c)
                                bits |= 1u << r;
                        if (bits) {
                            any = 1;
                            emitted++;
                        }
                        dst[x & 1023] = (uint8_t)bits;
                    }
                    cnt += any;
                }
                sum += (uint64_t)cnt + emitted;
            }
        a = now() - t0;
        if (a < best_nbd)
            best_nbd = a;
        t0 = now();
        {
            ic_indexed_t twin;
            if (!ic_quantize(&twin, &im, &q))
                ic_indexed_free(&twin, tracked_alloc);
        }
        a = now() - t0;
        if (a < best_ours)
            best_ours = a;
        t0 = now();
        {
            size_t i2;
            for (i2 = 0; npx <= 1048576 && i2 < (size_t)w * (size_t)h; i2++) {
                const uint8_t* p = px + i2 * 4;
                int c, bd = 1 << 30, bi = 0;
                for (c = 0; c < ix.ncol; c++) {
                    int dr = p[0] - ix.pal[c][0], dg = p[1] - ix.pal[c][1], db = p[2] - ix.pal[c][2], d = dr * dr + dg * dg + db * db;
                    if (d < bd) {
                        bd = d;
                        bi = c;
                    }
                }
                idx[i2] = (uint8_t)bi;
            }
        }
        sum += idx[(size_t)w * (size_t)h / 3];
        a = now() - t0;
        if (a < best_naive)
            best_naive = a;
    }
    if (npx > 1048576)
        best_nbd = best_naive = 0;
    printf("floor N=%-9ld %dx%-5d memcpy %9.2f us (%6.2f GB/s)  read-sum %9.2f us  base64 %9.2f us (%6.2f GB/s in)  quantise ours %9.3f ms  naive-map-only %9.3f ms  sixel-emit-model %9.3f ms  (sum %llu)\n", npx, w, h,
        best_cp * 1e6, (double)n / best_cp / 1e9, best_sum * 1e6, best_b64 * 1e6, (double)n / best_b64 / 1e9, best_ours * 1e3, best_naive * 1e3, best_nbd * 1e3, (unsigned long long)(sum & 0xff));
    ic_indexed_free(&ix, tracked_alloc);
    free(px);
    free(dst);
    free(b64);
    free(idx);
    return 0;
}

int main(int argc, char** argv)
{
    simd_init();
    if (argc >= 4 && !strcmp(argv[1], "sweep"))
        return cmd_sweep(argv[2], atol(argv[3]));
    if (argc >= 3 && !strcmp(argv[1], "growth"))
        return cmd_growth(argv[2]);
    if (argc >= 3 && !strcmp(argv[1], "floor"))
        return cmd_floor(atol(argv[2]));
    fprintf(stderr, "usage: bench_image_core sweep OP N | growth OP | floor N\n");
    return 2;
}
