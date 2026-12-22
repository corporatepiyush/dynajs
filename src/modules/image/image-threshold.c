#include "image-view.h"
#include "image-kernels.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_IMAGE)

#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifndef countof
#define countof(x) (sizeof(x) / sizeof((x)[0]))
#endif

static void th_tables(double* s1, double* s2, const uint8_t* src, size_t w, size_t h)
{
    size_t x, y, st = w + 1;

    for (x = 0; x < st; x++)
        s1[x] = s2[x] = 0.0;
    for (y = 0; y < h; y++) {
        const uint8_t* srow = src + y * w;
        const double* p1 = s1 + y * st;
        const double* p2 = s2 + y * st;
        double* d1 = s1 + (y + 1) * st;
        double* d2 = s2 + (y + 1) * st;
        double r1 = 0.0, r2 = 0.0;

        d1[0] = d2[0] = 0.0;
        for (x = 0; x < w; x++) {
            double v = (double)srow[x];

            r1 += v;
            r2 += v * v;
            d1[x + 1] = p1[x + 1] + r1;
            d2[x + 1] = p2[x + 1] + r2;
        }
    }
}

static double th_box(const double* p, size_t st, size_t x0, size_t y0, size_t x1, size_t y1)
{
    return p[(y1 + 1) * st + x1 + 1] - p[y0 * st + x1 + 1] - p[(y1 + 1) * st + x0] + p[y0 * st + x0];
}

static void th_adaptive_run(uint8_t* out, const uint8_t* src, size_t w, size_t h, size_t r, double param, int sauvola, double* s1)
{
    size_t x, y, st = w + 1;
    double* s2 = s1 + (w + 1) * (h + 1);

    th_tables(s1, s2, src, w, h);
    for (y = 0; y < h; y++) {
        size_t y0 = y > r ? y - r : 0, y1 = y + r < h ? y + r : h - 1;
        const uint8_t* srow = src + y * w;
        uint8_t* orow = out + y * w;

        if (sauvola) {
            for (x = 0; x < w; x++) {
                size_t x0 = x > r ? x - r : 0, x1 = x + r < w ? x + r : w - 1;
                double n = (double)(x1 - x0 + 1) * (double)(y1 - y0 + 1), sum = th_box(s1, st, x0, y0, x1, y1), v = (double)srow[x];
                double mean = sum / n, var = th_box(s2, st, x0, y0, x1, y1) / n - mean * mean, sd = sqrt(var > 0.0 ? var : 0.0);

                orow[x] = v > mean * (1.0 + param * (sd / 128.0 - 1.0)) ? 255 : 0;
            }
        } else {
            for (x = 0; x < w; x++) {
                size_t x0 = x > r ? x - r : 0, x1 = x + r < w ? x + r : w - 1;
                double n = (double)(x1 - x0 + 1) * (double)(y1 - y0 + 1), sum = th_box(s1, st, x0, y0, x1, y1), v = (double)srow[x];

                orow[x] = v * n > sum - param * n ? 255 : 0;
            }
        }
    }
}

static JSValue js_th_adaptive(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    size_t w, h, r;
    double param, *s1;
    IvView o, s;
    const char* mname;
    int sauvola;

    (void)this_val;
    if (argc != 7)
        return JS_ThrowTypeError(ctx, "adaptiveThreshold: expected (out, src, width, height, radius, param, method)");
    if (iv_int(ctx, argv[2], "adaptiveThreshold", "width", 1, IV_MAX_DIM, &w) || iv_int(ctx, argv[3], "adaptiveThreshold", "height", 1, IV_MAX_DIM, &h)
        || iv_int(ctx, argv[4], "adaptiveThreshold", "radius", 0, 1023, &r) || iv_num(ctx, argv[5], "adaptiveThreshold", "param", -1e6, 1e6, &param))
        return JS_EXCEPTION;
    if (!JS_IsString(argv[6]))
        return JS_ThrowTypeError(ctx, "adaptiveThreshold: method must be \"mean\" or \"sauvola\"");
    mname = JS_ToCString(ctx, argv[6]);
    if (!mname)
        return JS_EXCEPTION;
    sauvola = strcmp(mname, "sauvola") == 0;
    if (!sauvola && strcmp(mname, "mean") != 0) {
        JS_FreeCString(ctx, mname);
        return JS_ThrowRangeError(ctx, "adaptiveThreshold: method must be \"mean\" or \"sauvola\"");
    }
    JS_FreeCString(ctx, mname);
    o = iv_view_w(ctx, argv[0], "adaptiveThreshold", "out", IV_U8);
    if (!o.kind)
        return JS_EXCEPTION;
    s = iv_view(ctx, argv[1], "adaptiveThreshold", "src", IV_U8);
    if (!s.kind)
        return JS_EXCEPTION;
    if (w == 0 || h == 0 || w > 0x7fffffffu || h > 0x7fffffffu || iv_dims_overflow(w, h) || s.n != w * h || o.n != w * h)
        return JS_ThrowRangeError(ctx, "adaptiveThreshold: out and src must each hold width * height elements");
    if (iv_overlap(&o, &s))
        return JS_ThrowRangeError(ctx, "adaptiveThreshold: out and src must not overlap");
    if (w == 0 || h == 0 || iv_dims_overflow(w + 1, h + 1) || iv_dims_overflow((w + 1) * (h + 1), 2 * sizeof(double)))
        return JS_ThrowRangeError(ctx, "adaptiveThreshold: the image is too large");
    {
        int live = iv_should_offload();
        IvLocks lk;

        s1 = malloc(2 * (w + 1) * (h + 1) * sizeof(double));
        if (!s1)
            return JS_ThrowOutOfMemory(ctx);
        iv_locks_init(&lk);
        if (iv_lock_out(ctx, live, &o, &lk) || iv_lock_in(ctx, live, &s, &lk)) {
            iv_locks_unlock(ctx, &lk);
            free(s1);
            return JS_EXCEPTION;
        }
        (void)DYN_OFFLOAD_CPU_IF(live, (th_adaptive_run(o.base, s.base, w, h, r, param, sauvola, s1), 0));
        iv_locks_unlock(ctx, &lk);
        free(s1);
    }
    return JS_DupValue(ctx, argv[0]);
}

static void th_equalize(uint8_t* lut, const uint32_t* hist)
{
    uint64_t total = 0, cdf = 0, first = 0, den;
    int i, f = -1;

    for (i = 0; i < 256; i++) {
        total += hist[i];
        if (f < 0 && hist[i]) {
            f = i;
            first = hist[i];
        }
    }
    if (f < 0 || total == first) {
        for (i = 0; i < 256; i++)
            lut[i] = (uint8_t)i;
        return;
    }
    den = total - first;
    for (i = 0; i < 256; i++) {
        cdf += hist[i];
        lut[i] = i < f ? 0 : (uint8_t)(((cdf - first) * 255 + den / 2) / den);
    }
}

static JSValue js_th_equalize(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    IvView l, h;

    (void)this_val;
    if (argc != 2)
        return JS_ThrowTypeError(ctx, "equalizeHistLut: expected (lut, hist)");
    l = iv_view_w(ctx, argv[0], "equalizeHistLut", "lut", IV_U8);
    if (!l.kind)
        return JS_EXCEPTION;
    h = iv_view(ctx, argv[1], "equalizeHistLut", "hist", IV_U32);
    if (!h.kind)
        return JS_EXCEPTION;
    if (l.n != 256 || h.n != 256)
        return JS_ThrowRangeError(ctx, "equalizeHistLut: lut and hist must hold 256 entries");
    th_equalize(l.base, (const uint32_t*)h.ptr);
    return JS_DupValue(ctx, argv[0]);
}

static void th_clip(uint32_t* hist, uint64_t limit)
{
    uint64_t excess = 0;
    int i;

    for (i = 0; i < 256; i++)
        if (hist[i] > limit) {
            excess += hist[i] - limit;
            hist[i] = (uint32_t)limit;
        }
    for (i = 0; i < 256; i++)
        hist[i] += (uint32_t)(excess / 256 + ((uint64_t)i < excess % 256 ? 1 : 0));
}

static void th_clahe_run(uint8_t* out, const uint8_t* src, size_t w, size_t h, size_t tcols, size_t trows, double clip, uint8_t* luts, size_t* tcol)
{
    size_t x, y, t, cells = tcols * trows;
    uint32_t* hist = (uint32_t*)(void*)(luts + cells * 256);
    double inv_tw = (double)tcols / (double)w, inv_th = (double)trows / (double)h;

    for (x = 0; x < w; x++)
        tcol[x] = x * tcols / w;
    memset(hist, 0, cells * 256 * sizeof(uint32_t));
    for (y = 0; y < h; y++) {
        const uint8_t* srow = src + y * w;
        uint32_t* trow = hist + (y * trows / h) * tcols * 256;

        for (x = 0; x < w; x++)
            trow[tcol[x] * 256 + srow[x]]++;
    }
    for (t = 0; t < cells; t++) {
        uint32_t* hrow = hist + t * 256;
        uint64_t area = 0;
        double lim;
        int i;

        for (i = 0; i < 256; i++)
            area += hrow[i];
        lim = floor(clip * (double)area / 256.0);
        th_clip(hrow, lim < 1.0 ? 1 : (uint64_t)lim);
        th_equalize(luts + t * 256, hrow);
    }
    for (y = 0; y < h; y++) {
        double fy = ((double)y + 0.5) * inv_th - 0.5;
        size_t y0, y1;
        double wy;

        fy = fy < 0.0 ? 0.0 : (fy > (double)(trows - 1) ? (double)(trows - 1) : fy);
        y0 = (size_t)fy;
        y1 = y0 + 1 < trows ? y0 + 1 : trows - 1;
        wy = fy - (double)y0;
        for (x = 0; x < w; x++) {
            double fx = ((double)x + 0.5) * inv_tw - 0.5, wx, a, b, c, d, top, bot, r;
            size_t x0, x1, v = src[y * w + x];

            fx = fx < 0.0 ? 0.0 : (fx > (double)(tcols - 1) ? (double)(tcols - 1) : fx);
            x0 = (size_t)fx;
            x1 = x0 + 1 < tcols ? x0 + 1 : tcols - 1;
            wx = fx - (double)x0;
            a = luts[(y0 * tcols + x0) * 256 + v];
            b = luts[(y0 * tcols + x1) * 256 + v];
            c = luts[(y1 * tcols + x0) * 256 + v];
            d = luts[(y1 * tcols + x1) * 256 + v];
            top = a + (b - a) * wx;
            bot = c + (d - c) * wx;
            r = floor((top + (bot - top) * wy) + 0.5);
            out[y * w + x] = (uint8_t)(r < 0.0 ? 0.0 : (r > 255.0 ? 255.0 : r));
        }
    }
}

static JSValue js_th_clahe(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    size_t w, h, tcols, trows, cells;
    double clip;
    IvView o, s;
    uint8_t* luts;
    size_t* tcol;

    (void)this_val;
    if (argc != 7)
        return JS_ThrowTypeError(ctx, "clahe: expected (out, src, width, height, tileCols, tileRows, clipLimit)");
    if (iv_int(ctx, argv[2], "clahe", "width", 1, IV_MAX_DIM, &w) || iv_int(ctx, argv[3], "clahe", "height", 1, IV_MAX_DIM, &h)
        || iv_int(ctx, argv[4], "clahe", "tileCols", 1, 64, &tcols) || iv_int(ctx, argv[5], "clahe", "tileRows", 1, 64, &trows)
        || iv_num(ctx, argv[6], "clahe", "clipLimit", 1, 1000, &clip))
        return JS_EXCEPTION;
    o = iv_view_w(ctx, argv[0], "clahe", "out", IV_U8);
    if (!o.kind)
        return JS_EXCEPTION;
    s = iv_view(ctx, argv[1], "clahe", "src", IV_U8);
    if (!s.kind)
        return JS_EXCEPTION;
    if (w == 0 || h == 0 || w > 0x7fffffffu || h > 0x7fffffffu || iv_dims_overflow(w, h) || s.n != w * h || o.n != w * h)
        return JS_ThrowRangeError(ctx, "clahe: out and src must each hold width * height elements");
    if (tcols > w || trows > h)
        return JS_ThrowRangeError(ctx, "clahe: there must be at least one pixel per tile");
    if (iv_overlap(&o, &s))
        return JS_ThrowRangeError(ctx, "clahe: out and src must not overlap");
    cells = tcols * trows;
    {
        int live = iv_should_offload();
        IvLocks lk;

        luts = malloc(cells * 256 + cells * 256 * sizeof(uint32_t));
        tcol = malloc(w * sizeof(size_t));
        if (!luts || !tcol) {
            free(luts);
            free(tcol);
            return JS_ThrowOutOfMemory(ctx);
        }
        iv_locks_init(&lk);
        if (iv_lock_out(ctx, live, &o, &lk) || iv_lock_in(ctx, live, &s, &lk)) {
            iv_locks_unlock(ctx, &lk);
            free(luts);
            free(tcol);
            return JS_EXCEPTION;
        }
        (void)DYN_OFFLOAD_CPU_IF(live, (th_clahe_run(o.base, s.base, w, h, tcols, trows, clip, luts, tcol), 0));
        iv_locks_unlock(ctx, &lk);
        free(luts);
        free(tcol);
    }
    return JS_DupValue(ctx, argv[0]);
}

static JSValue js_th_adaptive_async(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) { return dyn_fiber_call(ctx, js_th_adaptive, this_val, argc, argv); }
static JSValue js_th_clahe_async(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) { return dyn_fiber_call(ctx, js_th_clahe, this_val, argc, argv); }

const JSCFunctionListEntry image_threshold_funcs[] = {
    JS_CFUNC_DEF("adaptiveThreshold", 7, js_th_adaptive_async),
    JS_CFUNC_DEF("equalizeHistLut", 2, js_th_equalize),
    JS_CFUNC_DEF("clahe", 7, js_th_clahe_async),
};

const int image_threshold_funcs_n = (int)countof(image_threshold_funcs);

#endif
