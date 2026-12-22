#include "image-view.h"
#include "image-kernels.h"
#include "core/dyn-sat.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_IMAGE)

#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifndef countof
#define countof(x) (sizeof(x) / sizeof((x)[0]))
#endif

static double wp_px(const IvView* s, size_t i)
{
    return s->kind == IV_U8 ? (double)s->base[i] : (double)((const float*)s->ptr)[i];
}

static void wp_store(IvView* o, size_t i, double v)
{
    if (o->kind == IV_U8) {
        double r = floor(v + 0.5);

        o->base[i] = (uint8_t)(r < 0.0 ? 0.0 : (r > 255.0 ? 255.0 : r));
    } else {
        ((float*)o->ptr)[i] = (float)v;
    }
}

static int wp_sample(const IvView* s, size_t sw, size_t sh, double sx, double sy, double* out)
{
    size_t x0, y0, x1, y1;
    double wx, wy, a, b, c, d;

    if (!(sx >= 0.0 && sx <= (double)(sw - 1) && sy >= 0.0 && sy <= (double)(sh - 1)))
        return 0;
    x0 = (size_t)sx;
    y0 = (size_t)sy;
    x1 = x0 + 1 < sw ? x0 + 1 : sw - 1;
    y1 = y0 + 1 < sh ? y0 + 1 : sh - 1;
    wx = sx - (double)x0;
    wy = sy - (double)y0;
    a = wp_px(s, y0 * sw + x0);
    b = wp_px(s, y0 * sw + x1);
    c = wp_px(s, y1 * sw + x0);
    d = wp_px(s, y1 * sw + x1);
    *out = (a * (1.0 - wx) + b * wx) * (1.0 - wy) + (c * (1.0 - wx) + d * wx) * wy;
    return 1;
}

static int wp_check(JSContext* ctx, const char* fn, JSValueConst vo, JSValueConst vs, size_t sw, size_t sh, size_t dw, size_t dh, IvView* o, IvView* s)
{
    *s = iv_view(ctx, vs, fn, "src", IV_U8 | IV_F32);
    if (!s->kind)
        return -1;
    *o = iv_view_w(ctx, vo, fn, "out", s->kind);
    if (!o->kind)
        return -1;
    if (iv_dims_overflow(sw, sh) || iv_dims_overflow(dw, dh) || s->n != sw * sh || o->n != dw * dh) {
        JS_ThrowRangeError(ctx, "%s: src and out must hold srcWidth * srcHeight and dstWidth * dstHeight elements", fn);
        return -1;
    }
    if (iv_overlap(o, s)) {
        JS_ThrowRangeError(ctx, "%s: out and src must not overlap", fn);
        return -1;
    }
    return 0;
}

static void wp_perspective_run(IvView* o, const IvView* s, size_t sw, size_t sh, size_t dw, size_t dh, const double m[9], double fill)
{
    size_t x, y;

    for (y = 0; y < dh; y++)
        for (x = 0; x < dw; x++) {
            double u = m[0] * (double)x + m[1] * (double)y + m[2], v = m[3] * (double)x + m[4] * (double)y + m[5], q = m[6] * (double)x + m[7] * (double)y + m[8], val;

            if (q != 0.0 && wp_sample(s, sw, sh, u / q, v / q, &val))
                wp_store(o, y * dw + x, val);
            else
                wp_store(o, y * dw + x, fill);
        }
}

static JSValue js_wp_perspective(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    size_t sw, sh, dw, dh;
    double fill = 0.0, m[9];
    IvView o, s, mv;

    (void)this_val;
    if (argc < 7 || argc > 8)
        return JS_ThrowTypeError(ctx, "warpPerspective: expected (out, src, srcWidth, srcHeight, dstWidth, dstHeight, matrix[, fill])");
    if (iv_int(ctx, argv[2], "warpPerspective", "srcWidth", 1, IV_MAX_DIM, &sw) || iv_int(ctx, argv[3], "warpPerspective", "srcHeight", 1, IV_MAX_DIM, &sh)
        || iv_int(ctx, argv[4], "warpPerspective", "dstWidth", 1, IV_MAX_DIM, &dw) || iv_int(ctx, argv[5], "warpPerspective", "dstHeight", 1, IV_MAX_DIM, &dh))
        return JS_EXCEPTION;
    if (argc > 7 && !JS_IsUndefined(argv[7]) && iv_num(ctx, argv[7], "warpPerspective", "fill", -1e30, 1e30, &fill))
        return JS_EXCEPTION;
    mv = iv_view(ctx, argv[6], "warpPerspective", "matrix", IV_F64);
    if (!mv.kind)
        return JS_EXCEPTION;
    if (mv.n != 9)
        return JS_ThrowRangeError(ctx, "warpPerspective: matrix must hold 9 elements");
    memcpy(m, mv.ptr, sizeof m);
    if (wp_check(ctx, "warpPerspective", argv[0], argv[1], sw, sh, dw, dh, &o, &s))
        return JS_EXCEPTION;
    if (iv_overlap(&o, &mv))
        return JS_ThrowRangeError(ctx, "warpPerspective: out must not overlap matrix");
    {
        int live = iv_should_offload();
        IvLocks lk;

        iv_locks_init(&lk);
        if (iv_lock_out(ctx, live, &o, &lk) || iv_lock_in(ctx, live, &s, &lk)) {
            iv_locks_unlock(ctx, &lk);
            return JS_EXCEPTION;
        }
        (void)DYN_OFFLOAD_CPU_IF(live, (wp_perspective_run(&o, &s, sw, sh, dw, dh, m, fill), 0));
        iv_locks_unlock(ctx, &lk);
    }
    return JS_DupValue(ctx, argv[0]);
}

static void wp_remap_run(IvView* o, const IvView* s, size_t sw, size_t sh, const float* mx, const float* my, double fill)
{
    size_t i;

    for (i = 0; i < o->n; i++) {
        double val;

        if (wp_sample(s, sw, sh, (double)mx[i], (double)my[i], &val))
            wp_store(o, i, val);
        else
            wp_store(o, i, fill);
    }
}

static JSValue js_wp_remap(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    size_t sw, sh, dw, dh;
    double fill = 0.0;
    IvView o, s, mx, my;

    (void)this_val;
    if (argc < 8 || argc > 9)
        return JS_ThrowTypeError(ctx, "remap: expected (out, src, srcWidth, srcHeight, dstWidth, dstHeight, mapX, mapY[, fill])");
    if (iv_int(ctx, argv[2], "remap", "srcWidth", 1, IV_MAX_DIM, &sw) || iv_int(ctx, argv[3], "remap", "srcHeight", 1, IV_MAX_DIM, &sh)
        || iv_int(ctx, argv[4], "remap", "dstWidth", 1, IV_MAX_DIM, &dw) || iv_int(ctx, argv[5], "remap", "dstHeight", 1, IV_MAX_DIM, &dh))
        return JS_EXCEPTION;
    if (argc > 8 && !JS_IsUndefined(argv[8]) && iv_num(ctx, argv[8], "remap", "fill", -1e30, 1e30, &fill))
        return JS_EXCEPTION;
    mx = iv_view(ctx, argv[6], "remap", "mapX", IV_F32);
    if (!mx.kind)
        return JS_EXCEPTION;
    my = iv_view(ctx, argv[7], "remap", "mapY", IV_F32);
    if (!my.kind)
        return JS_EXCEPTION;
    if (wp_check(ctx, "remap", argv[0], argv[1], sw, sh, dw, dh, &o, &s))
        return JS_EXCEPTION;
    if (mx.n != o.n || my.n != o.n)
        return JS_ThrowRangeError(ctx, "remap: mapX and mapY must hold dstWidth * dstHeight elements");
    if (iv_overlap(&o, &mx) || iv_overlap(&o, &my))
        return JS_ThrowRangeError(ctx, "remap: out must not overlap a map");
    {
        int live = iv_should_offload();
        IvLocks lk;

        iv_locks_init(&lk);
        if (iv_lock_out(ctx, live, &o, &lk) || iv_lock_in(ctx, live, &s, &lk) || iv_lock_in(ctx, live, &mx, &lk) || iv_lock_in(ctx, live, &my, &lk)) {
            iv_locks_unlock(ctx, &lk);
            return JS_EXCEPTION;
        }
        (void)DYN_OFFLOAD_CPU_IF(live, (wp_remap_run(&o, &s, sw, sh, (const float*)mx.ptr, (const float*)my.ptr, fill), 0));
        iv_locks_unlock(ctx, &lk);
    }
    return JS_DupValue(ctx, argv[0]);
}

static void wp_pyrdown_run(IvView* o, const IvView* s, size_t w, size_t h, size_t ow, size_t oh)
{
    static const unsigned k5[5] = { 1, 4, 6, 4, 1 };
    size_t x, y;

    if (s->kind == IV_U8) {
        const uint8_t* sp = s->base;
        uint8_t* op = o->base;

        for (y = 0; y < oh; y++) {
            uint8_t* orow = op + y * ow;
            for (x = 0; x < ow; x++) {
                uint64_t isum = 0;
                int j, i;

                for (j = 0; j < 5; j++) {
                    const uint8_t* row = sp + iv_cl((int64_t)(2 * y) + j - 2, h) * w;

                    for (i = 0; i < 5; i++)
                        isum += (uint64_t)k5[j] * k5[i] * row[iv_cl((int64_t)(2 * x) + i - 2, w)];
                }
                orow[x] = (uint8_t)((isum + 128) >> 8);
            }
        }
    } else {
        const float* sp = (const float*)s->ptr;
        float* op = (float*)o->ptr;

        for (y = 0; y < oh; y++) {
            float* orow = op + y * ow;
            for (x = 0; x < ow; x++) {
                double fsum = 0.0;
                int j, i;

                for (j = 0; j < 5; j++) {
                    const float* row = sp + iv_cl((int64_t)(2 * y) + j - 2, h) * w;

                    for (i = 0; i < 5; i++)
                        fsum += (double)(k5[j] * k5[i]) * (double)row[iv_cl((int64_t)(2 * x) + i - 2, w)];
                }
                orow[x] = (float)(fsum / 256.0);
            }
        }
    }
}

static JSValue js_wp_pyrdown(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    size_t w, h, ow, oh;
    IvView o, s;

    (void)this_val;
    if (argc != 4)
        return JS_ThrowTypeError(ctx, "pyrDown: expected (out, src, width, height)");
    if (iv_int(ctx, argv[2], "pyrDown", "width", 1, IV_MAX_DIM, &w) || iv_int(ctx, argv[3], "pyrDown", "height", 1, IV_MAX_DIM, &h))
        return JS_EXCEPTION;
    ow = (w + 1) / 2;
    oh = (h + 1) / 2;
    if (wp_check(ctx, "pyrDown", argv[0], argv[1], w, h, ow, oh, &o, &s))
        return JS_EXCEPTION;
    {
        int live = iv_should_offload();
        IvLocks lk;

        iv_locks_init(&lk);
        if (iv_lock_out(ctx, live, &o, &lk) || iv_lock_in(ctx, live, &s, &lk)) {
            iv_locks_unlock(ctx, &lk);
            return JS_EXCEPTION;
        }
        (void)DYN_OFFLOAD_CPU_IF(live, (wp_pyrdown_run(&o, &s, w, h, ow, oh), 0));
        iv_locks_unlock(ctx, &lk);
    }
    return JS_DupValue(ctx, argv[0]);
}

static int wp_bilateral_run(JSContext* ctx, int live, uint8_t* out, const uint8_t* src, size_t w, size_t h, size_t r, double ss, double sc, double* ws)
{
    size_t x, y, side = 2 * r + 1;
    double wc[256], inv_2ss2 = 1.0 / (2.0 * ss * ss);
    uint64_t tick = 0, ops_per_row = (uint64_t)w * (uint64_t)side * (uint64_t)side;
    int d;

    for (y = 0; y < side; y++) {
        double* wrow = ws + y * side;
        double dy = (double)y - (double)r;
        double dy2 = dy * dy;
        for (x = 0; x < side; x++) {
            double dx = (double)x - (double)r;

            wrow[x] = exp(-(dx * dx + dy2) * inv_2ss2);
        }
    }
    for (d = 0; d < 256; d++)
        wc[d] = exp(-((double)d * (double)d) / (2.0 * sc * sc));
    for (y = 0; y < h; y++) {
        if ((tick += ops_per_row) >= 262144u) {
            tick = 0;
            if (iv_stop_poll(ctx, live))
                return -1;
        }
        for (x = 0; x < w; x++) {
            size_t y0 = y > r ? y - r : 0, y1 = y + r < h ? y + r : h - 1, x0 = x > r ? x - r : 0, x1 = x + r < w ? x + r : w - 1, j, i;
            int c = src[y * w + x];
            double num = 0.0, den = 0.0;

            for (j = y0; j <= y1; j++)
                for (i = x0; i <= x1; i++) {
                    int v = src[j * w + i];
                    double wgt = ws[(j + r - y) * side + (i + r - x)] * wc[v > c ? v - c : c - v];

                    num += wgt * (double)v;
                    den += wgt;
                }
            out[y * w + x] = (uint8_t)floor(num / den + 0.5);
        }
    }
    return 0;
}

static JSValue js_wp_bilateral(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    size_t w, h, r, side;
    double ss, sc, *ws;
    IvView o, s;

    (void)this_val;
    if (argc != 7)
        return JS_ThrowTypeError(ctx, "bilateralFilter: expected (out, src, width, height, radius, sigmaSpace, sigmaColor)");
    if (iv_int(ctx, argv[2], "bilateralFilter", "width", 1, IV_MAX_DIM, &w) || iv_int(ctx, argv[3], "bilateralFilter", "height", 1, IV_MAX_DIM, &h)
        || iv_int(ctx, argv[4], "bilateralFilter", "radius", 1, 15, &r) || iv_num(ctx, argv[5], "bilateralFilter", "sigmaSpace", 1e-6, 1e6, &ss)
        || iv_num(ctx, argv[6], "bilateralFilter", "sigmaColor", 1e-6, 1e6, &sc))
        return JS_EXCEPTION;
    o = iv_view_w(ctx, argv[0], "bilateralFilter", "out", IV_U8);
    if (!o.kind)
        return JS_EXCEPTION;
    s = iv_view(ctx, argv[1], "bilateralFilter", "src", IV_U8);
    if (!s.kind)
        return JS_EXCEPTION;
    if (w == 0 || h == 0 || w > 0x7fffffffu || h > 0x7fffffffu || iv_dims_overflow(w, h) || s.n != w * h || o.n != w * h)
        return JS_ThrowRangeError(ctx, "bilateralFilter: out and src must each hold width * height elements");
    if (iv_overlap(&o, &s))
        return JS_ThrowRangeError(ctx, "bilateralFilter: out and src must not overlap");
    side = 2 * r + 1;
    {
        int live = iv_should_offload(), rc;
        IvLocks lk;

        ws = calloc(dyn_sat_mul(side, side), sizeof(double));
        if (!ws)
            return JS_ThrowOutOfMemory(ctx);
        iv_locks_init(&lk);
        if (iv_lock_out(ctx, live, &o, &lk) || iv_lock_in(ctx, live, &s, &lk)) {
            iv_locks_unlock(ctx, &lk);
            free(ws);
            return JS_EXCEPTION;
        }
        rc = DYN_OFFLOAD_CPU_IF(live, wp_bilateral_run(ctx, live, o.base, s.base, w, h, r, ss, sc, ws));
        iv_locks_unlock(ctx, &lk);
        free(ws);
        if (rc)
            return iv_throw_cancelled(ctx);
    }
    return JS_DupValue(ctx, argv[0]);
}


static void wp_box_table(double* t, const double* v, size_t w, size_t h)
{
    size_t x, y, st = w + 1;

    for (x = 0; x < st; x++)
        t[x] = 0.0;
    for (y = 0; y < h; y++) {
        const double* vrow = v + y * w;
        const double* prow = t + y * st;
        double* drow = t + (y + 1) * st;
        double run = 0.0;

        drow[0] = 0.0;
        for (x = 0; x < w; x++) {
            run += vrow[x];
            drow[x + 1] = prow[x + 1] + run;
        }
    }
}

static double wp_box_mean(const double* t, size_t w, size_t h, size_t r, size_t x, size_t y)
{
    size_t st = w + 1, x0 = x > r ? x - r : 0, y0 = y > r ? y - r : 0, x1 = x + r < w ? x + r : w - 1, y1 = y + r < h ? y + r : h - 1;
    double sum = t[(y1 + 1) * st + x1 + 1] - t[y0 * st + x1 + 1] - t[(y1 + 1) * st + x0] + t[y0 * st + x0];

    return sum / ((double)(x1 - x0 + 1) * (double)(y1 - y0 + 1));
}

static void wp_means(double* out, double* t, const double* v, size_t w, size_t h, size_t r)
{
    size_t x, y;

    wp_box_table(t, v, w, h);
    for (y = 0; y < h; y++) {
        double* orow = out + y * w;
        for (x = 0; x < w; x++)
            orow[x] = wp_box_mean(t, w, h, r, x, y);
    }
}

static void wp_guided_run(float* out, const IvView* gd, const IvView* s, size_t w, size_t h, size_t r, double eps, double* buf)
{
    size_t n = w * h, i, tab = (w + 1) * (h + 1);
    double *t = buf, *g = t + tab, *p = g + n, *a = p + n, *b = a + n, *mi = b + n, *mp = mi + n, *mii = mp + n, *mip = mii + n;

    for (i = 0; i < n; i++) {
        g[i] = wp_px(gd, i);
        p[i] = wp_px(s, i);
    }
    wp_means(mi, t, g, w, h, r);
    wp_means(mp, t, p, w, h, r);
    for (i = 0; i < n; i++) {
        a[i] = g[i] * g[i];
        b[i] = g[i] * p[i];
    }
    wp_means(mii, t, a, w, h, r);
    wp_means(mip, t, b, w, h, r);
    for (i = 0; i < n; i++) {
        double var = mii[i] - mi[i] * mi[i], cov = mip[i] - mi[i] * mp[i];

        a[i] = var + eps > 0.0 ? cov / (var + eps) : 0.0;
        b[i] = mp[i] - a[i] * mi[i];
    }
    wp_means(mi, t, a, w, h, r);
    wp_means(mp, t, b, w, h, r);
    for (i = 0; i < n; i++)
        out[i] = (float)(mi[i] * g[i] + mp[i]);
}

static JSValue js_wp_guided(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    size_t w, h, r, n, tab;
    double eps, *buf;
    IvView o, gd, s;

    (void)this_val;
    if (argc != 7)
        return JS_ThrowTypeError(ctx, "guidedFilter: expected (out, guide, src, width, height, radius, eps)");
    if (iv_int(ctx, argv[3], "guidedFilter", "width", 1, IV_MAX_DIM, &w) || iv_int(ctx, argv[4], "guidedFilter", "height", 1, IV_MAX_DIM, &h)
        || iv_int(ctx, argv[5], "guidedFilter", "radius", 0, 1023, &r) || iv_num(ctx, argv[6], "guidedFilter", "eps", 0, 1e12, &eps))
        return JS_EXCEPTION;
    o = iv_view_w(ctx, argv[0], "guidedFilter", "out", IV_F32);
    if (!o.kind)
        return JS_EXCEPTION;
    gd = iv_view(ctx, argv[1], "guidedFilter", "guide", IV_U8 | IV_F32);
    if (!gd.kind)
        return JS_EXCEPTION;
    s = iv_view(ctx, argv[2], "guidedFilter", "src", IV_U8 | IV_F32);
    if (!s.kind)
        return JS_EXCEPTION;
    if (w == 0 || h == 0 || w > 0x7fffffffu || h > 0x7fffffffu || iv_dims_overflow(w, h) || gd.n != w * h || s.n != w * h || o.n != w * h)
        return JS_ThrowRangeError(ctx, "guidedFilter: out, guide and src must each hold width * height elements");
    if (iv_overlap(&o, &gd) || iv_overlap(&o, &s))
        return JS_ThrowRangeError(ctx, "guidedFilter: out must not overlap guide or src");
    n = w * h;
    if (n > 0x1fffffffu || iv_dims_overflow(w + 1, h + 1))
        return JS_ThrowRangeError(ctx, "guidedFilter: the image is too large");
    tab = (w + 1) * (h + 1);
    {
        int live = iv_should_offload();
        IvLocks lk;

        // One zeroed block: the box table plus eight image-sized double planes.
        buf = calloc(dyn_sat_mla(8, n, tab), sizeof(double));
        if (!buf)
            return JS_ThrowOutOfMemory(ctx);
        iv_locks_init(&lk);
        if (iv_lock_out(ctx, live, &o, &lk) || iv_lock_in(ctx, live, &gd, &lk) || iv_lock_in(ctx, live, &s, &lk)) {
            iv_locks_unlock(ctx, &lk);
            free(buf);
            return JS_EXCEPTION;
        }
        (void)DYN_OFFLOAD_CPU_IF(live, (wp_guided_run((float*)o.ptr, &gd, &s, w, h, r, eps, buf), 0));
        iv_locks_unlock(ctx, &lk);
        free(buf);
    }
    return JS_DupValue(ctx, argv[0]);
}

static JSValue js_wp_perspective_async(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) { return dyn_fiber_call(ctx, js_wp_perspective, this_val, argc, argv); }
static JSValue js_wp_remap_async(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) { return dyn_fiber_call(ctx, js_wp_remap, this_val, argc, argv); }
static JSValue js_wp_pyrdown_async(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) { return dyn_fiber_call(ctx, js_wp_pyrdown, this_val, argc, argv); }
static JSValue js_wp_bilateral_async(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) { return dyn_fiber_call(ctx, js_wp_bilateral, this_val, argc, argv); }
static JSValue js_wp_guided_async(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) { return dyn_fiber_call(ctx, js_wp_guided, this_val, argc, argv); }

const JSCFunctionListEntry image_warp_funcs[] = {
    JS_CFUNC_DEF("warpPerspective", 7, js_wp_perspective_async),
    JS_CFUNC_DEF("remap", 8, js_wp_remap_async),
    JS_CFUNC_DEF("pyrDown", 4, js_wp_pyrdown_async),
    JS_CFUNC_DEF("bilateralFilter", 7, js_wp_bilateral_async),
    JS_CFUNC_DEF("guidedFilter", 7, js_wp_guided_async),
};

const int image_warp_funcs_n = (int)countof(image_warp_funcs);

#endif
