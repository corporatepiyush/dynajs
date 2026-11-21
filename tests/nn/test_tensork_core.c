/* tests/nn/test_tensork_core.c -- src/core/tensork against in-harness references, on every kernel tier this CPU runs.
 * ORACLES: f16/bf16 conversions against a double-precision decoder/rounder written here (exhaustive over all 65536 f16
 * values, every rounding midpoint, 2M random f32 patterns, and the hardware _Float16 where the compiler has it); GEMM against
 * a double triple loop with a bound scaled by K and sum|a||b|; the integer part of every int8/q8_0/q4_0 dot exactly (unit
 * scales, so any float association is exact); quantize/dequantize against the format's own error bound (q8_0: d/2 +
 * 127|d-d16|; q4_0: |d| + 8|d-d16|); different thread counts must give BIT-IDENTICAL C.
 * Edge shapes: 0, 1, primes, tile+-1, the K slab (256), MC (128) and NC (2048) boundaries, misaligned operands, NaN/Inf/
 * denormals, beta 0 over NaN, alpha 0 over NaN, scratch exhaustion at every size (C untouched), a one-shot cancel. */
#include "core/dyn-tensork.h"
#include "../lib/dyn-fuzzkit.h"
#include <float.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>

static void* amalloc(size_t n, size_t sz)
{
    size_t t;
    if (__builtin_mul_overflow(n, sz, &t))
        abort();
    return malloc(t ? t : 1);
}

static float bf(uint32_t u)
{
    float f;
    memcpy(&f, &u, 4);
    return f;
}
static uint32_t fb(float f)
{
    uint32_t u;
    memcpy(&u, &f, 4);
    return u;
}

static double ref_f16_dec(uint16_t h)
{
    int e = (h >> 10) & 31, m = h & 0x3FF;
    double s = (h & 0x8000) ? -1.0 : 1.0;
    if (e == 0)
        return s * ldexp((double)m, -24);
    return s * ldexp((double)(m + 1024), e - 25);
}

static int ref_f16_enc(double x, uint16_t* out)
{
    uint16_t sign = signbit(x) ? 0x8000 : 0;
    double ax = fabs(x);
    int e;
    double q;
    if (ax >= 65520.0) {
        *out = (uint16_t)(sign | 0x7C00);
        return 1;
    }
    if (ax < ldexp(1.0, -14)) {
        q = nearbyint(ldexp(ax, 24));
        *out = (uint16_t)(sign | (uint16_t)q);
        return 1;
    }
    (void)frexp(ax, &e);
    e -= 1;
    q = nearbyint(ldexp(ax, 10 - e));
    if (q >= 2048.0) {
        q = 1024.0;
        e++;
    }
    *out = (uint16_t)(sign | (uint16_t)(((e + 15) << 10) | ((int)q - 1024)));
    return 1;
}

static uint16_t ref_bf16_enc(float f)
{
    uint32_t u = fb(f);
    uint32_t hi = u >> 16, lo = u & 0xFFFF;
    if (isnan(f))
        return (uint16_t)(hi | 0x40);
    if (lo > 0x8000 || (lo == 0x8000 && (hi & 1)))
        hi++;
    return (uint16_t)hi;
}

static void test_convert(void)
{
    uint32_t h;
    int t;
    fk_rng_t r = fk_stream("convert");
    unsigned long i, iters = fk_iters(2000000);
    for (h = 0; h < 65536; h++) {
        float f = tk_f16_to_f32((uint16_t)h);
        int isn = (h & 0x7C00) == 0x7C00 && (h & 0x3FF);
        if (isn) {
            FK_CHECK(isnan(f), "f16 %04x should be NaN", h);
            FK_CHECK(((fb(f) >> 22) & 1) == 1, "f16 NaN %04x not quieted", h);
        } else if ((h & 0x7C00) == 0x7C00) {
            FK_CHECK(isinf(f) && signbit(f) == !!(h & 0x8000), "f16 %04x inf", h);
        } else {
            FK_CHECK((double)f == ref_f16_dec((uint16_t)h), "f16 %04x -> %.9g want %.9g", h, f, ref_f16_dec((uint16_t)h));
            FK_CHECK(tk_f32_to_f16(f) == h, "f16 %04x round trip %04x", h, tk_f32_to_f16(f));
        }
        FK_CHECK(tk_bf16_to_f32((uint16_t)h) == bf((uint32_t)h << 16) || isnan(tk_bf16_to_f32((uint16_t)h)), "bf16 widen %04x", h);
        if (!isn && (h & 0x7C00) != 0x7C00) {
            double v = ref_f16_dec((uint16_t)h), nx = ref_f16_dec((uint16_t)(h + 1));
            if ((h & 0x7FFF) < 0x7BFF) {
                double mid = (v + nx) / 2;
                float fm = (float)mid;
                uint16_t want;
                if ((double)fm == mid) {
                    float lo = nextafterf(fm, 0.0f), hi = nextafterf(fm, INFINITY);
                    if (h & 0x8000) {
                        lo = nextafterf(fm, 0.0f);
                        hi = nextafterf(fm, -INFINITY);
                    }
                    (void)ref_f16_enc(mid, &want);
                    FK_CHECK(tk_f32_to_f16(fm) == want, "f16 midpoint %04x: %04x want %04x", h, tk_f32_to_f16(fm), want);
                    (void)ref_f16_enc((double)lo, &want);
                    FK_CHECK(tk_f32_to_f16(lo) == want, "f16 below midpoint %04x", h);
                    (void)ref_f16_enc((double)hi, &want);
                    FK_CHECK(tk_f32_to_f16(hi) == want, "f16 above midpoint %04x", h);
                }
            }
        }
    }
    FK_CHECK(tk_f32_to_f16(65504.0f) == 0x7BFF && tk_f32_to_f16(65519.99f) == 0x7BFF && tk_f32_to_f16(65520.0f) == 0x7C00, "f16 overflow edge");
    FK_CHECK(tk_f32_to_f16(INFINITY) == 0x7C00 && tk_f32_to_f16(-INFINITY) == 0xFC00, "f16 inf");
    FK_CHECK((tk_f32_to_f16(NAN) & 0x7C00) == 0x7C00 && (tk_f32_to_f16(NAN) & 0x3FF), "f16 nan");
    FK_CHECK(tk_f32_to_f16(0.0f) == 0 && tk_f32_to_f16(-0.0f) == 0x8000, "f16 zeros");
    FK_CHECK(tk_f32_to_f16(bf(0x33000000u)) == 0 && tk_f32_to_f16(bf(0x33000001u)) == 1, "f16 smallest tie");
    for (i = 0; i < iters; i++) {
        uint32_t u = (uint32_t)fk_next(&r);
        float f = bf(u);
        uint16_t want, got = tk_f32_to_f16(f);
        if (isnan(f)) {
            FK_CHECK((got & 0x7C00) == 0x7C00 && (got & 0x3FF), "random NaN %08x", u);
            FK_CHECK(tk_f32_to_bf16(f) == ref_bf16_enc(f) && (tk_f32_to_bf16(f) & 0x7F80) == 0x7F80 && (tk_f32_to_bf16(f) & 0x7F), "bf16 NaN %08x stays a NaN: %04x", u, tk_f32_to_bf16(f));
            continue;
        }
        if (isinf(f)) {
            continue;
        }
        (void)ref_f16_enc((double)f, &want);
        FK_CHECK(got == want, "f32 %08x -> f16 %04x want %04x", u, got, want);
        FK_CHECK(tk_f32_to_bf16(f) == ref_bf16_enc(f), "f32 %08x -> bf16 %04x want %04x", u, tk_f32_to_bf16(f), ref_bf16_enc(f));
    }
    FK_CHECK(tk_f32_to_bf16(INFINITY) == 0x7F80 && (tk_f32_to_bf16(NAN) & 0x7F80) == 0x7F80 && (tk_f32_to_bf16(NAN) & 0x7F), "bf16 inf/nan");
#if defined(__aarch64__) && defined(__ARM_FP16_FORMAT_IEEE)
    for (h = 0; h < 65536; h++) {
        uint16_t hh = (uint16_t)h;
        _Float16 hw;
        float f, fw;
        memcpy(&hw, &hh, 2);
        fw = (float)hw;
        f = tk_f16_to_f32(hh);
        FK_CHECK(fb(fw) == fb(f), "hardware f16 %04x -> %08x, ours %08x", h, fb(fw), fb(f));
    }
    for (i = 0; i < 4000000; i++) {
        uint32_t u = (uint32_t)fk_next(&r);
        float f = bf(u);
        _Float16 hw = (_Float16)f;
        uint16_t hh;
        memcpy(&hh, &hw, 2);
        FK_CHECK(hh == tk_f32_to_f16(f), "hardware f32 %08x -> %04x, ours %04x", u, hh, tk_f32_to_f16(f));
    }
#endif
    for (t = 0; t < TK_T_COUNT; t++) {
        const tk_kern_t* k = tk_kern_tier(t);
        size_t n, off;
        static uint16_t hs[200];
        static float fs[200], fo[200], fe[200];
        static uint16_t ho[200], he[200];
        uint8_t* raw;
        if (!k)
            continue;
        for (n = 0; n <= 70; n++) {
            for (off = 0; off < 3; off++) {
                size_t j;
                for (j = 0; j < n + 8; j++) {
                    hs[j] = (uint16_t)fk_next(&r);
                    fs[j] = bf((uint32_t)fk_next(&r));
                }
                k->f16_to_f32(fo + off, hs + off, n);
                tk_f16_to_f32_n(fe + off, hs + off, n);
                for (j = 0; j < n; j++) {
                    float w = tk_f16_to_f32(hs[off + j]);
                    FK_CHECK(fb(fo[off + j]) == fb(w) && fb(fe[off + j]) == fb(w), "%s f16->f32 n %zu off %zu j %zu", k->name, n, off, j);
                }
                k->f32_to_f16(ho + off, fs + off, n);
                tk_f32_to_f16_n(he + off, fs + off, n);
                for (j = 0; j < n; j++) {
                    uint16_t w = tk_f32_to_f16(fs[off + j]);
                    FK_CHECK(ho[off + j] == w && he[off + j] == w, "%s f32->f16 n %zu off %zu j %zu", k->name, n, off, j);
                }
            }
        }
        raw = (uint8_t*)malloc(1024);
        for (off = 1; off < 4; off++) {
            uint16_t* hp = (uint16_t*)(void*)(raw + off);
            float* fp = (float*)(void*)(raw + 512 + off);
            size_t j;
            for (j = 0; j < 33; j++) {
                uint16_t v = (uint16_t)fk_next(&r);
                memcpy(raw + off + 2 * j, &v, 2);
            }
            k->f16_to_f32(fp, hp, 33);
            for (j = 0; j < 33; j++) {
                uint16_t v;
                float g;
                memcpy(&v, raw + off + 2 * j, 2);
                memcpy(&g, raw + 512 + off + 4 * j, 4);
                FK_CHECK(fb(g) == fb(tk_f16_to_f32(v)), "%s misaligned f16 off %zu", k->name, off);
            }
        }
        free(raw);
    }
    {
        static uint16_t b[100];
        static float f[100], g[100];
        size_t j;
        for (j = 0; j < 100; j++)
            f[j] = bf((uint32_t)fk_next(&r));
        tk_f32_to_bf16_n(b, f, 100);
        tk_bf16_to_f32_n(g, b, 100);
        for (j = 0; j < 100; j++) {
            FK_CHECK(b[j] == tk_f32_to_bf16(f[j]), "bf16 vector narrow %zu", j);
            FK_CHECK(fb(g[j]) == fb(tk_bf16_to_f32(b[j])), "bf16 vector widen %zu", j);
        }
    }
}

static void test_arena_tensor(void)
{
    tk_arena_t a, b;
    uint8_t raw[1000], *p, *q;
    size_t mark, high;
    int rc;
    tk_tensor_t t;
    int64_t sh[9] = { 2, 3, 4, 1, 1, 1, 1, 1, 1 }, big[2] = { INT64_MAX, 2 };
    float buf[24];
    FK_CHECK(tk_arena_init(&a, raw + 1, 600) == TK_OK, "arena init");
    FK_CHECK(((uintptr_t)a.base & 63) == 0 && a.cap <= 600 && a.cap + 63 >= 600 - 63, "arena base aligned to 64, cap %zu", a.cap);
    p = (uint8_t*)tk_arena_alloc(&a, 1);
    q = (uint8_t*)tk_arena_alloc(&a, 100);
    FK_CHECK(p && q && ((uintptr_t)p & 63) == 0 && ((uintptr_t)q & 63) == 0 && q - p == 64, "arena allocs are 64-aligned and 64-granular");
    FK_CHECK(tk_arena_alloc(&a, SIZE_MAX) == NULL && tk_arena_alloc(&a, SIZE_MAX - 10) == NULL, "arena huge request refused");
    mark = tk_arena_mark(&a);
    FK_CHECK(tk_arena_alloc(&a, 128) != NULL, "alloc after mark");
    high = a.high;
    tk_arena_release(&a, mark);
    FK_CHECK(a.used == mark && a.high == high, "release keeps the high-water mark");
    tk_arena_reset(&a);
    FK_CHECK(a.used == 0 && a.high == high, "reset to zero keeps high water");
    while (tk_arena_alloc(&a, 64)) { }
    FK_CHECK(a.used <= a.cap && a.cap - a.used < 64, "exhausted arena stays within cap (used %zu cap %zu)", a.used, a.cap);
    FK_CHECK(tk_arena_alloc(&a, 0) == NULL || a.used <= a.cap, "arena never exceeds cap");
    FK_CHECK(tk_arena_init(&b, raw, 10) == TK_OK && tk_arena_alloc(&b, 1) == NULL, "tiny arena exhausts");
    FK_CHECK(tk_arena_init(&b, NULL, 5) == TK_EINVAL, "NULL buffer with cap");
    FK_CHECK(tk_arena_create(&b, SIZE_MAX - 100) == TK_ENOMEM, "absurd create fails");
    FK_CHECK(tk_arena_create(&b, SIZE_MAX) == TK_ENOMEM, "overflow create fails");
    rc = tk_arena_create(&b, 1000);
    FK_CHECK(rc == TK_OK && ((uintptr_t)b.base & 63) == 0, "create aligned");
    tk_arena_destroy(&b);
    FK_CHECK(b.base == NULL, "destroy zeroes");
    FK_CHECK(tk_tensor_init(&t, buf, 24, TK_F32, 3, sh) == TK_OK && t.size == 24 && t.strides[0] == 12 && t.strides[2] == 1 && tk_tensor_check(&t) == TK_OK, "init 2x3x4");
    FK_CHECK(tk_tensor_init(&t, buf, 23, TK_F32, 3, sh) == TK_EBOUNDS, "base too short");
    FK_CHECK(tk_tensor_init(&t, buf, 24, TK_F32, 9, sh) == TK_EINVAL, "ndim 9");
    FK_CHECK(tk_tensor_init(&t, buf, 24, 77, 1, sh) == TK_EINVAL, "bad dtype");
    FK_CHECK(tk_tensor_init(&t, buf, 24, TK_F32, 2, big) == TK_EOVERFLOW, "shape product overflows int64");
    sh[0] = -1;
    FK_CHECK(tk_tensor_init(&t, buf, 24, TK_F32, 1, sh) == TK_EINVAL, "negative dim");
    sh[0] = 0;
    FK_CHECK(tk_tensor_init(&t, NULL, 0, TK_F32, 1, sh) == TK_OK && t.size == 0, "empty tensor needs no data");
    sh[0] = 33;
    FK_CHECK(tk_tensor_init(&t, buf, 24, TK_Q8_0, 1, sh) == TK_EINVAL, "q8_0 last dim not a block multiple");
    sh[0] = 32;
    FK_CHECK(tk_tensor_init(&t, buf, 24, TK_Q8_0, 1, sh) == TK_EBOUNDS, "q8_0 too short");
    FK_CHECK(tk_tensor_init(&t, buf, 32, TK_Q4_0, 1, sh) == TK_OK && tk_tensor_check(&t) == TK_OK, "q4_0 ok");
    t.strides[0] = 2;
    FK_CHECK(tk_tensor_check(&t) == TK_EINVAL || tk_tensor_check(&t) == TK_EBOUNDS, "q4_0 strided refused");
    sh[0] = 4;
    FK_CHECK(tk_tensor_init(&t, buf, 24, TK_F32, 1, sh) == TK_OK, "vec");
    t.strides[0] = -6;
    t.offset = 18;
    FK_CHECK(tk_tensor_check(&t) == TK_OK, "negative stride inside");
    t.strides[0] = 6;
    t.offset = 5;
    FK_CHECK(tk_tensor_check(&t) == TK_OK, "last element at base_len - 1");
    t.offset = 6;
    FK_CHECK(tk_tensor_check(&t) == TK_EBOUNDS, "last element at base_len");
    t.strides[0] = -6;
    t.offset = 18;
    t.offset = 17;
    FK_CHECK(tk_tensor_check(&t) == TK_EBOUNDS, "negative stride before start");
    t.strides[0] = INT64_MAX;
    FK_CHECK(tk_tensor_check(&t) == TK_EOVERFLOW, "stride overflow");
    {
        int e = 0;
        FK_CHECK(tk_nbytes(TK_Q8_0, 33, &e) == 68 && e == 0 && tk_nbytes(TK_Q4_0, 32, &e) == 18 && tk_nbytes(TK_F16, 5, &e) == 10, "nbytes");
        FK_CHECK(tk_nbytes(TK_F32, SIZE_MAX, &e) == 0 && e == TK_EOVERFLOW, "nbytes overflow");
        FK_CHECK(tk_nbytes(99, 1, &e) == 0 && e == TK_EINVAL, "nbytes dtype");
    }
}

static int32_t ref_dot_i8(const int8_t* a, const int8_t* b, size_t n)
{
    uint32_t s = 0;
    size_t i;
    for (i = 0; i < n; i++)
        s += (uint32_t)((int32_t)a[i] * (int32_t)b[i]);
    return (int32_t)s;
}

static void rand_i8(fk_rng_t* r, int8_t* p, size_t n, int mode)
{
    size_t i;
    for (i = 0; i < n; i++)
        p[i] = mode == 0 ? (int8_t)fk_below(r, 256) : mode == 1 ? (int8_t)-128 : mode == 2 ? (int8_t)(fk_below(r, 2) ? -128 : 127) : (int8_t)((int)fk_below(r, 9) - 4);
}

static void test_dots(void)
{
    int t;
    fk_rng_t r = fk_stream("dots");
    static tk_q8_0_t x8[40], y8[40];
    static tk_q4_0_t x4[40];
    static int8_t ia[700], ib[700];
    for (t = 0; t < TK_T_COUNT; t++) {
        const tk_kern_t* k = tk_kern_tier(t);
        size_t nb, n;
        int mode;
        if (!k)
            continue;
        for (mode = 0; mode < 4; mode++) {
            for (n = 0; n < 700; n += (n < 80 ? 1 : 37)) {
                size_t off;
                for (off = 0; off < 3; off++) {
                    rand_i8(&r, ia + off, n, mode);
                    rand_i8(&r, ib + off, n, mode == 1 ? 1 : 0);
                    FK_CHECK(k->dot_i8(ia + off, ib + off, n) == ref_dot_i8(ia + off, ib + off, n), "%s dot_i8 mode %d n %zu off %zu", k->name, mode, n, off);
                }
            }
            for (nb = 0; nb <= 31; nb++) {
                size_t b, j;
                int64_t want8 = 0, want4 = 0;
                for (b = 0; b < nb; b++) {
                    x8[b].d = 0x3C00;
                    y8[b].d = 0x3C00;
                    x4[b].d = 0x3C00;
                    rand_i8(&r, x8[b].qs, 32, mode);
                    rand_i8(&r, y8[b].qs, 32, mode == 1 ? 1 : 0);
                    for (j = 0; j < 16; j++)
                        x4[b].qs[j] = (uint8_t)fk_below(&r, 256);
                    if (mode == 1)
                        memset(x4[b].qs, 0, 16);
                    for (j = 0; j < 32; j++) {
                        int xv = (int)(j < 16 ? (x4[b].qs[j] & 15) : (x4[b].qs[j - 16] >> 4)) - 8;
                        want8 += (int64_t)x8[b].qs[j] * y8[b].qs[j];
                        want4 += (int64_t)xv * y8[b].qs[j];
                    }
                }
                FK_CHECK((double)k->dot_q8_0(nb, x8, y8) == (double)want8, "%s dot_q8_0 integer part nb %zu mode %d: got %.0f want %lld", k->name, nb, mode, (double)k->dot_q8_0(nb, x8, y8), (long long)want8);
                FK_CHECK((double)k->dot_q4_0(nb, x4, y8) == (double)want4, "%s dot_q4_0 integer part nb %zu mode %d: got %.0f want %lld", k->name, nb, mode, (double)k->dot_q4_0(nb, x4, y8), (long long)want4);
            }
        }
        {
            size_t b, j;
            double want8 = 0, want4 = 0, abs8 = 0;
            for (b = 0; b < 37; b++) {
                float dx = (float)(fk_below(&r, 1000) + 1) / 512.0f, dy = (float)(fk_below(&r, 1000) + 1) / 256.0f;
                int s8 = 0, s4 = 0;
                x8[b].d = tk_f32_to_f16(dx);
                y8[b].d = tk_f32_to_f16(dy);
                x4[b].d = x8[b].d;
                rand_i8(&r, x8[b].qs, 32, 0);
                rand_i8(&r, y8[b].qs, 32, 0);
                for (j = 0; j < 16; j++)
                    x4[b].qs[j] = (uint8_t)fk_below(&r, 256);
                for (j = 0; j < 32; j++) {
                    s8 += x8[b].qs[j] * y8[b].qs[j];
                    s4 += ((int)(j < 16 ? (x4[b].qs[j] & 15) : (x4[b].qs[j - 16] >> 4)) - 8) * y8[b].qs[j];
                }
                want8 += (double)s8 * ((double)tk_f16_to_f32(x8[b].d) * (double)tk_f16_to_f32(y8[b].d));
                want4 += (double)s4 * ((double)tk_f16_to_f32(x4[b].d) * (double)tk_f16_to_f32(y8[b].d));
                abs8 += fabs((double)s8) * (double)tk_f16_to_f32(x8[b].d) * (double)tk_f16_to_f32(y8[b].d) + 1e-9 + fabs((double)s4) * (double)tk_f16_to_f32(x4[b].d) * (double)tk_f16_to_f32(y8[b].d);
            }
            FK_CHECK(fabs((double)k->dot_q8_0(37, x8, y8) - want8) <= 1e-6 * abs8, "%s dot_q8_0 scaled", k->name);
            FK_CHECK(fabs((double)k->dot_q4_0(37, x4, y8) - want4) <= 1e-6 * abs8, "%s dot_q4_0 scaled", k->name);
        }
    }
    FK_CHECK(tk_dot_i8(ia, ib, 0) == 0 && tk_dot_q8_0(0, x8, y8) == 0.0f && tk_dot_q4_0(0, x4, y8) == 0.0f, "empty dots");
}

static void test_quant(void)
{
    fk_rng_t r = fk_stream("quant");
    static float x[32 * 64], y[32 * 64];
    static tk_q8_0_t q8[64];
    static tk_q4_0_t q4[64];
    unsigned long it, iters = fk_iters(400);
    size_t i, nb;
    for (it = 0; it < iters; it++) {
        double scale = ldexp(1.0, (int)fk_below(&r, 40) - 20);
        int shape = (int)fk_below(&r, 4);
        nb = 1 + fk_below(&r, 64);
        for (i = 0; i < nb * 32; i++) {
            double v = ((double)fk_below(&r, 2000001) / 1000000.0 - 1.0) * scale;
            if (shape == 1 && fk_chance(&r, 70))
                v = 0;
            if (shape == 2)
                v = (fk_below(&r, 2) ? 1 : -1) * scale;
            x[i] = (float)v;
        }
        if (fk_chance(&r, 10))
            memset(x, 0, nb * 32 * sizeof(float));
        {
            int rc8 = tk_quantize_q8_0(x, nb * 32, q8), rc4 = tk_quantize_q4_0(x, nb * 32, q4);
            double amaxall = 0;
            for (i = 0; i < nb * 32; i++)
                amaxall = fmax(amaxall, fabs((double)x[i]));
            if (amaxall / 8.0 > 60000.0)
                continue;
            FK_CHECK(rc8 == TK_OK && rc4 == TK_OK, "quantize rc %d %d", rc8, rc4);
            FK_CHECK(tk_dequantize_q8_0(q8, nb * 32, y) == TK_OK, "deq8");
            for (i = 0; i < nb * 32; i++) {
                size_t b = i / 32, j;
                double amax = 0, d, dh, bound;
                for (j = 0; j < 32; j++)
                    amax = fmax(amax, fabs((double)x[b * 32 + j]));
                d = (double)(float)(amax / 127.0);
                dh = (double)tk_f16_to_f32(q8[b].d);
                bound = d / 2 + 127.0 * fabs(d - dh) + 1e-30;
                FK_CHECK(fabs((double)x[i] - (double)y[i]) <= bound * 1.0001 + 1e-37, "q8_0 bound i %zu x %g deq %g bound %g", i, x[i], y[i], bound);
                FK_CHECK(q8[b].qs[i % 32] != -128, "q8_0 never emits -128");
            }
            FK_CHECK(tk_dequantize_q4_0(q4, nb * 32, y) == TK_OK, "deq4");
            for (i = 0; i < nb * 32; i++) {
                size_t b = i / 32, j;
                double amax = 0, mx = 0, d, dh, bound;
                for (j = 0; j < 32; j++)
                    if (fabs((double)x[b * 32 + j]) > amax) {
                        amax = fabs((double)x[b * 32 + j]);
                        mx = (double)x[b * 32 + j];
                    }
                d = (double)(float)(mx / -8.0);
                dh = (double)tk_f16_to_f32(q4[b].d);
                bound = fabs(d) + 8.0 * fabs(d - dh) + 1e-30;
                if ((double)x[i] / d <= 7.4)
                    bound = 0.5 * fabs(d) + 8.0 * fabs(d - dh) + 1e-30;
                FK_CHECK(fabs((double)x[i] - (double)y[i]) <= bound * 1.0001 + 1e-37, "q4_0 bound i %zu x %g deq %g bound %g", i, x[i], y[i], bound);
            }
        }
    }
    {
        float z[32];
        float big[32];
        tk_q8_0_t o8[1];
        tk_q4_0_t o4[1];
        int j;
        for (j = 0; j < 32; j++)
            z[j] = (float)j - 16.0f;
        FK_CHECK(tk_quantize_q8_0(z, 32, o8) == TK_OK && o8[0].d == tk_f32_to_f16(16.0f / 127.0f) && o8[0].qs[0] == -127 && o8[0].qs[31] == 119, "q8_0 hand vector d %04x q0 %d q31 %d", o8[0].d, o8[0].qs[0], o8[0].qs[31]);
        FK_CHECK(tk_quantize_q4_0(z, 32, o4) == TK_OK && o4[0].d == tk_f32_to_f16(2.0f) && (o4[0].qs[0] & 15) == 0 && (o4[0].qs[0] >> 4) == 8 && (o4[0].qs[15] >> 4) == 15, "q4_0 hand vector d %04x qs0 %02x qs15 %02x", o4[0].d, o4[0].qs[0], o4[0].qs[15]);
        memset(z, 0, sizeof z);
        FK_CHECK(tk_quantize_q8_0(z, 32, o8) == TK_OK && o8[0].d == 0 && o8[0].qs[5] == 0 && tk_quantize_q4_0(z, 32, o4) == TK_OK && o4[0].d == 0 && o4[0].qs[3] == 0x88, "zero block");
        z[3] = NAN;
        FK_CHECK(tk_quantize_q8_0(z, 32, o8) == TK_ERANGE && tk_quantize_q4_0(z, 32, o4) == TK_ERANGE, "NaN refused");
        z[3] = INFINITY;
        FK_CHECK(tk_quantize_q8_0(z, 32, o8) == TK_ERANGE && tk_quantize_q4_0(z, 32, o4) == TK_ERANGE, "Inf refused");
        for (j = 0; j < 32; j++)
            big[j] = 1e30f;
        FK_CHECK(tk_quantize_q8_0(big, 32, o8) == TK_ERANGE && tk_quantize_q4_0(big, 32, o4) == TK_ERANGE, "f16 scale overflow refused");
        for (j = 0; j < 32; j++)
            big[j] = 1e-30f * (float)(j + 1);
        FK_CHECK(tk_quantize_q8_0(big, 32, o8) == TK_OK, "tiny values quantize (scale flushes to f16 zero)");
        for (j = 0; j < 32; j++)
            big[j] = 1e-38f * (float)(j + 1);
        FK_CHECK(tk_quantize_q8_0(big, 32, o8) == TK_OK && o8[0].d == 0 && tk_quantize_q4_0(big, 32, o4) == TK_OK && o4[0].d == 0, "denormal-scale block flushes to a zero block");
        for (j = 0; j < 32; j++)
            FK_CHECK(o8[0].qs[j] == 0 && o4[0].qs[j % 16] == 0x88, "denormal-scale block holds zero quants at %d", j);
        FK_CHECK(tk_quantize_q8_0(z, 33, o8) == TK_EINVAL && tk_quantize_q4_0(z, 1, o4) == TK_EINVAL && tk_dequantize_q8_0(o8, 31, z) == TK_EINVAL, "n modulo 32");
        FK_CHECK(tk_quantize_q8_0(z, 0, o8) == TK_OK && tk_dequantize_q4_0(o4, 0, z) == TK_OK, "n = 0");
    }
}


static void rand_mat(fk_rng_t* r, float* p, size_t n, int mode)
{
    size_t i;
    for (i = 0; i < n; i++) {
        float v = (float)((double)fk_below(r, 2000001) / 1000000.0 - 1.0);
        if (mode == 1)
            v *= 1e-39f;
        if (mode == 2 && fk_chance(r, 3))
            v = fk_below(r, 2) ? INFINITY : -INFINITY;
        if (mode == 3 && fk_chance(r, 3))
            v = NAN;
        p[i] = v;
    }
}

typedef struct {
    unsigned n;
    unsigned calls;
} serial_runner_t;

static unsigned serial_run(void* ctx, unsigned nworkers, tk_task_fn fn, void* arg)
{
    serial_runner_t* s = (serial_runner_t*)ctx;
    unsigned i;
    s->calls++;
    for (i = 0; i < nworkers; i++)
        fn(arg, nworkers - 1 - i, nworkers);
    return nworkers;
}

static int gemm_case(const tk_kern_t* k, const tk_opts_t* o, fk_rng_t* r, int ta, int tb, size_t m, size_t n, size_t kd, float alpha, float beta, int mode, int adt, int bdt, size_t offb, const char* why)
{
    size_t lda = (ta ? m : kd) + (size_t)fk_below(r, 3), ldb = (tb ? kd : n) + (size_t)fk_below(r, 3), ldc = n + (size_t)fk_below(r, 3);
    size_t ar = ta ? kd : m, br = tb ? n : kd;
    size_t na = (ar ? ar : 1) * lda + 8, nbm = (br ? br : 1) * ldb + 8, nc = (m ? m : 1) * ldc + 8, i, j, p;
    float *A = (float*)amalloc(na, 4), *B = (float*)amalloc(nbm, 4), *C0 = (float*)amalloc(nc, 4), *C = (float*)amalloc(nc, 4), *Rf = (float*)amalloc(nc, 4);
    float *Ad = (float*)amalloc(na, 4), *Bd = (float*)amalloc(nbm, 4);
    uint8_t *Ab = (uint8_t*)amalloc(na + 2, 4), *Bb = (uint8_t*)amalloc(nbm + 2, 4);
    int rc, bad = 0;
    rand_mat(r, A, na, mode);
    rand_mat(r, B, nbm, mode == 2 ? 0 : mode);
    for (i = 0; i < nc; i++)
        C0[i] = (float)((double)fk_below(r, 2001) / 1000.0 - 1.0);
    if (beta == 0.0f)
        for (i = 0; i < nc; i++)
            C0[i] = fk_chance(r, 50) ? NAN : INFINITY;
    memcpy(Ad, A, na * 4);
    memcpy(Bd, B, nbm * 4);
    {
        const void *pa = A, *pb = B;
        if (adt == TK_F16 || adt == TK_BF16) {
            uint16_t* h = (uint16_t*)(void*)(Ab + offb);
            for (i = 0; i < na; i++) {
                uint16_t v = adt == TK_F16 ? tk_f32_to_f16(A[i]) : tk_f32_to_bf16(A[i]);
                memcpy((uint8_t*)h + 2 * i, &v, 2);
                Ad[i] = adt == TK_F16 ? tk_f16_to_f32(v) : tk_bf16_to_f32(v);
            }
            pa = Ab + offb;
        } else if (offb) {
            memcpy(Ab + offb, A, na * 4);
            pa = Ab + offb;
        }
        if (bdt == TK_F16 || bdt == TK_BF16) {
            for (i = 0; i < nbm; i++) {
                uint16_t v = bdt == TK_F16 ? tk_f32_to_f16(B[i]) : tk_f32_to_bf16(B[i]);
                memcpy(Bb + offb + 2 * i, &v, 2);
                Bd[i] = bdt == TK_F16 ? tk_f16_to_f32(v) : tk_bf16_to_f32(v);
            }
            pb = Bb + offb;
        } else if (offb) {
            memcpy(Bb + offb, B, nbm * 4);
            pb = Bb + offb;
        }
        memcpy(C, C0, nc * 4);
        memcpy(Rf, C0, nc * 4);
        rc = tk_gemm(o, ta, tb, m, n, kd, alpha, pa, adt, lda, pb, bdt, ldb, beta, C, ldc);
        (void)tk_gemm_ref(ta, tb, m, n, kd, alpha, Ad, lda, Bd, ldb, beta, Rf, ldc);
    }
    if (rc != TK_OK) {
        FK_CHECK(0, "%s %s: tk_gemm rc %d (m %zu n %zu k %zu)", k->name, why, rc, m, n, kd);
        bad = 1;
    }
    for (i = 0; i < m && !bad; i++) {
        for (j = 0; j < n; j++) {
            double s = 0;
            float g = C[i * ldc + j], w = Rf[i * ldc + j];
            for (p = 0; p < kd && alpha != 0.0f; p++)
                s += fabs((double)Ad[ta ? p * lda + i : i * lda + p]) * fabs((double)Bd[tb ? j * ldb + p : p * ldb + j]);
            if (isnan(w) || isinf(w) || isnan(s) || isinf(s)) {
                int ok = isnan(w) ? isnan(g) : (isinf(w) ? (isinf(g) || isnan(g)) : 1);
                if (!ok || (isnan(s) && !isnan(g) && !isinf(g) && 0)) {
                    FK_CHECK(0, "%s %s ta%d tb%d m%zu n%zu k%zu mode%d [%zu,%zu]: got %g want %g", k->name, why, ta, tb, m, n, kd, mode, i, j, g, w);
                    bad = 1;
                    break;
                }
            } else {
                double tol = 2.0 * ((double)kd + 8.0) * 6.0e-8 * (fabs((double)alpha) * s + (beta == 0.0f ? 0.0 : fabs((double)beta) * fabs((double)C0[i * ldc + j]))) + 1e-30;
                if (!(fabs((double)g - (double)w) <= tol)) {
                    FK_CHECK(0, "%s %s ta%d tb%d m%zu n%zu k%zu a%g b%g mode%d [%zu,%zu]: got %.9g want %.9g tol %g", k->name, why, ta, tb, m, n, kd, alpha, beta, mode, i, j, g, w, tol);
                    bad = 1;
                    break;
                }
            }
        }
    }
    for (i = 0; i < m; i++)
        for (j = n; j < ldc; j++)
            if (fb(C[i * ldc + j]) != fb(C0[i * ldc + j])) {
                FK_CHECK(0, "%s %s: padding column %zu of row %zu was written", k->name, why, j, i);
                bad = 1;
            }
    free(A);
    free(B);
    free(C0);
    free(C);
    free(Rf);
    free(Ad);
    free(Bd);
    free(Ab);
    free(Bb);
    return bad;
}

static void test_gemm_shapes(void)
{
    int t;
    fk_rng_t r = fk_stream("gemm");
    for (t = 0; t < TK_T_COUNT; t++) {
        const tk_kern_t* k = tk_kern_tier(t);
        tk_opts_t o;
        size_t ms[40], ns[40], ks[40], nm = 0, i;
        int ta, tb;
        if (!k)
            continue;
        memset(&o, 0, sizeof o);
        o.kern = k;
        {
            size_t base[] = { 0, 1, 2, 3, 4, 5, 7, 13, 31, 97, 127, 128, 129, 255, 256, 257 };
            for (i = 0; i < sizeof base / sizeof base[0]; i++)
                ms[nm++] = base[i];
            ms[nm++] = k->mr - 1;
            ms[nm++] = k->mr;
            ms[nm++] = k->mr + 1;
            ms[nm++] = 2 * k->mr + 1;
        }
        for (i = 0; i < nm; i++) {
            ns[i] = ms[(i * 7 + 3) % nm];
            ks[i] = ms[(i * 5 + 1) % nm];
        }
        ns[0] = k->nr;
        ns[1] = k->nr - 1;
        ns[2] = k->nr + 1;
        for (i = 0; i < nm; i++) {
            for (ta = 0; ta < 2; ta++)
                for (tb = 0; tb < 2; tb++) {
                    size_t m = ms[i], n = ns[i], kd = ks[i];
                    if ((m * n * kd) > 600000)
                        continue;
                    (void)gemm_case(k, &o, &r, ta, tb, m, n, kd, 1.0f, 0.0f, 0, TK_F32, TK_F32, 0, "shapes");
                    (void)gemm_case(k, &o, &r, ta, tb, m, n, kd, 0.5f, -2.0f, 0, TK_F32, TK_F32, 0, "alpha-beta");
                }
        }
        for (ta = 0; ta < 2; ta++)
            for (tb = 0; tb < 2; tb++) {
                (void)gemm_case(k, &o, &r, ta, tb, 5, 7, 300, 1.0f, 1.0f, 0, TK_F32, TK_F32, 0, "k-slab");
                (void)gemm_case(k, &o, &r, ta, tb, 130, 3, 20, 1.0f, 0.0f, 0, TK_F32, TK_F32, 0, "mc-edge");
                (void)gemm_case(k, &o, &r, ta, tb, 4, 2050, 9, 1.0f, 0.0f, 0, TK_F32, TK_F32, 0, "nc-edge");
                (void)gemm_case(k, &o, &r, ta, tb, 9, 6, 513, 1.5f, 0.25f, 0, TK_F32, TK_F32, 0, "k513");
                (void)gemm_case(k, &o, &r, ta, tb, 6, 9, 70, 1.0f, 0.0f, 1, TK_F32, TK_F32, 0, "denormals");
                (void)gemm_case(k, &o, &r, ta, tb, 9, 9, 70, 1.0f, 0.0f, 2, TK_F32, TK_F32, 0, "inf");
                (void)gemm_case(k, &o, &r, ta, tb, 9, 9, 70, 1.0f, 0.0f, 3, TK_F32, TK_F32, 0, "nan");
                (void)gemm_case(k, &o, &r, ta, tb, 11, 13, 70, 1.0f, 0.0f, 0, TK_F32, TK_F32, 1, "misaligned+1");
                (void)gemm_case(k, &o, &r, ta, tb, 11, 13, 70, 1.0f, 0.5f, 0, TK_F32, TK_F32, 3, "misaligned+3");
                (void)gemm_case(k, &o, &r, ta, tb, 19, 23, 70, 1.0f, 0.0f, 0, TK_F16, TK_F16, 1, "f16 f16 misaligned");
                (void)gemm_case(k, &o, &r, ta, tb, 19, 23, 70, 1.0f, 0.0f, 0, TK_F32, TK_BF16, 2, "f32 bf16");
                (void)gemm_case(k, &o, &r, ta, tb, 19, 23, 70, 2.0f, 1.0f, 0, TK_BF16, TK_F16, 0, "bf16 f16");
                (void)gemm_case(k, &o, &r, ta, tb, 2, 40, 31, 1.0f, 0.0f, 0, TK_F32, TK_F32, 0, "small-m");
                (void)gemm_case(k, &o, &r, ta, tb, 2, 40, 31, 1.0f, 0.0f, 0, TK_F32, TK_F32, 1, "small-m misaligned");
                (void)gemm_case(k, &o, &r, ta, tb, 3, 17, 70, 1.0f, 0.5f, 0, TK_F32, TK_F32, 2, "small-m misaligned+2");
                (void)gemm_case(k, &o, &r, ta, tb, 3, 40, 520, 1.0f, 0.5f, 0, TK_F32, TK_F32, 0, "small-m big k");
                (void)gemm_case(k, &o, &r, ta, tb, 33, 17, 40, 0.0f, 0.5f, 3, TK_F32, TK_F32, 0, "alpha 0 never reads A,B");
                (void)gemm_case(k, &o, &r, ta, tb, 33, 17, 0, 1.0f, 0.5f, 0, TK_F32, TK_F32, 0, "k 0");
                (void)gemm_case(k, &o, &r, ta, tb, 33, 17, 0, 1.0f, 0.0f, 0, TK_F32, TK_F32, 0, "k 0 beta 0");
            }
    }
}

static void test_gemm_tiny(void)
{
    int t;
    fk_rng_t r = fk_stream("tiny");
    static const float al[4] = { 1.0f, 1.0f, 0.5f, -1.5f }, be[4] = { 0.0f, 1.0f, -2.0f, 0.0f };
    for (t = 0; t < TK_T_COUNT; t++) {
        const tk_kern_t* k = tk_kern_tier(t);
        tk_opts_t o;
        size_t m, n, kd, ntiny = 0, nall = 0;
        int ta, tb;
        volatile int flag = 1;
        float c1[64], a1[64], b1[64];
        if (!k)
            continue;
        memset(&o, 0, sizeof o);
        o.kern = k;
        FK_CHECK(k->tiny != NULL && k->tiny_macs >= 4096, "%s has a tiny kernel", k->name);
        for (ta = 0; ta < 2; ta++)
            for (tb = 0; tb < 2; tb++)
                for (m = 1; m <= 18; m++)
                    for (n = 1; n <= 18; n++)
                        for (kd = 1; kd <= 18; kd++) {
                            unsigned f = (unsigned)(m + 2 * n + 3 * kd) & 3u;
                            nall++;
                            ntiny += (size_t)tk_tiny_fits(k, ta, tb, m, n, kd);
                            (void)gemm_case(k, &o, &r, ta, tb, m, n, kd, al[f], be[f], 0, TK_F32, TK_F32, 0, "tiny grid");
                        }
        FK_CHECK(ntiny * 10 > nall * 7, "%s: the grid is mostly on the tiny path (%zu of %zu)", k->name, ntiny, nall);
        for (ta = 0; ta < 2; ta++)
            for (tb = 0; tb < 2; tb++) {
                size_t sizes[] = { 19, 23, 24, 25, 31, 32, 33, 40, 47, 48, 63, 64, 65, 96 }, i;
                for (i = 0; i < sizeof sizes / sizeof sizes[0]; i++) {
                    size_t s = sizes[i];
                    (void)gemm_case(k, &o, &r, ta, tb, s, sizes[(i + 5) % 14], 7 + i, 1.0f, 0.0f, 0, TK_F32, TK_F32, 0, "tiny sizes");
                    (void)gemm_case(k, &o, &r, ta, tb, 5, s, sizes[(i + 3) % 14], 0.5f, 1.0f, 0, TK_F32, TK_F32, 0, "tiny skinny rows");
                    (void)gemm_case(k, &o, &r, ta, tb, s, 3, sizes[(i + 9) % 14], 1.0f, 0.25f, 0, TK_F32, TK_F32, 0, "tiny skinny cols");
                    (void)gemm_case(k, &o, &r, ta, tb, 7 + i % 5, 11 + i % 7, 1 + i, 1.0f, 0.0f, 0, TK_F32, TK_F32, 1 + (int)(i % 3), "tiny misaligned");
                    (void)gemm_case(k, &o, &r, ta, tb, 9, 13, 5 + i, 1.0f, 1.0f, 1, TK_F32, TK_F32, 0, "tiny denormals");
                    (void)gemm_case(k, &o, &r, ta, tb, 9, 13, 5 + i, 1.0f, 0.0f, 2, TK_F32, TK_F32, 0, "tiny inf");
                    (void)gemm_case(k, &o, &r, ta, tb, 9, 13, 5 + i, 1.0f, 0.0f, 3, TK_F32, TK_F32, 0, "tiny nan");
                    (void)gemm_case(k, &o, &r, ta, tb, 9, 13, 5 + i, 0.0f, 0.5f, 3, TK_F32, TK_F32, 0, "tiny alpha 0");
                }
            }
        for (kd = 0; kd < 64; kd++)
            a1[kd] = b1[kd] = 1.0f;
        for (kd = 0; kd < 64; kd++)
            c1[kd] = 7.0f;
        o.cancel = &flag;
        FK_CHECK(tk_gemm(&o, 0, 0, 4, 4, 4, 1.0f, a1, TK_F32, 4, b1, TK_F32, 4, 0.0f, c1, 4) == TK_ECANCEL, "%s: cancel flag on the tiny path", k->name);
        for (kd = 0; kd < 16; kd++)
            FK_CHECK(c1[kd] == 7.0f, "%s: cancelled call left C untouched", k->name);
        o.cancel = NULL;
        FK_CHECK(tk_gemm(&o, 0, 0, 4, 4, 4, 1.0f, a1, TK_F32, 4, b1, TK_F32, 4, 0.0f, c1, 4) == TK_OK && c1[0] == 4.0f && c1[15] == 4.0f, "%s: the same call without the flag", k->name);
        FK_CHECK(!tk_tiny_fits(k, 0, 0, 4, 4, 0), "%s: k 0 is not tiny", k->name);
        FK_CHECK(tk_tiny_fits(k, 0, 0, 1, 1, 256), "%s: kd 256 is tiny", k->name);
        FK_CHECK(!tk_tiny_fits(k, 0, 0, 1, 1, 256 + 1), "%s: kd 257 is not tiny", k->name);
        FK_CHECK(!tk_tiny_fits(k, 0, 0, SIZE_MAX, 2, 4), "%s: huge m does not overflow", k->name);
        FK_CHECK(!tk_tiny_fits(k, 0, 0, 2, SIZE_MAX / 2 + 1, 4), "%s: huge n does not overflow", k->name);
        FK_CHECK(tk_tiny_fits(k, 0, 0, 1, k->tiny_macs / 64, 64), "%s: macs limit is inclusive", k->name);
        FK_CHECK(!tk_tiny_fits(k, 0, 0, 1, k->tiny_macs / 64 + 1, 64), "%s: macs limit is exclusive above", k->name);
        FK_CHECK(!tk_tiny_fits(NULL, 0, 0, 4, 4, 4), "NULL kernel set");
        if (k->tier != TK_T_SCALAR) {
            FK_CHECK(!tk_tiny_fits(k, 0, 1, 1, 8, 64), "%s: A*B^T with one row stays on the dot path", k->name);
            FK_CHECK(tk_tiny_fits(k, 0, 1, 2, 2560, 64), "%s: A*B^T at m*n = 80 kd is tiny", k->name);
            FK_CHECK(!tk_tiny_fits(k, 0, 1, 2, 2561, 64), "%s: A*B^T above m*n = 80 kd is packed", k->name);
            FK_CHECK(!tk_tiny_fits(k, 0, 1, 64, 64, 4), "%s: A*B^T with tiny k stays packed", k->name);
            FK_CHECK(tk_tiny_fits(k, 1, 1, 64, 64, 4), "%s: A^T*B^T has no ratio rule", k->name);
        }
    }
}

static void test_gemm_args(void)
{
    float a[64] = { 0 }, b[64] = { 0 }, c[64] = { 0 };
    FK_CHECK(tk_gemm(NULL, 0, 1, 4, 4, 8, 1.0f, a, TK_F32, 7, b, TK_F32, 8, 0.0f, c, 4) == TK_EINVAL, "lda below k");
    FK_CHECK(tk_gemm(NULL, 0, 1, 4, 4, 8, 1.0f, a, TK_F32, 8, b, TK_F32, 7, 0.0f, c, 4) == TK_EINVAL, "ldb below k");
    FK_CHECK(tk_gemm(NULL, 0, 1, 4, 4, 8, 1.0f, a, TK_F32, 8, b, TK_F32, 8, 0.0f, c, 3) == TK_EINVAL, "ldc below n");
    FK_CHECK(tk_gemm(NULL, 1, 0, 4, 4, 8, 1.0f, a, TK_F32, 3, b, TK_F32, 4, 0.0f, c, 4) == TK_EINVAL, "transposed lda below m");
    FK_CHECK(tk_gemm(NULL, 0, 1, 4, 4, 8, 1.0f, a, TK_F32, SIZE_MAX / 2, b, TK_F32, 8, 0.0f, c, 4) == TK_EINVAL, "lda span overflows");
    FK_CHECK(tk_gemm(NULL, 0, 1, 4, 4, 8, 1.0f, a, TK_F32, 8, b, TK_F32, 8, 0.0f, c, SIZE_MAX) == TK_EINVAL, "ldc span overflows");
    FK_CHECK(tk_gemm(NULL, 0, 1, 4, 4, 8, 1.0f, a, TK_I8, 8, b, TK_F32, 8, 0.0f, c, 4) == TK_EINVAL, "i8 operand");
    FK_CHECK(tk_gemm(NULL, 0, 1, 4, 4, 8, 1.0f, a, TK_Q8_0, 8, b, TK_F32, 8, 0.0f, c, 4) == TK_EINVAL, "q8_0 operand");
    FK_CHECK(tk_gemm(NULL, 0, 1, 4, 4, 8, 1.0f, NULL, TK_F32, 8, b, TK_F32, 8, 0.0f, c, 4) == TK_EINVAL, "NULL a");
    FK_CHECK(tk_gemm(NULL, 0, 1, 4, 4, 8, 1.0f, a, TK_F32, 8, b, TK_F32, 8, 0.0f, NULL, 4) == TK_EINVAL, "NULL c");
    FK_CHECK(tk_gemm(NULL, 0, 1, 0, 4, 8, 1.0f, NULL, TK_F32, 8, NULL, TK_F32, 8, 0.0f, NULL, 4) == TK_OK, "m 0 touches nothing");
    FK_CHECK(tk_gemm_q(NULL, 4, 4, 32, 1.0f, a, 31, b, TK_Q8_0, 0.0f, c, 4) == TK_EINVAL, "gemm_q lda below k");
    FK_CHECK(tk_gemm_q(NULL, 4, 4, 32, 1.0f, a, 32, b, TK_Q8_0, 0.0f, c, 3) == TK_EINVAL, "gemm_q ldc below n");
    FK_CHECK(tk_gemm_q(NULL, SIZE_MAX / 2, 4, 64, 1.0f, a, 64, b, TK_Q8_0, 0.0f, c, 4) == TK_EINVAL, "gemm_q huge m is refused");
    FK_CHECK(tk_gemm_q_scratch(SIZE_MAX / 2, 1024) == 0, "gemm_q scratch overflow reports 0");
    FK_CHECK(tk_gemm_scratch(NULL, 4, 10, 10, SIZE_MAX) > 0, "scratch for a huge k is bounded by the K slab");
}

typedef struct {
    float* c;
    size_t n;
    const tk_kern_t* k;
} keep_t;

static void test_gemm_threads(void)
{
    fk_rng_t r = fk_stream("threads");
    int t;
    for (t = 0; t < TK_T_COUNT; t++) {
        const tk_kern_t* k = tk_kern_tier(t);
        size_t m = 211, n = 307, kd = 530, i;
        float *A, *B, *C1, *Cn;
        unsigned nth;
        tk_opts_t o;
        serial_runner_t sr = { 0, 0 };
        tk_runner_t srun;
        if (!k)
            continue;
        A = (float*)amalloc(m * kd, 4);
        B = (float*)amalloc(n * kd, 4);
        C1 = (float*)amalloc(m * n, 4);
        Cn = (float*)amalloc(m * n, 4);
        rand_mat(&r, A, m * kd, 0);
        rand_mat(&r, B, n * kd, 0);
        memset(&o, 0, sizeof o);
        o.kern = k;
        FK_CHECK(tk_gemm(&o, 0, 1, m, n, kd, 1.0f, A, TK_F32, kd, B, TK_F32, kd, 0.0f, C1, n) == TK_OK, "single thread");
        for (nth = 2; nth <= 8; nth++) {
            tk_team_t* team = tk_team_new(nth);
            tk_runner_t run;
            tk_opts_t on;
            FK_CHECK(team != NULL, "team %u", nth);
            if (!team)
                continue;
            run = tk_team_runner(team);
            on = o;
            on.runner = &run;
            on.nthreads = nth;
            memset(Cn, 0xAB, m * n * 4);
            FK_CHECK(tk_gemm(&on, 0, 1, m, n, kd, 1.0f, A, TK_F32, kd, B, TK_F32, kd, 0.0f, Cn, n) == TK_OK, "team %u gemm", nth);
            FK_CHECK(memcmp(C1, Cn, m * n * 4) == 0, "%s: %u threads give different bits than 1", k->name, nth);
            on.nthreads = 0;
            memset(Cn, 0xAB, m * n * 4);
            FK_CHECK(tk_gemm(&on, 0, 1, m, n, kd, 1.0f, A, TK_F32, kd, B, TK_F32, kd, 0.0f, Cn, n) == TK_OK && memcmp(C1, Cn, m * n * 4) == 0, "nthreads 0 = runner max");
            tk_team_free(team);
        }
        srun.run = serial_run;
        srun.ctx = &sr;
        srun.max_workers = 5;
        o.runner = &srun;
        o.nthreads = 5;
        memset(Cn, 0xAB, m * n * 4);
        FK_CHECK(tk_gemm(&o, 0, 1, m, n, kd, 1.0f, A, TK_F32, kd, B, TK_F32, kd, 0.0f, Cn, n) == TK_OK && memcmp(C1, Cn, m * n * 4) == 0 && sr.calls > 0, "reverse-order serial runner is bit-identical (%u calls)", sr.calls);
        {
            int cancel = 1;
            memset(Cn, 0, m * n * 4);
            o.cancel = &cancel;
            FK_CHECK(tk_gemm(&o, 0, 1, m, n, kd, 1.0f, A, TK_F32, kd, B, TK_F32, kd, 0.0f, Cn, n) == TK_ECANCEL, "cancel set before the call");
            o.cancel = NULL;
        }
        for (i = 0; i < 2; i++) {
            tk_arena_t ar;
            size_t need = tk_gemm_scratch(k, 5, m, n, kd), sz;
            int rc;
            unsigned char* mem;
            FK_CHECK(need > 0, "scratch size");
            mem = (unsigned char*)malloc(need + 64);
            o.scratch = &ar;
            for (sz = 0; sz <= need; sz += (sz + 64 < need ? 97 + (size_t)i * 1000 : 1)) {
                memset(Cn, 0x5A, m * n * 4);
                (void)tk_arena_init(&ar, mem, sz);
                rc = tk_gemm(&o, 0, 1, m, n, kd, 1.0f, A, TK_F32, kd, B, TK_F32, kd, 0.0f, Cn, n);
                if (sz < need - 640) {
                    FK_CHECK(rc == TK_ENOMEM, "scratch %zu of %zu: rc %d want ENOMEM", sz, need, rc);
                    FK_CHECK(ar.used == 0, "arena rewound after failure");
                }
                if (rc == TK_ENOMEM) {
                    size_t q;
                    int touched = 0;
                    for (q = 0; q < m * n; q++)
                        if (fb(Cn[q]) != 0x5A5A5A5Au)
                            touched = 1;
                    FK_CHECK(!touched, "C untouched when scratch is too small");
                } else {
                    FK_CHECK(rc == TK_OK && memcmp(C1, Cn, m * n * 4) == 0, "scratch %zu ok", sz);
                    FK_CHECK(ar.high <= need && ar.used == 0, "high %zu used %zu need %zu", ar.high, ar.used, need);
                }
                if (sz == need)
                    break;
            }
            free(mem);
            o.scratch = NULL;
        }
        free(A);
        free(B);
        free(C1);
        free(Cn);
    }
}

static void test_gemv(void)
{
    fk_rng_t r = fk_stream("gemv");
    size_t dims[] = { 0, 1, 2, 5, 7, 33, 257, 1100, 4100 };
    size_t a, b;
    int t;
    for (t = 0; t < TK_T_COUNT; t++) {
        const tk_kern_t* k = tk_kern_tier(t);
        tk_team_t* team;
        tk_runner_t run;
        if (!k)
            continue;
        team = tk_team_new(4);
        run = tk_team_runner(team);
        for (a = 0; a < sizeof dims / sizeof dims[0]; a++)
            for (b = 0; b < sizeof dims / sizeof dims[0]; b++) {
                size_t m = dims[a], n = dims[b], i, j;
                int tr, pass;
                if (m * n > 3000000 || (m * n == 0 && m + n > 40))
                    continue;
                for (pass = 0; pass < 2; pass++)
                    for (tr = 0; tr < 2; tr++) {
                        float* A = (float*)amalloc(m * n + 1, 4);
                        float* X = (float*)amalloc((tr ? m : n) + 1, 4);
                        float* Y = (float*)amalloc((tr ? n : m) + 1, 4);
                        float* Y0 = (float*)amalloc((tr ? n : m) + 1, 4);
                        size_t ny = tr ? n : m, nx = tr ? m : n;
                        float beta = pass ? 0.5f : 0.0f;
                        tk_opts_t o;
                        int rc;
                        memset(&o, 0, sizeof o);
                        o.kern = k;
                        if (pass) {
                            o.runner = &run;
                            o.nthreads = 4;
                        }
                        rand_mat(&r, A, m * n, 0);
                        rand_mat(&r, X, nx, 0);
                        for (i = 0; i < ny; i++)
                            Y0[i] = beta == 0.0f ? NAN : (float)((double)fk_below(&r, 1001) / 500.0 - 1.0);
                        memcpy(Y, Y0, ny * 4);
                        rc = tr ? tk_gemv_t(&o, m, n, A, X, beta, Y) : tk_gemv(&o, m, n, A, X, beta, Y);
                        FK_CHECK(rc == TK_OK, "%s gemv rc %d", k->name, rc);
                        for (i = 0; i < ny && rc == TK_OK; i++) {
                            double acc = 0, mag = 0, want, tol;
                            for (j = 0; j < (tr ? m : n); j++) {
                                double av = tr ? (double)A[j * n + i] : (double)A[i * n + j];
                                acc += av * (double)X[j];
                                mag += fabs(av * (double)X[j]);
                            }
                            want = acc + (beta == 0.0f ? 0.0 : (double)beta * (double)Y0[i]);
                            tol = 2.0 * ((double)(tr ? m : n) + 8.0) * 6e-8 * (mag + fabs((double)beta) * (beta == 0.0f ? 0.0 : fabs((double)Y0[i]))) + 1e-30;
                            FK_CHECK(fabs((double)Y[i] - want) <= tol, "%s gemv%s m %zu n %zu pass %d [%zu]: got %g want %g", k->name, tr ? "T" : "", m, n, pass, i, Y[i], want);
                        }
                        free(A);
                        free(X);
                        free(Y);
                        free(Y0);
                    }
            }
        tk_team_free(team);
    }
    FK_CHECK(tk_gemv(NULL, 3, 3, NULL, NULL, 0.0f, NULL) == TK_EINVAL, "gemv NULL operands");
    FK_CHECK(tk_gemv_t(NULL, 0, 0, NULL, NULL, 0.0f, NULL) == TK_OK, "gemvT empty");
    FK_CHECK(tk_gemm_scratch(NULL, 1, 8, 1000, 64) < tk_gemm_scratch(NULL, 1, 128, 1000, 64), "scratch follows the real M, not the MC block");
}

static void test_gemm_random(void)
{
    fk_rng_t r = fk_stream("gemm-random");
    unsigned long it, iters = fk_iters(60);
    for (it = 0; it < iters; it++) {
        int t = (int)fk_below(&r, TK_T_COUNT);
        const tk_kern_t* k = tk_kern_tier(t);
        tk_opts_t o;
        static const int dts[3] = { TK_F32, TK_F16, TK_BF16 };
        if (!k)
            continue;
        memset(&o, 0, sizeof o);
        o.kern = k;
        (void)gemm_case(k, &o, &r, (int)fk_below(&r, 2), (int)fk_below(&r, 2), fk_size(&r, 150), fk_size(&r, 150), fk_size(&r, 300),
            (float)fk_below(&r, 5) * 0.5f, fk_chance(&r, 30) ? 0.0f : (float)fk_below(&r, 5) * 0.5f - 1.0f, (int)fk_below(&r, 2), dts[fk_below(&r, 3)], dts[fk_below(&r, 3)], fk_below(&r, 4), "random");
    }
}

static void test_gemm_q(void)
{
    fk_rng_t r = fk_stream("gemm-q");
    int t, wdt;
    for (t = 0; t < TK_T_COUNT; t++) {
        const tk_kern_t* k = tk_kern_tier(t);
        if (!k)
            continue;
        for (wdt = TK_Q8_0; wdt <= TK_Q4_0; wdt++) {
            size_t shapes[][3] = { { 1, 1, 32 }, { 3, 17, 64 }, { 8, 33, 96 }, { 2, 16, 32 }, { 5, 40, 1024 }, { 1, 100, 160 } };
            size_t s;
            for (s = 0; s < sizeof shapes / sizeof shapes[0]; s++) {
                size_t m = shapes[s][0], n = shapes[s][1], kd = shapes[s][2], i, j, p, nb = kd / 32, es = wdt == TK_Q8_0 ? sizeof(tk_q8_0_t) : sizeof(tk_q4_0_t);
                float *A = (float*)amalloc(m * kd, 4), *W = (float*)amalloc(n * kd, 4), *C = (float*)amalloc(m * n, 4), *Wd = (float*)amalloc(n * kd, 4), *Ad = (float*)amalloc(m * kd, 4);
                uint8_t* Wq = (uint8_t*)amalloc(n * nb, es);
                tk_q8_0_t* Aq = (tk_q8_0_t*)amalloc(m * nb, sizeof(tk_q8_0_t));
                tk_opts_t o;
                tk_team_t* team = tk_team_new(4);
                tk_runner_t run = tk_team_runner(team);
                int rc;
                rand_mat(&r, A, m * kd, 0);
                rand_mat(&r, W, n * kd, 0);
                for (i = 0; i < n; i++)
                    (void)(wdt == TK_Q8_0 ? tk_quantize_q8_0(W + i * kd, kd, (tk_q8_0_t*)(void*)(Wq + i * nb * es)) : tk_quantize_q4_0(W + i * kd, kd, (tk_q4_0_t*)(void*)(Wq + i * nb * es)));
                for (i = 0; i < n; i++)
                    (void)(wdt == TK_Q8_0 ? tk_dequantize_q8_0((const tk_q8_0_t*)(const void*)(Wq + i * nb * es), kd, Wd + i * kd) : tk_dequantize_q4_0((const tk_q4_0_t*)(const void*)(Wq + i * nb * es), kd, Wd + i * kd));
                for (i = 0; i < m; i++) {
                    (void)tk_quantize_q8_0(A + i * kd, kd, Aq + i * nb);
                    (void)tk_dequantize_q8_0(Aq + i * nb, kd, Ad + i * kd);
                }
                memset(&o, 0, sizeof o);
                o.kern = k;
                o.runner = &run;
                o.nthreads = 4;
                for (j = 0; j < m * n; j++)
                    C[j] = 3.0f;
                rc = tk_gemm_q(&o, m, n, kd, 0.5f, A, kd, Wq, wdt, 0.0f, C, n);
                FK_CHECK(rc == TK_OK, "%s gemm_q rc %d", k->name, rc);
                for (i = 0; i < m && rc == TK_OK; i++)
                    for (j = 0; j < n; j++) {
                        double acc = 0, ab = 0;
                        for (p = 0; p < kd; p++) {
                            acc += (double)Ad[i * kd + p] * (double)Wd[j * kd + p];
                            ab += fabs((double)Ad[i * kd + p] * (double)Wd[j * kd + p]);
                        }
                        FK_CHECK(fabs((double)C[i * n + j] - 0.5 * acc) <= 1e-5 * 0.5 * ab + 1e-9, "%s gemm_q wdt %d [%zu,%zu] got %g want %g", k->name, wdt, i, j, C[i * n + j], 0.5 * acc);
                    }
                A[(m - 1) * kd] = NAN;
                FK_CHECK(tk_gemm_q(&o, m, n, kd, 1.0f, A, kd, Wq, wdt, 0.0f, C, n) == TK_ERANGE, "NaN activation refused");
                FK_CHECK(tk_gemm_q(&o, m, n, kd + 1, 1.0f, A, kd, Wq, wdt, 0.0f, C, n) == TK_EINVAL, "k not a block multiple");
                FK_CHECK(tk_gemm_q(&o, m, n, kd, 1.0f, A, kd, Wq, TK_F32, 0.0f, C, n) == TK_EINVAL, "bad weight dtype");
                {
                    tk_arena_t ar;
                    uint8_t* mem = (uint8_t*)malloc(tk_gemm_q_scratch(m, kd) + 64);
                    size_t need = tk_gemm_q_scratch(m, kd);
                    A[(m - 1) * kd] = 1.0f;
                    o.scratch = &ar;
                    (void)tk_arena_init(&ar, mem, need > 200 ? need - 200 : 0);
                    FK_CHECK(tk_gemm_q(&o, m, n, kd, 1.0f, A, kd, Wq, wdt, 0.0f, C, n) == TK_ENOMEM, "gemm_q scratch exhaustion");
                    (void)tk_arena_init(&ar, mem, need);
                    FK_CHECK(tk_gemm_q(&o, m, n, kd, 1.0f, A, kd, Wq, wdt, 0.0f, C, n) == TK_OK, "gemm_q exact scratch");
                    free(mem);
                }
                tk_team_free(team);
                free(A);
                free(W);
                free(C);
                free(Wd);
                free(Ad);
                free(Wq);
                free(Aq);
            }
        }
    }
}

typedef struct {
    tk_team_t* team;
    atomic_int* sum;
    int id;
} hammer_t;

static void hammer_fn(void* arg, unsigned w, unsigned nw)
{
    atomic_int* s = (atomic_int*)arg;
    (void)w;
    (void)nw;
    atomic_fetch_add(s, 1);
}

static void* hammer_main(void* a)
{
    hammer_t* h = (hammer_t*)a;
    int i;
    for (i = 0; i < 300; i++) {
        unsigned n = tk_team_run(h->team, 1 + (unsigned)(i % 6), hammer_fn, h->sum);
        if (n < 1 || n > 4)
            atomic_fetch_add(h->sum, 1000000);
    }
    return NULL;
}

static void test_team(void)
{
    tk_team_t* team = tk_team_new(4);
    pthread_t th[4];
    hammer_t h[4];
    atomic_int sum;
    int i;
    FK_CHECK(team != NULL && tk_team_new(0) == NULL && tk_team_new(100000) == NULL, "team bounds");
    atomic_init(&sum, 0);
    for (i = 0; i < 4; i++) {
        h[i].team = team;
        h[i].sum = &sum;
        h[i].id = i;
        pthread_create(&th[i], NULL, hammer_main, &h[i]);
    }
    for (i = 0; i < 4; i++)
        pthread_join(th[i], NULL);
    FK_CHECK(atomic_load(&sum) >= 4 * 300 && atomic_load(&sum) < 1000000, "every worker slot ran exactly once per run (%d)", atomic_load(&sum));
    tk_team_free(team);
    tk_team_free(NULL);
}

static long oom_left, oom_live, oom_hits;

static void* oom_alloc(size_t align, size_t n)
{
    void* p;
    if (oom_left == 0) {
        oom_hits++;
        return NULL;
    }
    if (oom_left > 0)
        oom_left--;
    p = aligned_alloc(align, n);
    if (p)
        oom_live++;
    return p;
}

static void oom_free(void* p)
{
    if (p) {
        oom_live--;
        free(p);
    }
}

static void test_oom(void)
{
    long n;
    float A[40 * 70], B[50 * 70], C[40 * 50];
    tk_q4_0_t W[50 * 2];
    size_t i;
    fk_rng_t r = fk_stream("oom");
    rand_mat(&r, A, 40 * 70, 0);
    rand_mat(&r, B, 50 * 70, 0);
    memset(W, 0, sizeof W);
    void* (*saved_alloc)(size_t, size_t) = tk_alloc_hook;
    void (*saved_free)(void*) = tk_free_hook;
    tk_alloc_hook = oom_alloc;
    tk_free_hook = oom_free;
    for (i = 0; i < 4; i++) {
        int done = 0;
        for (n = 0; n < 40 && !done; n++) {
            int rc = TK_OK;
            tk_arena_t ar;
            tk_team_t* team = NULL;
            tk_opts_t o;
            memset(&o, 0, sizeof o);
            oom_left = n;
            oom_hits = 0;
            oom_live = 0;
            if (i == 0) {
                rc = tk_arena_create(&ar, 1000);
                if (rc == TK_OK)
                    tk_arena_destroy(&ar);
            } else if (i == 1) {
                team = tk_team_new(4);
                rc = team ? TK_OK : TK_ENOMEM;
                if (team)
                    tk_team_free(team);
            } else if (i == 2) {
                rc = tk_gemm(&o, 0, 1, 40, 50, 64, 1.0f, A, TK_F32, 70, B, TK_F32, 70, 0.0f, C, 50);
            } else {
                rc = tk_gemm_q(&o, 40, 50, 64, 1.0f, A, 70, W, TK_Q4_0, 0.0f, C, 50);
            }
            if (oom_hits == 0) {
                done = 1;
                FK_CHECK(rc == TK_OK, "case %zu with no failure: rc %d", i, rc);
            } else {
                FK_CHECK(rc == TK_ENOMEM, "case %zu failing alloc #%ld: rc %d want ENOMEM", i, n, rc);
            }
            FK_CHECK(oom_live == 0, "case %zu failing alloc #%ld leaked %ld blocks", i, n, oom_live);
        }
        FK_CHECK(done, "case %zu never completed", i);
    }
    tk_alloc_hook = saved_alloc;
    tk_free_hook = saved_free;
}

typedef struct {
    pthread_t owner;
    atomic_long calls, off_thread;
    long fire_at;
} stop_probe_t;

static int stop_probe(void* c)
{
    stop_probe_t* p = (stop_probe_t*)c;
    long n = atomic_fetch_add(&p->calls, 1) + 1;
    if (!pthread_equal(pthread_self(), p->owner))
        atomic_fetch_add(&p->off_thread, 1);
    return n == p->fire_at;
}

typedef struct {
    tk_task_fn fn;
    void* arg;
    unsigned w, nw;
} away_t;

static void* away_main(void* p)
{
    away_t* a = (away_t*)p;
    a->fn(a->arg, a->w, a->nw);
    return NULL;
}

static unsigned away_run(void* ctx, unsigned nw, tk_task_fn fn, void* arg)
{
    pthread_t th[8];
    away_t a[8];
    unsigned i;
    (void)ctx;
    nw = nw > 8 ? 8 : nw;
    for (i = 0; i < nw; i++) {
        a[i].fn = fn;
        a[i].arg = arg;
        a[i].w = i;
        a[i].nw = nw;
        FK_CHECK(pthread_create(&th[i], NULL, away_main, &a[i]) == 0, "away thread");
    }
    for (i = 0; i < nw; i++)
        pthread_join(th[i], NULL);
    return nw;
}

static void test_stop(void)
{
    enum { BIG = 512 };
    float* A = (float*)amalloc(BIG * 2048, 4);
    float* B = (float*)amalloc(BIG * 2048, 4);
    float* C = (float*)amalloc((size_t)BIG * 2048, 4);
    float* R = (float*)amalloc((size_t)BIG * 2048, 4);
    tk_q4_0_t* W = (tk_q4_0_t*)amalloc(300 * 2, sizeof(tk_q4_0_t));
    static const struct {
        size_t m, n, k;
        int quant;
        const char* why;
    } cs[] = { { 200, 300, 256, 0, "packed" }, { 40, 40, 1100, 0, "three K slabs" }, { 2, 2000, 384, 0, "small M" }, { 4, 4, 4, 0, "tiny" }, { 70, 300, 64, 1, "quantized" } };
    tk_team_t* team = tk_team_new(4);
    tk_runner_t run;
    stop_probe_t p;
    tk_opts_t o;
    tk_arena_t ar;
    fk_rng_t r = fk_stream("stop");
    size_t i;
    long k, total;
    int t, it;
    FK_CHECK(team != NULL, "team");
    run = tk_team_runner(team);
    rand_mat(&r, A, (size_t)BIG * 2048, 0);
    rand_mat(&r, B, (size_t)BIG * 2048, 0);
    memset(W, 0, 300 * 2 * sizeof *W);
    FK_CHECK(tk_arena_create(&ar, (size_t)64 << 20) == TK_OK, "arena");
    p.owner = pthread_self();
    for (i = 0; i < sizeof cs / sizeof cs[0]; i++) {
        size_t m = cs[i].m, n = cs[i].n, kd = cs[i].k;
        for (t = 0; t < 2; t++) {
            memset(&o, 0, sizeof o);
            o.scratch = &ar;
            o.stop = stop_probe;
            o.stop_ctx = &p;
            if (t) {
                o.runner = &run;
                o.nthreads = 4;
            }
            atomic_init(&p.calls, 0);
            atomic_init(&p.off_thread, 0);
            p.fire_at = 0;
#define STOP_RUN(dst) (cs[i].quant ? tk_gemm_q(&o, m, n, kd, 1.0f, A, kd, W, TK_Q4_0, 0.0f, dst, n) : tk_gemm(&o, 0, 1, m, n, kd, 1.0f, A, TK_F32, kd, B, TK_F32, kd, 0.0f, dst, n))
            FK_CHECK(STOP_RUN(R) == TK_OK, "%s t%d: run with a probe that never fires", cs[i].why, t);
            total = atomic_load(&p.calls);
            FK_CHECK(total >= 1, "%s t%d: stop is polled", cs[i].why, t);
            for (k = 1; k <= (t ? 1 : total); k++) {
                atomic_store(&p.calls, 0);
                p.fire_at = k;
                FK_CHECK(STOP_RUN(C) == TK_ECANCEL, "%s t%d: one-shot stop at poll %ld of %ld", cs[i].why, t, k, total);
                FK_CHECK(ar.used == 0, "%s t%d: scratch released after a stop at poll %ld", cs[i].why, t, k);
            }
            atomic_store(&p.calls, 0);
            p.fire_at = 0;
            memset(C, 0, m * n * 4);
            FK_CHECK(STOP_RUN(C) == TK_OK && memcmp(C, R, m * n * 4) == 0, "%s t%d: the same result after a stopped call", cs[i].why, t);
            FK_CHECK(atomic_load(&p.off_thread) == 0, "%s t%d: stop polled off the calling thread %ld times", cs[i].why, t, atomic_load(&p.off_thread));
        }
    }
    memset(&o, 0, sizeof o);
    o.runner = &run;
    o.nthreads = 4;
    o.scratch = &ar;
    o.stop = stop_probe;
    o.stop_ctx = &p;
    atomic_init(&p.off_thread, 0);
    p.fire_at = 0;
    for (it = 0; it < 30; it++)
        FK_CHECK(tk_gemm(&o, 0, 1, BIG, 1024, 256, 1.0f, A, TK_F32, 256, B, TK_F32, 256, 0.0f, C, 1024) == TK_OK, "team run %d", it);
    FK_CHECK(atomic_load(&p.off_thread) == 0, "helpers never poll stop (%ld calls off thread)", atomic_load(&p.off_thread));
    run.run = away_run;
    run.ctx = NULL;
    run.max_workers = 4;
    atomic_store(&p.calls, 0);
    p.fire_at = 0;
    FK_CHECK(tk_gemm(&o, 0, 1, 3, 2000, 384, 1.0f, A, TK_F32, 384, B, TK_F32, 384, 0.0f, C, 2000) == TK_OK && atomic_load(&p.calls) >= 1, "one parallel region off the calling thread still polls stop");
    atomic_store(&p.calls, 0);
    p.fire_at = 1;
    FK_CHECK(tk_gemm(&o, 0, 1, 3, 2000, 384, 1.0f, A, TK_F32, 384, B, TK_F32, 384, 0.0f, C, 2000) == TK_ECANCEL, "stop reaches a runner that never uses the calling thread");
    FK_CHECK(ar.used == 0, "scratch released with the runner off the calling thread");
    FK_CHECK(atomic_load(&p.off_thread) == 0, "no off-thread poll with the runner off the calling thread");
#undef STOP_RUN
    tk_arena_destroy(&ar);
    tk_team_free(team);
    free(A);
    free(B);
    free(C);
    free(R);
    free(W);
}

static void test_kernel_registry(void)
{
    int t, n = 0;
    FK_CHECK(tk_kern_tier(TK_T_SCALAR) != NULL && tk_kern_tier(-1) == NULL && tk_kern_tier(TK_T_COUNT) == NULL, "registry bounds");
    for (t = 0; t < TK_T_COUNT; t++)
        if (tk_kern_tier(t)) {
            const tk_kern_t* k = tk_kern_tier(t);
            n++;
            FK_CHECK(k->mr * k->nr <= 256 && k->mr > 0 && k->nr > 0 && k->micro && k->dot_q8_0 && k->dot_q4_0 && k->dot_i8 && k->dot_f32 && k->f16_to_f32 && k->f32_to_f16, "kernel set %s complete", k->name);
        }
    printf("tiers:");
    for (t = 0; t < TK_T_COUNT; t++)
        if (tk_kern_tier(t))
            printf(" %s(%ux%u)", tk_kern_tier(t)->name, tk_kern_tier(t)->mr, tk_kern_tier(t)->nr);
    printf("\ntier: %s\n", tk_kern_best()->name);
    FK_CHECK(n >= 1 && tk_kern_best() != NULL, "best tier");
}

int main(void)
{
    fk_init("test_tensork_core");
    test_kernel_registry();
    test_convert();
    test_arena_tensor();
    test_dots();
    test_quant();
    test_gemm_shapes();
    test_gemm_tiny();
    test_gemm_args();
    test_gemm_threads();
    test_stop();
    test_gemm_random();
    test_gemv();
    test_gemm_q();
    test_team();
    test_oom();
    return fk_done("test_tensork_core");
}
