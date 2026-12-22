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

static double mt_mse_run(const IvView* a, const IvView* b)
{
    size_t i;

    if (a->kind == IV_U8) {
        uint64_t total = 0;
        size_t block;

        for (i = 0; i < a->n; i += block) {
            uint32_t s = 0;
            size_t k;

            block = a->n - i < 4096 ? a->n - i : 4096;
            for (k = 0; k < block; k++) {
                int d = (int)a->base[i + k] - (int)b->base[i + k];

                s += (uint32_t)(d * d);
            }
            total += s;
        }
        return (double)total / (double)a->n;
    }
    {
        double acc = 0.0;
        const float *pa = (const float*)a->ptr, *pb = (const float*)b->ptr;

        for (i = 0; i < a->n; i++) {
            double d = (double)pa[i] - (double)pb[i];

            acc += d * d;
        }
        return acc / (double)a->n;
    }
}

static int mt_mse(JSContext* ctx, JSValueConst va, JSValueConst vb, const char* fn, double* out)
{
    IvView a, b;

    a = iv_view(ctx, va, fn, "a", IV_U8 | IV_F32);
    if (!a.kind)
        return -1;
    b = iv_view(ctx, vb, fn, "b", IV_U8 | IV_F32);
    if (!b.kind)
        return -1;
    if (a.kind != b.kind) {
        JS_ThrowTypeError(ctx, "%s: a and b must be the same kind of array", fn);
        return -1;
    }
    if (a.n != b.n) {
        JS_ThrowRangeError(ctx, "%s: a and b must have the same length", fn);
        return -1;
    }
    if (a.n == 0) {
        JS_ThrowRangeError(ctx, "%s: the arrays are empty", fn);
        return -1;
    }
    {
        int live = iv_should_offload();
        IvLocks lk;

        iv_locks_init(&lk);
        if (iv_lock_in(ctx, live, &a, &lk) || iv_lock_in(ctx, live, &b, &lk)) {
            iv_locks_unlock(ctx, &lk);
            return -1;
        }
        *out = DYN_OFFLOAD_CPU_IF(live, mt_mse_run(&a, &b));
        iv_locks_unlock(ctx, &lk);
    }
    return 0;
}

static JSValue js_mt_mse(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    double m;

    (void)this_val;
    if (argc != 2)
        return JS_ThrowTypeError(ctx, "mse: expected (a, b)");
    if (mt_mse(ctx, argv[0], argv[1], "mse", &m))
        return JS_EXCEPTION;
    return JS_NewFloat64(ctx, m);
}

static JSValue js_mt_psnr(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    double m, peak = 255.0;

    (void)this_val;
    if (argc < 2 || argc > 3)
        return JS_ThrowTypeError(ctx, "psnr: expected (a, b[, maxValue])");
    if (argc > 2 && !JS_IsUndefined(argv[2]) && iv_num(ctx, argv[2], "psnr", "maxValue", 1e-300, 1e300, &peak))
        return JS_EXCEPTION;
    if (mt_mse(ctx, argv[0], argv[1], "psnr", &m))
        return JS_EXCEPTION;
    return JS_NewFloat64(ctx, m == 0.0 ? HUGE_VAL : 10.0 * log10(peak * peak / m));
}

static double mt_ssim_run(const uint8_t* a, const uint8_t* b, size_t w, size_t h, size_t win, double* t)
{
    size_t x, y, st = w + 1, plane = (h + 1) * st, cells = 0;
    double total = 0.0, c1 = (0.01 * 255.0) * (0.01 * 255.0), c2 = (0.03 * 255.0) * (0.03 * 255.0), nn = (double)(win * win);

    for (y = 0; y < h; y++) {
        double r[5] = { 0, 0, 0, 0, 0 };

        for (x = 0; x < w; x++) {
            double va = (double)a[y * w + x], vb = (double)b[y * w + x];
            int p;

            r[0] += va;
            r[1] += vb;
            r[2] += va * va;
            r[3] += vb * vb;
            r[4] += va * vb;
            for (p = 0; p < 5; p++)
                t[(size_t)p * plane + (y + 1) * st + x + 1] = t[(size_t)p * plane + y * st + x + 1] + r[p];
        }
    }
    for (y = 0; y + win <= h; y++)
        for (x = 0; x + win <= w; x++) {
            double s[5], mua, mub, va, vb, cov;
            int p;

            for (p = 0; p < 5; p++) {
                const double* q = t + (size_t)p * plane;

                s[p] = q[(y + win) * st + x + win] - q[y * st + x + win] - q[(y + win) * st + x] + q[y * st + x];
            }
            mua = s[0] / nn;
            mub = s[1] / nn;
            va = s[2] / nn - mua * mua;
            vb = s[3] / nn - mub * mub;
            cov = s[4] / nn - mua * mub;
            total += ((2.0 * mua * mub + c1) * (2.0 * cov + c2)) / ((mua * mua + mub * mub + c1) * (va + vb + c2));
            cells++;
        }
    return total / (double)cells;
}

static JSValue js_mt_ssim(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    size_t w, h, win = 7, plane;
    IvView a, b;
    double *t, res;

    (void)this_val;
    if (argc < 4 || argc > 5)
        return JS_ThrowTypeError(ctx, "ssim: expected (a, b, width, height[, window])");
    if (iv_int(ctx, argv[2], "ssim", "width", 1, IV_MAX_DIM, &w) || iv_int(ctx, argv[3], "ssim", "height", 1, IV_MAX_DIM, &h))
        return JS_EXCEPTION;
    if (argc > 4 && !JS_IsUndefined(argv[4]) && iv_int(ctx, argv[4], "ssim", "window", 3, 63, &win))
        return JS_EXCEPTION;
    if ((win & 1) == 0)
        return JS_ThrowRangeError(ctx, "ssim: window must be odd");
    a = iv_view(ctx, argv[0], "ssim", "a", IV_U8);
    if (!a.kind)
        return JS_EXCEPTION;
    b = iv_view(ctx, argv[1], "ssim", "b", IV_U8);
    if (!b.kind)
        return JS_EXCEPTION;
    if (w == 0 || h == 0 || w > 0x7fffffffu || h > 0x7fffffffu || iv_dims_overflow(w, h) || a.n != w * h || b.n != w * h)
        return JS_ThrowRangeError(ctx, "ssim: a and b must each hold width * height elements");
    if (w < win || h < win)
        return JS_ThrowRangeError(ctx, "ssim: the image must be at least window x window");
    if (w == 0 || h == 0 || iv_dims_overflow(w + 1, h + 1) || iv_dims_overflow((w + 1) * (h + 1), 5 * sizeof(double)))
        return JS_ThrowRangeError(ctx, "ssim: the image is too large");
    plane = (h + 1) * (w + 1);
    {
        int live = iv_should_offload();
        IvLocks lk;

        t = calloc(dyn_sat_mul(plane, 5), sizeof(double));
        if (!t)
            return JS_ThrowOutOfMemory(ctx);
        iv_locks_init(&lk);
        if (iv_lock_in(ctx, live, &a, &lk) || iv_lock_in(ctx, live, &b, &lk)) {
            iv_locks_unlock(ctx, &lk);
            free(t);
            return JS_EXCEPTION;
        }
        res = DYN_OFFLOAD_CPU_IF(live, mt_ssim_run(a.base, b.base, w, h, win, t));
        iv_locks_unlock(ctx, &lk);
        free(t);
    }
    return JS_NewFloat64(ctx, res);
}

static JSValue js_mt_mse_async(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) { return dyn_fiber_call(ctx, js_mt_mse, this_val, argc, argv); }
static JSValue js_mt_psnr_async(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) { return dyn_fiber_call(ctx, js_mt_psnr, this_val, argc, argv); }
static JSValue js_mt_ssim_async(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) { return dyn_fiber_call(ctx, js_mt_ssim, this_val, argc, argv); }

const JSCFunctionListEntry image_metrics_funcs[] = {
    JS_CFUNC_DEF("mse", 2, js_mt_mse_async),
    JS_CFUNC_DEF("psnr", 2, js_mt_psnr_async),
    JS_CFUNC_DEF("ssim", 4, js_mt_ssim_async),
};

const int image_metrics_funcs_n = (int)countof(image_metrics_funcs);

#endif
