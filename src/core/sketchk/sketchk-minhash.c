#include "sketchk.h"

#include <math.h>
#include <string.h>

#define SK_MH_SETS 256u
#define SK_MH_WAYS 4u
#define SK_MH_HOLD 512u
#define SK_MH_CHEAP 4u
#define SK_MH_VACANT UINT64_MAX
#define SK_MH_SEEDMIX 0x6A09E667F3BCC908ull
#define SK_MH_STEP 0x9E3779B97F4A7C15ull

static inline uint64_t sk_mh_mix(uint64_t z)
{
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

static inline uint32_t sk_mh_print(uint64_t x)
{
    uint32_t f = (uint32_t)(x >> 32);
    return f - (f == DYN_SK_EMPTY);
}

static inline uint32_t sk_mh_bin(uint64_t y, unsigned round, unsigned k)
{
    return round < k ? (uint32_t)(((y >> 32) * k) >> 32) : round - k;
}

size_t dyn_sk_minhash_bytes(unsigned k)
{
    if (!k || k > DYN_SK_MAX_HASHES)
        return 0;
    return (size_t)k * (sizeof(uint64_t) + sizeof(uint32_t) + 2 * sizeof(uint16_t)) + (SK_MH_HOLD + SK_MH_SETS * SK_MH_WAYS) * sizeof(uint64_t);
}

int dyn_sk_minhash_init(dyn_sk_minhash_t* m, unsigned k, uint64_t seed, void* work)
{
    unsigned i, w;
    if (!m || !work || !dyn_sk_minhash_bytes(k))
        return DYN_SK_E_ARG;
    m->k = k;
    m->top = 0;
    m->streaming = 0;
    m->held = 0;
    m->seed = sk_mh_mix(seed ^ SK_MH_SEEDMIX);
    m->key = work;
    m->hold = m->key + k;
    m->seen = m->hold + SK_MH_HOLD;
    m->print = (uint32_t*)(void*)(m->seen + SK_MH_SETS * SK_MH_WAYS);
    m->hist = (uint16_t*)(void*)(m->print + k);
    for (i = 0; i < k; i++) {
        m->key[i] = SK_MH_VACANT;
        m->print[i] = DYN_SK_EMPTY;
    }
    for (i = 0; i < SK_MH_SETS; i++)
        for (w = 0; w < SK_MH_WAYS; w++)
            m->seen[i * SK_MH_WAYS + w] = i ^ 1u;
    return DYN_SK_OK;
}

static inline int sk_mh_repeat(dyn_sk_minhash_t* m, uint64_t x)
{
    uint64_t* w = m->seen + (x & (SK_MH_SETS - 1u)) * SK_MH_WAYS;
    if (w[0] == x || w[1] == x || w[2] == x || w[3] == x)
        return 1;
    w[3] = w[2];
    w[2] = w[1];
    w[1] = w[0];
    w[0] = x;
    return 0;
}

static void sk_mh_rounds_first(dyn_sk_minhash_t* m)
{
    unsigned k = m->k, round, filled = 0, i;
    size_t j;
    for (round = 0; round < 2 * k && filled < k; round++) {
        for (j = 0; j < m->held; j++) {
            uint64_t x = m->hold[j], y = sk_mh_mix(x + (round + 1ull) * SK_MH_STEP), key = (uint64_t)round << 32 | (uint32_t)y;
            uint32_t b = sk_mh_bin(y, round, k), f = sk_mh_print(x);
            if (key < m->key[b] || (key == m->key[b] && f < m->print[b])) {
                filled += m->key[b] == SK_MH_VACANT;
                m->key[b] = key;
                m->print[b] = f;
            }
        }
    }
    memset(m->hist, 0, 2 * (size_t)k * sizeof *m->hist);
    for (i = 0; i < k; i++) {
        unsigned r = (unsigned)(m->key[i] >> 32);
        m->hist[r]++;
        if (r > m->top)
            m->top = r;
    }
    m->held = 0;
    m->streaming = 1;
}

static inline void sk_mh_element(dyn_sk_minhash_t* m, uint64_t x)
{
    unsigned k = m->k, round;
    uint32_t f = sk_mh_print(x);
    for (round = 0; round <= m->top; round++) {
        uint64_t y = sk_mh_mix(x + (round + 1ull) * SK_MH_STEP), key = (uint64_t)round << 32 | (uint32_t)y;
        uint32_t b = sk_mh_bin(y, round, k);
        if (key < m->key[b] || (key == m->key[b] && f < m->print[b])) {
            unsigned old = (unsigned)(m->key[b] >> 32);
            m->key[b] = key;
            m->print[b] = f;
            if (old != round) {
                m->hist[old]--;
                m->hist[round]++;
                while (!m->hist[m->top])
                    m->top--;
            }
        }
    }
}

static void sk_mh_flat(dyn_sk_minhash_t* m, const uint64_t* h, size_t n)
{
    uint64_t* key = m->key;
    uint32_t* print = m->print;
    const uint64_t seed = m->seed, k = m->k;
    size_t i;
    for (i = 0; i < n; i++) {
        uint64_t x = sk_mh_mix(h[i] ^ seed), y = sk_mh_mix(x + SK_MH_STEP), b = ((y >> 32) * k) >> 32, v = (uint32_t)y;
        if (__builtin_expect(v <= key[b], 0)) {
            uint32_t f = sk_mh_print(x);
            if (v < key[b] || f < print[b]) {
                key[b] = v;
                print[b] = f;
            }
        }
    }
}

void dyn_sk_minhash_add(dyn_sk_minhash_t* m, const uint64_t* h, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++) {
        uint64_t x;
        if (m->streaming && !m->top) {
            sk_mh_flat(m, h + i, n - i);
            return;
        }
        x = sk_mh_mix(h[i] ^ m->seed);
        if (m->streaming) {
            if (m->top < SK_MH_CHEAP || !sk_mh_repeat(m, x))
                sk_mh_element(m, x);
        } else if (!sk_mh_repeat(m, x)) {
            m->hold[m->held++] = x;
            if (m->held == SK_MH_HOLD)
                sk_mh_rounds_first(m);
        }
    }
}

void dyn_sk_minhash_get(dyn_sk_minhash_t* m, uint32_t* out)
{
    if (m->held)
        sk_mh_rounds_first(m);
    memcpy(out, m->print, m->k * sizeof *out);
}

double dyn_sk_minhash_jaccard(const uint32_t* a, const uint32_t* b, size_t k)
{
    size_t i, same = 0, filled = 0;
    for (i = 0; i < k; i++) {
        same += a[i] == b[i] && a[i] != DYN_SK_EMPTY;
        filled += a[i] != DYN_SK_EMPTY || b[i] != DYN_SK_EMPTY;
    }
    return filled ? (double)same / (double)k : (double)NAN;
}
