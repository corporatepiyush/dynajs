#include "simd-internal.h"
#include "dyna-arg.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_SIMD)

#include <float.h>
#include <stdint.h>
#include <math.h>

#define IMG_U8 (DYN_TA_U8 | DYN_TA_ALLOW_U8C | DYN_TA_NO_SAB)
#define IMG_F32 (DYN_TA_F32 | DYN_TA_NO_SAB)
#define IMG_F64 (DYN_TA_F64 | DYN_TA_NO_SAB)
#define IMG_U32 (DYN_TA_U32 | DYN_TA_NO_SAB)
#define IMG_MAX_DIM ((double)0x7fffffff)
#define IMG_MAX_TAPS 63

typedef DynTaView ImgView;

static int img_view(JSContext* ctx, JSValueConst v, const char* fn, const char* what, unsigned spec, ImgView* out)
{
    return dyn_ta_view(ctx, v, spec, fn, what, out);
}

static int img_overlap(const ImgView* a, const ImgView* b)
{
    return dyn_ta_overlap(a, b);
}

// Numbers convert before any array is read: valueOf may run JS that detaches or resizes a buffer.
static int img_int(JSContext* ctx, JSValueConst v, const char* fn, const char* what, double lo, double hi, size_t* out)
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

static uint64_t img_sad_u8(const uint8_t* a, const uint8_t* b, size_t n)
{
    uint64_t total = 0;
    size_t i = 0;

    while (i < n) {
        size_t m = n - i < 65536 ? n - i : 65536, k;
        uint32_t s = 0;

        for (k = 0; k < m; k++) {
            int d = (int)a[i + k] - (int)b[i + k];
            s += (uint32_t)(d < 0 ? -d : d);
        }
        total += s;
        i += m;
    }
    return total;
}

static uint64_t img_ssd_u8(const uint8_t* a, const uint8_t* b, size_t n)
{
    uint64_t total = 0;
    size_t i = 0;

    while (i < n) {
        size_t m = n - i < 4096 ? n - i : 4096, k;
        uint32_t s = 0;

        for (k = 0; k < m; k++) {
            int d = (int)a[i + k] - (int)b[i + k];
            s += (uint32_t)(d * d);
        }
        total += s;
        i += m;
    }
    return total;
}

static JSValue js_simd_u8_dist(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    static const char* const names[] = { "u8Sad", "u8Ssd", "u8Hamming" };
    const char* fn = names[magic];
    size_t off = 0, len = 0;
    int has_win = 0;
    ImgView a, b;
    uint64_t r;

    (void)this_val;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "%s: expected (a, b[, offset, length])", fn);
    if (argc != 2 && argc != 4)
        return JS_ThrowTypeError(ctx, "%s: the window is both offset and length or neither", fn);
    if (argc == 4) {
        if (img_int(ctx, argv[2], fn, "offset", 0, 9e15, &off) || img_int(ctx, argv[3], fn, "length", 0, 9e15, &len))
            return JS_EXCEPTION;
        has_win = 1;
    }
    if (img_view(ctx, argv[0], fn, "a", IMG_U8, &a) || img_view(ctx, argv[1], fn, "b", IMG_U8, &b))
        return JS_EXCEPTION;
    if (has_win) {
        if (off > a.n || len > a.n - off || off > b.n || len > b.n - off)
            return JS_ThrowRangeError(ctx, "%s: window out of range", fn);
        a.base += off;
        b.base += off;
        a.n = b.n = len;
    } else if (a.n != b.n) {
        return JS_ThrowRangeError(ctx, "%s: a and b must have the same length", fn);
    }
    r = magic == 0 ? img_sad_u8(a.base, b.base, a.n) : magic == 1 ? img_ssd_u8(a.base, b.base, a.n) : simd.hamming_u8(a.base, b.base, a.n);
    return JS_NewFloat64(ctx, (double)r);
}

#define IMG_INTEGRAL(NAME, T, ACC) \
    static void NAME(double* out, const T* src, size_t w, size_t h) \
    { \
        size_t x, y, stride = w + 1; \
        memset(out, 0, stride * sizeof(double)); \
        for (y = 0; y < h; y++) { \
            const double* prev = out + y * stride; \
            double* cur = out + (y + 1) * stride; \
            const T* row = src + y * w; \
            ACC run = 0; \
            cur[0] = 0.0; \
            for (x = 0; x < w; x++) { \
                run += (ACC)row[x]; \
                cur[x + 1] = prev[x + 1] + (double)run; \
            } \
        } \
    }

IMG_INTEGRAL(img_integral_u8, uint8_t, uint64_t)
IMG_INTEGRAL(img_integral_f32, float, double)
IMG_INTEGRAL(img_integral_f64, double, double)

static JSValue js_simd_integral(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    size_t w, h, cells;
    ImgView o, s;

    (void)this_val;
    if (argc != 4)
        return JS_ThrowTypeError(ctx, "summedArea2D: expected (out, src, cols, rows)");
    if (img_int(ctx, argv[2], "summedArea2D", "cols", 1, IMG_MAX_DIM, &w) || img_int(ctx, argv[3], "summedArea2D", "rows", 1, IMG_MAX_DIM, &h))
        return JS_EXCEPTION;
    if (simd_dims_overflow(w + 1, h + 1))
        return JS_ThrowRangeError(ctx, "summedArea2D: the image is too large");
    cells = (w + 1) * (h + 1);
    if (img_view(ctx, argv[0], "summedArea2D", "out", IMG_F64 | DYN_TA_WRITE, &o)
        || img_view(ctx, argv[1], "summedArea2D", "src", IMG_U8 | IMG_F32 | IMG_F64, &s))
        return JS_EXCEPTION;
    if (simd_dims_overflow(w, h) || s.n != w * h)
        return JS_ThrowRangeError(ctx, "summedArea2D: src must hold cols * rows elements");
    if (o.n != cells)
        return JS_ThrowRangeError(ctx, "summedArea2D: out must hold (cols + 1) * (rows + 1) elements");
    if (img_overlap(&o, &s))
        return JS_ThrowRangeError(ctx, "summedArea2D: out and src must not overlap");
    if (s.kind == DYN_TA_U8)
        img_integral_u8((double*)o.ptr, s.base, w, h);
    else if (s.kind == DYN_TA_F32)
        img_integral_f32((double*)o.ptr, (const float*)s.ptr, w, h);
    else
        img_integral_f64((double*)o.ptr, (const double*)s.ptr, w, h);
    return JS_DupValue(ctx, argv[0]);
}

#define IMG_CONV3_PIX(r0, r1, r2, xm, x, xp) \
    (k0 * (float)r0[xm] + k1 * (float)r0[x] + k2 * (float)r0[xp] + k3 * (float)r1[xm] + k4 * (float)r1[x] + k5 * (float)r1[xp] \
        + k6 * (float)r2[xm] + k7 * (float)r2[x] + k8 * (float)r2[xp])

#define IMG_CONV3(NAME, T) \
    static void NAME(float* out, const T* src, size_t w, size_t h, const float* k) \
    { \
        size_t x, y; \
        const float k0 = k[0], k1 = k[1], k2 = k[2], k3 = k[3], k4 = k[4], k5 = k[5], k6 = k[6], k7 = k[7], k8 = k[8]; \
        for (y = 0; y < h; y++) { \
            const T* r0 = src + (y ? y - 1 : 0) * w; \
            const T* r1 = src + y * w; \
            const T* r2 = src + (y + 1 < h ? y + 1 : h - 1) * w; \
            float* o = out + y * w; \
            o[0] = IMG_CONV3_PIX(r0, r1, r2, 0, 0, (w > 1 ? 1 : 0)); \
            if (w > 1) { \
                for (x = 1; x + 1 < w; x++) \
                    o[x] = IMG_CONV3_PIX(r0, r1, r2, x - 1, x, x + 1); \
                o[w - 1] = IMG_CONV3_PIX(r0, r1, r2, w - 2, w - 1, w - 1); \
            } \
        } \
    }

IMG_CONV3(img_conv3_u8, uint8_t)
IMG_CONV3(img_conv3_f32, float)

static JSValue js_simd_conv3(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    size_t w, h;
    ImgView o, s, k;

    (void)this_val;
    if (argc != 5)
        return JS_ThrowTypeError(ctx, "conv2d3x3: expected (out, src, cols, rows, kernel)");
    if (img_int(ctx, argv[2], "conv2d3x3", "cols", 1, IMG_MAX_DIM, &w) || img_int(ctx, argv[3], "conv2d3x3", "rows", 1, IMG_MAX_DIM, &h))
        return JS_EXCEPTION;
    if (img_view(ctx, argv[0], "conv2d3x3", "out", IMG_F32 | DYN_TA_WRITE, &o)
        || img_view(ctx, argv[1], "conv2d3x3", "src", IMG_U8 | IMG_F32, &s)
        || img_view(ctx, argv[4], "conv2d3x3", "kernel", IMG_F32, &k))
        return JS_EXCEPTION;
    if (simd_dims_overflow(w, h) || s.n != w * h || o.n != w * h)
        return JS_ThrowRangeError(ctx, "conv2d3x3: out and src must each hold cols * rows elements");
    if (k.n != 9)
        return JS_ThrowRangeError(ctx, "conv2d3x3: kernel must hold 9 elements");
    if (img_overlap(&o, &s) || img_overlap(&o, &k))
        return JS_ThrowRangeError(ctx, "conv2d3x3: out must not overlap src or kernel");
    if (s.kind == DYN_TA_U8)
        img_conv3_u8((float*)o.ptr, s.base, w, h, (const float*)k.ptr);
    else
        img_conv3_f32((float*)o.ptr, (const float*)s.ptr, w, h, (const float*)k.ptr);
    return JS_DupValue(ctx, argv[0]);
}

#define IMG_SEP_EDGE(T, row, kx, nx, r, w, x) \
    do { \
        float acc_ = 0.0f; \
        size_t i_; \
        for (i_ = 0; i_ < (nx); i_++) { \
            size_t xi_ = (x) + i_ < (r) ? 0 : (x) + i_ - (r); \
            if (xi_ >= (w)) \
                xi_ = (w) - 1; \
            acc_ += (kx)[i_] * (float)(row)[xi_]; \
        } \
        t[x] = acc_; \
    } while (0)

#define IMG_SEP_ROWS(NAME, T) \
    static void NAME(float* tmp, const T* src, size_t w, size_t h, const float* kx, size_t nx) \
    { \
        size_t x, y, i, r = nx / 2, lo = r < w ? r : w, hi = w > r ? w - r : 0; \
        if (hi < lo) \
            hi = lo; \
        for (y = 0; y < h; y++) { \
            const T* row = src + y * w; \
            float* t = tmp + y * w; \
            for (x = 0; x < lo; x++) \
                IMG_SEP_EDGE(T, row, kx, nx, r, w, x); \
            for (x = hi; x < w; x++) \
                IMG_SEP_EDGE(T, row, kx, nx, r, w, x); \
            for (x = lo; x < hi; x++) \
                t[x] = 0.0f; \
            for (i = 0; i < nx; i++) { \
                const float c = kx[i]; \
                for (x = lo; x < hi; x++) \
                    t[x] += c * (float)row[x + i - r]; \
            } \
        } \
    }

IMG_SEP_ROWS(img_sep_rows_u8, uint8_t)
IMG_SEP_ROWS(img_sep_rows_f32, float)

static void img_sep_cols(float* out, const float* tmp, size_t w, size_t h, const float* ky, size_t ny)
{
    size_t xb, y, j, k, r = ny / 2;

    for (y = 0; y < h; y++) {
        float* o = out + y * w;

        for (xb = 0; xb < w; xb += 64) {
            size_t blk = w - xb < 64 ? w - xb : 64;
            float acc[64];

            for (k = 0; k < blk; k++)
                acc[k] = 0.0f;
            for (j = 0; j < ny; j++) {
                size_t yj = y + j < r ? 0 : y + j - r;
                const float* row;
                const float c = ky[j];

                if (yj >= h)
                    yj = h - 1;
                row = tmp + yj * w + xb;
                for (k = 0; k < blk; k++)
                    acc[k] += c * row[k];
            }
            for (k = 0; k < blk; k++)
                o[xb + k] = acc[k];
        }
    }
}

static JSValue js_simd_separable(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    size_t w, h;
    ImgView o, s, kx, ky;
    float* tmp;
    size_t cells;

    (void)this_val;
    if (argc != 6)
        return JS_ThrowTypeError(ctx, "separableConv2d: expected (out, src, cols, rows, kx, ky)");
    if (img_int(ctx, argv[2], "separableConv2d", "cols", 1, IMG_MAX_DIM, &w) || img_int(ctx, argv[3], "separableConv2d", "rows", 1, IMG_MAX_DIM, &h))
        return JS_EXCEPTION;
    if (img_view(ctx, argv[0], "separableConv2d", "out", IMG_F32 | DYN_TA_WRITE, &o)
        || img_view(ctx, argv[1], "separableConv2d", "src", IMG_U8 | IMG_F32, &s)
        || img_view(ctx, argv[4], "separableConv2d", "kx", IMG_F32, &kx)
        || img_view(ctx, argv[5], "separableConv2d", "ky", IMG_F32, &ky))
        return JS_EXCEPTION;
    if (simd_dims_overflow(w, h) || s.n != w * h || o.n != w * h)
        return JS_ThrowRangeError(ctx, "separableConv2d: out and src must each hold cols * rows elements");
    if (kx.n < 1 || kx.n > IMG_MAX_TAPS || (kx.n & 1) == 0 || ky.n < 1 || ky.n > IMG_MAX_TAPS || (ky.n & 1) == 0)
        return JS_ThrowRangeError(ctx, "separableConv2d: kx and ky must have an odd length in [1, %d]", IMG_MAX_TAPS);
    if (img_overlap(&o, &s) || img_overlap(&o, &kx) || img_overlap(&o, &ky))
        return JS_ThrowRangeError(ctx, "separableConv2d: out must not overlap src or a kernel");
    if (simd_dims_overflow(w * h, sizeof(float)))
        return JS_ThrowRangeError(ctx, "separableConv2d: the image is too large");
    cells = w * h;
    if (cells == 0 || cells > (size_t)-1 / sizeof(float))
        return JS_ThrowRangeError(ctx, "separableConv2d: cols and rows must be positive");
    tmp = malloc(cells * sizeof(float));
    if (!tmp)
        return JS_ThrowOutOfMemory(ctx);
    if (s.kind == DYN_TA_U8)
        img_sep_rows_u8(tmp, s.base, w, h, (const float*)kx.ptr, kx.n);
    else
        img_sep_rows_f32(tmp, (const float*)s.ptr, w, h, (const float*)kx.ptr, kx.n);
    img_sep_cols((float*)o.ptr, tmp, w, h, (const float*)ky.ptr, ky.n);
    free(tmp);
    return JS_DupValue(ctx, argv[0]);
}

static JSValue js_simd_u8_to_f32(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    double scale = 1.0, offset = 0.0;
    ImgView o, s;
    float fs, fo, *out;
    const uint8_t* src;
    size_t i, n;

    (void)this_val;
    if (argc < 2 || argc > 4)
        return JS_ThrowTypeError(ctx, "u8ToF32: expected (out, src[, scale, offset])");
    if (argc > 2 && !JS_IsUndefined(argv[2]) && JS_ToFloat64(ctx, &scale, argv[2]))
        return JS_EXCEPTION;
    if (argc > 3 && !JS_IsUndefined(argv[3]) && JS_ToFloat64(ctx, &offset, argv[3]))
        return JS_EXCEPTION;
    if (!isfinite(scale) || !isfinite(offset) || fabs(scale) > (double)FLT_MAX || fabs(offset) > (double)FLT_MAX)
        return JS_ThrowRangeError(ctx, "u8ToF32: scale and offset must be finite float32 values");
    if (img_view(ctx, argv[0], "u8ToF32", "out", IMG_F32 | DYN_TA_WRITE, &o)
        || img_view(ctx, argv[1], "u8ToF32", "src", IMG_U8, &s))
        return JS_EXCEPTION;
    if (o.n != s.n)
        return JS_ThrowRangeError(ctx, "u8ToF32: out and src must have the same length");
    if (img_overlap(&o, &s))
        return JS_ThrowRangeError(ctx, "u8ToF32: out and src must not overlap");
    fs = (float)scale;
    fo = (float)offset;
    out = (float*)o.ptr;
    src = s.base;
    for (i = 0, n = s.n; i < n; i++)
        out[i] = (float)src[i] * fs + fo;
    return JS_DupValue(ctx, argv[0]);
}

static JSValue js_simd_f32_to_u8(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    double scale = 1.0, offset = 0.0;
    ImgView o, s;
    float fs, fo;
    const float* src;
    uint8_t* out;
    size_t i, n;

    (void)this_val;
    if (argc < 2 || argc > 4)
        return JS_ThrowTypeError(ctx, "f32ToU8: expected (out, src[, scale, offset])");
    if (argc > 2 && !JS_IsUndefined(argv[2]) && JS_ToFloat64(ctx, &scale, argv[2]))
        return JS_EXCEPTION;
    if (argc > 3 && !JS_IsUndefined(argv[3]) && JS_ToFloat64(ctx, &offset, argv[3]))
        return JS_EXCEPTION;
    if (!isfinite(scale) || !isfinite(offset) || fabs(scale) > (double)FLT_MAX || fabs(offset) > (double)FLT_MAX)
        return JS_ThrowRangeError(ctx, "f32ToU8: scale and offset must be finite float32 values");
    if (img_view(ctx, argv[0], "f32ToU8", "out", IMG_U8 | DYN_TA_WRITE, &o)
        || img_view(ctx, argv[1], "f32ToU8", "src", IMG_F32, &s))
        return JS_EXCEPTION;
    if (o.n != s.n)
        return JS_ThrowRangeError(ctx, "f32ToU8: out and src must have the same length");
    if (img_overlap(&o, &s))
        return JS_ThrowRangeError(ctx, "f32ToU8: out and src must not overlap");
    fs = (float)scale;
    fo = (float)offset;
    src = (const float*)s.ptr;
    out = o.base;
    for (i = 0, n = s.n; i < n; i++) {
        float v = src[i] * fs + fo;
        out[i] = v >= 255.0f ? 255 : v > 0.0f ? (uint8_t)nearbyintf(v) : 0;
    }
    return JS_DupValue(ctx, argv[0]);
}

static JSValue js_simd_lut_u8(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    ImgView o, s, l;
    size_t i, n;
    uint8_t* po;
    const uint8_t *ps, *pl;

    (void)this_val;
    if (argc != 3)
        return JS_ThrowTypeError(ctx, "lutU8: expected (out, src, lut)");
    if (img_view(ctx, argv[0], "lutU8", "out", IMG_U8 | DYN_TA_WRITE, &o)
        || img_view(ctx, argv[1], "lutU8", "src", IMG_U8, &s)
        || img_view(ctx, argv[2], "lutU8", "lut", IMG_U8, &l))
        return JS_EXCEPTION;
    if (o.n != s.n)
        return JS_ThrowRangeError(ctx, "lutU8: out and src must have the same length");
    if (l.n != 256)
        return JS_ThrowRangeError(ctx, "lutU8: lut must hold 256 entries");
    if (img_overlap(&o, &l) || (img_overlap(&o, &s) && o.base != s.base))
        return JS_ThrowRangeError(ctx, "lutU8: out may be src itself but must not partly overlap src or the table");
    po = o.base;
    ps = s.base;
    pl = l.base;
    for (i = 0, n = s.n; i < n; i++)
        po[i] = pl[ps[i]];
    return JS_DupValue(ctx, argv[0]);
}

static JSValue js_simd_u8_histogram(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    size_t off = 0, len = 0, i;
    ImgView h, s;
    uint32_t sub[4][256];
    uint32_t* hist;
    int k;

    (void)this_val;
    if (argc != 2 && argc != 4)
        return JS_ThrowTypeError(ctx, "u8Histogram: expected (hist, src[, offset, length])");
    if (argc == 4 && (img_int(ctx, argv[2], "u8Histogram", "offset", 0, 9e15, &off) || img_int(ctx, argv[3], "u8Histogram", "length", 0, 9e15, &len)))
        return JS_EXCEPTION;
    if (img_view(ctx, argv[0], "u8Histogram", "hist", IMG_U32 | DYN_TA_WRITE, &h)
        || img_view(ctx, argv[1], "u8Histogram", "src", IMG_U8, &s))
        return JS_EXCEPTION;
    if (h.n != 256)
        return JS_ThrowRangeError(ctx, "u8Histogram: hist must hold 256 entries");
    if (argc == 4) {
        if (off > s.n || len > s.n - off)
            return JS_ThrowRangeError(ctx, "u8Histogram: window out of range");
        s.base += off;
        s.n = len;
    }
    if (s.n > 0xffffffffu)
        return JS_ThrowRangeError(ctx, "u8Histogram: more than 2^32 - 1 samples overflow a 32-bit count");
    if (img_overlap(&h, &s))
        return JS_ThrowRangeError(ctx, "u8Histogram: hist and src must not overlap");
    hist = (uint32_t*)h.ptr;
    if (s.n < 4096) {
        memset(hist, 0, 256 * sizeof(uint32_t));
        for (i = 0; i < s.n; i++)
            hist[s.base[i]]++;
        return JS_DupValue(ctx, argv[0]);
    }
    memset(sub, 0, sizeof sub);
    for (i = 0; i + 4 <= s.n; i += 4) {
        sub[0][s.base[i]]++;
        sub[1][s.base[i + 1]]++;
        sub[2][s.base[i + 2]]++;
        sub[3][s.base[i + 3]]++;
    }
    for (; i < s.n; i++)
        sub[0][s.base[i]]++;
    for (i = 0; i < 256; i++) {
        uint32_t t = 0;

        for (k = 0; k < 4; k++)
            t += sub[k][i];
        hist[i] = t;
    }
    return JS_DupValue(ctx, argv[0]);
}

static JSValue img_pair(JSContext* ctx, double a, double b)
{
    JSValue arr = JS_NewArray(ctx);

    if (JS_IsException(arr))
        return arr;
    if (JS_SetPropertyUint32(ctx, arr, 0, JS_NewFloat64(ctx, a)) < 0 || JS_SetPropertyUint32(ctx, arr, 1, JS_NewFloat64(ctx, b)) < 0) {
        JS_FreeValue(ctx, arr);
        return JS_EXCEPTION;
    }
    return arr;
}

static JSValue js_simd_u8_minmax(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    ImgView s;
    uint8_t lo = 255, hi = 0;
    size_t i;

    (void)this_val;
    if (argc != 1)
        return JS_ThrowTypeError(ctx, "u8MinMax: expected (src)");
    if (img_view(ctx, argv[0], "u8MinMax", "src", IMG_U8, &s))
        return JS_EXCEPTION;
    if (s.n == 0)
        return JS_ThrowRangeError(ctx, "u8MinMax: src is empty");
    for (i = 0; i < s.n; i++) {
        uint8_t v = s.base[i];

        lo = v < lo ? v : lo;
        hi = v > hi ? v : hi;
    }
    return img_pair(ctx, lo, hi);
}

static JSValue js_simd_u8_meanstd(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    ImgView s;
    uint64_t sum = 0, sq = 0;
    size_t i;
    double n, var;
    __int128 num;

    (void)this_val;
    if (argc != 1)
        return JS_ThrowTypeError(ctx, "u8MeanStd: expected (src)");
    if (img_view(ctx, argv[0], "u8MeanStd", "src", IMG_U8, &s))
        return JS_EXCEPTION;
    if (s.n == 0)
        return JS_ThrowRangeError(ctx, "u8MeanStd: src is empty");
    for (i = 0; i < s.n;) {
        size_t m = s.n - i < 4096 ? s.n - i : 4096, k;
        uint32_t a = 0, q = 0;

        for (k = 0; k < m; k++) {
            uint32_t v = s.base[i + k];

            a += v;
            q += v * v;
        }
        sum += a;
        sq += q;
        i += m;
    }
    n = (double)s.n;
    num = (__int128)s.n * (__int128)sq - (__int128)sum * (__int128)sum;
    var = (double)num / (n * n);
    return img_pair(ctx, (double)sum / n, sqrt(var));
}

#define IMG_INTEGRAL_SQ(NAME, T) \
    static void NAME(double* out, const T* src, size_t w, size_t h) \
    { \
        size_t x, y, stride = w + 1; \
        for (x = 0; x < stride; x++) \
            out[x] = 0.0; \
        for (y = 0; y < h; y++) { \
            const double* prev = out + y * stride; \
            double* cur = out + (y + 1) * stride; \
            const T* row = src + y * w; \
            double run = 0.0; \
            cur[0] = 0.0; \
            for (x = 0; x < w; x++) { \
                double v = (double)row[x]; \
                run += v * v; \
                cur[x + 1] = prev[x + 1] + run; \
            } \
        } \
    }

IMG_INTEGRAL_SQ(img_integral_sq_u8, uint8_t)
IMG_INTEGRAL_SQ(img_integral_sq_f32, float)
IMG_INTEGRAL_SQ(img_integral_sq_f64, double)

static JSValue js_simd_integral_sq(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    size_t w, h;
    ImgView o, s;

    (void)this_val;
    if (argc != 4)
        return JS_ThrowTypeError(ctx, "summedAreaSq2D: expected (out, src, cols, rows)");
    if (img_int(ctx, argv[2], "summedAreaSq2D", "cols", 1, IMG_MAX_DIM, &w) || img_int(ctx, argv[3], "summedAreaSq2D", "rows", 1, IMG_MAX_DIM, &h))
        return JS_EXCEPTION;
    if (simd_dims_overflow(w + 1, h + 1))
        return JS_ThrowRangeError(ctx, "summedAreaSq2D: the image is too large");
    if (img_view(ctx, argv[0], "summedAreaSq2D", "out", IMG_F64 | DYN_TA_WRITE, &o)
        || img_view(ctx, argv[1], "summedAreaSq2D", "src", IMG_U8 | IMG_F32 | IMG_F64, &s))
        return JS_EXCEPTION;
    if (simd_dims_overflow(w, h) || s.n != w * h)
        return JS_ThrowRangeError(ctx, "summedAreaSq2D: src must hold cols * rows elements");
    if (o.n != (w + 1) * (h + 1))
        return JS_ThrowRangeError(ctx, "summedAreaSq2D: out must hold (cols + 1) * (rows + 1) elements");
    if (img_overlap(&o, &s))
        return JS_ThrowRangeError(ctx, "summedAreaSq2D: out and src must not overlap");
    if (s.kind == DYN_TA_U8)
        img_integral_sq_u8((double*)o.ptr, s.base, w, h);
    else if (s.kind == DYN_TA_F32)
        img_integral_sq_f32((double*)o.ptr, (const float*)s.ptr, w, h);
    else
        img_integral_sq_f64((double*)o.ptr, (const double*)s.ptr, w, h);
    return JS_DupValue(ctx, argv[0]);
}

const JSCFunctionListEntry simd_grid_funcs[] = {
    JS_CFUNC_MAGIC_DEF("u8Sad", 2, js_simd_u8_dist, 0),
    JS_CFUNC_MAGIC_DEF("u8Ssd", 2, js_simd_u8_dist, 1),
    JS_CFUNC_MAGIC_DEF("u8Hamming", 2, js_simd_u8_dist, 2),
    JS_CFUNC_DEF("summedArea2D", 4, js_simd_integral),
    JS_CFUNC_DEF("conv2d3x3", 5, js_simd_conv3),
    JS_CFUNC_DEF("separableConv2d", 6, js_simd_separable),
    JS_CFUNC_DEF("u8ToF32", 2, js_simd_u8_to_f32),
    JS_CFUNC_DEF("f32ToU8", 2, js_simd_f32_to_u8),
    JS_CFUNC_DEF("lutU8", 3, js_simd_lut_u8),
    JS_CFUNC_DEF("u8Histogram", 2, js_simd_u8_histogram),
    JS_CFUNC_DEF("u8MinMax", 1, js_simd_u8_minmax),
    JS_CFUNC_DEF("u8MeanStd", 1, js_simd_u8_meanstd),
    JS_CFUNC_DEF("summedAreaSq2D", 4, js_simd_integral_sq),
};

const int simd_grid_funcs_n = (int)countof(simd_grid_funcs);

#endif
