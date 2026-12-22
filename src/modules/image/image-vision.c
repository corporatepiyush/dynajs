#include "image-view.h"
#include "image-kernels.h"
#include "core/dyn-harden.h"
#include "cutils.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_IMAGE)

#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifndef countof
#define countof(x) (sizeof(x) / sizeof((x)[0]))
#endif

// Numbers convert before any array is read: valueOf may run JS that detaches or resizes a buffer.
int iv_int(JSContext* ctx, JSValueConst v, const char* fn, const char* what, double lo, double hi, size_t* out)
{
    double d;

    if (JS_ToFloat64(ctx, &d, v))
        return -1;
    if (!(d == d) || d != floor(d)) {
        JS_ThrowTypeError(ctx, "%s: %s must be an integer", fn, what);
        return -1;
    }
    if (d < lo || d > hi) {
        JS_ThrowRangeError(ctx, "%s: %s must be in [%.0f, %.0f]", fn, what, lo, hi);
        return -1;
    }
    *out = (size_t)d;
    return 0;
}

int iv_num(JSContext* ctx, JSValueConst v, const char* fn, const char* what, double lo, double hi, double* out)
{
    double d;

    if (JS_ToFloat64(ctx, &d, v))
        return -1;
    if (!isfinite(d)) {
        JS_ThrowTypeError(ctx, "%s: %s must be a finite number", fn, what);
        return -1;
    }
    if (d < lo || d > hi) {
        JS_ThrowRangeError(ctx, "%s: %s must be in [%g, %g]", fn, what, lo, hi);
        return -1;
    }
    *out = d;
    return 0;
}

static JSValue js_iv_otsu(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    IvView h;
    const uint32_t* c;
    uint64_t total = 0, sum_all = 0, wb = 0, sum_b = 0;
    double best = -1;
    int i, t = 0;

    (void)this_val;
    if (argc != 1)
        return JS_ThrowTypeError(ctx, "otsuThreshold: expected (hist)");
    h = iv_view(ctx, argv[0], "otsuThreshold", "hist", IV_U32);
    if (!h.kind)
        return JS_EXCEPTION;
    if (h.n != 256)
        return JS_ThrowRangeError(ctx, "otsuThreshold: hist must hold 256 entries");
    c = (const uint32_t*)h.ptr;
    for (i = 0; i < 256; i++) {
        total += c[i];
        sum_all += (uint64_t)i * c[i];
    }
    if (total == 0)
        return JS_NewInt32(ctx, 0);
    for (i = 0; i < 256; i++) {
        double mb, mf, between, dwb, dwf;

        wb += c[i];
        if (wb == 0)
            continue;
        if (wb == total)
            break;
        sum_b += (uint64_t)i * c[i];
        dwb = (double)wb;
        dwf = (double)(total - wb);
        mb = (double)sum_b / dwb;
        mf = (double)(sum_all - sum_b) / dwf;
        between = dwb * dwf * (mb - mf) * (mb - mf);
        if (between > best) {
            best = between;
            t = i;
        }
    }
    return JS_NewInt32(ctx, t);
}

#define IV_SOBEL_PX(xm, x, xp) \
    do { \
        float gx = ((float)r0[xp] - (float)r0[xm]) + 2.0f * ((float)r1[xp] - (float)r1[xm]) + ((float)r2[xp] - (float)r2[xm]); \
        float gy = ((float)r2[xm] + 2.0f * (float)r2[x] + (float)r2[xp]) - ((float)r0[xm] + 2.0f * (float)r0[x] + (float)r0[xp]); \
        o[x] = sqrtf(gx * gx + gy * gy); \
    } while (0)

#define IV_SOBEL(NAME, T) \
    static void NAME(float* out, const T* src, size_t w, size_t h) \
    { \
        size_t x, y; \
        for (y = 0; y < h; y++) { \
            const T* r0 = src + iv_cl((int64_t)y - 1, h) * w; \
            const T* r1 = src + y * w; \
            const T* r2 = src + iv_cl((int64_t)y + 1, h) * w; \
            float* o = out + y * w; \
            IV_SOBEL_PX(0, 0, (w > 1 ? 1 : 0)); \
            for (x = 1; x + 1 < w; x++) \
                IV_SOBEL_PX(x - 1, x, x + 1); \
            if (w > 1) \
                IV_SOBEL_PX(w - 2, w - 1, w - 1); \
        } \
    }

IV_SOBEL(iv_sobel_u8, uint8_t)
IV_SOBEL(iv_sobel_f32, float)

static JSValue js_iv_sobel(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    size_t w, h;
    IvView o, s;

    (void)this_val;
    if (argc != 4)
        return JS_ThrowTypeError(ctx, "sobelMagnitude: expected (out, src, width, height)");
    if (iv_int(ctx, argv[2], "sobelMagnitude", "width", 1, IV_MAX_DIM, &w) || iv_int(ctx, argv[3], "sobelMagnitude", "height", 1, IV_MAX_DIM, &h))
        return JS_EXCEPTION;
    o = iv_view_w(ctx, argv[0], "sobelMagnitude", "out", IV_F32);
    if (!o.kind)
        return JS_EXCEPTION;
    s = iv_view(ctx, argv[1], "sobelMagnitude", "src", IV_U8 | IV_F32);
    if (!s.kind)
        return JS_EXCEPTION;
    if (iv_dims_overflow(w, h) || s.n != w * h || o.n != w * h)
        return JS_ThrowRangeError(ctx, "sobelMagnitude: out and src must each hold width * height elements");
    if (iv_overlap(&o, &s))
        return JS_ThrowRangeError(ctx, "sobelMagnitude: out and src must not overlap");
    {
        int live = iv_should_offload();
        IvLocks lk;

        iv_locks_init(&lk);
        if (iv_lock_out(ctx, live, &o, &lk) || iv_lock_in(ctx, live, &s, &lk)) {
            iv_locks_unlock(ctx, &lk);
            return JS_EXCEPTION;
        }
        if (s.kind == IV_U8)
            (void)DYN_OFFLOAD_CPU_IF(live, (iv_sobel_u8((float*)o.ptr, s.base, w, h), 0));
        else
            (void)DYN_OFFLOAD_CPU_IF(live, (iv_sobel_f32((float*)o.ptr, (const float*)s.ptr, w, h), 0));
        iv_locks_unlock(ctx, &lk);
    }
    return JS_DupValue(ctx, argv[0]);
}

static JSValue js_iv_sobel_async(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) { return dyn_fiber_call(ctx, js_iv_sobel, this_val, argc, argv); }

const JSCFunctionListEntry image_vision_funcs[] = {
    JS_CFUNC_DEF("otsuThreshold", 1, js_iv_otsu),
    JS_CFUNC_DEF("sobelMagnitude", 4, js_iv_sobel_async),
};

const int image_vision_funcs_n = (int)countof(image_vision_funcs);

#endif
