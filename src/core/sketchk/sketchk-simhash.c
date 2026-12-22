#include "sketchk.h"

#include <string.h>

#if defined(__GNUC__) && !defined(DYN_SIMD_FORCE_PORTABLE)
#define SK_GNU 1
#else
#define SK_GNU 0
#endif

#define SK_PLANES 8u
#define SK_FLUSH ((1u << SK_PLANES) - 1u)
#define SK_WIDE_MIN 256u

static inline void sk_add_planes(const void* planes, size_t lanes, unsigned n, unsigned shift, uint64_t count[64])
{
    size_t l;
    unsigned i, j, k;
    for (l = 0; l < lanes; l++) {
        uint64_t byte[8] = { 0 }, w, any = 0;
        for (k = 0; k < n; k++) {
            memcpy(&w, (const unsigned char*)planes + (k * lanes + l) * sizeof w, sizeof w);
            any |= w;
            for (j = 0; j < 8; j++)
                byte[j] |= ((w >> j) & 0x0101010101010101ull) << k;
        }
        if (!any)
            continue;
        for (i = 0; i < 8; i++)
            for (j = 0; j < 8; j++)
                count[8 * i + j] += ((byte[j] >> (8 * i)) & 0xFFu) << shift;
    }
}

static void sk_count_bits(const uint64_t* h, size_t n, uint64_t count[64])
{
    size_t i;
    unsigned b;
    for (i = 0; i < n; i++)
        for (b = 0; b < 64; b++)
            count[b] += (h[i] >> b) & 1u;
}

#define SK_CSA(carry, sum, x, y)                 \
    do {                                         \
        u = (sum) ^ (x);                         \
        (carry) = ((sum) & (x)) | (u & (y));     \
        (sum) = u ^ (y);                         \
    } while (0)

#define SK_KERNEL(NAME, T, ATTR, REST, MIN)                                      \
    ATTR static void NAME(const uint64_t* h, size_t n, uint64_t count[64])    \
    {                                                                         \
        const size_t lanes = sizeof(T) / sizeof(uint64_t), step = 16 * lanes; \
        T p[4 + SK_PLANES], d[16], ta, tb, fa, fb, ea, eb, c, t, u;            \
        unsigned k, blocks = 0;                                               \
        memset(p, 0, sizeof p);                                               \
        if (n < (MIN)) {                                                      \
            REST(h, n, count);                                                \
            return;                                                           \
        }                                                                     \
        for (; n >= step; n -= step, h += step) {                             \
            memcpy(d, h, sizeof d);                                           \
            SK_CSA(ta, p[0], d[0], d[1]);                                   \
            SK_CSA(tb, p[0], d[2], d[3]);                                   \
            SK_CSA(fa, p[1], ta, tb);                                       \
            SK_CSA(ta, p[0], d[4], d[5]);                                   \
            SK_CSA(tb, p[0], d[6], d[7]);                                   \
            SK_CSA(fb, p[1], ta, tb);                                       \
            SK_CSA(ea, p[2], fa, fb);                                       \
            SK_CSA(ta, p[0], d[8], d[9]);                                   \
            SK_CSA(tb, p[0], d[10], d[11]);                                 \
            SK_CSA(fa, p[1], ta, tb);                                       \
            SK_CSA(ta, p[0], d[12], d[13]);                                 \
            SK_CSA(tb, p[0], d[14], d[15]);                                 \
            SK_CSA(fb, p[1], ta, tb);                                       \
            SK_CSA(eb, p[2], fa, fb);                                       \
            SK_CSA(c, p[3], ea, eb);                                        \
            for (k = 0; k < SK_PLANES; k++) {                                 \
                t = p[4 + k] & c;                                             \
                p[4 + k] ^= c;                                                \
                c = t;                                                        \
            }                                                                 \
            if (++blocks == SK_FLUSH) {                                       \
                sk_add_planes(p + 4, lanes, SK_PLANES, 4, count);             \
                memset(p + 4, 0, SK_PLANES * sizeof *p);                      \
                blocks = 0;                                                   \
            }                                                                 \
        }                                                                     \
        sk_add_planes(p, lanes, 8, 0, count);                                 \
        sk_add_planes(p + 8, lanes, SK_PLANES - 4, 8, count);                 \
        REST(h, n, count);                                                    \
    }

SK_KERNEL(sk_count_u64, uint64_t, , sk_count_bits, step)

#if SK_GNU
typedef uint64_t sk_v128 __attribute__((vector_size(16)));
SK_KERNEL(sk_count_v128, sk_v128, , sk_count_u64, SK_WIDE_MIN)
#if defined(__x86_64__) || defined(__i386__)
#define SK_X86 1
typedef uint64_t sk_v256 __attribute__((vector_size(32)));
SK_KERNEL(sk_count_avx2, sk_v256, __attribute__((target("avx2"))), sk_count_u64, SK_WIDE_MIN)
#endif
#endif

static const dyn_sk_kern_t sk_kernels[] = {
    { "scalar", sk_count_u64 },
#if SK_GNU
    { "v128", sk_count_v128 },
#ifdef SK_X86
    { "avx2", sk_count_avx2 },
#endif
#endif
};

static unsigned sk_nkernels(void)
{
    unsigned n = sizeof sk_kernels / sizeof sk_kernels[0];
#ifdef SK_X86
    if (!__builtin_cpu_supports("avx2"))
        n--;
#endif
    return n;
}

const dyn_sk_kern_t* dyn_sk_kernel(unsigned i)
{
    return i < sk_nkernels() ? &sk_kernels[i] : NULL;
}

void dyn_sk_simhash_init(dyn_sk_simhash_t* s, const dyn_sk_kern_t* kern)
{
    s->kern = kern ? kern : &sk_kernels[sk_nkernels() - 1];
    s->n = 0;
    s->held = 0;
    memset(s->count, 0, sizeof s->count);
}

void dyn_sk_simhash_add(dyn_sk_simhash_t* s, const uint64_t* h, size_t n)
{
    size_t m;
    if (!n)
        return;
    s->n += n;
    if (s->held) {
        m = DYN_SK_HOLD - s->held;
        if (m > n)
            m = n;
        memcpy(s->hold + s->held, h, m * sizeof *h);
        s->held += m;
        h += m;
        n -= m;
        if (s->held < DYN_SK_HOLD)
            return;
        s->kern->count(s->hold, DYN_SK_HOLD, s->count);
        s->held = 0;
    }
    m = n - n % DYN_SK_HOLD;
    if (m)
        s->kern->count(h, m, s->count);
    if (n > m)
        memcpy(s->hold, h + m, (n - m) * sizeof *h);
    s->held = n - m;
}

void dyn_sk_simhash_counts(const dyn_sk_simhash_t* s, uint64_t out[64])
{
    memcpy(out, s->count, sizeof s->count);
    if (s->held)
        s->kern->count(s->hold, s->held, out);
}

static uint64_t sk_majority(const uint64_t count[64], uint64_t n)
{
    uint64_t v = 0;
    unsigned b;
    for (b = 0; b < 64; b++)
        v |= (uint64_t)(count[b] > n - count[b]) << b;
    return v;
}

uint64_t dyn_sk_simhash_value(const dyn_sk_simhash_t* s)
{
    uint64_t count[64];
    dyn_sk_simhash_counts(s, count);
    return sk_majority(count, s->n);
}

void dyn_sk_wsimhash_init(dyn_sk_wsimhash_t* s)
{
    memset(s, 0, sizeof *s);
}

void dyn_sk_wsimhash_add(dyn_sk_wsimhash_t* s, const uint64_t* h, const int32_t* w, size_t n)
{
    size_t i;
    unsigned b;
    for (i = 0; i < n; i++) {
        int64_t x = w[i];
        uint64_t key = h[i];
        s->all += x;
        for (b = 0; b < 64; b++)
            s->with[b] += x & -(int64_t)((key >> b) & 1u);
    }
}

uint64_t dyn_sk_wsimhash_value(const dyn_sk_wsimhash_t* s)
{
    uint64_t v = 0;
    unsigned b;
    for (b = 0; b < 64; b++)
        v |= (uint64_t)(s->with[b] > s->all - s->with[b]) << b;
    return v;
}

uint64_t dyn_sk_simhash_of(const uint64_t* h, const int32_t* w, size_t n)
{
    dyn_sk_wsimhash_t s;
    if (!w) {
        uint64_t count[64];
        memset(count, 0, sizeof count);
        if (n)
            sk_kernels[sk_nkernels() - 1].count(h, n, count);
        return sk_majority(count, n);
    }
    dyn_sk_wsimhash_init(&s);
    dyn_sk_wsimhash_add(&s, h, w, n);
    return dyn_sk_wsimhash_value(&s);
}
