#include "image-view.h"
#include "image-kernels.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_IMAGE)

#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifndef countof
#define countof(x) (sizeof(x) / sizeof((x)[0]))
#endif

#define EG_PX(xm, x, xp) \
    do { \
        gx[x] = ((double)r0[xp] - (double)r0[xm]) + 2.0 * ((double)r1[xp] - (double)r1[xm]) + ((double)r2[xp] - (double)r2[xm]); \
        gy[x] = ((double)r2[xm] + 2.0 * (double)r2[x] + (double)r2[xp]) - ((double)r0[xm] + 2.0 * (double)r0[x] + (double)r0[xp]); \
    } while (0)

#define EG_ROW(NAME, T) \
    static void NAME(const T* src, size_t w, size_t h, size_t y, double* gx, double* gy) \
    { \
        const T* r0 = src + iv_cl((int64_t)y - 1, h) * w; \
        const T* r1 = src + y * w; \
        const T* r2 = src + iv_cl((int64_t)y + 1, h) * w; \
        size_t x; \
        EG_PX(0, 0, (w > 1 ? 1 : 0)); \
        for (x = 1; x + 1 < w; x++) \
            EG_PX(x - 1, x, x + 1); \
        if (w > 1) \
            EG_PX(w - 2, w - 1, w - 1); \
    }

EG_ROW(eg_row_u8, uint8_t)
EG_ROW(eg_row_f32, float)

#define EG_DIRECTION(NAME, T, ROW) \
    static void NAME(float* out, const T* src, size_t w, size_t h, double* gx, double* gy) \
    { \
        size_t x, y; \
        for (y = 0; y < h; y++) { \
            ROW(src, w, h, y, gx, gy); \
            for (x = 0; x < w; x++) \
                out[y * w + x] = (float)atan2(gy[x], gx[x]); \
        } \
    }

EG_DIRECTION(eg_dir_u8, uint8_t, eg_row_u8)
EG_DIRECTION(eg_dir_f32, float, eg_row_f32)

static JSValue js_eg_direction(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    size_t w, h;
    IvView o, s;
    double* g;

    (void)this_val;
    if (argc != 4)
        return JS_ThrowTypeError(ctx, "gradientDirection: expected (out, src, width, height)");
    if (iv_int(ctx, argv[2], "gradientDirection", "width", 1, IV_MAX_DIM, &w) || iv_int(ctx, argv[3], "gradientDirection", "height", 1, IV_MAX_DIM, &h))
        return JS_EXCEPTION;
    o = iv_view_w(ctx, argv[0], "gradientDirection", "out", IV_F32);
    if (!o.kind)
        return JS_EXCEPTION;
    s = iv_view(ctx, argv[1], "gradientDirection", "src", IV_U8 | IV_F32);
    if (!s.kind)
        return JS_EXCEPTION;
    if (w == 0 || h == 0 || w > 0x7fffffffu || h > 0x7fffffffu || iv_dims_overflow(w, h) || s.n != w * h || o.n != w * h)
        return JS_ThrowRangeError(ctx, "gradientDirection: out and src must each hold width * height elements");
    if (iv_overlap(&o, &s))
        return JS_ThrowRangeError(ctx, "gradientDirection: out and src must not overlap");
    {
        int live = iv_should_offload();
        IvLocks lk;

        g = malloc(2 * w * sizeof(double));
        if (!g)
            return JS_ThrowOutOfMemory(ctx);
        iv_locks_init(&lk);
        if (iv_lock_out(ctx, live, &o, &lk) || iv_lock_in(ctx, live, &s, &lk)) {
            iv_locks_unlock(ctx, &lk);
            free(g);
            return JS_EXCEPTION;
        }
        if (s.kind == IV_U8)
            (void)DYN_OFFLOAD_CPU_IF(live, (eg_dir_u8((float*)o.ptr, s.base, w, h, g, g + w), 0));
        else
            (void)DYN_OFFLOAD_CPU_IF(live, (eg_dir_f32((float*)o.ptr, (const float*)s.ptr, w, h, g, g + w), 0));
        iv_locks_unlock(ctx, &lk);
        free(g);
    }
    return JS_DupValue(ctx, argv[0]);
}

static int eg_bin(int32_t gx, int32_t gy)
{
    int64_t ax = gx < 0 ? -(int64_t)gx : gx, ay = gy < 0 ? -(int64_t)gy : gy;

    if (ay * 1000 <= ax * 414)
        return 0;
    if (ay * 1000 >= ax * 2414)
        return 2;
    return (gx > 0) == (gy > 0) ? 1 : 3;
}

static int32_t eg_mag_at(const int32_t* m, size_t w, size_t h, int64_t x, int64_t y)
{
    if (x < 0 || y < 0 || (size_t)x >= w || (size_t)y >= h)
        return 0;
    return m[(size_t)y * w + (size_t)x];
}

static void eg_canny(uint8_t* out, const uint8_t* src, size_t w, size_t h, double lo2, double hi2, int32_t* m, int32_t* nm, uint8_t* dir, uint8_t* st, int32_t* stack, double* gx, double* gy)
{
    static const int dx[4] = { 1, 1, 0, 1 }, dy[4] = { 0, 1, 1, -1 };
    size_t x, y, top = 0, n = w * h, i;

    for (y = 0; y < h; y++) {
        int32_t* mrow = m + y * w;
        uint8_t* drow = dir + y * w;
        eg_row_u8(src, w, h, y, gx, gy);
        for (x = 0; x < w; x++) {
            int32_t ix = (int32_t)gx[x], iy = (int32_t)gy[x];

            mrow[x] = ix * ix + iy * iy;
            drow[x] = (uint8_t)eg_bin(ix, iy);
        }
    }
    for (y = 0; y < h; y++) {
        const int32_t* mrow = m + y * w;
        const uint8_t* drow = dir + y * w;
        int32_t* nmrow = nm + y * w;
        for (x = 0; x < w; x++) {
            int32_t v = mrow[x];
            int b = drow[x];
            int32_t n1 = eg_mag_at(m, w, h, (int64_t)x - dx[b], (int64_t)y - dy[b]);
            int32_t n2 = eg_mag_at(m, w, h, (int64_t)x + dx[b], (int64_t)y + dy[b]);

            nmrow[x] = (v > 0 && v > n1 && v >= n2) ? v : 0;
        }
    }
    for (i = 0; i < n; i++) {
        st[i] = nm[i] >= hi2 && nm[i] > 0 ? 2 : (nm[i] >= lo2 && nm[i] > 0 ? 1 : 0);
        if (st[i] == 2)
            stack[top++] = (int32_t)i;
    }
    while (top > 0) {
        size_t p = (size_t)stack[--top], py = p / w, px = p - py * w;
        int64_t j, k;

        for (j = -1; j <= 1; j++)
            for (k = -1; k <= 1; k++) {
                int64_t qx = (int64_t)px + k, qy = (int64_t)py + j;
                size_t q;

                if (qx < 0 || qy < 0 || (size_t)qx >= w || (size_t)qy >= h)
                    continue;
                q = (size_t)qy * w + (size_t)qx;
                if (st[q] == 1) {
                    st[q] = 2;
                    stack[top++] = (int32_t)q;
                }
            }
    }
    for (i = 0; i < n; i++)
        out[i] = st[i] == 2 ? 255 : 0;
}

static JSValue js_eg_canny(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    size_t w, h, n;
    double lo, hi;
    IvView o, s;
    int32_t* blk;
    double* g;

    (void)this_val;
    if (argc != 6)
        return JS_ThrowTypeError(ctx, "cannyEdges: expected (out, src, width, height, low, high)");
    if (iv_int(ctx, argv[2], "cannyEdges", "width", 1, IV_MAX_DIM, &w) || iv_int(ctx, argv[3], "cannyEdges", "height", 1, IV_MAX_DIM, &h)
        || iv_num(ctx, argv[4], "cannyEdges", "low", 0, 1500, &lo) || iv_num(ctx, argv[5], "cannyEdges", "high", 0, 1500, &hi))
        return JS_EXCEPTION;
    if (lo > hi)
        return JS_ThrowRangeError(ctx, "cannyEdges: low must not exceed high");
    o = iv_view_w(ctx, argv[0], "cannyEdges", "out", IV_U8);
    if (!o.kind)
        return JS_EXCEPTION;
    s = iv_view(ctx, argv[1], "cannyEdges", "src", IV_U8);
    if (!s.kind)
        return JS_EXCEPTION;
    if (w == 0 || h == 0 || w > 0x7fffffffu || h > 0x7fffffffu || iv_dims_overflow(w, h) || s.n != w * h || o.n != w * h)
        return JS_ThrowRangeError(ctx, "cannyEdges: out and src must each hold width * height elements");
    if (iv_overlap(&o, &s))
        return JS_ThrowRangeError(ctx, "cannyEdges: out and src must not overlap");
    n = w * h;
    if (n == 0 || n > 0x1fffffffu)
        return JS_ThrowRangeError(ctx, "cannyEdges: the image is too large");
    {
        int live = iv_should_offload();
        IvLocks lk;

        blk = malloc(n * (3 * sizeof(int32_t) + 2));
        g = malloc(2 * w * sizeof(double));
        if (!blk || !g) {
            free(blk);
            free(g);
            return JS_ThrowOutOfMemory(ctx);
        }
        iv_locks_init(&lk);
        if (iv_lock_out(ctx, live, &o, &lk) || iv_lock_in(ctx, live, &s, &lk)) {
            iv_locks_unlock(ctx, &lk);
            free(blk);
            free(g);
            return JS_EXCEPTION;
        }
        (void)DYN_OFFLOAD_CPU_IF(live, (eg_canny(o.base, s.base, w, h, lo * lo, hi * hi, blk, blk + n, (uint8_t*)(blk + 3 * n), (uint8_t*)(blk + 3 * n) + n, blk + 2 * n, g, g + w), 0));
        iv_locks_unlock(ctx, &lk);
        free(blk);
        free(g);
    }
    return JS_DupValue(ctx, argv[0]);
}

#define EG_TENSOR(NAME, T, ROW) \
    static void NAME(double* t, const T* src, size_t w, size_t h, double* gx, double* gy) \
    { \
        size_t x, y, st = w + 1, plane = (h + 1) * st; \
        for (x = 0; x < 3 * plane; x += plane) \
            memset(t + x, 0, st * sizeof(double)); \
        for (y = 0; y < h; y++) { \
            double ra = 0, rb = 0, rc = 0; \
            ROW(src, w, h, y, gx, gy); \
            for (x = 0; x < 3; x++) \
                t[(size_t)x * plane + (y + 1) * st] = 0.0; \
            for (x = 0; x < w; x++) { \
                size_t at = (y + 1) * st + x + 1, up = y * st + x + 1; \
                ra += gx[x] * gx[x]; \
                rb += gx[x] * gy[x]; \
                rc += gy[x] * gy[x]; \
                t[at] = t[up] + ra; \
                t[plane + at] = t[plane + up] + rb; \
                t[2 * plane + at] = t[2 * plane + up] + rc; \
            } \
        } \
    }

EG_TENSOR(eg_tensor_u8, uint8_t, eg_row_u8)
EG_TENSOR(eg_tensor_f32, float, eg_row_f32)

static double eg_box(const double* p, size_t st, size_t x0, size_t y0, size_t x1, size_t y1)
{
    return p[(y1 + 1) * st + x1 + 1] - p[y0 * st + x1 + 1] - p[(y1 + 1) * st + x0] + p[y0 * st + x0];
}

static void eg_corner(float* out, const double* t, size_t w, size_t h, size_t r, double k, int shi)
{
    size_t x, y, st = w + 1, plane = (h + 1) * st;

    for (y = 0; y < h; y++) {
        size_t y0 = y > r ? y - r : 0, y1 = y + r < h ? y + r : h - 1;
        float* o = out + y * w;

        if (shi) {
            for (x = 0; x < w; x++) {
                size_t x0 = x > r ? x - r : 0, x1 = x + r < w ? x + r : w - 1;
                double a = eg_box(t, st, x0, y0, x1, y1), b = eg_box(t + plane, st, x0, y0, x1, y1), c = eg_box(t + 2 * plane, st, x0, y0, x1, y1);

                o[x] = (float)(0.5 * ((a + c) - sqrt((a - c) * (a - c) + 4.0 * b * b)));
            }
        } else {
            for (x = 0; x < w; x++) {
                size_t x0 = x > r ? x - r : 0, x1 = x + r < w ? x + r : w - 1;
                double a = eg_box(t, st, x0, y0, x1, y1), b = eg_box(t + plane, st, x0, y0, x1, y1), c = eg_box(t + 2 * plane, st, x0, y0, x1, y1);

                o[x] = (float)((a * c - b * b) - k * (a + c) * (a + c));
            }
        }
    }
}

static JSValue js_eg_corner(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    const char* fn = magic ? "shiTomasiResponse" : "harrisResponse";
    size_t w, h, r = 1;
    double k = 0.04;
    int extra = magic ? 0 : 1, ri = 4 + extra;
    IvView o, s;
    double *t, *g;

    (void)this_val;
    if (argc < 4 || argc > 5 + extra)
        return JS_ThrowTypeError(ctx, "%s: expected (out, src, width, height%s)", fn, magic ? "[, radius]" : "[, k, radius]");
    if (iv_int(ctx, argv[2], fn, "width", 1, IV_MAX_DIM, &w) || iv_int(ctx, argv[3], fn, "height", 1, IV_MAX_DIM, &h))
        return JS_EXCEPTION;
    if (!magic && argc > 4 && !JS_IsUndefined(argv[4]) && iv_num(ctx, argv[4], fn, "k", 0, 1, &k))
        return JS_EXCEPTION;
    if (argc > ri && !JS_IsUndefined(argv[ri]) && iv_int(ctx, argv[ri], fn, "radius", 0, 255, &r))
        return JS_EXCEPTION;
    o = iv_view_w(ctx, argv[0], fn, "out", IV_F32);
    if (!o.kind)
        return JS_EXCEPTION;
    s = iv_view(ctx, argv[1], fn, "src", IV_U8 | IV_F32);
    if (!s.kind)
        return JS_EXCEPTION;
    if (w == 0 || h == 0 || w > 0x7fffffffu || h > 0x7fffffffu || iv_dims_overflow(w, h) || s.n != w * h || o.n != w * h)
        return JS_ThrowRangeError(ctx, "%s: out and src must each hold width * height elements", fn);
    if (iv_overlap(&o, &s))
        return JS_ThrowRangeError(ctx, "%s: out and src must not overlap", fn);
    if (iv_dims_overflow(w + 1, h + 1) || iv_dims_overflow((w + 1) * (h + 1), 3 * sizeof(double)))
        return JS_ThrowRangeError(ctx, "%s: the image is too large", fn);
    {
        int live = iv_should_offload();
        IvLocks lk;

        t = malloc(3 * (w + 1) * (h + 1) * sizeof(double));
        g = malloc(2 * w * sizeof(double));
        if (!t || !g) {
            free(t);
            free(g);
            return JS_ThrowOutOfMemory(ctx);
        }
        iv_locks_init(&lk);
        if (iv_lock_out(ctx, live, &o, &lk) || iv_lock_in(ctx, live, &s, &lk)) {
            iv_locks_unlock(ctx, &lk);
            free(t);
            free(g);
            return JS_EXCEPTION;
        }
        (void)DYN_OFFLOAD_CPU_IF(live, (s.kind == IV_U8 ? eg_tensor_u8(t, s.base, w, h, g, g + w) : eg_tensor_f32(t, (const float*)s.ptr, w, h, g, g + w), eg_corner((float*)o.ptr, t, w, h, r, k, magic), 0));
        iv_locks_unlock(ctx, &lk);
        free(t);
        free(g);
    }
    return JS_DupValue(ctx, argv[0]);
}

static const int8_t eg_circle[16][2] = { { 0, -3 }, { 1, -3 }, { 2, -2 }, { 3, -1 }, { 3, 0 }, { 3, 1 }, { 2, 2 }, { 1, 3 }, { 0, 3 }, { -1, 3 }, { -2, 2 }, { -3, 1 }, { -3, 0 }, { -3, -1 }, { -2, -2 }, { -1, -3 } };

static int eg_fast_at(const uint8_t* src, size_t w, size_t x, size_t y, int t, int arc)
{
    int cls[16], i, run, sign, best;
    int p = src[y * w + x];

    for (i = 0; i < 16; i++) {
        int v = src[(size_t)((int64_t)y + eg_circle[i][1]) * w + (size_t)((int64_t)x + eg_circle[i][0])];

        cls[i] = v > p + t ? 1 : (v < p - t ? -1 : 0);
    }
    for (sign = -1; sign <= 1; sign += 2) {
        best = 0;
        run = 0;
        for (i = 0; i < 32; i++) {
            if (cls[i & 15] == sign) {
                run++;
                if (run > best)
                    best = run;
            } else {
                run = 0;
            }
        }
        if (best >= arc)
            return 1;
    }
    return 0;
}

static void eg_fast_run(uint8_t* out, const uint8_t* src, size_t w, size_t h, int thr, int arc)
{
    size_t x, y;

    memset(out, 0, w * h);
    for (y = 3; y + 3 < h; y++)
        for (x = 3; x + 3 < w; x++)
            out[y * w + x] = eg_fast_at(src, w, x, y, thr, arc) ? 255 : 0;
}

static JSValue js_eg_fast(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    size_t w, h, arc = 9, thr;
    IvView o, s;

    (void)this_val;
    if (argc < 5 || argc > 6)
        return JS_ThrowTypeError(ctx, "fastCorners: expected (out, src, width, height, threshold[, arc])");
    if (iv_int(ctx, argv[2], "fastCorners", "width", 1, IV_MAX_DIM, &w) || iv_int(ctx, argv[3], "fastCorners", "height", 1, IV_MAX_DIM, &h)
        || iv_int(ctx, argv[4], "fastCorners", "threshold", 0, 255, &thr))
        return JS_EXCEPTION;
    if (argc > 5 && !JS_IsUndefined(argv[5]) && iv_int(ctx, argv[5], "fastCorners", "arc", 9, 16, &arc))
        return JS_EXCEPTION;
    o = iv_view_w(ctx, argv[0], "fastCorners", "out", IV_U8);
    if (!o.kind)
        return JS_EXCEPTION;
    s = iv_view(ctx, argv[1], "fastCorners", "src", IV_U8);
    if (!s.kind)
        return JS_EXCEPTION;
    if (w == 0 || h == 0 || w > 0x7fffffffu || h > 0x7fffffffu || iv_dims_overflow(w, h) || s.n != w * h || o.n != w * h)
        return JS_ThrowRangeError(ctx, "fastCorners: out and src must each hold width * height elements");
    if (iv_overlap(&o, &s))
        return JS_ThrowRangeError(ctx, "fastCorners: out and src must not overlap");
    {
        int live = iv_should_offload();
        IvLocks lk;

        iv_locks_init(&lk);
        if (iv_lock_out(ctx, live, &o, &lk) || iv_lock_in(ctx, live, &s, &lk)) {
            iv_locks_unlock(ctx, &lk);
            return JS_EXCEPTION;
        }
        (void)DYN_OFFLOAD_CPU_IF(live, (eg_fast_run(o.base, s.base, w, h, (int)thr, (int)arc), 0));
        iv_locks_unlock(ctx, &lk);
    }
    return JS_DupValue(ctx, argv[0]);
}

static JSValue js_eg_direction_async(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) { return dyn_fiber_call(ctx, js_eg_direction, this_val, argc, argv); }
static JSValue js_eg_canny_async(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) { return dyn_fiber_call(ctx, js_eg_canny, this_val, argc, argv); }
static JSValue js_eg_corner_async(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic) { return dyn_fiber_call_magic(ctx, js_eg_corner, this_val, argc, argv, magic); }
static JSValue js_eg_fast_async(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) { return dyn_fiber_call(ctx, js_eg_fast, this_val, argc, argv); }

const JSCFunctionListEntry image_edges_funcs[] = {
    JS_CFUNC_DEF("gradientDirection", 4, js_eg_direction_async),
    JS_CFUNC_DEF("cannyEdges", 6, js_eg_canny_async),
    JS_CFUNC_MAGIC_DEF("harrisResponse", 4, js_eg_corner_async, 0),
    JS_CFUNC_MAGIC_DEF("shiTomasiResponse", 4, js_eg_corner_async, 1),
    JS_CFUNC_DEF("fastCorners", 5, js_eg_fast_async),
};

const int image_edges_funcs_n = (int)countof(image_edges_funcs);

#endif
