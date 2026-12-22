#include "../core/ds/ds-internal.h"
#include "../core/ds/ds-alloc.h"
#include "../core/ds/ds-typed.h"
#include "../core/ds/ds-bloom-filter.h"
#include "../core/ds/ds-cuckoo-filter.h"
#include "../core/ds/ds-count-min-sketch.h"
#include "../core/ds/ds-hyperloglog.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __clang__
#pragma STDC FP_CONTRACT OFF
#endif

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

#define FZ_KEYS 256u
#define FZ_MAXBITS 2048u
#define FZ_MAXW 32u
#define FZ_MAXD 4u
#define FZ_BUDGET (1u << 20)

typedef struct {
    const uint8_t* p;
    size_t n, i;
} fz_in;

typedef struct {
    uint8_t* p;
    size_t n, cap;
} fz_out;

typedef struct {
    const uint8_t* p;
    size_t n, r;
    uint64_t budget;
} fz_src;

typedef struct {
    int type;
    dyn_bloom_t b;
    dyn_cms_t* m;
    dyn_hll_t* h;
    dyn_cuckoo_t c;
} fz_obj;

static uint8_t fz_key[FZ_KEYS][4];
static uint32_t fz_klen[FZ_KEYS];
static int fz_ready;
static uint8_t fz_kbuf[64 * 4];
static uint32_t fz_koff[65], fz_ids[64], fz_nids;
static uint64_t fz_kcnt[64], fz_o64[64];
static uint8_t fz_has[64];
static uint8_t fz_mb[FZ_MAXBITS];
static uint64_t fz_mc[FZ_MAXW * FZ_MAXD], fz_mtotal;
static uint8_t fz_mr[1u << 9];
static uint32_t fz_cc[FZ_KEYS], fz_ccount;
static uint32_t fz_u32s[FZ_MAXBITS];
static uint16_t fz_u16s[64 * DYN_CUCKOO_SLOTS];
static double fz_f64[FZ_MAXW * FZ_MAXD];
static uint8_t fz_u8s[1u << 9];
static uint8_t fz_buf[1u << 16], fz_hbuf[1u << 16], fz_rbuf[1u << 16];
static long fz_calls, fz_fail_at;
static size_t fz_maxalloc;
static unsigned fz_ncodec;

static void* fz_malloc(size_t n)
{
    if (fz_fail_at && ++fz_calls == fz_fail_at)
        return NULL;
    if (n > fz_maxalloc)
        fz_maxalloc = n;
    return malloc(n);
}

static void* fz_realloc(void* p, size_t n)
{
    if (fz_fail_at && ++fz_calls == fz_fail_at)
        return NULL;
    if (n > fz_maxalloc)
        fz_maxalloc = n;
    return realloc(p, n);
}

static void fz_die(const char* cls, const char* why)
{
    fprintf(stderr, "fuzz_ds_sketch oracle [%s]: %s\n", cls, why);
    abort();
}

static unsigned fz_u8(fz_in* in)
{
    return in->i < in->n ? in->p[in->i++] : 0u;
}

static uint32_t fz_u16(fz_in* in)
{
    uint32_t a = fz_u8(in);
    return a | fz_u8(in) << 8;
}

static uint64_t fz_seed(fz_in* in)
{
    uint64_t a = fz_u8(in), b = fz_u8(in);
    return (a * 0x9E3779B97F4A7C15ULL) ^ (b << 56) ^ b;
}

static unsigned fz_op(unsigned op)
{
    unsigned s = op & 15;
    return s == 13 ? 7u : s & 7u;
}

static void fz_arm(fz_in* in, int on)
{
    fz_calls = 0;
    fz_fail_at = on ? 1 + (long)(fz_u8(in) % 4) : 0;
}

static void fz_keys_init(void)
{
    uint32_t i;
    if (fz_ready)
        return;
    for (i = 0; i < FZ_KEYS; i++) {
        fz_klen[i] = 1 + (i & 3);
        fz_key[i][0] = (uint8_t)i;
        fz_key[i][1] = (uint8_t)(i * 31 + 7);
        fz_key[i][2] = (uint8_t)(i ^ 0xA5);
        fz_key[i][3] = 0;
    }
    fz_ready = 1;
}

static uint64_t fz_khv[FZ_KEYS];
static uint32_t fz_khg[FZ_KEYS], fz_gen;

static uint64_t fz_kh(uint32_t id, uint64_t seed)
{
    if (fz_khg[id] != fz_gen) {
        fz_khv[id] = dyn_ds_xxh64(fz_key[id], fz_klen[id], seed);
        fz_khg[id] = fz_gen;
    }
    return fz_khv[id];
}

static void fz_batch(fz_in* in, int counts)
{
    uint32_t j, at = 0;
    fz_nids = fz_u8(in) % 17;
    for (j = 0; j < fz_nids; j++) {
        uint32_t id = fz_u8(in);
        fz_ids[j] = id;
        fz_koff[j] = at;
        memcpy(fz_kbuf + at, fz_key[id], fz_klen[id]);
        at += fz_klen[id];
        if (counts) {
            unsigned c = fz_u8(in);
            fz_kcnt[j] = c == 0xFF ? UINT64_MAX - fz_u8(in) : c % 8;
        }
    }
    fz_koff[fz_nids] = at;
}

static int fz_sink_put(void* ud, const uint8_t* p, size_t n)
{
    fz_out* o = (fz_out*)ud;
    if (o->n + n > o->cap)
        return -1;
    memcpy(o->p + o->n, p, n);
    o->n += n;
    return 0;
}

static int fz_get(void* ud, uint8_t* p, size_t n)
{
    fz_src* s = (fz_src*)ud;
    if (n > s->n - s->r)
        return -1;
    memcpy(p, s->p + s->r, n);
    s->r += n;
    return 0;
}

static size_t fz_left(void* ud)
{
    fz_src* s = (fz_src*)ud;
    return s->n - s->r;
}

static int fz_charge(void* ud, uint64_t n)
{
    fz_src* s = (fz_src*)ud;
    if (n > s->budget)
        return -1;
    s->budget -= n;
    return 0;
}

static size_t fz_encode(const fz_obj* o, uint8_t* to, size_t cap)
{
    fz_out b = { to, 0, cap };
    dyn_ds_sink s = { &b, fz_sink_put };
    int rc = o->type == 0 ? dyn_bloom_encode(&o->b, &s)
        : o->type == 1    ? dyn_cms_encode(o->m, &s)
        : o->type == 2    ? dyn_hll_encode(o->h, &s)
                          : dyn_cuckoo_encode(&o->c, &s);
    if (rc < 0)
        fz_die("codec", "encode failed");
    return b.n;
}

static int fz_decode(int type, const uint8_t* p, size_t n, fz_obj* o, size_t* left)
{
    fz_src fs = { p, n, 0, FZ_BUDGET };
    dyn_ds_source src = { &fs, fz_get, fz_left, fz_charge };
    int rc;
    memset(o, 0, sizeof(*o));
    o->type = type;
    fz_maxalloc = 0;
    rc = type == 0 ? dyn_bloom_decode(&o->b, &src)
        : type == 1 ? dyn_cms_decode(&o->m, &src)
        : type == 2 ? dyn_hll_decode(&o->h, &src)
                    : dyn_cuckoo_decode(&o->c, &src);
    if (fz_maxalloc > (size_t)FZ_BUDGET + 4096)
        fz_die("codec", "decode allocated past its budget");
    if (rc < 0 && (o->b.words || o->m || o->h || o->c.t))
        fz_die("codec", "a failed decode left an object");
    *left = fs.n - fs.r;
    return rc;
}

static void fz_free(fz_obj* o)
{
    if (o->type == 0)
        dyn_bloom_free(&o->b);
    else if (o->type == 1)
        dyn_cms_free(o->m);
    else if (o->type == 2)
        dyn_hll_free(o->h);
    else
        dyn_cuckoo_free(&o->c);
    o->m = NULL;
    o->h = NULL;
}

static int fz_equals(const fz_obj* a, const fz_obj* b)
{
    return a->type == 0 ? dyn_bloom_equals(&a->b, &b->b)
        : a->type == 1  ? dyn_cms_equals(a->m, b->m)
        : a->type == 2  ? dyn_hll_equals(a->h, b->h)
                        : dyn_cuckoo_equals(&a->c, &b->c);
}

static void fz_valid(const fz_obj* o)
{
    uint32_t i, used = 0;
    if (o->type == 0) {
        if (!o->b.nbits || o->b.nbits > DYN_BLOOM_MAX_BITS || !o->b.k || o->b.k > DYN_BLOOM_MAX_HASHES || o->b.nwords != (o->b.nbits + 63) / 64)
            fz_die("bloom", "decoded parameters out of range");
        if ((o->b.nbits & 63) && o->b.words[o->b.nwords - 1] >> (o->b.nbits & 63))
            fz_die("bloom", "bits past nbits are set");
    } else if (o->type == 1) {
        uint64_t n = (uint64_t)dyn_cms_width(o->m) * dyn_cms_depth(o->m);
        if (!n || n > DYN_CMS_MAX_COUNTERS || dyn_cms_depth(o->m) > DYN_CMS_MAX_DEPTH)
            fz_die("cms", "decoded shape out of range");
    } else if (o->type == 2) {
        if (dyn_hll_regs_valid(o->h) < 0)
            fz_die("hll", "decoded registers invalid");
    } else {
        if (!o->c.nb || (o->c.nb & (o->c.nb - 1)) || o->c.mask != o->c.nb - 1)
            fz_die("cuckoo", "decoded bucket count invalid");
        for (i = 0; i < o->c.nb * DYN_CUCKOO_SLOTS; i++)
            used += o->c.t[i] != 0;
        if (used + (o->c.has_victim ? 1u : 0u) != o->c.count)
            fz_die("cuckoo", "decoded count differs from the slots");
        if (o->c.has_victim && (!o->c.victim_fp || o->c.victim_i >= o->c.nb))
            fz_die("cuckoo", "decoded victim invalid");
    }
}

static uint64_t fz_le(const uint8_t* p, unsigned n)
{
    uint64_t v = 0;
    while (n--)
        v = v << 8 | p[n];
    return v;
}

static void fz_legacy_check(const fz_obj* d, const uint8_t* p, size_t used)
{
    uint64_t first = fz_le(p, 4), a = fz_le(p + 4, 4);
    int tagged = first == DYN_DS_SKETCH_SEEDED || first == DYN_DS_SKETCH_EXT;
    if (d->type == 0) {
        if (first != DYN_DS_SKETCH_SEEDED && (d->b.hash != DYN_BLOOM_HASH_LEGACY || d->b.seed))
            fz_die("bloom", "a pre-seed record decoded with a seeded hash");
        if (!tagged && (d->b.nbits != first || d->b.k != a || used != 8 + (size_t)d->b.nwords * 8))
            fz_die("bloom", "a legacy raw record decoded against its layout");
    } else if (d->type == 1) {
        if (first != DYN_DS_SKETCH_SEEDED && dyn_cms_seed(d->m))
            fz_die("cms", "a pre-seed record decoded with a seed");
        if (!tagged && (dyn_cms_width(d->m) != first || dyn_cms_depth(d->m) != a || dyn_cms_total(d->m) != fz_le(p + 8, 8)
                || used != 16 + (size_t)first * a * 8))
            fz_die("cms", "a legacy raw record decoded against its layout");
    } else if (d->type == 2) {
        if (first != DYN_DS_SKETCH_SEEDED && dyn_hll_seed(d->h))
            fz_die("hll", "a pre-seed record decoded with a seed");
        if (!tagged && (dyn_hll_precision(d->h) != first || a != (1u << first) || used != 8 + a))
            fz_die("hll", "a legacy raw record decoded against its layout");
    } else if (first != DYN_DS_SKETCH_SEEDED) {
        if (d->c.seed != DYN_CUCKOO_LEGACY_SEED || d->c.nb != first || d->c.count != a || used != 15 + (size_t)first * 8)
            fz_die("cuckoo", "a legacy record decoded against its layout");
    }
}

static void fz_raw(fz_in* in, unsigned r, int type)
{
    static const uint32_t marks[] = { DYN_DS_SKETCH_SEEDED, DYN_DS_SKETCH_EXT };
    size_t n = 0, k = fz_u16(in) % 1024, left, r2;
    fz_obj d, e;
    int rc;
    uint32_t j;
    if ((r & 3) < 2) {
        memcpy(fz_hbuf, &marks[r & 1], 4);
        n = 4;
    }
    if (k > in->n - in->i)
        k = in->n - in->i;
    memcpy(fz_hbuf + n, in->p + in->i, k);
    in->i += k;
    n += k;
    rc = fz_decode(type, fz_hbuf, n, &d, &left);
    if (rc == -2)
        fz_die("codec", "out of memory without injection");
    if (rc < 0)
        return;
    fz_valid(&d);
    if (n >= 8)
        fz_legacy_check(&d, fz_hbuf, n - left);
    r2 = fz_encode(&d, fz_rbuf, sizeof fz_rbuf);
    if (fz_decode(type, fz_rbuf, r2, &e, &left) != 0 || !fz_equals(&d, &e))
        fz_die("codec", "an accepted record does not round trip");
    fz_free(&e);
    if (type == 0)
        for (j = 0; j < 8; j++) {
            dyn_bloom_add(&d.b, fz_key[j * 31], fz_klen[j * 31]);
            if (!dyn_bloom_may_contain(&d.b, fz_key[j * 31], fz_klen[j * 31]))
                fz_die("bloom", "false negative on a decoded filter");
        }
    fz_free(&d);
}

static void fz_codec(fz_in* in, const fz_obj* o)
{
    size_t len, left, n, at;
    fz_obj d, e;
    unsigned mode, r;
    int rc;
    if (++fz_ncodec > 3)
        return;
    r = fz_u8(in);
    if (r >= 0xC0) {
        fz_raw(in, r, o->type);
        return;
    }
    mode = r % 4;
    len = fz_encode(o, fz_buf, sizeof fz_buf);
    rc = fz_decode(o->type, fz_buf, len, &d, &left);
    if (rc < 0)
        fz_die("codec", "a record it wrote is rejected");
    if (left || !fz_equals(&d, o))
        fz_die("codec", "round trip differs");
    fz_free(&d);
    memcpy(fz_hbuf, fz_buf, len);
    n = len;
    if (mode == 0) {
        n = fz_u16(in) % len;
        if (fz_decode(o->type, fz_hbuf, n, &d, &left) != -1)
            fz_die("codec", "a truncated record decoded");
        return;
    }
    if (mode == 1) {
        at = fz_u16(in) % len;
        fz_hbuf[at] ^= (uint8_t)(1 + fz_u8(in) % 255);
    } else if (mode == 2) {
        static const uint32_t big[] = { 0xFFFFFFFFu, 0x80000000u, 0x01000001u, 0x00010000u, 0u, 0x40000001u };
        uint32_t v = big[fz_u8(in) % 6];
        at = 4u * (1 + fz_u8(in) % 3);
        if (at + 4 <= len)
            memcpy(fz_hbuf + at, &v, 4);
    } else {
        fz_arm(in, 1);
    }
    rc = fz_decode(o->type, fz_hbuf, n, &d, &left);
    fz_arm(in, 0);
    if (rc == -2 && mode != 3)
        fz_die("codec", "out of memory without injection");
    if (rc < -2 || rc > 0)
        fz_die("codec", "decode returned an unknown code");
    if (rc == 0) {
        fz_valid(&d);
        if (mode == 1) {
            size_t r = fz_encode(&d, fz_rbuf, sizeof fz_rbuf);
            if (fz_decode(o->type, fz_rbuf, r, &e, &left) != 0 || !fz_equals(&d, &e))
                fz_die("codec", "a decoded record does not round trip");
            fz_free(&e);
        }
        if (mode == 3 && !fz_equals(&d, o))
            fz_die("codec", "decode under injection differs");
        fz_free(&d);
    }
}

static uint32_t fz_bloom_bit(uint64_t h1, uint64_t h2, uint32_t i, uint32_t m, uint32_t k)
{
    unsigned __int128 s;
    uint64_t wraps, w64;
    if (k <= 4 || h2 % m)
        return (uint32_t)((h1 + (uint64_t)i * h2) % m);
    s = (unsigned __int128)h1 + (unsigned __int128)i * h2;
    wraps = (uint64_t)(s >> 64);
    w64 = (uint64_t)(((unsigned __int128)1 << 64) % m);
    return (uint32_t)(((unsigned __int128)(h1 % m) + i + m - (unsigned __int128)(wraps % m) * w64 % m) % m);
}

static void fz_bloom_model_add(uint32_t id, uint32_t nbits, uint32_t k, uint64_t seed)
{
    uint64_t h1 = fz_kh(id, seed), h2 = ds_mix64(h1 ^ 0xC2B2AE3D27D4EB4FULL) | 1;
    uint32_t i;
    for (i = 0; i < k; i++)
        fz_mb[fz_bloom_bit(h1, h2, i, nbits, k)] = 1;
}

static int fz_bloom_model_has(uint32_t id, uint32_t nbits, uint32_t k, uint64_t seed)
{
    uint64_t h1 = fz_kh(id, seed), h2 = ds_mix64(h1 ^ 0xC2B2AE3D27D4EB4FULL) | 1;
    uint32_t i;
    for (i = 0; i < k; i++)
        if (!fz_mb[fz_bloom_bit(h1, h2, i, nbits, k)])
            return 0;
    return 1;
}

static void fz_bloom_check(const dyn_bloom_t* b)
{
    uint32_t i;
    for (i = 0; i < b->nwords * 64; i++)
        if (((b->words[i >> 6] >> (i & 63)) & 1) != (i < b->nbits ? fz_mb[i] : 0))
            fz_die("bloom", "bits differ from the model");
}

static void fz_bloom(fz_in* in)
{
    uint32_t nbits = 1 + fz_u16(in) % FZ_MAXBITS, k = 1 + fz_u8(in) % 12, i, j;
    uint64_t seed = fz_seed(in);
    fz_obj o = { 0 };
    o.type = 0;
    if (dyn_bloom_init(&o.b, nbits, k, DYN_BLOOM_HASH_XXH, seed) < 0)
        fz_die("bloom", "init");
    memset(fz_mb, 0, nbits);
    while (in->i < in->n) {
        unsigned op = fz_u8(in), oom = op >> 7;
        switch (fz_op(op)) {
        case 0: {
            uint32_t id = fz_u8(in);
            dyn_bloom_add(&o.b, fz_key[id], fz_klen[id]);
            fz_bloom_model_add(id, nbits, k, seed);
            if (!dyn_bloom_may_contain(&o.b, fz_key[id], fz_klen[id]))
                fz_die("bloom", "false negative");
            break;
        }
        case 1:
            fz_batch(in, 0);
            dyn_bloom_add_many(&o.b, fz_kbuf, fz_koff, fz_nids);
            for (j = 0; j < fz_nids; j++)
                fz_bloom_model_add(fz_ids[j], nbits, k, seed);
            break;
        case 2:
            fz_batch(in, 0);
            dyn_bloom_has_many(&o.b, fz_kbuf, fz_koff, fz_nids, fz_has);
            for (j = 0; j < fz_nids; j++)
                if (fz_has[j] != fz_bloom_model_has(fz_ids[j], nbits, k, seed))
                    fz_die("bloom", "has_many differs from the model");
            break;
        case 3: {
            unsigned mode = fz_u8(in) % 4;
            uint32_t nb2 = nbits, k2 = k;
            uint64_t s2 = seed;
            dyn_bloom_t t;
            int want = 0, rc;
            if (mode == 1) {
                s2 ^= 1 + fz_u8(in);
                want = -2;
            } else if (mode == 2) {
                nb2 = nbits > 1 && (fz_u8(in) & 1) ? nbits - 1 : nbits + 1;
                want = -1;
            } else if (mode == 3) {
                k2 = k > 1 && (fz_u8(in) & 1) ? k - 1 : k + 1;
                want = -1;
            }
            if (dyn_bloom_init(&t, nb2, k2, DYN_BLOOM_HASH_XXH, s2) < 0)
                fz_die("bloom", "merge peer init");
            fz_batch(in, 0);
            dyn_bloom_add_many(&t, fz_kbuf, fz_koff, fz_nids);
            rc = dyn_bloom_merge(&o.b, &t);
            if (rc != want)
                fz_die("bloom", "merge result differs from its parameter and seed check");
            if (!rc)
                for (j = 0; j < fz_nids; j++)
                    fz_bloom_model_add(fz_ids[j], nbits, k, seed);
            dyn_bloom_free(&t);
            fz_bloom_check(&o.b);
            break;
        }
        case 4: {
            fz_obj d = { 0 };
            int rc;
            d.type = 0;
            fz_arm(in, oom);
            rc = dyn_bloom_clone(&d.b, &o.b);
            fz_arm(in, 0);
            if (rc == 0 && !fz_equals(&d, &o))
                fz_die("bloom", "clone differs");
            if (rc < 0 && (!oom || d.b.words))
                fz_die("bloom", "clone failed without injection or left words");
            fz_free(&d);
            break;
        }
        case 5:
            fz_codec(in, &o);
            break;
        case 6:
            dyn_bloom_clear(&o.b);
            memset(fz_mb, 0, nbits);
            fz_bloom_check(&o.b);
            break;
        default: {
            uint64_t pc = dyn_bloom_popcount(&o.b), start = fz_u16(in) % (pc + 2), seen = 0;
            dyn_tview_t tv = { (uint8_t*)fz_u32s, 1 + fz_u8(in) % 64, DYN_ELEM_U32 };
            uint32_t got = dyn_bloom_copy_into(&o.b, start, &tv), w = 0;
            for (i = 0; i < nbits && w < tv.n; i++)
                if (fz_mb[i] && seen++ >= start)
                    if (fz_u32s[w++] != i)
                        fz_die("bloom", "copy_into differs from the model");
            if (got != w)
                fz_die("bloom", "copy_into count differs from the model");
            break;
        }
        }
    }
    fz_bloom_check(&o.b);
    dyn_bloom_free(&o.b);
}

static void fz_cms_model_add(uint32_t id, uint64_t cnt, uint32_t w, uint32_t d, uint64_t seed)
{
    uint64_t h1 = fz_kh(id, seed), h2 = ds_mix64(h1 ^ 0x9E3779B97F4A7C15ULL) | 1;
    uint32_t i;
    for (i = 0; i < d; i++) {
        uint64_t* c = &fz_mc[(size_t)i * w + (size_t)((h1 + (uint64_t)i * h2) % w)];
        *c = *c > UINT64_MAX - cnt ? UINT64_MAX : *c + cnt;
    }
    fz_mtotal = fz_mtotal > UINT64_MAX - cnt ? UINT64_MAX : fz_mtotal + cnt;
}

static uint64_t fz_cms_model_count(uint32_t id, uint32_t w, uint32_t d, uint64_t seed)
{
    uint64_t h1 = fz_kh(id, seed), h2 = ds_mix64(h1 ^ 0x9E3779B97F4A7C15ULL) | 1, best = UINT64_MAX;
    uint32_t i;
    for (i = 0; i < d; i++) {
        uint64_t v = fz_mc[(size_t)i * w + (size_t)((h1 + (uint64_t)i * h2) % w)];
        if (v < best)
            best = v;
    }
    return best;
}

static void fz_cms_check(const dyn_cms_t* m, uint32_t w, uint32_t d)
{
    if (memcmp(dyn_cms_counters(m), fz_mc, (size_t)w * d * 8) || dyn_cms_total(m) != fz_mtotal)
        fz_die("cms", "counters differ from the model");
}

static void fz_cms(fz_in* in)
{
    uint32_t w = 1 + fz_u8(in) % FZ_MAXW, d = 1 + fz_u8(in) % FZ_MAXD, j;
    uint64_t seed = fz_seed(in);
    fz_obj o = { 0 };
    o.type = 1;
    o.m = dyn_cms_new_seeded(w, d, seed);
    if (!o.m)
        fz_die("cms", "new");
    memset(fz_mc, 0, (size_t)w * d * 8);
    fz_mtotal = 0;
    while (in->i < in->n) {
        unsigned op = fz_u8(in), oom = op >> 7;
        switch (fz_op(op)) {
        case 0: {
            uint32_t id = fz_u8(in);
            unsigned c = fz_u8(in);
            uint64_t cnt = c == 0xFF ? UINT64_MAX - fz_u8(in) : c % 8;
            dyn_cms_add(o.m, (const char*)fz_key[id], fz_klen[id], cnt);
            fz_cms_model_add(id, cnt, w, d, seed);
            break;
        }
        case 1: {
            int ones = fz_u8(in) & 1;
            fz_batch(in, !ones);
            dyn_cms_add_many(o.m, fz_kbuf, fz_koff, ones ? NULL : fz_kcnt, fz_nids);
            for (j = 0; j < fz_nids; j++)
                fz_cms_model_add(fz_ids[j], ones ? 1 : fz_kcnt[j], w, d, seed);
            fz_cms_check(o.m, w, d);
            break;
        }
        case 2:
            fz_batch(in, 0);
            dyn_cms_count_many(o.m, fz_kbuf, fz_koff, fz_nids, fz_o64);
            for (j = 0; j < fz_nids; j++)
                if (fz_o64[j] != fz_cms_model_count(fz_ids[j], w, d, seed)
                    || fz_o64[j] != dyn_cms_count(o.m, (const char*)fz_key[fz_ids[j]], fz_klen[fz_ids[j]]))
                    fz_die("cms", "count_many differs from the model");
            break;
        case 3: {
            unsigned mode = fz_u8(in) % 4;
            uint32_t w2 = w, d2 = d;
            uint64_t s2 = seed;
            dyn_cms_t* t;
            int want = 0, rc;
            if (mode == 1) {
                s2 ^= 1 + fz_u8(in);
                want = -2;
            } else if (mode == 2) {
                w2 = w > 1 && (fz_u8(in) & 1) ? w - 1 : w + 1;
                want = -1;
            } else if (mode == 3) {
                d2 = d > 1 && (fz_u8(in) & 1) ? d - 1 : d + 1;
                want = -1;
            }
            t = dyn_cms_new_seeded(w2, d2, s2);
            if (!t)
                fz_die("cms", "merge peer new");
            fz_batch(in, 1);
            dyn_cms_add_many(t, fz_kbuf, fz_koff, fz_kcnt, fz_nids);
            rc = dyn_cms_merge(o.m, t);
            if (rc != want)
                fz_die("cms", "merge result differs from its shape and seed check");
            if (!rc)
                for (j = 0; j < fz_nids; j++)
                    fz_cms_model_add(fz_ids[j], fz_kcnt[j], w, d, seed);
            dyn_cms_free(t);
            fz_cms_check(o.m, w, d);
            break;
        }
        case 4: {
            fz_obj c = { 0 };
            c.type = 1;
            fz_arm(in, oom);
            c.m = dyn_cms_clone(o.m);
            fz_arm(in, 0);
            if (c.m ? !fz_equals(&c, &o) : !oom)
                fz_die("cms", "clone differs or failed without injection");
            fz_free(&c);
            break;
        }
        case 5:
            fz_codec(in, &o);
            break;
        case 6:
            dyn_cms_clear(o.m);
            memset(fz_mc, 0, (size_t)w * d * 8);
            fz_mtotal = 0;
            fz_cms_check(o.m, w, d);
            break;
        default: {
            uint64_t start = fz_u16(in) % (w * d + 2);
            dyn_tview_t tv = { (uint8_t*)fz_f64, 1 + fz_u8(in) % (FZ_MAXW * FZ_MAXD), DYN_ELEM_F64 };
            uint32_t got = dyn_cms_copy_into(o.m, start, &tv), want = start >= w * d ? 0 : (uint32_t)(w * d - start);
            if (want > tv.n)
                want = (uint32_t)tv.n;
            if (got != want)
                fz_die("cms", "copy_into count");
            for (j = 0; j < got; j++)
                if (fz_f64[j] != (double)fz_mc[start + j])
                    fz_die("cms", "copy_into differs from the model");
            break;
        }
        }
    }
    fz_cms_check(o.m, w, d);
    dyn_cms_free(o.m);
}

static void fz_hll_model_hash(uint64_t hv, uint32_t p)
{
    uint32_t idx = (uint32_t)(hv >> (64 - p));
    uint8_t r = 1;
    uint64_t x = hv << p;
    while (r <= 64 - p && !(x >> 63)) {
        r++;
        x <<= 1;
    }
    if (r > fz_mr[idx])
        fz_mr[idx] = r;
}

static double fz_hll_sigma(double x)
{
    double y = 1.0, z = x, zp;
    if (x == 1.0)
        return HUGE_VAL;
    do {
        x *= x;
        zp = z;
        z += x * y;
        y += y;
    } while (zp != z);
    return z;
}

static double fz_hll_tau(double x)
{
    double y = 1.0, z, zp;
    if (x == 0.0 || x == 1.0)
        return 0.0;
    z = 1.0 - x;
    do {
        x = sqrt(x);
        zp = z;
        y *= 0.5;
        z -= (1.0 - x) * (1.0 - x) * y;
    } while (zp != z);
    return z / 3.0;
}

static double fz_hll_ref(uint32_t p)
{
    uint32_t c[64] = { 0 }, i, q = 64 - p;
    double m = (double)(1u << p), z;
    for (i = 0; i < (1u << p); i++)
        c[fz_mr[i] & 63]++;
    z = m * fz_hll_tau((m - (double)c[q + 1]) / m);
    for (i = q; i >= 1; i--) {
        z += (double)c[i];
        z *= 0.5;
    }
    z += m * fz_hll_sigma((double)c[0] / m);
    return (0.5 / log(2.0)) * m * m / z;
}

static void fz_hll_check(const dyn_hll_t* h, uint32_t p, int est)
{
    double e;
    uint32_t i, zero = 1;
    if (memcmp(dyn_hll_data(h), fz_mr, 1u << p))
        fz_die("hll", "registers differ from the model");
    if (!est)
        return;
    for (i = 0; i < (1u << p); i++)
        zero &= !fz_mr[i];
    e = dyn_hll_count((dyn_hll_t*)h);
    if (!(e >= 0) || e > 1e20 || (zero && e != 0))
        fz_die("hll", "estimate out of range");
    if (fabs(e - fz_hll_ref(p)) > 1e-12 * e)
        fz_die("hll", "estimate differs from the register histogram model");
}

static void fz_hll(fz_in* in)
{
    uint32_t p = DYN_HLL_MIN_PRECISION + fz_u8(in) % 5, j;
    uint64_t seed = fz_seed(in);
    fz_obj o = { 0 };
    o.type = 2;
    o.h = dyn_hll_new_seeded(p, seed);
    if (!o.h)
        fz_die("hll", "new");
    memset(fz_mr, 0, 1u << p);
    while (in->i < in->n) {
        unsigned op = fz_u8(in), oom = op >> 7;
        switch (fz_op(op)) {
        case 0: {
            uint32_t id = fz_u8(in);
            dyn_hll_add(o.h, (const char*)fz_key[id], fz_klen[id]);
            fz_hll_model_hash(fz_kh(id, seed), p);
            break;
        }
        case 1:
            fz_batch(in, 0);
            dyn_hll_add_many(o.h, fz_kbuf, fz_koff, fz_nids);
            for (j = 0; j < fz_nids; j++)
                fz_hll_model_hash(fz_kh(fz_ids[j], seed), p);
            fz_hll_check(o.h, p, 0);
            break;
        case 2: {
            uint64_t hv = fz_seed(in) ^ ((uint64_t)fz_u16(in) << 20);
            if (fz_u8(in) & 1)
                hv >>= fz_u8(in) % 64;
            dyn_hll_add_hash(o.h, hv);
            fz_hll_model_hash(hv, p);
            break;
        }
        case 3: {
            unsigned mode = fz_u8(in) % 3;
            uint32_t p2 = p;
            uint64_t s2 = seed;
            dyn_hll_t* t;
            int want = 0, rc;
            if (mode == 1) {
                s2 ^= 1 + fz_u8(in);
                want = -2;
            } else if (mode == 2) {
                p2 = p > DYN_HLL_MIN_PRECISION && (fz_u8(in) & 1) ? p - 1 : p + 1;
                want = -1;
            }
            t = dyn_hll_new_seeded(p2, s2);
            if (!t)
                fz_die("hll", "merge peer new");
            fz_batch(in, 0);
            dyn_hll_add_many(t, fz_kbuf, fz_koff, fz_nids);
            rc = dyn_hll_merge(o.h, t);
            if (rc != want)
                fz_die("hll", "merge result differs from its precision and seed check");
            if (!rc)
                for (j = 0; j < fz_nids; j++)
                    fz_hll_model_hash(fz_kh(fz_ids[j], seed), p);
            dyn_hll_free(t);
            fz_hll_check(o.h, p, 1);
            break;
        }
        case 4: {
            fz_obj c = { 0 };
            c.type = 2;
            fz_arm(in, oom);
            c.h = dyn_hll_clone(o.h);
            fz_arm(in, 0);
            if (c.h ? !fz_equals(&c, &o) : !oom)
                fz_die("hll", "clone differs or failed without injection");
            fz_free(&c);
            break;
        }
        case 5:
            fz_codec(in, &o);
            break;
        case 6:
            dyn_hll_clear(o.h);
            memset(fz_mr, 0, 1u << p);
            fz_hll_check(o.h, p, 1);
            break;
        default: {
            uint64_t start = fz_u16(in) % ((1u << p) + 2);
            dyn_tview_t tv = { fz_u8s, 1 + fz_u8(in) % (1u << p), DYN_ELEM_U8 };
            uint32_t got = dyn_hll_copy_into(o.h, start, &tv), want = start >= (1u << p) ? 0 : (uint32_t)((1u << p) - start);
            if (want > tv.n)
                want = (uint32_t)tv.n;
            if (got != want || memcmp(fz_u8s, fz_mr + (start < (1u << p) ? start : 0), got))
                fz_die("hll", "copy_into differs from the model");
            break;
        }
        }
    }
    fz_hll_check(o.h, p, 1);
    dyn_hll_free(o.h);
}

static void fz_ck_hash(uint32_t id, uint64_t seed, uint32_t mask, uint32_t* i, uint16_t* fp)
{
    uint64_t h = fz_kh(id, seed);
    *fp = (uint16_t)(h >> 48) ? (uint16_t)(h >> 48) : 1;
    *i = (uint32_t)h & mask;
}

static void fz_ck_check(const dyn_cuckoo_t* c, uint64_t seed, int full)
{
    uint32_t id, i, used = 0;
    uint16_t fp;
    if (c->count != fz_ccount)
        fz_die("cuckoo", "count differs from the model");
    if (!full)
        return;
    for (i = 0; i < c->nb * DYN_CUCKOO_SLOTS; i++)
        used += c->t[i] != 0;
    if (used + (c->has_victim ? 1u : 0u) != c->count)
        fz_die("cuckoo", "count differs from the slots");
    for (id = 0; id < FZ_KEYS; id++)
        if (fz_cc[id]) {
            fz_ck_hash(id, seed, c->mask, &i, &fp);
            if (!dyn_cuckoo_contains(c, i, fp))
                fz_die("cuckoo", "false negative");
        }
}

static void fz_cuckoo(fz_in* in)
{
    uint32_t nb = 1u << (fz_u8(in) % 6), j;
    uint64_t seed = fz_seed(in);
    fz_obj o = { 0 };
    o.type = 3;
    if (dyn_cuckoo_init_seeded(&o.c, nb, seed) < 0)
        fz_die("cuckoo", "init");
    memset(fz_cc, 0, sizeof fz_cc);
    fz_ccount = 0;
    while (in->i < in->n) {
        unsigned op = fz_u8(in), oom = op >> 7;
        switch (fz_op(op)) {
        case 0: {
            uint32_t id = fz_u8(in), i, mi;
            uint16_t fp, mfp;
            int victim = o.c.has_victim, rc;
            dyn_cuckoo_hash(&o.c, (const char*)fz_key[id], fz_klen[id], &i, &fp);
            fz_ck_hash(id, seed, nb - 1, &mi, &mfp);
            if (i != mi || fp != mfp)
                fz_die("cuckoo", "hash differs from the model");
            rc = dyn_cuckoo_insert(&o.c, i, fp);
            if (rc != !victim)
                fz_die("cuckoo", "insert fails only when the victim stash is full");
            if (rc) {
                fz_cc[id]++;
                fz_ccount++;
            }
            fz_ck_check(&o.c, seed, 0);
            break;
        }
        case 1: {
            uint32_t got;
            fz_batch(in, 0);
            got = dyn_cuckoo_add_many(&o.c, fz_kbuf, fz_koff, fz_nids);
            if (got > fz_nids || (got < fz_nids && !o.c.has_victim))
                fz_die("cuckoo", "add_many stopped without a full table");
            for (j = 0; j < got; j++)
                fz_cc[fz_ids[j]]++;
            fz_ccount += got;
            fz_ck_check(&o.c, seed, 1);
            break;
        }
        case 2:
            fz_batch(in, 0);
            dyn_cuckoo_has_many(&o.c, fz_kbuf, fz_koff, fz_nids, fz_has);
            for (j = 0; j < fz_nids; j++)
                if (fz_cc[fz_ids[j]] && !fz_has[j])
                    fz_die("cuckoo", "has_many false negative");
            break;
        case 3: {
            uint32_t id = fz_u8(in), k, i;
            uint16_t fp;
            for (k = 0; k < FZ_KEYS && !fz_cc[(id + k) & 255]; k++)
                ;
            if (k == FZ_KEYS)
                break;
            id = (id + k) & 255;
            fz_ck_hash(id, seed, nb - 1, &i, &fp);
            if (fz_u8(in) & 1) {
                if (dyn_cuckoo_delete_many(&o.c, fz_key[id], (const uint32_t[]){ 0, fz_klen[id] }, 1) != 1)
                    fz_die("cuckoo", "delete_many of a present key failed");
            } else if (!dyn_cuckoo_delete(&o.c, i, fp)) {
                fz_die("cuckoo", "delete of a present key failed");
            }
            fz_cc[id]--;
            fz_ccount--;
            fz_ck_check(&o.c, seed, 1);
            break;
        }
        case 4: {
            fz_obj c = { 0 };
            uint32_t id = fz_u8(in), before;
            int rc;
            c.type = 3;
            fz_arm(in, oom);
            rc = dyn_cuckoo_clone(&c.c, &o.c);
            fz_arm(in, 0);
            if (rc < 0) {
                if (!oom || c.c.t)
                    fz_die("cuckoo", "clone failed without injection or left a table");
                break;
            }
            if (!fz_equals(&c, &o))
                fz_die("cuckoo", "clone differs");
            if (!fz_cc[id]) {
                before = c.c.count;
                dyn_cuckoo_delete_many(&c.c, fz_key[id], (const uint32_t[]){ 0, fz_klen[id] }, 1);
                if (c.c.count != before && c.c.count + 1 != before)
                    fz_die("cuckoo", "absent delete removed more than one entry");
            }
            fz_free(&c);
            break;
        }
        case 5:
            fz_codec(in, &o);
            break;
        case 6:
            dyn_cuckoo_clear(&o.c);
            memset(fz_cc, 0, sizeof fz_cc);
            fz_ccount = 0;
            fz_ck_check(&o.c, seed, 1);
            break;
        default: {
            uint64_t start = fz_u16(in) % (nb * DYN_CUCKOO_SLOTS + 2);
            dyn_tview_t tv = { (uint8_t*)fz_u16s, 1 + fz_u8(in) % (nb * DYN_CUCKOO_SLOTS), DYN_ELEM_U16 };
            uint32_t got = dyn_cuckoo_copy_into(&o.c, start, &tv), want = start >= nb * DYN_CUCKOO_SLOTS ? 0 : (uint32_t)(nb * DYN_CUCKOO_SLOTS - start);
            if (want > tv.n)
                want = (uint32_t)tv.n;
            if (got != want || (got && memcmp(fz_u16s, o.c.t + start, (size_t)got * 2)))
                fz_die("cuckoo", "copy_into differs from the slots");
            break;
        }
        }
    }
    fz_ck_check(&o.c, seed, 1);
    dyn_cuckoo_free(&o.c);
}

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    fz_in in;
    if (size < 1)
        return 0;
    fz_keys_init();
    fz_ncodec = 0;
    if (++fz_gen == 0) {
        memset(fz_khg, 0, sizeof fz_khg);
        fz_gen = 1;
    }
    in.p = data + 1;
    in.n = size - 1 < 512 ? size - 1 : 512;
    in.i = 0;
    dyn_ds_set_allocator(fz_malloc, fz_realloc, free);
    switch (data[0] & 3) {
    case 0:
        fz_bloom(&in);
        break;
    case 1:
        fz_cms(&in);
        break;
    case 2:
        fz_hll(&in);
        break;
    default:
        fz_cuckoo(&in);
        break;
    }
    fz_fail_at = 0;
    dyn_ds_set_allocator(NULL, NULL, NULL);
    return 0;
}
