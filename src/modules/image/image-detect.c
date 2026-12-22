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

#define DT_NMS_MAX_BOXES 65536u
#define DT_NCC_MAX_OPS (256ull * 1024ull * 1024ull)

static double dt_iou(const float* a, const float* b)
{
    double ax = (double)a[2] - (double)a[0], ay = (double)a[3] - (double)a[1], bx = (double)b[2] - (double)b[0], by = (double)b[3] - (double)b[1];
    double aa = (ax > 0 ? ax : 0) * (ay > 0 ? ay : 0), ba = (bx > 0 ? bx : 0) * (by > 0 ? by : 0);
    double ix = fmin((double)a[2], (double)b[2]) - fmax((double)a[0], (double)b[0]), iy = fmin((double)a[3], (double)b[3]) - fmax((double)a[1], (double)b[1]);
    double inter = (ix > 0 ? ix : 0) * (iy > 0 ? iy : 0), uni = aa + ba - inter;

    return uni > 0 ? inter / uni : 0.0;
}

static void dt_iou_run(float* out, const float* a, const float* b, size_t na, size_t nb)
{
    size_t i, j;

    for (i = 0; i < na; i++)
        for (j = 0; j < nb; j++)
            out[i * nb + j] = (float)dt_iou(a + 4 * i, b + 4 * j);
}

static JSValue js_dt_iou(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    IvView o, a, b;
    size_t na, nb;

    (void)this_val;
    if (argc != 3)
        return JS_ThrowTypeError(ctx, "iouMatrix: expected (out, a, b)");
    o = iv_view_w(ctx, argv[0], "iouMatrix", "out", IV_F32);
    if (!o.kind)
        return JS_EXCEPTION;
    a = iv_view(ctx, argv[1], "iouMatrix", "a", IV_F32);
    if (!a.kind)
        return JS_EXCEPTION;
    b = iv_view(ctx, argv[2], "iouMatrix", "b", IV_F32);
    if (!b.kind)
        return JS_EXCEPTION;
    if (a.n % 4 != 0 || b.n % 4 != 0)
        return JS_ThrowRangeError(ctx, "iouMatrix: a and b must hold four numbers per box");
    na = a.n / 4;
    nb = b.n / 4;
    if (iv_dims_overflow(na, nb) || o.n != na * nb)
        return JS_ThrowRangeError(ctx, "iouMatrix: out must hold one value per pair of boxes");
    if (iv_overlap(&o, &a) || iv_overlap(&o, &b))
        return JS_ThrowRangeError(ctx, "iouMatrix: out must not overlap a or b");
    {
        int live = iv_should_offload();
        IvLocks lk;

        iv_locks_init(&lk);
        if (iv_lock_out(ctx, live, &o, &lk) || iv_lock_in(ctx, live, &a, &lk) || iv_lock_in(ctx, live, &b, &lk)) {
            iv_locks_unlock(ctx, &lk);
            return JS_EXCEPTION;
        }
        (void)DYN_OFFLOAD_CPU_IF(live, (dt_iou_run((float*)o.ptr, (const float*)a.ptr, (const float*)b.ptr, na, nb), 0));
        iv_locks_unlock(ctx, &lk);
    }
    return JS_DupValue(ctx, argv[0]);
}

typedef struct {
    float s;
    uint32_t i;
} DtScored;

static int dt_cmp(const void* pa, const void* pb)
{
    const DtScored *a = pa, *b = pb;

    if (a->s > b->s)
        return -1;
    if (a->s < b->s)
        return 1;
    return a->i < b->i ? -1 : (a->i > b->i ? 1 : 0);
}

static int dt_nms_run(JSContext* ctx, int live, uint32_t* keep, const float* boxes, const float* scores, size_t n, double thr, DtScored* order, size_t* out_count)
{
    uint8_t* dead = (uint8_t*)(order + n);
    size_t i, j, count = 0;
    uint64_t tick = 0;

    for (i = 0; i < n; i++) {
        order[i].s = scores[i];
        order[i].i = (uint32_t)i;
        dead[i] = 0;
    }
    qsort(order, n, sizeof(DtScored), dt_cmp);
    for (i = 0; i < n; i++) {
        uint32_t bi = order[i].i;

        if (dead[i]) {
            if ((++tick) >= 65536u) {
                tick = 0;
                if (iv_stop_poll(ctx, live))
                    return -1;
            }
            continue;
        }
        if ((tick += (uint64_t)(n - i)) >= 65536u) {
            tick = 0;
            if (iv_stop_poll(ctx, live))
                return -1;
        }
        keep[count++] = bi;
        for (j = i + 1; j < n; j++)
            if (!dead[j] && dt_iou(boxes + 4 * (size_t)bi, boxes + 4 * (size_t)order[j].i) > thr)
                dead[j] = 1;
    }
    *out_count = count;
    return 0;
}

static JSValue js_dt_nms(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    IvView k, b, sc;
    double thr;
    size_t n, i, count = 0;
    DtScored* order;

    (void)this_val;
    if (argc != 4)
        return JS_ThrowTypeError(ctx, "nms: expected (keep, boxes, scores, iouThreshold)");
    if (iv_num(ctx, argv[3], "nms", "iouThreshold", 0, 1, &thr))
        return JS_EXCEPTION;
    k = iv_view_w(ctx, argv[0], "nms", "keep", IV_U32);
    if (!k.kind)
        return JS_EXCEPTION;
    b = iv_view(ctx, argv[1], "nms", "boxes", IV_F32);
    if (!b.kind)
        return JS_EXCEPTION;
    sc = iv_view(ctx, argv[2], "nms", "scores", IV_F32);
    if (!sc.kind)
        return JS_EXCEPTION;
    if (b.n % 4 != 0)
        return JS_ThrowRangeError(ctx, "nms: boxes must hold four numbers per box");
    n = b.n / 4;
    if (sc.n != n || k.n != n)
        return JS_ThrowRangeError(ctx, "nms: keep and scores must hold one element per box");
    if (n > DT_NMS_MAX_BOXES)
        return JS_ThrowRangeError(ctx, "nms: too many boxes");
    if (iv_overlap(&k, &b) || iv_overlap(&k, &sc))
        return JS_ThrowRangeError(ctx, "nms: keep must not overlap boxes or scores");
    {
        const float* sp = (const float*)sc.ptr;
        int nan = 0;

        for (i = 0; i < n; i++)
            nan |= isnan(sp[i]);
        if (nan)
            return JS_ThrowRangeError(ctx, "nms: a score is NaN");
    }
    if (n == 0)
        return JS_NewInt32(ctx, 0);
    {
        int live = iv_should_offload(), rc;
        IvLocks lk;

        order = malloc(n * sizeof(DtScored) + n);
        if (!order)
            return JS_ThrowOutOfMemory(ctx);
        iv_locks_init(&lk);
        if (iv_lock_out(ctx, live, &k, &lk) || iv_lock_in(ctx, live, &b, &lk) || iv_lock_in(ctx, live, &sc, &lk)) {
            iv_locks_unlock(ctx, &lk);
            free(order);
            return JS_EXCEPTION;
        }
        rc = DYN_OFFLOAD_CPU_IF(live, dt_nms_run(ctx, live, (uint32_t*)k.ptr, (const float*)b.ptr, (const float*)sc.ptr, n, thr, order, &count));
        iv_locks_unlock(ctx, &lk);
        free(order);
        if (rc)
            return iv_throw_cancelled(ctx);
    }
    return JS_NewUint32(ctx, (uint32_t)count);
}

static int dt_ncc_run(JSContext* ctx, int live, float* out, const uint8_t* src, size_t sw, size_t sh, const uint8_t* tmpl, size_t tw, size_t th)
{
    size_t ow = sw - tw + 1, oh = sh - th + 1, n = tw * th, i, j, x, y;
    uint64_t st = 0, stt = 0, tick = 0;
    __int128 tv;

    for (i = 0; i < n; i++) {
        if ((i & 65535u) == 65535u && iv_stop_poll(ctx, live))
            return -1;
        st += tmpl[i];
        stt += (uint64_t)tmpl[i] * tmpl[i];
    }
    tv = (__int128)n * (__int128)stt - (__int128)st * (__int128)st;
    for (y = 0; y < oh; y++)
        for (x = 0; x < ow; x++) {
            uint64_t si = 0, sii = 0, sit = 0;
            __int128 num, iv;
            double den;

            if (n <= 65536u && (tick += n) >= 65536u) {
                tick = 0;
                if (iv_stop_poll(ctx, live))
                    return -1;
            }
            for (j = 0; j < th; j++) {
                const uint8_t* a = src + (y + j) * sw + x;
                const uint8_t* b = tmpl + j * tw;

                if (n > 65536u && (tick += tw) >= 65536u) {
                    tick = 0;
                    if (iv_stop_poll(ctx, live))
                        return -1;
                }
                for (i = 0; i < tw; i++) {
                    si += a[i];
                    sii += (uint64_t)a[i] * a[i];
                    sit += (uint64_t)a[i] * b[i];
                }
            }
            num = (__int128)n * (__int128)sit - (__int128)si * (__int128)st;
            iv = (__int128)n * (__int128)sii - (__int128)si * (__int128)si;
            den = sqrt((double)iv * (double)tv);
            out[y * ow + x] = den == 0.0 ? 0.0f : (float)((double)num / den);
        }
    return 0;
}

static JSValue js_dt_ncc(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    size_t sw, sh, tw, th, ow, oh, n;
    IvView o, s, t;

    (void)this_val;
    if (argc != 7)
        return JS_ThrowTypeError(ctx, "templateMatchNcc: expected (out, src, srcWidth, srcHeight, tmpl, tmplWidth, tmplHeight)");
    if (iv_int(ctx, argv[2], "templateMatchNcc", "srcWidth", 1, IV_MAX_DIM, &sw) || iv_int(ctx, argv[3], "templateMatchNcc", "srcHeight", 1, IV_MAX_DIM, &sh)
        || iv_int(ctx, argv[5], "templateMatchNcc", "tmplWidth", 1, IV_MAX_DIM, &tw) || iv_int(ctx, argv[6], "templateMatchNcc", "tmplHeight", 1, IV_MAX_DIM, &th))
        return JS_EXCEPTION;
    o = iv_view_w(ctx, argv[0], "templateMatchNcc", "out", IV_F32);
    if (!o.kind)
        return JS_EXCEPTION;
    s = iv_view(ctx, argv[1], "templateMatchNcc", "src", IV_U8);
    if (!s.kind)
        return JS_EXCEPTION;
    t = iv_view(ctx, argv[4], "templateMatchNcc", "tmpl", IV_U8);
    if (!t.kind)
        return JS_EXCEPTION;
    if (tw > sw || th > sh)
        return JS_ThrowRangeError(ctx, "templateMatchNcc: the template must fit inside the image");
    ow = sw - tw + 1;
    oh = sh - th + 1;
    if (iv_dims_overflow(sw, sh) || iv_dims_overflow(tw, th) || iv_dims_overflow(ow, oh) || s.n != sw * sh || t.n != tw * th || o.n != ow * oh)
        return JS_ThrowRangeError(ctx, "templateMatchNcc: out, src and tmpl must hold (srcWidth - tmplWidth + 1) * (srcHeight - tmplHeight + 1), srcWidth * srcHeight and tmplWidth * tmplHeight elements");
    n = tw * th;
    if (dyn_sat_mul(ow * oh, n) > DT_NCC_MAX_OPS)
        return JS_ThrowRangeError(ctx, "templateMatchNcc: too much work");
    if (iv_overlap(&o, &s) || iv_overlap(&o, &t))
        return JS_ThrowRangeError(ctx, "templateMatchNcc: out must not overlap src or tmpl");
    {
        int live = iv_should_offload(), rc;
        IvLocks lk;

        iv_locks_init(&lk);
        if (iv_lock_out(ctx, live, &o, &lk) || iv_lock_in(ctx, live, &s, &lk) || iv_lock_in(ctx, live, &t, &lk)) {
            iv_locks_unlock(ctx, &lk);
            return JS_EXCEPTION;
        }
        rc = DYN_OFFLOAD_CPU_IF(live, dt_ncc_run(ctx, live, (float*)o.ptr, s.base, sw, sh, t.base, tw, th));
        iv_locks_unlock(ctx, &lk);
        if (rc)
            return iv_throw_cancelled(ctx);
    }
    return JS_DupValue(ctx, argv[0]);
}

static JSValue js_dt_iou_async(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) { return dyn_fiber_call(ctx, js_dt_iou, this_val, argc, argv); }
static JSValue js_dt_nms_async(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) { return dyn_fiber_call(ctx, js_dt_nms, this_val, argc, argv); }
static JSValue js_dt_ncc_async(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) { return dyn_fiber_call(ctx, js_dt_ncc, this_val, argc, argv); }

const JSCFunctionListEntry image_detect_funcs[] = {
    JS_CFUNC_DEF("iouMatrix", 3, js_dt_iou_async),
    JS_CFUNC_DEF("nms", 4, js_dt_nms_async),
    JS_CFUNC_DEF("templateMatchNcc", 7, js_dt_ncc_async),
};

const int image_detect_funcs_n = (int)countof(image_detect_funcs);

#endif
