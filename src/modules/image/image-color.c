#include "image-view.h"
#include "image-kernels.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_IMAGE)

#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifndef countof
#define countof(x) (sizeof(x) / sizeof((x)[0]))
#endif

static uint8_t cl_sat(int v)
{
    return (uint8_t)(v < 0 ? 0 : (v > 255 ? 255 : v));
}

static int cl_pair(JSContext* ctx, const char* fn, JSValueConst vo, unsigned ok, JSValueConst vs, unsigned sk, IvView* o, IvView* s)
{
    *o = iv_view_w(ctx, vo, fn, "out", ok);
    if (!o->kind)
        return -1;
    *s = iv_view(ctx, vs, fn, "src", sk);
    if (!s->kind)
        return -1;
    if (o->n != s->n || o->n % 3 != 0) {
        JS_ThrowRangeError(ctx, "%s: out and src must have the same length, a multiple of 3", fn);
        return -1;
    }
    if (iv_overlap(o, s)) {
        JS_ThrowRangeError(ctx, "%s: out and src must not overlap", fn);
        return -1;
    }
    return 0;
}

static void cl_rgb_hsv(float* restrict out, const uint8_t* restrict rgb, size_t npx)
{
    const double inv255 = 1.0 / 255.0;
    size_t p;

    for (p = 0; p < npx; p++) {
        const uint8_t* s = rgb + 3 * p;
        float* o = out + 3 * p;
        double r = s[0], g = s[1], b = s[2];
        double mx = fmax(r, fmax(g, b)), mn = fmin(r, fmin(g, b)), d = mx - mn, hh = 0.0;

        if (d != 0.0) {
            double inv_d = 1.0 / d;
            if (mx == r)
                hh = ((g - b) * inv_d) * 60.0;
            else if (mx == g)
                hh = ((b - r) * inv_d + 2.0) * 60.0;
            else
                hh = ((r - g) * inv_d + 4.0) * 60.0;
            if (hh < 0.0)
                hh += 360.0;
        }
        o[0] = (float)hh;
        o[1] = (float)(mx == 0.0 ? 0.0 : d / mx);
        o[2] = (float)(mx * inv255);
    }
}

static JSValue js_cl_rgb_hsv(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    IvView o, s;

    (void)this_val;
    if (argc != 2)
        return JS_ThrowTypeError(ctx, "rgbToHsv: expected (out, rgb)");
    if (cl_pair(ctx, "rgbToHsv", argv[0], IV_F32, argv[1], IV_U8, &o, &s))
        return JS_EXCEPTION;
    {
        int live = iv_should_offload();
        IvLocks lk;

        iv_locks_init(&lk);
        if (iv_lock_out(ctx, live, &o, &lk) || iv_lock_in(ctx, live, &s, &lk)) {
            iv_locks_unlock(ctx, &lk);
            return JS_EXCEPTION;
        }
        (void)DYN_OFFLOAD_CPU_IF(live, (cl_rgb_hsv((float*)o.ptr, s.base, s.n / 3), 0));
        iv_locks_unlock(ctx, &lk);
    }
    return JS_DupValue(ctx, argv[0]);
}

static int cl_hsv_rgb_run(uint8_t* restrict out, const float* restrict hp, size_t n)
{
    size_t i;
    int bad = 0;

    for (i = 0; i < n; i++)
        bad |= !isfinite(hp[i]);
    if (bad)
        return -1;
    for (i = 0; i < n; i += 3) {
        double hh = (double)hp[i], sat = (double)hp[i + 1], val = (double)hp[i + 2];
        double c, x, m, rr, gg, bb;
        int sector;

        sat = sat < 0.0 ? 0.0 : (sat > 1.0 ? 1.0 : sat);
        val = val < 0.0 ? 0.0 : (val > 1.0 ? 1.0 : val);
        hh = fmod(hh, 360.0);
        if (hh < 0.0)
            hh += 360.0;
        hh /= 60.0;
        sector = (int)hh;
        c = val * sat;
        x = c * (1.0 - fabs(fmod(hh, 2.0) - 1.0));
        m = val - c;
        switch (sector) {
        case 0: rr = c; gg = x; bb = 0; break;
        case 1: rr = x; gg = c; bb = 0; break;
        case 2: rr = 0; gg = c; bb = x; break;
        case 3: rr = 0; gg = x; bb = c; break;
        case 4: rr = x; gg = 0; bb = c; break;
        default: rr = c; gg = 0; bb = x; break;
        }
        out[i] = cl_sat((int)floor((rr + m) * 255.0 + 0.5));
        out[i + 1] = cl_sat((int)floor((gg + m) * 255.0 + 0.5));
        out[i + 2] = cl_sat((int)floor((bb + m) * 255.0 + 0.5));
    }
    return 0;
}

static JSValue js_cl_hsv_rgb(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    IvView o, s;

    (void)this_val;
    if (argc != 2)
        return JS_ThrowTypeError(ctx, "hsvToRgb: expected (out, hsv)");
    if (cl_pair(ctx, "hsvToRgb", argv[0], IV_U8, argv[1], IV_F32, &o, &s))
        return JS_EXCEPTION;
    {
        int live = iv_should_offload(), bad;
        IvLocks lk;

        iv_locks_init(&lk);
        if (iv_lock_out(ctx, live, &o, &lk) || iv_lock_in(ctx, live, &s, &lk)) {
            iv_locks_unlock(ctx, &lk);
            return JS_EXCEPTION;
        }
        bad = DYN_OFFLOAD_CPU_IF(live, cl_hsv_rgb_run(o.base, (const float*)s.ptr, s.n));
        iv_locks_unlock(ctx, &lk);
        if (bad)
            return JS_ThrowRangeError(ctx, "hsvToRgb: hue, saturation and value must be finite");
    }
    return JS_DupValue(ctx, argv[0]);
}

static void cl_rgb_ycc(uint8_t* restrict out, const uint8_t* restrict rgb, size_t npx)
{
    size_t p;

    for (p = 0; p < npx; p++) {
        int r = rgb[3 * p], g = rgb[3 * p + 1], b = rgb[3 * p + 2];

        out[3 * p] = cl_sat((77 * r + 150 * g + 29 * b + 128) >> 8);
        out[3 * p + 1] = cl_sat(128 + ((-43 * r - 85 * g + 128 * b + 128) >> 8));
        out[3 * p + 2] = cl_sat(128 + ((128 * r - 107 * g - 21 * b + 128) >> 8));
    }
}

static void cl_ycc_rgb(uint8_t* restrict out, const uint8_t* restrict ycc, size_t npx)
{
    size_t p;

    for (p = 0; p < npx; p++) {
        int y = ycc[3 * p], cb = ycc[3 * p + 1] - 128, cr = ycc[3 * p + 2] - 128;

        out[3 * p] = cl_sat(y + ((359 * cr + 128) >> 8));
        out[3 * p + 1] = cl_sat(y - ((88 * cb + 183 * cr + 128) >> 8));
        out[3 * p + 2] = cl_sat(y + ((454 * cb + 128) >> 8));
    }
}

static JSValue js_cl_rgb_ycc(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    IvView o, s;

    (void)this_val;
    if (argc != 2)
        return JS_ThrowTypeError(ctx, "rgbToYCbCr: expected (out, rgb)");
    if (cl_pair(ctx, "rgbToYCbCr", argv[0], IV_U8, argv[1], IV_U8, &o, &s))
        return JS_EXCEPTION;
    {
        int live = iv_should_offload();
        IvLocks lk;

        iv_locks_init(&lk);
        if (iv_lock_out(ctx, live, &o, &lk) || iv_lock_in(ctx, live, &s, &lk)) {
            iv_locks_unlock(ctx, &lk);
            return JS_EXCEPTION;
        }
        (void)DYN_OFFLOAD_CPU_IF(live, (cl_rgb_ycc(o.base, s.base, s.n / 3), 0));
        iv_locks_unlock(ctx, &lk);
    }
    return JS_DupValue(ctx, argv[0]);
}

static JSValue js_cl_ycc_rgb(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    IvView o, s;

    (void)this_val;
    if (argc != 2)
        return JS_ThrowTypeError(ctx, "yCbCrToRgb: expected (out, ycbcr)");
    if (cl_pair(ctx, "yCbCrToRgb", argv[0], IV_U8, argv[1], IV_U8, &o, &s))
        return JS_EXCEPTION;
    {
        int live = iv_should_offload();
        IvLocks lk;

        iv_locks_init(&lk);
        if (iv_lock_out(ctx, live, &o, &lk) || iv_lock_in(ctx, live, &s, &lk)) {
            iv_locks_unlock(ctx, &lk);
            return JS_EXCEPTION;
        }
        (void)DYN_OFFLOAD_CPU_IF(live, (cl_ycc_rgb(o.base, s.base, s.n / 3), 0));
        iv_locks_unlock(ctx, &lk);
    }
    return JS_DupValue(ctx, argv[0]);
}

static JSValue js_cl_rgb_hsv_async(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) { return dyn_fiber_call(ctx, js_cl_rgb_hsv, this_val, argc, argv); }
static JSValue js_cl_hsv_rgb_async(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) { return dyn_fiber_call(ctx, js_cl_hsv_rgb, this_val, argc, argv); }
static JSValue js_cl_rgb_ycc_async(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) { return dyn_fiber_call(ctx, js_cl_rgb_ycc, this_val, argc, argv); }
static JSValue js_cl_ycc_rgb_async(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) { return dyn_fiber_call(ctx, js_cl_ycc_rgb, this_val, argc, argv); }

const JSCFunctionListEntry image_color_funcs[] = {
    JS_CFUNC_DEF("rgbToHsv", 2, js_cl_rgb_hsv_async),
    JS_CFUNC_DEF("hsvToRgb", 2, js_cl_hsv_rgb_async),
    JS_CFUNC_DEF("rgbToYCbCr", 2, js_cl_rgb_ycc_async),
    JS_CFUNC_DEF("yCbCrToRgb", 2, js_cl_ycc_rgb_async),
};

const int image_color_funcs_n = (int)countof(image_color_funcs);

#endif
