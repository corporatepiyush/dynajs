/* tests/simd/test_simd_diff.c -- every simd_t entry, at every level this CPU can
 * run, against the scalar table: lengths 0..3*64 bytes (plus unrolled-loop
 * sizes), every element alignment inside 64 bytes.
 * Memory: each window is one allocation that ENDS exactly at its last byte, so
 * ASan catches any over-read or over-write; the bytes before the window are
 * decoys (inputs) or canaries (outputs).
 * Tolerance (dyna:simd d.ts): reductions match a scalar loop to a relative
 * tolerance and propagate NaN; argmax/argmin, element-wise ops, integer and
 * byte kernels are exact (a NaN matches any NaN). Fused vs separate rounding is
 * allowed 4 ulp of the terms; sigmoid-family and softmax 1e-3.
 * DYN_FUZZ_SEED replays, DYN_FUZZ_ITERS scales the random rounds. */
#include "core/dyn-simdk.h"
#include "../lib/dyn-fuzzkit.h"
#include <float.h>
#include <math.h>
#include <stdlib.h>

#if defined(__has_feature)
#if __has_feature(address_sanitizer)
#include <sanitizer/common_interface_defs.h>
#define DIFF_ASAN 1
#endif
#elif defined(__SANITIZE_ADDRESS__)
#include <sanitizer/common_interface_defs.h>
#define DIFF_ASAN 1
#endif

#define ENTRIES(X)                                                                                                                                             \
    X(dot_f, red2)                                                                                                                                             \
    X(dot, red2)                                                                                                                                               \
    X(norm_l2_sq, red1)                                                                                                                                        \
    X(norm_l2, red1)                                                                                                                                           \
    X(norm_l1, red1)                                                                                                                                           \
    X(axpy, axpy)                                                                                                                                              \
    X(axpby, axpby)                                                                                                                                            \
    X(sum, red1)                                                                                                                                               \
    X(max, red1)                                                                                                                                               \
    X(min, red1)                                                                                                                                               \
    X(argmax, arg)                                                                                                                                             \
    X(argmin, arg)                                                                                                                                             \
    X(argminmax, argmm)                                                                                                                                        \
    X(add, bin) X(sub, bin) X(mul, bin) X(div, bin)                                                                                                            \
        X(abs, un) X(fma, fma) X(add_s, uns) X(mul_s, uns) X(scale_add_s, sas) X(sigmoid, un)                                                                  \
            X(relu, un) X(relu6, un) X(leaky_relu, uns) X(elu, uns) X(tanh_fast, un) X(gelu, un)                                                               \
                X(silu, un) X(softmax, un) X(log_softmax, un) X(vlog, un) X(vsqrt, un) X(vrsqrt, un)                                                           \
                    X(vinv, un) X(dist_l2_sq, red2) X(dist_l1, red2) X(dist_cos, red2) X(dist_cheb, red2)                                                      \
                        X(dist_l2, red2) X(dist_matrix_l2_sq, mat) X(dist_matrix_cos, mat) X(dist_matrix_l1, mat)                                              \
                            X(threshold, uns) X(threshold_sign, uns) X(hamming, ham) X(sigmoid_f, one) X(tanh_f, one)                                          \
                                X(exp_f, one) X(topk_indices, topk) X(clamp, clamp) X(f64_sum, d1) X(f64_dot, d2)                                              \
                                    X(f64_min, d1) X(f64_max, d1) X(f64_scale, dscale) X(f64_axpy, daxpy) X(i32_sum, isum)                                     \
                                        X(i32_min, iext) X(i32_max, iext) X(i32_dot, idot) X(i32_add, ibin) X(i32_mul, ibin)                                   \
                                            X(i32_scale, iscale) X(f32_cumsum, fcum) X(i32_cumsum, icum) X(f32_cummax, fcum)                                   \
                                                X(i32_cummax, icum) X(find_u8, find) X(find_u16, find) X(find_u32, find) X(find_f32, find)                     \
                                                    X(find_f64, find) X(strfind, strfind) X(count_u8, count) X(find_first_of, ffo)                             \
                                                        X(find_first_of_u16, ffo16) X(find_bitmap, fbm) X(validate_utf8, vu8) X(base64_encode, b64e)           \
                                                            X(base64_decode, b64d) X(hex_encode, hexe) X(hex_decode, hexd) X(latin1_to_utf8, l2u)              \
                                                                X(utf8_to_latin1, u2l) X(count_utf8, cu8) X(utf8_to_utf16le, u8u16)                            \
                                                                    X(utf16le_to_utf8, u16u8) X(validate_utf16le, vu16) X(count_utf16, cu16) X(dot_i8, doti8)  \
                                                                        X(ascii_prefix, scan) X(printable_run, scan) X(json_escape, scan) X(html_escape, scan) \
                                                                            X(find_not, fnot) X(ascii_lower, casemap) X(ascii_upper, casemap) \
                                                                                X(hamming_u8, hamu8) X(fastscan_adc4, fsadc4)

#define COUNT_ONE(n, k) +1
_Static_assert(sizeof(simd_t) == (0 ENTRIES(COUNT_ONE)) * sizeof(void (*)(void)),
    "a simd_t entry has no differential case");

typedef struct {
    const char* name;
    simd_t t;
} level_t;

static level_t levels[8];
static int nlevels;
static const char* g_level;
static const char* g_entry;
static size_t g_n, g_off;
static unsigned long long g_calls;
static int g_bad, g_total_bad;

static void where(void)
{
    fprintf(stderr, "while: level=%s entry=%s n=%zu off=%zu seed=%llu\n", g_level, g_entry, g_n, g_off,
        (unsigned long long)fk_seed);
}

#define FAIL(...)                                                               \
    do {                                                                        \
        if (g_bad++ < 3) {                                                      \
            printf("FAIL %s/%s n=%zu off=%zu: ", g_level, g_entry, g_n, g_off); \
            printf(__VA_ARGS__);                                                \
            printf("\n");                                                       \
        }                                                                       \
    } while (0)

static void* held[32];
static int nheld;

static void* win(size_t off, size_t bytes, int fill)
{
    void* b = NULL;
    if (nheld == 32 || posix_memalign(&b, 64, off + bytes) != 0)
        abort();
    memset(b, fill, off);
    held[nheld++] = b;
    return (uint8_t*)b + off;
}

static void release(void)
{
    while (nheld)
        free(held[--nheld]);
}

static void canary(const void* p, size_t off, const char* what)
{
    const uint8_t* b = (const uint8_t*)p - off;
    for (size_t i = 0; i < off; i++)
        if (b[i] != 0xA5) {
            FAIL("%s: wrote %zu bytes before the output", what, off - i);
            return;
        }
}

#define OUT(bytes) win(g_off, (bytes), 0xA5)
#define IN(bytes) win(g_off, (bytes), 0xFF)

static uint32_t bits_of(float f)
{
    uint32_t u;
    memcpy(&u, &f, 4);
    return u;
}

static int same_f(float a, float b)
{
    return bits_of(a) == bits_of(b) || (a != a && b != b);
}

static int same_d(double a, double b)
{
    return memcmp(&a, &b, 8) == 0 || (a != a && b != b);
}

static int near_d(double got, double ref, double scale, double tol)
{
    if (scale > (double)FLT_MAX / 4 && scale < (double)INFINITY)
        return 1;
    if (got != got || ref != ref)
        return got != got && ref != ref;
    if (isinf(got) || isinf(ref))
        return got == ref;
    return fabs(got - ref) <= tol * scale + 4 * (double)FLT_TRUE_MIN;
}

static float rf(fk_rng_t* r, int special)
{
    static const float s[] = { 0.0f, -0.0f, INFINITY, -INFINITY, NAN, -NAN, FLT_MIN, -FLT_MIN, FLT_TRUE_MIN,
        FLT_MAX, -FLT_MAX, 1e20f, -1e20f, 1e-20f, 88.0f, -88.0f, 89.0f, -89.0f, 30.0f, -30.0f, 31.0f, -31.0f,
        10.0f, -10.0f, 11.0f, -11.0f, 6.0f, 6.001f, 1.0f, -1.0f };
    if (special == 1 && fk_chance(r, 30))
        return s[fk_below(r, sizeof s / sizeof s[0])];
    if (special == 2)
        return fk_chance(r, 50) ? 0.0f : -0.0f;
    if (fk_chance(r, 25))
        return (float)((int)fk_below(r, 5) - 2);
    return (float)((int)fk_below(r, 200001) - 100000) / 997.0f;
}

static double rd(fk_rng_t* r, int special)
{
    static const double s[] = { 0.0, -0.0, (double)INFINITY, -(double)INFINITY, (double)NAN, DBL_MIN, -DBL_MIN,
        DBL_TRUE_MIN, DBL_MAX, -DBL_MAX, 1.0, -1.0 };
    if (special == 1 && fk_chance(r, 30))
        return s[fk_below(r, sizeof s / sizeof s[0])];
    if (special == 2)
        return fk_chance(r, 50) ? 0.0 : -0.0;
    if (fk_chance(r, 25))
        return (double)((int)fk_below(r, 5) - 2);
    return (double)((int)fk_below(r, 2000001) - 1000000) / 9973.0;
}

static int32_t ri(fk_rng_t* r, int special)
{
    static const int32_t s[] = { 0, -1, 1, INT32_MAX, INT32_MIN, INT32_MAX - 1, INT32_MIN + 1 };
    if (special && fk_chance(r, 30))
        return s[fk_below(r, sizeof s / sizeof s[0])];
    return (int32_t)fk_next(r) >> fk_below(r, 24);
}

static float* fin(fk_rng_t* r, size_t n, int sp)
{
    float* p = IN(n * 4);
    for (size_t i = 0; i < n; i++)
        p[i] = rf(r, sp);
    return p;
}

static double* din(fk_rng_t* r, size_t n, int sp)
{
    double* p = IN(n * 8);
    for (size_t i = 0; i < n; i++)
        p[i] = rd(r, sp);
    return p;
}

static int32_t* iin(fk_rng_t* r, size_t n, int sp)
{
    int32_t* p = IN(n * 4);
    for (size_t i = 0; i < n; i++)
        p[i] = ri(r, sp);
    return p;
}

typedef struct {
    const simd_t* lv;
    const simd_t* ref;
    size_t entry_off;
    fk_rng_t* r;
    size_t n;
    int sp;
} ctx_t;

#define SLOT(table, c, T) (*(T*)(void*)((const char*)(table) + (c)->entry_off))

static int cmp_floats(const float* got, const float* ref, size_t n, double tol, const char* what)
{
    for (size_t i = 0; i < n; i++) {
        if (same_f(got[i], ref[i]))
            continue;
        if (tol > 0 && near_d(got[i], ref[i], fabs((double)ref[i]) > 1 ? fabs((double)ref[i]) : 1, tol))
            continue;
        FAIL("%s[%zu] = %.9g (0x%08x), scalar %.9g (0x%08x)", what, i, (double)got[i], bits_of(got[i]),
            (double)ref[i], bits_of(ref[i]));
        return 0;
    }
    return 1;
}

static double soft_tol(const char* e)
{
    if (!strcmp(e, "sigmoid") || !strcmp(e, "tanh_fast") || !strcmp(e, "silu") || !strcmp(e, "softmax")
        || !strcmp(e, "log_softmax"))
        return 1e-3;
    return 0;
}

static int cmp_fused(const float* got, const float* ref, const double* t1, const double* t2, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        double scale = fabs(t1[i]) + fabs(t2[i]);
        if ((isfinite(t1[i]) && fabs(t1[i]) > (double)FLT_MAX / 4) || (isfinite(t2[i]) && fabs(t2[i]) > (double)FLT_MAX / 4))
            continue;
        if (same_f(got[i], ref[i]) || near_d(got[i], ref[i], scale, 4.0 * FLT_EPSILON))
            continue;
        FAIL("out[%zu] = %.9g, scalar %.9g", i, (double)got[i], (double)ref[i]);
        return 0;
    }
    return 1;
}

static void k_un(ctx_t* c)
{
    typedef void (*fn)(float*, const float*, size_t);
    float* a = fin(c->r, c->n, c->sp);
    float* got = OUT(c->n * 4);
    float* ref = OUT(c->n * 4);
    float* keep = IN(c->n * 4);
    memcpy(keep, a, c->n * 4);
    SLOT(c->lv, c, fn)(got, a, c->n);
    SLOT(c->ref, c, fn)(ref, a, c->n);
    if (memcmp(keep, a, c->n * 4))
        FAIL("input modified");
    if (!strcmp(g_entry, "softmax") || !strcmp(g_entry, "log_softmax")) {
        for (size_t i = 0; i < c->n; i++)
            if (a[i] != a[i] || isinf(a[i]) || fabsf(a[i]) > 1e6f)
                return;
    }
    if (!strcmp(g_entry, "gelu")) {
        double* t1 = win(0, c->n * 8, 0);
        double* t2 = win(0, c->n * 8, 0);
        for (size_t i = 0; i < c->n; i++) {
            t1[i] = a[i];
            t2[i] = 1;
        }
        cmp_fused(got, ref, t1, t2, c->n);
        canary(got, g_off, "out");
        memcpy(got, keep, c->n * 4);
        SLOT(c->lv, c, fn)(got, got, c->n);
        cmp_fused(got, ref, t1, t2, c->n);
        return;
    }
    cmp_floats(got, ref, c->n, soft_tol(g_entry), "out");
    canary(got, g_off, "out");
    if (strcmp(g_entry, "abs")) {
        memcpy(got, keep, c->n * 4);
        SLOT(c->lv, c, fn)(got, got, c->n);
        cmp_floats(got, ref, c->n, soft_tol(g_entry), "in-place out");
    }
}

static void k_uns(ctx_t* c)
{
    typedef void (*fn)(float*, const float*, float, size_t);
    float* a = fin(c->r, c->n, c->sp);
    float s = rf(c->r, c->sp);
    float* got = OUT(c->n * 4);
    float* ref = OUT(c->n * 4);
    SLOT(c->lv, c, fn)(got, a, s, c->n);
    SLOT(c->ref, c, fn)(ref, a, s, c->n);
    if (!cmp_floats(got, ref, c->n, 0, "out"))
        printf("      scalar argument %.9g\n", (double)s);
    canary(got, g_off, "out");
    if (strcmp(g_entry, "threshold_sign")) {
        memcpy(got, a, c->n * 4);
        SLOT(c->lv, c, fn)(got, got, s, c->n);
        cmp_floats(got, ref, c->n, 0, "in-place out");
    }
}

static void k_sas(ctx_t* c)
{
    typedef void (*fn)(float*, float, const float*, float, size_t);
    float* x = fin(c->r, c->n, c->sp);
    float al = rf(c->r, c->sp), be = rf(c->r, c->sp);
    float* got = OUT(c->n * 4);
    float* ref = OUT(c->n * 4);
    double* t1 = win(0, c->n * 8, 0);
    double* t2 = win(0, c->n * 8, 0);
    for (size_t i = 0; i < c->n; i++) {
        t1[i] = (double)al * (double)x[i];
        t2[i] = be;
    }
    SLOT(c->lv, c, fn)(got, al, x, be, c->n);
    SLOT(c->ref, c, fn)(ref, al, x, be, c->n);
    cmp_fused(got, ref, t1, t2, c->n);
    canary(got, g_off, "out");
    memcpy(got, x, c->n * 4);
    SLOT(c->lv, c, fn)(got, al, got, be, c->n);
    cmp_fused(got, ref, t1, t2, c->n);
}

static void k_clamp(ctx_t* c)
{
    typedef void (*fn)(float*, const float*, float, float, size_t);
    float* a = fin(c->r, c->n, c->sp);
    float lo = rf(c->r, c->sp), hi = rf(c->r, c->sp);
    float* got = OUT(c->n * 4);
    float* ref = OUT(c->n * 4);
    if (hi < lo && fk_chance(c->r, 60)) {
        float t = lo;
        lo = hi;
        hi = t;
    }
    SLOT(c->lv, c, fn)(got, a, lo, hi, c->n);
    SLOT(c->ref, c, fn)(ref, a, lo, hi, c->n);
    if (!cmp_floats(got, ref, c->n, 0, "out"))
        printf("      lo %.9g hi %.9g\n", (double)lo, (double)hi);
    canary(got, g_off, "out");
}

static void k_bin(ctx_t* c)
{
    typedef void (*fn)(float*, const float*, const float*, size_t);
    float* a = fin(c->r, c->n, c->sp);
    float* b = fin(c->r, c->n, c->sp);
    float* got = OUT(c->n * 4);
    float* ref = OUT(c->n * 4);
    SLOT(c->lv, c, fn)(got, a, b, c->n);
    SLOT(c->ref, c, fn)(ref, a, b, c->n);
    cmp_floats(got, ref, c->n, 0, "out");
    canary(got, g_off, "out");
    if (strcmp(g_entry, "div")) {
        memcpy(got, a, c->n * 4);
        SLOT(c->lv, c, fn)(got, got, b, c->n);
        cmp_floats(got, ref, c->n, 0, "in-place out");
    }
}

static void k_fma(ctx_t* c)
{
    typedef void (*fn)(float*, const float*, const float*, size_t);
    float* a = fin(c->r, c->n, c->sp);
    float* b = fin(c->r, c->n, c->sp);
    float* got = OUT(c->n * 4);
    float* ref = OUT(c->n * 4);
    double* t1 = win(0, c->n * 8, 0);
    double* t2 = win(0, c->n * 8, 0);
    for (size_t i = 0; i < c->n; i++) {
        got[i] = ref[i] = t1[i] = rf(c->r, c->sp);
        t2[i] = (double)a[i] * (double)b[i];
    }
    SLOT(c->lv, c, fn)(got, a, b, c->n);
    SLOT(c->ref, c, fn)(ref, a, b, c->n);
    cmp_fused(got, ref, t1, t2, c->n);
    canary(got, g_off, "z");
}

static void k_axpy(ctx_t* c)
{
    typedef void (*fn)(float*, float, const float*, size_t);
    float* x = fin(c->r, c->n, c->sp);
    float al = rf(c->r, c->sp);
    float* got = OUT(c->n * 4);
    float* ref = OUT(c->n * 4);
    double* t1 = win(0, c->n * 8, 0);
    double* t2 = win(0, c->n * 8, 0);
    for (size_t i = 0; i < c->n; i++) {
        got[i] = ref[i] = t1[i] = rf(c->r, c->sp);
        t2[i] = (double)al * (double)x[i];
    }
    SLOT(c->lv, c, fn)(got, al, x, c->n);
    SLOT(c->ref, c, fn)(ref, al, x, c->n);
    cmp_fused(got, ref, t1, t2, c->n);
    canary(got, g_off, "y");
}

static void k_axpby(ctx_t* c)
{
    typedef void (*fn)(float*, float, const float*, float, const float*, size_t);
    float* x = fin(c->r, c->n, c->sp);
    float* y = fin(c->r, c->n, c->sp);
    float a = rf(c->r, c->sp), b = rf(c->r, c->sp);
    float* got = OUT(c->n * 4);
    float* ref = OUT(c->n * 4);
    double* t1 = win(0, c->n * 8, 0);
    double* t2 = win(0, c->n * 8, 0);
    for (size_t i = 0; i < c->n; i++) {
        t1[i] = (double)a * (double)x[i];
        t2[i] = (double)b * (double)y[i];
    }
    SLOT(c->lv, c, fn)(got, a, x, b, y, c->n);
    SLOT(c->ref, c, fn)(ref, a, x, b, y, c->n);
    cmp_fused(got, ref, t1, t2, c->n);
    canary(got, g_off, "z");
}

static void k_red1(ctx_t* c)
{
    typedef float (*fn)(const float*, size_t);
    float* x = fin(c->r, c->n, c->sp);
    float got = SLOT(c->lv, c, fn)(x, c->n);
    float ref = SLOT(c->ref, c, fn)(x, c->n);
    double scale = 0, sq = 0;
    int nan = 0;
    for (size_t i = 0; i < c->n; i++) {
        scale += fabs((double)x[i]);
        sq += (double)x[i] * (double)x[i];
        nan |= x[i] != x[i];
    }
    if (!strcmp(g_entry, "max") || !strcmp(g_entry, "min")) {
        if (!nan && !(got == ref))
            FAIL("%.9g, scalar %.9g", (double)got, (double)ref);
        return;
    }
    double big = 0;
    for (size_t i = 0; i < c->n; i++)
        if (isfinite(x[i]))
            big += !strncmp(g_entry, "norm_l2", 7) ? (double)x[i] * (double)x[i] : fabs((double)x[i]);
    if (big > (double)FLT_MAX / 4)
        return;
    if (!strcmp(g_entry, "norm_l2_sq"))
        scale = sq;
    if (!strcmp(g_entry, "norm_l2")) {
        scale = sqrt(sq);
        if (sq > (double)FLT_MAX / 4 || (sq != 0 && sq < 1e-30))
            return;
    }
    if (!same_f(got, ref) && !near_d(got, ref, scale, 1e-4))
        FAIL("%.9g, scalar %.9g (terms %.9g)", (double)got, (double)ref, scale);
}

static void k_red2(ctx_t* c)
{
    typedef float (*fn)(const float*, const float*, size_t);
    float* a = fin(c->r, c->n, c->sp);
    float* b = fin(c->r, c->n, c->sp);
    float got = SLOT(c->lv, c, fn)(a, b, c->n);
    float ref = SLOT(c->ref, c, fn)(a, b, c->n);
    double dot = 0, l1 = 0, sq = 0, na = 0, nb = 0, scale;
    for (size_t i = 0; i < c->n; i++) {
        double x = a[i], y = b[i];
        dot += fabs(x * y);
        l1 += fabs(x - y);
        sq += (x - y) * (x - y);
        na += x * x;
        nb += y * y;
    }
    double big = 0;
    for (size_t i = 0; i < c->n; i++) {
        double x = a[i], y = b[i], t = !strncmp(g_entry, "dot", 3) ? fabs(x * y) : !strcmp(g_entry, "dist_l1") ? fabs(x - y)
                                                                                                               : (x - y) * (x - y);
        if (isfinite(x) && isfinite(y))
            big += t;
    }
    if (strcmp(g_entry, "dist_cheb") && strcmp(g_entry, "dist_cos") && big > (double)FLT_MAX / 4)
        return;
    scale = !strncmp(g_entry, "dot", 3) ? dot : !strcmp(g_entry, "dist_l1") ? l1
        : !strcmp(g_entry, "dist_l2_sq")                                    ? sq
        : !strcmp(g_entry, "dist_l2")                                       ? sqrt(sq)
                                                                            : 1.0;
    if (!strcmp(g_entry, "dist_cheb")) {
        if (!same_f(got, ref))
            FAIL("%.9g, scalar %.9g", (double)got, (double)ref);
        return;
    }
    if (!strcmp(g_entry, "dist_cos")
        && (na > 1e30 || nb > 1e30 || (na != 0 && na < 1e-15) || (nb != 0 && nb < 1e-15)))
        return;
    if (!strcmp(g_entry, "dist_l2") && (sq > (double)FLT_MAX / 4 || (sq != 0 && sq < 1e-30)))
        return;
    if (!same_f(got, ref) && !near_d(got, ref, scale, 1e-4))
        FAIL("%.9g, scalar %.9g (terms %.9g)", (double)got, (double)ref, scale);
}

static void k_arg(ctx_t* c)
{
    typedef size_t (*fn)(const float*, size_t);
    float* x = fin(c->r, c->n, c->sp);
    size_t got = SLOT(c->lv, c, fn)(x, c->n);
    size_t ref = SLOT(c->ref, c, fn)(x, c->n);
    for (size_t i = 0; i < c->n; i++)
        if (x[i] != x[i])
            return;
    if (got != ref)
        FAIL("index %zu (%.9g), scalar %zu (%.9g)", got, got < c->n ? (double)x[got] : 0.0, ref,
            ref < c->n ? (double)x[ref] : 0.0);
}

static void k_argmm(ctx_t* c)
{
    typedef void (*fn)(const float*, size_t, size_t*, size_t*);
    float* x = fin(c->r, c->n, c->sp);
    size_t g0 = 77, g1 = 77, r0 = 88, r1 = 88;
    SLOT(c->lv, c, fn)(x, c->n, &g0, &g1);
    SLOT(c->ref, c, fn)(x, c->n, &r0, &r1);
    for (size_t i = 0; i < c->n; i++)
        if (x[i] != x[i])
            return;
    if (g0 != r0 || g1 != r1)
        FAIL("(%zu,%zu), scalar (%zu,%zu)", g0, g1, r0, r1);
}

static void k_mat(ctx_t* c)
{
    typedef void (*fn)(float*, const float*, const float*, size_t, size_t, size_t);
    size_t d = c->n, rows = 1 + fk_below(c->r, 5), cols = 1 + fk_below(c->r, 5);
    float* a = fin(c->r, rows * d, 0);
    float* b = fin(c->r, cols * d, 0);
    float* got = OUT(rows * cols * 4);
    float* ref = OUT(rows * cols * 4);
    SLOT(c->lv, c, fn)(got, a, b, rows, cols, d);
    SLOT(c->ref, c, fn)(ref, a, b, rows, cols, d);
    for (size_t i = 0; i < rows * cols; i++) {
        double scale = fabs((double)ref[i]) > 1 ? fabs((double)ref[i]) : 1;
        if (!same_f(got[i], ref[i]) && !near_d(got[i], ref[i], scale, 1e-4)) {
            FAIL("out[%zu] = %.9g, scalar %.9g (n=%zu m=%zu d=%zu)", i, (double)got[i], (double)ref[i], rows,
                cols, d);
            break;
        }
    }
    canary(got, g_off, "out");
}

static void k_ham(ctx_t* c)
{
    typedef float (*fn)(const uint32_t*, const uint32_t*, size_t);
    uint32_t* a = (uint32_t*)iin(c->r, c->n, 1);
    uint32_t* b = (uint32_t*)iin(c->r, c->n, 1);
    float got = SLOT(c->lv, c, fn)(a, b, c->n);
    float ref = SLOT(c->ref, c, fn)(a, b, c->n);
    if (got != ref)
        FAIL("%.9g, scalar %.9g", (double)got, (double)ref);
}

static void k_hamu8(ctx_t* c)
{
    typedef uint64_t (*fn)(const uint8_t*, const uint8_t*, size_t);
    size_t boff = c->sp == 1 ? g_off + 1u : g_off;
    uint8_t* a = (uint8_t*)win(g_off, c->n, 0xA5);
    uint8_t* b = (uint8_t*)win(boff, c->n, 0x5A);
    for (size_t i = 0; i < c->n; i++) {
        a[i] = (uint8_t)fk_next(c->r);
        b[i] = c->sp == 1 ? (uint8_t)~a[i] : c->sp == 2 ? a[i] : (uint8_t)fk_next(c->r);
    }
    uint64_t got = SLOT(c->lv, c, fn)(a, b, c->n);
    uint64_t ref = SLOT(c->ref, c, fn)(a, b, c->n);
    if (got != ref)
        FAIL("%llu, scalar %llu", (unsigned long long)got, (unsigned long long)ref);
}

static void k_fsadc4(ctx_t* c)
{
    typedef void (*fn)(uint16_t*, const uint8_t*, const uint8_t*, size_t, size_t);
    size_t n_vecs = c->n;
    size_t n_sub = c->sp == 1 && n_vecs <= 257u ? 257u : 1u + (size_t)fk_below(c->r, 17u);
    size_t n_blocks = n_vecs / 32u + ((n_vecs % 32u) != 0u);
    size_t lut_n = n_sub * 16u;
    size_t codes_n = n_blocks * n_sub * 16u;
    size_t uoff = c->sp == 1 ? g_off + 1u : g_off;
    uint8_t* lut = (uint8_t*)win(uoff, lut_n, 0x5A);
    uint8_t* codes = (uint8_t*)win(uoff, codes_n, 0xA5);
    uint16_t* got = (uint16_t*)OUT(n_vecs * sizeof(uint16_t));
    uint16_t* ref = (uint16_t*)OUT(n_vecs * sizeof(uint16_t));
    for (size_t i = 0; i < lut_n; i++)
        lut[i] = (uint8_t)(c->sp == 1 ? 255u : c->sp == 2 ? 0u : fk_next(c->r));
    for (size_t i = 0; i < codes_n; i++)
        codes[i] = (uint8_t)fk_next(c->r);
    SLOT(c->lv, c, fn)(got, lut, codes, n_sub, n_vecs);
    SLOT(c->ref, c, fn)(ref, lut, codes, n_sub, n_vecs);
    for (size_t i = 0; i < n_vecs; i++) {
        if (got[i] != ref[i]) {
            FAIL("out[%zu]=%u, scalar %u (n_sub=%zu n_vecs=%zu)", i, got[i], ref[i], n_sub, n_vecs);
            break;
        }
    }
    canary(got, g_off, "out");
    canary(ref, g_off, "ref");
}

static void k_one(ctx_t* c)
{
    typedef float (*fn)(float);
    for (int i = 0; i < 16; i++) {
        float x = rf(c->r, c->sp);
        float got = SLOT(c->lv, c, fn)(x);
        float ref = SLOT(c->ref, c, fn)(x);
        if (!same_f(got, ref) && !near_d(got, ref, fabs((double)ref) > 1 ? fabs((double)ref) : 1, 1e-3))
            FAIL("f(%.9g) = %.9g, scalar %.9g", (double)x, (double)got, (double)ref);
    }
}

static const float* g_topk_vals;

static int topk_cmp(const void* pa, const void* pb)
{
    uint32_t a = *(const uint32_t*)pa, b = *(const uint32_t*)pb;
    float x = g_topk_vals[a], y = g_topk_vals[b];
    if (x != x)
        x = -INFINITY;
    if (y != y)
        y = -INFINITY;
    if (x > y)
        return -1;
    if (x < y)
        return 1;
    return a < b ? -1 : a > b;
}

static void k_topk(ctx_t* c)
{
    typedef void (*fn)(const float*, uint32_t*, size_t, size_t);
    float* v = fin(c->r, c->n, c->sp);
    size_t k = fk_below(c->r, (uint32_t)c->n + 3);
    size_t m = k < c->n ? k : c->n;
    uint32_t* got = OUT(m * 4);
    uint32_t* ref = OUT(m * 4);
    SLOT(c->lv, c, fn)(v, got, c->n, k);
    SLOT(c->ref, c, fn)(v, ref, c->n, k);
    canary(got, g_off, "indices");
    for (size_t i = 0; i < m; i++)
        if (got[i] >= c->n) {
            FAIL("index %u out of range (n=%zu k=%zu)", got[i], c->n, k);
            return;
        }
    g_topk_vals = v;
    qsort(got, m, 4, topk_cmp);
    qsort(ref, m, 4, topk_cmp);
    for (size_t i = 0; i < m; i++)
        if (v[got[i]] != v[ref[i]] && !(v[got[i]] != v[got[i]] && v[ref[i]] != v[ref[i]])) {
            FAIL("rank %zu is value %.9g, scalar %.9g (k=%zu)", i, (double)v[got[i]], (double)v[ref[i]], k);
            return;
        }
    for (size_t i = 1; i < m; i++)
        if (got[i] == got[i - 1]) {
            FAIL("index %u returned twice", got[i]);
            return;
        }
}

static void k_d1(ctx_t* c)
{
    typedef double (*fn)(const double*, size_t);
    double* x = din(c->r, c->n, c->sp);
    double got = SLOT(c->lv, c, fn)(x, c->n);
    double ref = SLOT(c->ref, c, fn)(x, c->n);
    double scale = 0;
    int nan = 0;
    for (size_t i = 0; i < c->n; i++) {
        scale += fabs(x[i]);
        nan |= x[i] != x[i];
    }
    if (!strcmp(g_entry, "f64_sum")) {
        if (same_d(got, ref) || !(scale <= DBL_MAX / 4) || fabs(got - ref) <= 1e-12 * scale)
            return;
        FAIL("%.17g, scalar %.17g", got, ref);
        return;
    }
    if (!nan && !same_d(got, ref))
        FAIL("%.17g (%s), scalar %.17g (%s)", got, signbit(got) ? "neg" : "pos", ref, signbit(ref) ? "neg" : "pos");
}

static void k_d2(ctx_t* c)
{
    typedef double (*fn)(const double*, const double*, size_t);
    double* a = din(c->r, c->n, c->sp);
    double* b = din(c->r, c->n, c->sp);
    double got = SLOT(c->lv, c, fn)(a, b, c->n);
    double ref = SLOT(c->ref, c, fn)(a, b, c->n);
    double scale = 0;
    for (size_t i = 0; i < c->n; i++)
        scale += fabs(a[i] * b[i]);
    if (same_d(got, ref) || !(scale <= DBL_MAX / 4) || fabs(got - ref) <= 1e-12 * scale)
        return;
    FAIL("%.17g, scalar %.17g", got, ref);
}

static void k_dscale(ctx_t* c)
{
    typedef void (*fn)(double*, const double*, double, size_t);
    double* x = din(c->r, c->n, c->sp);
    double s = rd(c->r, c->sp);
    double* got = OUT(c->n * 8);
    double* ref = OUT(c->n * 8);
    SLOT(c->lv, c, fn)(got, x, s, c->n);
    SLOT(c->ref, c, fn)(ref, x, s, c->n);
    for (size_t i = 0; i < c->n; i++)
        if (!same_d(got[i], ref[i])) {
            FAIL("out[%zu] = %.17g, scalar %.17g", i, got[i], ref[i]);
            break;
        }
    canary(got, g_off, "out");
    memcpy(got, x, c->n * 8);
    SLOT(c->lv, c, fn)(got, got, s, c->n);
    for (size_t i = 0; i < c->n; i++)
        if (!same_d(got[i], ref[i])) {
            FAIL("in-place out[%zu] = %.17g, scalar %.17g", i, got[i], ref[i]);
            break;
        }
}

static void k_daxpy(ctx_t* c)
{
    typedef void (*fn)(double*, double, const double*, size_t);
    double* x = din(c->r, c->n, c->sp);
    double al = rd(c->r, c->sp);
    double* got = OUT(c->n * 8);
    double* ref = OUT(c->n * 8);
    double* y = IN(c->n * 8);
    for (size_t i = 0; i < c->n; i++)
        got[i] = ref[i] = y[i] = rd(c->r, c->sp);
    SLOT(c->lv, c, fn)(got, al, x, c->n);
    SLOT(c->ref, c, fn)(ref, al, x, c->n);
    for (size_t i = 0; i < c->n; i++) {
        double scale = fabs(y[i]) + fabs(al * x[i]);
        if (!same_d(got[i], ref[i]) && scale <= DBL_MAX / 4 && !(fabs(got[i] - ref[i]) <= 4 * DBL_EPSILON * scale)) {
            FAIL("y[%zu] = %.17g, scalar %.17g", i, got[i], ref[i]);
            break;
        }
    }
    canary(got, g_off, "y");
}

static void k_isum(ctx_t* c)
{
    typedef int64_t (*fn)(const int32_t*, size_t);
    int32_t* x = iin(c->r, c->n, c->sp);
    int64_t got = SLOT(c->lv, c, fn)(x, c->n);
    int64_t ref = SLOT(c->ref, c, fn)(x, c->n);
    if (got != ref)
        FAIL("%lld, scalar %lld", (long long)got, (long long)ref);
}

static void k_iext(ctx_t* c)
{
    typedef int32_t (*fn)(const int32_t*, size_t);
    int32_t* x = iin(c->r, c->n, c->sp);
    int32_t got = SLOT(c->lv, c, fn)(x, c->n);
    int32_t ref = SLOT(c->ref, c, fn)(x, c->n);
    if (got != ref)
        FAIL("%d, scalar %d", got, ref);
}

static void k_idot(ctx_t* c)
{
    typedef double (*fn)(const int32_t*, const int32_t*, size_t);
    int32_t* a = iin(c->r, c->n, c->sp);
    int32_t* b = iin(c->r, c->n, c->sp);
    double got = SLOT(c->lv, c, fn)(a, b, c->n);
    double ref = SLOT(c->ref, c, fn)(a, b, c->n);
    double scale = 0;
    for (size_t i = 0; i < c->n; i++)
        scale += fabs((double)a[i] * (double)b[i]);
    if (!(fabs(got - ref) <= 1e-12 * scale))
        FAIL("%.17g, scalar %.17g", got, ref);
}

static void cmp_i32(const int32_t* got, const int32_t* ref, size_t n, const char* what)
{
    for (size_t i = 0; i < n; i++)
        if (got[i] != ref[i]) {
            FAIL("%s[%zu] = %d, scalar %d", what, i, got[i], ref[i]);
            return;
        }
}

static void k_ibin(ctx_t* c)
{
    typedef void (*fn)(int32_t*, const int32_t*, const int32_t*, size_t);
    int32_t* a = iin(c->r, c->n, c->sp);
    int32_t* b = iin(c->r, c->n, c->sp);
    int32_t* got = OUT(c->n * 4);
    int32_t* ref = OUT(c->n * 4);
    SLOT(c->lv, c, fn)(got, a, b, c->n);
    SLOT(c->ref, c, fn)(ref, a, b, c->n);
    cmp_i32(got, ref, c->n, "out");
    canary(got, g_off, "out");
}

static void k_iscale(ctx_t* c)
{
    typedef void (*fn)(int32_t*, const int32_t*, int32_t, size_t);
    int32_t* a = iin(c->r, c->n, c->sp);
    int32_t s = ri(c->r, c->sp);
    int32_t* got = OUT(c->n * 4);
    int32_t* ref = OUT(c->n * 4);
    SLOT(c->lv, c, fn)(got, a, s, c->n);
    SLOT(c->ref, c, fn)(ref, a, s, c->n);
    cmp_i32(got, ref, c->n, "out");
    canary(got, g_off, "out");
    memcpy(got, a, c->n * 4);
    SLOT(c->lv, c, fn)(got, got, s, c->n);
    cmp_i32(got, ref, c->n, "in-place out");
}

static void k_icum(ctx_t* c)
{
    typedef void (*fn)(int32_t*, const int32_t*, size_t);
    int32_t* a = iin(c->r, c->n, c->sp);
    int32_t* got = OUT(c->n * 4);
    int32_t* ref = OUT(c->n * 4);
    SLOT(c->lv, c, fn)(got, a, c->n);
    SLOT(c->ref, c, fn)(ref, a, c->n);
    cmp_i32(got, ref, c->n, "out");
    canary(got, g_off, "out");
    memcpy(got, a, c->n * 4);
    SLOT(c->lv, c, fn)(got, got, c->n);
    cmp_i32(got, ref, c->n, "in-place out");
}

static void k_fcum(ctx_t* c)
{
    typedef void (*fn)(float*, const float*, size_t);
    float* a = fin(c->r, c->n, c->sp);
    if (c->n && fk_chance(c->r, 50))
        for (size_t i = 0; i < c->n; i++)
            a[i] = i < c->n / 3 ? (fk_chance(c->r, 50) ? -0.0f : 0.0f) : a[i];
    if (c->n > 8 && fk_chance(c->r, 30))
        a[fk_below(c->r, 4)] = 1.0f;
    float* got = OUT(c->n * 4);
    float* ref = OUT(c->n * 4);
    double run = 0;
    int exact = !strcmp(g_entry, "f32_cummax");
    SLOT(c->lv, c, fn)(got, a, c->n);
    SLOT(c->ref, c, fn)(ref, a, c->n);
    for (size_t i = 0; i < c->n; i++) {
        run += fabs((double)a[i]);
        if (exact ? !same_f(got[i], ref[i]) : (!same_f(got[i], ref[i]) && !near_d(got[i], ref[i], run, 1e-5))) {
            FAIL("out[%zu] = %.9g (0x%08x), scalar %.9g (0x%08x)", i, (double)got[i], bits_of(got[i]),
                (double)ref[i], bits_of(ref[i]));
            break;
        }
    }
    canary(got, g_off, "out");
    memcpy(ref, got, c->n * 4);
    memcpy(got, a, c->n * 4);
    SLOT(c->lv, c, fn)(got, got, c->n);
    cmp_floats(got, ref, c->n, 1e-5, "in-place out");
}

#define FIND_CASE(T, GEN, NEEDLE_FROM)                                    \
    do {                                                                  \
        typedef size_t (*fn)(const T*, T, size_t);                        \
        T needle = NEEDLE_FROM;                                           \
        T* p = win(g_off, c->n * sizeof(T), 0);                           \
        for (size_t k = 0; k < g_off / sizeof(T); k++)                    \
            memcpy((char*)p - g_off + k * sizeof(T), &needle, sizeof(T)); \
        for (size_t i = 0; i < c->n; i++) {                               \
            T v = GEN;                                                    \
            if (fk_chance(c->r, c->sp ? 20 : 1))                          \
                v = needle;                                               \
            p[i] = v;                                                     \
        }                                                                 \
        size_t got = SLOT(c->lv, c, fn)(p, needle, c->n);                 \
        size_t ref = SLOT(c->ref, c, fn)(p, needle, c->n);                \
        if (got != ref)                                                   \
            FAIL("found %zd, scalar %zd", (ssize_t)got, (ssize_t)ref);    \
    } while (0)

static void k_find(ctx_t* c)
{
    if (!strcmp(g_entry, "find_u8"))
        FIND_CASE(uint8_t, (uint8_t)fk_next(c->r), (uint8_t)fk_next(c->r));
    else if (!strcmp(g_entry, "find_u16"))
        FIND_CASE(uint16_t, (uint16_t)(fk_next(c->r) & 0x0303), (uint16_t)(fk_next(c->r) & 0x0303));
    else if (!strcmp(g_entry, "find_u32"))
        FIND_CASE(uint32_t, (uint32_t)(fk_next(c->r) & 0x00030003), (uint32_t)(fk_next(c->r) & 0x00030003));
    else if (!strcmp(g_entry, "find_f32"))
        FIND_CASE(float, rf(c->r, 1), rf(c->r, 1));
    else
        FIND_CASE(double, rd(c->r, 1), rd(c->r, 1));
}

static uint8_t* bin_bytes(ctx_t* c, size_t n, int decoy, const char* alpha, size_t na)
{
    uint8_t* p = win(g_off, n, decoy);
    for (size_t i = 0; i < n; i++)
        p[i] = (alpha && !fk_chance(c->r, 3)) ? (uint8_t)alpha[fk_below(c->r, (uint32_t)na)] : (uint8_t)fk_next(c->r);
    return p;
}

static void k_strfind(ctx_t* c)
{
    typedef size_t (*fn)(const uint8_t*, size_t, const uint8_t*, size_t);
    size_t m = fk_below(c->r, 4) == 0 ? fk_below(c->r, 70) : fk_below(c->r, 6);
    uint8_t* pat = bin_bytes(c, m, 'a', "ab", 2);
    uint8_t* t = bin_bytes(c, c->n, m ? pat[0] : 'a', "ab", c->sp ? 1 : 2);
    if (m && m <= c->n && fk_chance(c->r, 60)) {
        size_t at = fk_chance(c->r, 50) ? c->n - m : fk_below(c->r, (uint32_t)(c->n - m + 1));
        memcpy(t + at, pat, m);
    }
    size_t got = SLOT(c->lv, c, fn)(t, c->n, pat, m);
    size_t ref = SLOT(c->ref, c, fn)(t, c->n, pat, m);
    if (got != ref)
        FAIL("m=%zu found %zd, scalar %zd", m, (ssize_t)got, (ssize_t)ref);
}

static void k_count(ctx_t* c)
{
    typedef size_t (*fn)(const uint8_t*, uint8_t, size_t);
    uint8_t needle = (uint8_t)fk_next(c->r);
    uint8_t* p = win(g_off, c->n, needle);
    for (size_t i = 0; i < c->n; i++)
        p[i] = fk_chance(c->r, c->sp ? 90 : 5) ? needle : (uint8_t)fk_next(c->r);
    size_t got = SLOT(c->lv, c, fn)(p, needle, c->n);
    size_t ref = SLOT(c->ref, c, fn)(p, needle, c->n);
    if (got != ref)
        FAIL("%zu, scalar %zu", got, ref);
}

static void k_ffo(ctx_t* c)
{
    typedef size_t (*fn)(const uint8_t*, size_t, const uint8_t*, size_t);
    size_t sl = fk_below(c->r, 5) == 0 ? fk_below(c->r, 40) : fk_below(c->r, 9);
    uint8_t* set = bin_bytes(c, sl, 0, NULL, 0);
    uint8_t* p = win(g_off, c->n, sl ? set[0] : 0);
    for (size_t i = 0; i < c->n; i++)
        p[i] = sl && fk_chance(c->r, c->sp ? 10 : 1) ? set[fk_below(c->r, (uint32_t)sl)] : (uint8_t)fk_next(c->r);
    size_t got = SLOT(c->lv, c, fn)(p, c->n, set, sl);
    size_t ref = SLOT(c->ref, c, fn)(p, c->n, set, sl);
    if (got != ref)
        FAIL("setlen=%zu found %zd, scalar %zd", sl, (ssize_t)got, (ssize_t)ref);
}

static void k_ffo16(ctx_t* c)
{
    typedef size_t (*fn)(const uint16_t*, size_t, const uint16_t*, size_t);
    size_t sl = fk_below(c->r, 5) == 0 ? fk_below(c->r, 24) : fk_below(c->r, 6);
    uint16_t* set = win(g_off & ~(size_t)1, sl * 2, 0);
    for (size_t i = 0; i < sl; i++)
        set[i] = (uint16_t)(fk_next(c->r) & 0x0f0f);
    uint16_t* p = win(g_off & ~(size_t)1, c->n * 2, 0);
    for (size_t k = 0; k < g_off / 2; k++)
        p[-(ptrdiff_t)k - 1] = sl ? set[0] : 0;
    for (size_t i = 0; i < c->n; i++)
        p[i] = sl && fk_chance(c->r, c->sp ? 10 : 1) ? set[fk_below(c->r, (uint32_t)sl)] : (uint16_t)fk_next(c->r);
    size_t got = SLOT(c->lv, c, fn)(p, c->n, set, sl);
    size_t ref = SLOT(c->ref, c, fn)(p, c->n, set, sl);
    if (got != ref)
        FAIL("setlen=%zu found %zd, scalar %zd", sl, (ssize_t)got, (ssize_t)ref);
}

static void k_fbm(ctx_t* c)
{
    typedef size_t (*fn)(const uint8_t*, size_t, const uint8_t*);
    uint8_t* bm = win(g_off, 32, 0xFF);
    uint32_t density = fk_below(c->r, 4);
    memset(bm, 0, 32);
    for (int b = 0; b < 256; b++)
        if (fk_chance(c->r, density == 0 ? 1 : density == 1 ? 5
                    : density == 2                          ? 50
                                                            : 99))
            bm[b >> 3] |= (uint8_t)(1u << (b & 7));
    int decoy = 0;
    for (int b = 0; b < 256; b++)
        if (bm[b >> 3] >> (b & 7) & 1)
            decoy = b;
    uint8_t* p = win(g_off, c->n, decoy);
    for (size_t i = 0; i < c->n; i++) {
        int b = (int)fk_below(c->r, 256);
        for (int tries = 0; tries < 8 && (bm[b >> 3] >> (b & 7) & 1) && !fk_chance(c->r, 3); tries++)
            b = (int)fk_below(c->r, 256);
        p[i] = (uint8_t)b;
    }
    size_t got = SLOT(c->lv, c, fn)(p, c->n, bm);
    size_t ref = SLOT(c->ref, c, fn)(p, c->n, bm);
    if (got != ref)
        FAIL("found %zd, scalar %zd", (ssize_t)got, (ssize_t)ref);
}

static size_t utf8_gen(ctx_t* c, uint8_t* p, size_t n, int corrupt, uint32_t maxcp)
{
    size_t o = 0;
    uint32_t ascii = fk_below(c->r, 3) == 0 ? 50 : 96;
    while (o < n) {
        uint32_t cp;
        if (fk_chance(c->r, ascii))
            cp = fk_below(c->r, 128);
        else
            cp = fk_chance(c->r, 40)  ? 0x80 + fk_below(c->r, 0x80)
                : fk_chance(c->r, 50) ? fk_below(c->r, 0x800)
                : fk_chance(c->r, 50) ? fk_below(c->r, 0x10000)
                                      : 0x10000 + fk_below(c->r, 0x100000);
        if (cp > maxcp)
            cp &= 0xFF;
        if (cp >= 0xD800 && cp <= 0xDFFF)
            cp = 0x20;
        size_t l = cp < 0x80 ? 1 : cp < 0x800 ? 2
            : cp < 0x10000                    ? 3
                                              : 4;
        if (o + l > n) {
            p[o++] = (uint8_t)('a' + fk_below(c->r, 26));
            continue;
        }
        if (l == 1)
            p[o] = (uint8_t)cp;
        else if (l == 2) {
            p[o] = (uint8_t)(0xC0 | (cp >> 6));
            p[o + 1] = (uint8_t)(0x80 | (cp & 0x3F));
        } else if (l == 3) {
            p[o] = (uint8_t)(0xE0 | (cp >> 12));
            p[o + 1] = (uint8_t)(0x80 | ((cp >> 6) & 0x3F));
            p[o + 2] = (uint8_t)(0x80 | (cp & 0x3F));
        } else {
            p[o] = (uint8_t)(0xF0 | (cp >> 18));
            p[o + 1] = (uint8_t)(0x80 | ((cp >> 12) & 0x3F));
            p[o + 2] = (uint8_t)(0x80 | ((cp >> 6) & 0x3F));
            p[o + 3] = (uint8_t)(0x80 | (cp & 0x3F));
        }
        o += l;
    }
    if (corrupt && n) {
        static const uint8_t bad[] = { 0x80, 0xBF, 0xC0, 0xC1, 0xC2, 0xE0, 0xED, 0xF0, 0xF4, 0xF5, 0xFF, 0xA0, 0x9F, 0x90, 0x8F };
        int k = 1 + (int)fk_below(c->r, 3);
        while (k--)
            p[fk_below(c->r, (uint32_t)n)] = bad[fk_below(c->r, sizeof bad)];
    }
    return o;
}

static void k_vu8(ctx_t* c)
{
    typedef size_t (*fn)(const uint8_t*, size_t);
    uint8_t* p = win(g_off, c->n, 0x80);
    utf8_gen(c, p, c->n, c->sp, 0x10FFFF);
    size_t got = SLOT(c->lv, c, fn)(p, c->n);
    size_t ref = SLOT(c->ref, c, fn)(p, c->n);
    if (got != ref)
        FAIL("valid prefix %zu, scalar %zu", got, ref);
}

static void k_cu8(ctx_t* c)
{
    typedef size_t (*fn)(const uint8_t*, size_t);
    uint8_t* p = bin_bytes(c, c->n, 'a', c->sp ? "a\x80\xbf\xc2" : NULL, 4);
    size_t got = SLOT(c->lv, c, fn)(p, c->n);
    size_t ref = SLOT(c->ref, c, fn)(p, c->n);
    if (got != ref)
        FAIL("%zu, scalar %zu", got, ref);
}

static void cmp_bytes(const uint8_t* got, const uint8_t* ref, size_t n, const char* what)
{
    for (size_t i = 0; i < n; i++)
        if (got[i] != ref[i]) {
            FAIL("%s[%zu] = 0x%02x, scalar 0x%02x (len %zu)", what, i, got[i], ref[i], n);
            return;
        }
}

static void k_l2u(ctx_t* c)
{
    typedef size_t (*fn)(const uint8_t*, size_t, uint8_t*);
    uint8_t* p = bin_bytes(c, c->n, 0xFF, c->sp ? "abcdefgh\x80\xff" : NULL, 10);
    uint8_t* got = OUT(2 * c->n);
    uint8_t* ref = OUT(2 * c->n);
    size_t gl = SLOT(c->lv, c, fn)(p, c->n, got);
    size_t rl = SLOT(c->ref, c, fn)(p, c->n, ref);
    if (gl != rl)
        FAIL("length %zu, scalar %zu", gl, rl);
    else
        cmp_bytes(got, ref, rl, "out");
    canary(got, g_off, "out");
}

static void k_u2l(ctx_t* c)
{
    typedef int (*fn)(const uint8_t*, size_t, uint8_t*, size_t*);
    uint8_t* p = win(g_off, c->n, 0x80);
    utf8_gen(c, p, c->n, fk_chance(c->r, 30), c->sp ? 0x10FFFF : 0xFF);
    uint8_t* got = OUT(c->n);
    uint8_t* ref = OUT(c->n);
    size_t gl = 0, rl = 0;
    int gr = SLOT(c->lv, c, fn)(p, c->n, got, &gl);
    int rr = SLOT(c->ref, c, fn)(p, c->n, ref, &rl);
    if (gr != rr)
        FAIL("rc %d, scalar %d", gr, rr);
    else if (!rr) {
        if (gl != rl)
            FAIL("length %zu, scalar %zu", gl, rl);
        else
            cmp_bytes(got, ref, rl, "out");
    }
    canary(got, g_off, "out");
}

static void k_u8u16(ctx_t* c)
{
    typedef int (*fn)(const uint8_t*, size_t, uint16_t*, size_t*);
    uint8_t* p = win(g_off, c->n, 0x80);
    utf8_gen(c, p, c->n, c->sp && fk_chance(c->r, 60), 0x10FFFF);
    uint16_t* got = win(g_off & ~(size_t)1, 2 * c->n, 0xA5);
    uint16_t* ref = win(g_off & ~(size_t)1, 2 * c->n, 0xA5);
    size_t gl = 0, rl = 0;
    int gr = SLOT(c->lv, c, fn)(p, c->n, got, &gl);
    int rr = SLOT(c->ref, c, fn)(p, c->n, ref, &rl);
    if (gr != rr)
        FAIL("rc %d, scalar %d", gr, rr);
    else if (!rr) {
        if (gl != rl)
            FAIL("units %zu, scalar %zu", gl, rl);
        else
            cmp_bytes((uint8_t*)got, (uint8_t*)ref, 2 * rl, "out");
    }
    canary(got, g_off & ~(size_t)1, "out");
}

static uint16_t* u16_gen(ctx_t* c, size_t n)
{
    uint16_t* p = win(g_off & ~(size_t)1, n * 2, 0xDD);
    uint32_t ascii = fk_below(c->r, 3) == 0 ? 40 : 96;
    for (size_t i = 0; i < n; i++) {
        if (fk_chance(c->r, ascii))
            p[i] = (uint16_t)fk_below(c->r, 128);
        else if (fk_chance(c->r, 30) && i + 1 < n) {
            p[i] = (uint16_t)(0xD800 + fk_below(c->r, 0x400));
            p[++i] = (uint16_t)(0xDC00 + fk_below(c->r, 0x400));
        } else if (c->sp && fk_chance(c->r, 20))
            p[i] = (uint16_t)(0xD800 + fk_below(c->r, 0x800));
        else {
            uint32_t v = fk_chance(c->r, 50) ? fk_below(c->r, 0x800) : fk_below(c->r, 0x10000);
            p[i] = (uint16_t)(v >= 0xD800 && v <= 0xDFFF ? 0xE000 : v);
        }
    }
    return p;
}

static void k_u16u8(ctx_t* c)
{
    typedef int (*fn)(const uint16_t*, size_t, uint8_t*, size_t*);
    uint16_t* p = u16_gen(c, c->n);
    uint8_t* got = OUT(3 * c->n);
    uint8_t* ref = OUT(3 * c->n);
    size_t gl = 0, rl = 0;
    int gr = SLOT(c->lv, c, fn)(p, c->n, got, &gl);
    int rr = SLOT(c->ref, c, fn)(p, c->n, ref, &rl);
    if (gr != rr)
        FAIL("rc %d, scalar %d", gr, rr);
    else if (!rr) {
        if (gl != rl)
            FAIL("length %zu, scalar %zu", gl, rl);
        else
            cmp_bytes(got, ref, rl, "out");
    }
    canary(got, g_off, "out");
}

static void k_vu16(ctx_t* c)
{
    typedef int (*fn)(const uint16_t*, size_t);
    uint16_t* p = u16_gen(c, c->n);
    int got = SLOT(c->lv, c, fn)(p, c->n);
    int ref = SLOT(c->ref, c, fn)(p, c->n);
    if (got != ref)
        FAIL("%d, scalar %d", got, ref);
}

static void k_cu16(ctx_t* c)
{
    typedef size_t (*fn)(const uint16_t*, size_t);
    uint16_t* p = u16_gen(c, c->n);
    size_t got = SLOT(c->lv, c, fn)(p, c->n);
    size_t ref = SLOT(c->ref, c, fn)(p, c->n);
    if (got != ref)
        FAIL("%zu, scalar %zu", got, ref);
}

static void k_b64e(ctx_t* c)
{
    typedef size_t (*fn)(const uint8_t*, size_t, char*);
    uint8_t* p = bin_bytes(c, c->n, 0xFF, NULL, 0);
    size_t cap = (c->n + 2) / 3 * 4;
    uint8_t* got = OUT(cap);
    uint8_t* ref = OUT(cap);
    size_t gl = SLOT(c->lv, c, fn)(p, c->n, (char*)got);
    size_t rl = SLOT(c->ref, c, fn)(p, c->n, (char*)ref);
    if (gl != rl)
        FAIL("length %zu, scalar %zu", gl, rl);
    else
        cmp_bytes(got, ref, rl, "out");
    canary(got, g_off, "out");
}

static void k_b64d(ctx_t* c)
{
    typedef size_t (*fn)(const char*, size_t, uint8_t*);
    static const char al[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t n = c->n;
    if (!fk_chance(c->r, 10))
        n &= ~(size_t)3;
    uint8_t* p = win(g_off, n, '=');
    for (size_t i = 0; i < n; i++)
        p[i] = (uint8_t)al[fk_below(c->r, 64)];
    if (n >= 4 && fk_chance(c->r, 50)) {
        p[n - 1] = '=';
        if (fk_chance(c->r, 50))
            p[n - 2] = '=';
    }
    if (n && c->sp && fk_chance(c->r, 60))
        p[fk_below(c->r, (uint32_t)n)] = (uint8_t)(fk_chance(c->r, 40) ? '=' : fk_next(c->r));
    size_t cap = n / 4 * 3;
    if (n >= 4 && !(n & 3)) {
        cap -= p[n - 1] == '=';
        cap -= p[n - 1] == '=' && p[n - 2] == '=';
    }
    uint8_t* got = OUT(cap);
    uint8_t* ref = OUT(n / 4 * 3);
    size_t rl = SLOT(c->ref, c, fn)((char*)p, n, ref);
    if (rl == SIZE_MAX) {
        uint8_t* wide = OUT(n / 4 * 3);
        size_t gl = SLOT(c->lv, c, fn)((char*)p, n, wide);
        if (gl != SIZE_MAX)
            FAIL("accepted invalid input of length %zu (%zu bytes)", n, gl);
        canary(wide, g_off, "out");
        return;
    }
    size_t gl = SLOT(c->lv, c, fn)((char*)p, n, got);
    if (gl != rl)
        FAIL("length %zd, scalar %zd (input %zu)", (ssize_t)gl, (ssize_t)rl, n);
    else
        cmp_bytes(got, ref, rl, "out");
    canary(got, g_off, "out");
}

static void k_hexe(ctx_t* c)
{
    typedef void (*fn)(const uint8_t*, size_t, char*);
    uint8_t* p = bin_bytes(c, c->n, 0xFF, NULL, 0);
    uint8_t* got = OUT(2 * c->n);
    uint8_t* ref = OUT(2 * c->n);
    SLOT(c->lv, c, fn)(p, c->n, (char*)got);
    SLOT(c->ref, c, fn)(p, c->n, (char*)ref);
    cmp_bytes(got, ref, 2 * c->n, "out");
    canary(got, g_off, "out");
}

static void k_hexd(ctx_t* c)
{
    typedef size_t (*fn)(const char*, size_t, uint8_t*);
    static const char al[] = "0123456789abcdefABCDEF";
    size_t n = c->n;
    if (!fk_chance(c->r, 10))
        n &= ~(size_t)1;
    uint8_t* p = win(g_off, n, 'g');
    for (size_t i = 0; i < n; i++)
        p[i] = (uint8_t)al[fk_below(c->r, 22)];
    if (n && c->sp && fk_chance(c->r, 60))
        p[fk_below(c->r, (uint32_t)n)] = (uint8_t)(fk_chance(c->r, 40) ? "/:@G`g"[fk_below(c->r, 6)] : fk_next(c->r));
    uint8_t* got = OUT(n / 2);
    uint8_t* ref = OUT(n / 2);
    size_t gl = SLOT(c->lv, c, fn)((char*)p, n, got);
    size_t rl = SLOT(c->ref, c, fn)((char*)p, n, ref);
    if (gl != rl)
        FAIL("length %zd, scalar %zd (input %zu)", (ssize_t)gl, (ssize_t)rl, n);
    else if (rl != SIZE_MAX)
        cmp_bytes(got, ref, rl, "out");
    canary(got, g_off, "out");
}

static void k_doti8(ctx_t* c)
{
    typedef int32_t (*fn)(const int8_t*, const int8_t*, size_t);
    int8_t* a = (int8_t*)bin_bytes(c, c->n, 0x80, c->sp ? "\x80\x7f" : NULL, 2);
    int8_t* b = (int8_t*)bin_bytes(c, c->n, 0x80, c->sp ? "\x80\x7f" : NULL, 2);
    int32_t got = SLOT(c->lv, c, fn)(a, b, c->n);
    int32_t ref = SLOT(c->ref, c, fn)(a, b, c->n);
    if (got != ref)
        FAIL("%d, scalar %d", got, ref);
}

static int stops(const char* e, uint8_t b)
{
    if (!strcmp(e, "ascii_prefix"))
        return b >= 0x80;
    if (!strcmp(e, "printable_run"))
        return b < 0x20 || b > 0x7E;
    if (!strcmp(e, "json_escape"))
        return b < 0x20 || b == 0x22 || b == 0x5C;
    return b == 0x26 || b == 0x3C || b == 0x3E || b == 0x22 || b == 0x27;
}

static size_t model_stop(const char* e, const uint8_t* p, size_t n)
{
    size_t i = 0;
    while (i < n && !stops(e, p[i]))
        i++;
    return i;
}

static void k_scan(ctx_t* c)
{
    typedef size_t (*fn)(const uint8_t*, size_t);
    int decoy = !strcmp(g_entry, "ascii_prefix") ? 0x80 : !strcmp(g_entry, "html_escape") ? '&'
                                                                                          : 1;
    uint8_t* p = win(g_off, c->n, decoy);
    uint32_t rate = c->sp == 0 ? 0 : c->sp == 1 ? 2
                                                : 40;
    for (size_t i = 0; i < c->n; i++) {
        uint8_t b = (uint8_t)fk_next(c->r);
        if (stops(g_entry, b) && !fk_chance(c->r, rate))
            b = 'a';
        p[i] = b;
    }
    size_t got = SLOT(c->lv, c, fn)(p, c->n);
    size_t ref = SLOT(c->ref, c, fn)(p, c->n);
    size_t want = model_stop(g_entry, p, c->n);
    if (got != want || ref != want)
        FAIL("got %zu, scalar %zu, model %zu", got, ref, want);
}

static void k_fnot(ctx_t* c)
{
    typedef size_t (*fn)(const uint8_t*, size_t, const uint8_t*, size_t);
    size_t sl = fk_below(c->r, 13);
    uint8_t* set = bin_bytes(c, sl, 0, NULL, 0);
    uint8_t in[256] = { 0 };
    for (size_t k = 0; k < sl; k++)
        in[set[k]] = 1;
    int out = 0;
    while (out < 255 && in[out])
        out++;
    uint8_t* p = win(g_off, c->n, out);
    uint32_t rate = c->sp == 0 ? 0 : c->sp == 1 ? 2
                                                : 40;
    for (size_t i = 0; i < c->n; i++)
        p[i] = sl && !fk_chance(c->r, rate) ? set[fk_below(c->r, (uint32_t)sl)] : (uint8_t)fk_next(c->r);
    size_t got = SLOT(c->lv, c, fn)(p, c->n, set, sl);
    size_t ref = SLOT(c->ref, c, fn)(p, c->n, set, sl);
    size_t want = 0;
    while (want < c->n && in[p[want]])
        want++;
    if (got != want || ref != want)
        FAIL("setlen=%zu got %zu, scalar %zu, model %zu", sl, got, ref, want);
}

static uint8_t model_case(const char* e, uint8_t b)
{
    if (!strcmp(e, "ascii_lower"))
        return b >= 'A' && b <= 'Z' ? (uint8_t)(b + 32) : b;
    return b >= 'a' && b <= 'z' ? (uint8_t)(b - 32) : b;
}

static void k_casemap(ctx_t* c)
{
    typedef void (*fn)(uint8_t*, const uint8_t*, size_t);
    uint8_t* p = bin_bytes(c, c->n, 'A', c->sp ? "AZaz@[`{\xc1\xe1" : NULL, 10);
    uint8_t* got = OUT(c->n);
    uint8_t* ref = OUT(c->n);
    SLOT(c->lv, c, fn)(got, p, c->n);
    SLOT(c->ref, c, fn)(ref, p, c->n);
    for (size_t i = 0; i < c->n; i++)
        if (got[i] != model_case(g_entry, p[i]) || ref[i] != got[i]) {
            FAIL("out[%zu] = 0x%02x from 0x%02x, scalar 0x%02x", i, got[i], p[i], ref[i]);
            break;
        }
    canary(got, g_off, "out");
    memcpy(got, p, c->n);
    SLOT(c->lv, c, fn)(got, got, c->n);
    cmp_bytes(got, ref, c->n, "in-place out");
}

static void every_byte(const simd_t* lv, const char* only)
{
    static const size_t lens[] = { 1, 7, 8, 9, 15, 16, 17, 31, 32, 33, 47, 63, 64, 65, 127, 128, 129, 200 };
    static const char* names[] = { "ascii_prefix", "printable_run", "json_escape", "html_escape" };
    size_t (*fns[])(const uint8_t*, size_t) = { lv->ascii_prefix, lv->printable_run, lv->json_escape, lv->html_escape };
    for (int e = 0; e < 4; e++) {
        if (only && strcmp(only, names[e]))
            continue;
        g_entry = names[e];
        g_bad = 0;
        for (size_t li = 0; li < sizeof lens / sizeof lens[0] && g_bad < 3; li++) {
            size_t n = lens[li];
            uint8_t* p = win(0, n, 0);
            memset(p, 'a', n);
            g_n = n;
            for (size_t at = 0; at < n && g_bad < 3; at++) {
                for (int b = 0; b < 256; b++) {
                    p[at] = (uint8_t)b;
                    size_t want = stops(g_entry, (uint8_t)b) ? at : n;
                    size_t got = fns[e](p, n);
                    g_calls++;
                    if (got != want) {
                        FAIL("byte 0x%02x at %zu: got %zu want %zu", b, at, got, want);
                        break;
                    }
                }
                p[at] = 'a';
            }
            release();
        }
        if (g_bad)
            g_total_bad++;
    }
}

typedef struct {
    const char* name;
    size_t off;
    void (*run)(ctx_t*);
    size_t elem;
} entry_t;

#define ROW(n, k) { #n, offsetof(simd_t, n), k_##k, sizeof(ELEM_##k) },
typedef float ELEM_red1, ELEM_red2, ELEM_arg, ELEM_argmm, ELEM_bin, ELEM_un, ELEM_uns, ELEM_sas, ELEM_fma,
    ELEM_axpy, ELEM_axpby, ELEM_mat, ELEM_one, ELEM_topk, ELEM_clamp, ELEM_fcum;
typedef uint32_t ELEM_ham, ELEM_isum, ELEM_iext, ELEM_idot, ELEM_ibin, ELEM_iscale, ELEM_icum;
typedef double ELEM_d1, ELEM_d2, ELEM_dscale, ELEM_daxpy;
typedef uint8_t ELEM_find, ELEM_strfind, ELEM_count, ELEM_ffo, ELEM_fbm, ELEM_vu8, ELEM_b64e, ELEM_b64d,
    ELEM_hexe, ELEM_hexd, ELEM_l2u, ELEM_u2l, ELEM_cu8, ELEM_u8u16, ELEM_doti8;
typedef uint8_t ELEM_scan, ELEM_fnot, ELEM_casemap, ELEM_hamu8;
typedef uint16_t ELEM_ffo16, ELEM_u16u8, ELEM_vu16, ELEM_cu16, ELEM_fsadc4;

static const entry_t entries[] = { ENTRIES(ROW) };

static size_t elem_of(const entry_t* e)
{
    if (!strcmp(e->name, "find_u16"))
        return 2;
    if (!strcmp(e->name, "find_u32") || !strcmp(e->name, "find_f32"))
        return 4;
    if (!strcmp(e->name, "find_f64"))
        return 8;
    return e->elem;
}

static void one(const entry_t* e, ctx_t* c, size_t n, size_t off, int sp)
{
    g_n = c->n = n;
    g_off = off;
    c->sp = sp;
    e->run(c);
    release();
    g_calls++;
}

static void run_entry(const entry_t* e, const simd_t* lv, const simd_t* ref, uint32_t rounds)
{
    static const size_t big[] = { 255, 256, 257, 511, 512, 513, 1023, 1025, 4096, 4099 };
    fk_rng_t r = { fk_seed ^ (uint64_t)(e->off + 1) * 0x9E3779B97F4A7C15ULL };
    ctx_t c = { lv, ref, e->off, &r, 0, 0 };
    size_t es = elem_of(e), top = 3 * (64 / es) + 3;
    int mat = e->run == k_mat;
    g_entry = e->name;
    g_bad = 0;
    for (size_t n = 0; n <= top && g_bad < 3; n++)
        for (size_t off = 0; off < 64 && g_bad < 3; off += es)
            one(e, &c, n, off, (int)((n + off / es) % 3));
    for (size_t i = 0; i < sizeof big / sizeof big[0] && !mat && g_bad < 3; i++)
        for (size_t off = 0; off < 64 && g_bad < 3; off += es * 3)
            one(e, &c, big[i], off, (int)(i % 2));
    for (uint32_t i = 0; i < rounds && g_bad < 3; i++) {
        size_t n = fk_below(&r, (uint32_t)top + 1);
        one(e, &c, n, es * fk_below(&r, (uint32_t)(64 / es)), (int)fk_below(&r, 3));
    }
    if (g_bad) {
        printf("FAIL: %s/%s: %d failing case(s) before stopping\n", g_level, e->name, g_bad);
        g_total_bad++;
    }
}

static void add_level(const char* name, const simd_t* t)
{
    levels[nlevels].name = name;
    levels[nlevels].t = *t;
    nlevels++;
}

static void build_levels(void)
{
    uint64_t caps = cpu_features();
    simd_t cur = simd_scalar;
    simd_override_swar(&cur);
    add_level("swar", &cur);
#if defined(__x86_64__)
    if (caps & CPU_SSE42) {
        simd_override_sse42(&cur);
        add_level("sse42", &cur);
    }
    if (caps & CPU_AVX2) {
        simd_override_avx2(&cur);
        simd_ai_init(&cur, CPU_AVX2);
        add_level("avx2", &cur);
        if (caps & CPU_AVX_VNNI) {
            simd_override_avxvnni(&cur);
            add_level("avxvnni", &cur);
        }
    }
    if ((caps & (CPU_AVX512F | CPU_AVX512DQ | CPU_AVX512BW)) == (CPU_AVX512F | CPU_AVX512DQ | CPU_AVX512BW)) {
        simd_override_avx512(&cur);
        add_level("avx512", &cur);
        if (caps & CPU_AVX512_VNNI) {
            simd_override_avx512vnni(&cur);
            add_level("avx512vnni", &cur);
        }
    }
#else
    if (caps & CPU_NEON) {
        simd_override_neon(&cur);
        simd_ai_init(&cur, CPU_NEON);
        add_level("neon", &cur);
        if (caps & CPU_NEON_DOTPROD) {
            simd_override_dotprod(&cur);
            add_level("dotprod", &cur);
        }
    }
#if defined(__ARM_FEATURE_SVE)
    if (caps & CPU_SVE) {
        simd_override_sve(&cur);
        add_level("sve", &cur);
    }
#endif
#endif
}

int main(int argc, char** argv)
{
    const char* only = argc > 1 ? argv[1] : NULL;
    const char* es = getenv("DYN_FUZZ_SEED");
    const char* ei = getenv("DYN_FUZZ_ITERS");
    uint32_t rounds = 400 * (ei ? (uint32_t)strtoul(ei, NULL, 10) : 1);
    setvbuf(stdout, NULL, _IONBF, 0);
    fk_seed = es ? strtoull(es, NULL, 10) : 0x51D0D1FFULL;
#ifdef DIFF_ASAN
    __sanitizer_set_death_callback(where);
#endif
    simd_init();
    build_levels();
    printf("tier: %s\n", cpu_features() & CPU_AVX2 ? "avx2" : cpu_features() & CPU_SSE42 ? "sse4.2"
                                                                                         : "neon");
    printf("seed %llu caps 0x%llx levels:", (unsigned long long)fk_seed, (unsigned long long)cpu_features());
    for (int i = 0; i < nlevels; i++)
        printf(" %s", levels[i].name);
    printf("\n");
    for (int l = 0; l < nlevels; l++) {
        const simd_t* below = l ? &levels[l - 1].t : &simd_scalar;
        int done = 0;
        g_level = levels[l].name;
        for (size_t i = 0; i < sizeof entries / sizeof entries[0]; i++) {
            void (*mine)(void) = *(void (**)(void))(void*)((char*)&levels[l].t + entries[i].off);
            void (*theirs)(void) = *(void (**)(void))(void*)((const char*)below + entries[i].off);
            if (mine == theirs || (only && strcmp(only, entries[i].name)))
                continue;
            run_entry(&entries[i], &levels[l].t, &simd_scalar, rounds);
            done++;
        }
        if (levels[l].t.ascii_prefix != below->ascii_prefix)
            every_byte(&levels[l].t, only);
        printf("level %s: %d entries compared with scalar\n", g_level, done);
    }
    printf("test_simd_diff: %d levels, %llu cases, %d failing entries\n", nlevels, g_calls, g_total_bad);
    return g_total_bad || !nlevels ? 1 : 0;
}
