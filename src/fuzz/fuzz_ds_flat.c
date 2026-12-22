#include "../core/ds/ds-common.h"
#include "../core/ds/ds-flat.h"
#include "../core/dyn-sat.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

#define FZ_UNI 256u
#define FZ_COLL 128u
#define FZ_SEED 0x9E3779B97F4A7C15ULL
#define FZ_BATCH 48u
#define FZ_ITS 3u

typedef struct {
    const uint8_t* p;
    size_t n, i;
} fz_in;

typedef struct {
    uint64_t k[FZ_UNI], v[FZ_UNI], seq[FZ_UNI];
    uint32_t n;
    uint64_t last_seq;
} fz_model;

typedef struct {
    uint8_t* p;
    size_t n, cap, r;
} fz_buf;

static uint64_t fz_coll[3][FZ_COLL];
static uint8_t fz_coll_ready[3];
static long fz_live, fz_calls, fz_fail_at;

static void fz_die(const char* why)
{
    fprintf(stderr, "fuzz_ds_flat oracle: %s\n", why);
    abort();
}

#define FZ_OK(c, why) \
    do {              \
        if (!(c))     \
            fz_die(why); \
    } while (0)

static void* fz_realloc(void* ud, void* p, size_t old_n, size_t new_n)
{
    size_t* h = p ? (size_t*)p - 2 : NULL;
    size_t* q;
    (void)ud;
    FZ_OK((p ? h[0] : 0) == old_n, "allocator told a wrong old size");
    if (!new_n) {
        fz_live--;
        free(h);
        return NULL;
    }
    if (fz_fail_at && ++fz_calls == fz_fail_at)
        return NULL;
    q = (size_t*)malloc(new_n + 16);
    if (!q)
        return NULL;
    q[0] = new_n;
    if (p) {
        memcpy(q + 2, p, old_n < new_n ? old_n : new_n);
        free(h);
    } else {
        fz_live++;
    }
    return q + 2;
}

static const dyn_ds_mem fz_mem = { fz_realloc, NULL };

static unsigned fz_u8(fz_in* in)
{
    return in->i < in->n ? in->p[in->i++] : 0u;
}

static uint32_t fz_width(unsigned kind)
{
    return kind == DYN_FLAT_NONE ? 0 : kind <= DYN_FLAT_I32 ? 4
                                                            : 8;
}

static void fz_store(void* p, uint64_t v, uint32_t w)
{
    uint32_t x = (uint32_t)v;
    if (w == 4)
        memcpy(p, &x, 4);
    else if (w == 8)
        memcpy(p, &v, 8);
}

static uint64_t fz_load(const void* p, uint32_t w)
{
    uint32_t x = 0;
    uint64_t v = 0;
    if (w == 4) {
        memcpy(&x, p, 4);
        return x;
    }
    if (w == 8)
        memcpy(&v, p, 8);
    return v;
}

static double fz_d(uint64_t u)
{
    double d;
    memcpy(&d, &u, 8);
    return d;
}

static uint64_t fz_u(double d)
{
    uint64_t u;
    memcpy(&u, &d, 8);
    return u;
}

static uint64_t fz_canon(unsigned kk, uint64_t k)
{
    if (kk == DYN_FLAT_F64) {
        double d = fz_d(k);
        if (d == 0)
            return 0;
        if (d != d)
            return 0x7FF8000000000000ULL;
    }
    return k;
}

static const uint64_t* fz_collisions(unsigned kk)
{
    int cls = kk == DYN_FLAT_F64 ? 2 : fz_width(kk) == 4 ? 0
                                                         : 1;
    if (!fz_coll_ready[cls]) {
        dyn_flat_t t;
        uint32_t found = 0;
        uint64_t c;
        dyn_flat_init(&t, (dyn_flat_kind)kk, DYN_FLAT_NONE, FZ_SEED, &fz_mem);
        for (c = 1; found < FZ_COLL; c++) {
            uint64_t k = cls == 2 ? fz_u((double)c) : c * 2654435761u, h;
            uint8_t b[8];
            fz_store(b, k, fz_width(kk));
            h = dyn_flat_hash(&t, b);
            if (((h >> 32) & 31) == 0 && (found >= FZ_COLL / 2 || dyn_fx_fp(h) < 4))
                fz_coll[cls][found++] = fz_load(b, fz_width(kk));
            FZ_OK(c < 20000000, "no colliding keys found");
        }
        fz_coll_ready[cls] = 1;
    }
    return fz_coll[cls];
}

static uint64_t fz_key(unsigned kk, unsigned sel)
{
    static const uint64_t f64s[] = { 0, 0x8000000000000000ULL, 0x7FF8000000000000ULL, 0x7FF0000000000001ULL,
        0xFFF8000000000000ULL, 0x7FF0000000000000ULL, 0xFFF0000000000000ULL, 1 };
    static const uint64_t ints[] = { 0, 1, UINT64_MAX, 0x7FFFFFFFULL, 0x80000000ULL, 0x7FFFFFFFFFFFFFFFULL,
        0x8000000000000000ULL, 2 };
    uint64_t k;
    if (sel < FZ_COLL)
        return fz_collisions(kk)[sel];
    if (sel < FZ_COLL + 8) {
        k = kk == DYN_FLAT_F64 ? f64s[sel - FZ_COLL] : ints[sel - FZ_COLL];
        return fz_width(kk) == 4 ? (uint32_t)k : k;
    }
    return kk == DYN_FLAT_F64 ? fz_u((double)sel - 190.0) : sel;
}

static uint64_t fz_val(unsigned vk, unsigned sel)
{
    static const uint64_t ints[] = { 0, 1, UINT64_MAX, 0x7FFFFFFFULL, 0x80000000ULL, 0x7FFFFFFFFFFFFFFFULL,
        0x8000000000000000ULL, 0xFFFFFFFFULL };
    uint64_t v;
    if (!fz_width(vk))
        return 0;
    if (vk == DYN_FLAT_F64) {
        if (sel < 8)
            return sel & 1 ? 0x7FF8000000000000ULL : (uint64_t)(sel >> 1) << 63;
        return fz_u((double)sel / 4 - 16);
    }
    v = sel < 8 ? ints[sel] : (uint64_t)sel;
    return fz_width(vk) == 4 ? (uint32_t)v : v;
}

static int fz_add(unsigned vk, uint64_t a, uint64_t d, uint64_t* out)
{
    __int128 x, lo, hi;
    if (vk == DYN_FLAT_F64) {
        *out = fz_u(fz_d(a) + fz_d(d));
        return 0;
    }
    if (vk == DYN_FLAT_U32 || vk == DYN_FLAT_U64) {
        x = (__int128)(unsigned __int128)a + (__int128)(unsigned __int128)d;
        lo = 0;
        hi = vk == DYN_FLAT_U32 ? (__int128)UINT32_MAX : (__int128)UINT64_MAX;
    } else {
        x = vk == DYN_FLAT_I32 ? (__int128)(int32_t)(uint32_t)a + (int32_t)(uint32_t)d : (__int128)(int64_t)a + (int64_t)d;
        lo = vk == DYN_FLAT_I32 ? INT32_MIN : INT64_MIN;
        hi = vk == DYN_FLAT_I32 ? INT32_MAX : INT64_MAX;
    }
    if (x < lo || x > hi)
        return -2;
    *out = fz_width(vk) == 4 ? (uint32_t)(uint64_t)x : (uint64_t)x;
    return 0;
}

static int fz_val_eq(unsigned vk, uint64_t a, uint64_t b)
{
    return a == b || (vk == DYN_FLAT_F64 && fz_d(a) != fz_d(a) && fz_d(b) != fz_d(b));
}

static int fz_find(const fz_model* m, uint64_t k)
{
    uint32_t i;
    for (i = 0; i < m->n; i++)
        if (m->k[i] == k)
            return (int)i;
    return -1;
}

static int fz_mput(fz_model* m, uint64_t k, uint64_t v)
{
    int i = fz_find(m, k);
    if (i >= 0) {
        m->v[i] = v;
        return 0;
    }
    FZ_OK(m->n < FZ_UNI, "model overflow");
    m->k[m->n] = k;
    m->v[m->n] = v;
    m->seq[m->n] = ++m->last_seq;
    m->n++;
    return 1;
}

static int fz_mdel(fz_model* m, uint64_t k)
{
    int i = fz_find(m, k);
    size_t tail;
    if (i < 0)
        return 0;
    tail = (m->n - (uint32_t)i - 1) * sizeof(uint64_t);
    memmove(m->k + i, m->k + i + 1, tail);
    memmove(m->v + i, m->v + i + 1, tail);
    memmove(m->seq + i, m->seq + i + 1, tail);
    m->n--;
    return 1;
}

static void fz_same(const dyn_flat_t* f, const fz_model* m, uint32_t kw, uint32_t vw, unsigned vk, int deep)
{
    uint32_t pos = 0, i = 0;
    uint8_t kb[8], vb[8];
    FZ_OK(!deep || dyn_flat_check(f) == 0, "check()");
    FZ_OK(dyn_flat_size(f) == m->n, "size");
    while (dyn_flat_next(f, &pos, kb, vb)) {
        FZ_OK(i < m->n && fz_load(kb, kw) == m->k[i], "order or key");
        FZ_OK(!vw || fz_val_eq(vk, fz_load(vb, vw), m->v[i]), "value");
        i++;
    }
    FZ_OK(i == m->n, "walk length");
}

static void fz_kernels(const uint8_t* data, size_t size)
{
    dyn_fx_group g;
    uint32_t want = 0, native = 0, i;
    uint64_t hit;
    uint8_t b;
    if (size < 17)
        return;
    memcpy(g.ctrl, data + size - 17, 16);
    b = data[size - 1];
    for (i = 0; i < DYN_FX_SLOTS; i++)
        want |= (uint32_t)(g.ctrl[i] == b) << i;
    for (hit = dyn_fx_match(&g, b); hit; hit &= hit - 1)
        native |= 1u << dyn_fx_slot(hit);
    FZ_OK(native == want, "native group kernel");
    FZ_OK(dyn_fx_match_swar(&g, b) == want, "swar group kernel");
}

static int fz_put_buf(void* ud, const uint8_t* p, size_t n)
{
    fz_buf* b = (fz_buf*)ud;
    if (b->n + n > b->cap) {
        size_t nc = dyn_sat_mul(b->n + n, 2);
        uint8_t* q = (uint8_t*)realloc(b->p, nc);
        FZ_OK(q != NULL, "harness oom");
        b->p = q;
        b->cap = nc;
    }
    memcpy(b->p + b->n, p, n);
    b->n += n;
    return 0;
}

static int fz_get_buf(void* ud, uint8_t* p, size_t n)
{
    fz_buf* b = (fz_buf*)ud;
    if (n > b->n - b->r)
        return -1;
    memcpy(p, b->p + b->r, n);
    b->r += n;
    return 0;
}

static size_t fz_left(void* ud)
{
    fz_buf* b = (fz_buf*)ud;
    return b->n - b->r;
}

static int fz_charge(void* ud, uint64_t n)
{
    (void)ud;
    return n > (1u << 22) ? -1 : 0;
}

static void fz_decode(const uint8_t* data, size_t size, int fix)
{
    uint8_t* copy = (uint8_t*)malloc(size ? size : 1);
    fz_buf in = { 0 }, out = { 0 };
    dyn_ds_source src = { &in, fz_get_buf, fz_left, fz_charge };
    dyn_ds_sink sink = { &out, fz_put_buf };
    dyn_flat_t f;
    int r;
    FZ_OK(copy != NULL, "harness oom");
    if (size)
        memcpy(copy, data, size);
    if (fix && size >= 8) {
        uint32_t kk = 1 + copy[1] % 5, vk = copy[2] % 6;
        uint32_t n = (uint32_t)((size - 8) / (fz_width(kk) + fz_width(vk)));
        if (copy[3] & 1)
            n = n > 1 ? n - 1 : n;
        copy[0] = 1;
        copy[1] = (uint8_t)kk;
        copy[2] = (uint8_t)vk;
        copy[3] = 0;
        fz_store(copy + 4, n, 4);
    }
    in.p = copy;
    in.n = size;
    r = dyn_flat_decode(&f, &src, FZ_SEED, &fz_mem);
    if (r == 0) {
        dyn_flat_t g;
        FZ_OK(dyn_flat_check(&f) == 0, "decoded check()");
        FZ_OK(dyn_flat_encode(&f, &sink) == 0, "encode");
        FZ_OK(out.n == in.r && !memcmp(out.p, copy, in.r), "accepted record is not canonical");
        in.r = 0;
        FZ_OK(dyn_flat_decode(&g, &src, 1, &fz_mem) == 0, "re-decode");
        FZ_OK(dyn_flat_check(&g) == 0 && dyn_flat_equal(&f, &g) == 1, "re-decoded equal");
        dyn_flat_free(&g);
        dyn_flat_free(&f);
    } else {
        FZ_OK((r == -2 || r == -3) && !f.ent && !f.ix.raw, "failed decode left state or wrong rc");
    }
    FZ_OK(fz_live == 0, "decode leak");
    free(out.p);
    free(copy);
}

static void fz_ops(fz_in* in)
{
    unsigned kk = 1 + fz_u8(in) % 5, vk = fz_u8(in) % 6, flags = fz_u8(in), steps = 0;
    uint32_t kw = fz_width(kk), vw = fz_width(vk);
    fz_model m, save;
    dyn_flat_t f;
    dyn_flat_iter_t it[FZ_ITS];
    uint64_t itlast[FZ_ITS];
    int itopen[FZ_ITS] = { 0 };
    uint8_t kb[8], vb[8], keys[8 * FZ_BATCH], vals[8 * FZ_BATCH], found[FZ_BATCH];
    unsigned i;
    memset(&m, 0, sizeof m);
    memset(it, 0, sizeof it);
    dyn_flat_init(&f, (dyn_flat_kind)kk, (dyn_flat_kind)vk, FZ_SEED, &fz_mem);
    if (flags & 1) {
        unsigned pre = flags >> 2;
        for (i = 0; i < pre; i++) {
            uint64_t k = fz_key(kk, i);
            fz_store(kb, k, kw);
            FZ_OK(dyn_flat_put(&f, kb, NULL) == fz_mput(&m, fz_canon(kk, k), 0), "prefill");
        }
    }
    while (in->i < in->n && steps++ < 64) {
        unsigned op = fz_u8(in) % 20, sel = fz_u8(in);
        uint64_t k = fz_key(kk, sel), ck = fz_canon(kk, k);
        fz_store(kb, k, kw);
        switch (op) {
        case 0:
        case 1: {
            uint64_t v = fz_val(vk, fz_u8(in));
            int fail = op == 1 ? (int)(fz_u8(in) % 3) + 1 : 0, r;
            fz_store(vb, v, vw);
            fz_calls = 0;
            fz_fail_at = fail;
            r = dyn_flat_put(&f, kb, vw ? vb : NULL);
            fz_fail_at = 0;
            if (r == -1) {
                FZ_OK(fail && fz_find(&m, ck) < 0, "put oom without cause");
                break;
            }
            FZ_OK(r == fz_mput(&m, ck, v), "put rc");
            break;
        }
        case 2: {
            int at = fz_find(&m, ck);
            FZ_OK(dyn_flat_get(&f, kb, vb) == (at >= 0), "get rc");
            FZ_OK(at < 0 || !vw || fz_val_eq(vk, fz_load(vb, vw), m.v[at]), "get value");
            break;
        }
        case 3:
        case 4:
            if ((op == 4 || (sel & 3) == 0) && m.n) {
                ck = m.k[sel % m.n];
                fz_store(kb, ck, kw);
            }
            FZ_OK(dyn_flat_del(&f, kb) == fz_mdel(&m, ck), "del rc");
            break;
        case 5: {
            uint64_t d = fz_val(vk, fz_u8(in)), want = d, got;
            int at = fz_find(&m, ck), rc = 0;
            fz_store(vb, d, vw);
            if (!vw) {
                FZ_OK(dyn_flat_incr(&f, kb, vb, NULL) == -4, "incr set");
                break;
            }
            if (at >= 0)
                rc = fz_add(vk, m.v[at], d, &want);
            if (!rc)
                rc = fz_mput(&m, ck, want);
            FZ_OK(dyn_flat_incr(&f, kb, vb, vb) == rc, "incr rc");
            if (rc >= 0) {
                got = fz_load(vb, vw);
                FZ_OK(fz_val_eq(vk, got, want), "incr result");
                m.v[fz_find(&m, ck)] = got;
            }
            break;
        }
        case 6:
        case 7: {
            unsigned n = sel % FZ_BATCH, fresh = 0;
            int incr = op == 7, rc = 0, nodelta = incr && (fz_u8(in) & 1), fail = (fz_u8(in) & 7) == 7;
            size_t added = 7;
            save = m;
            for (i = 0; i < n; i++) {
                uint64_t k2 = fz_key(kk, fz_u8(in)), v = fz_val(vk, fz_u8(in)), c2 = fz_canon(kk, k2), want;
                int at;
                if (nodelta)
                    v = vk == DYN_FLAT_F64 ? fz_u(1) : 1;
                fz_store(keys + i * kw, k2, kw);
                fz_store(vals + i * vw, v, vw);
                if (rc < 0)
                    continue;
                at = fz_find(&m, c2);
                want = v;
                if (incr && at >= 0)
                    rc = fz_add(vk, m.v[at], v, &want);
                if (!rc)
                    fresh += (unsigned)fz_mput(&m, c2, want);
            }
            fz_calls = 0;
            fz_fail_at = fail;
            if (incr) {
                int r = dyn_flat_incr_many(&f, keys, nodelta || !vw ? NULL : vals, n, &added);
                fz_fail_at = 0;
                if (!vw)
                    rc = -4;
                if (r == -1) {
                    FZ_OK(fail && !added, "incr_many oom");
                    m = save;
                    break;
                }
                FZ_OK(r == rc, "incr_many rc");
            } else {
                int r = dyn_flat_put_many(&f, keys, vw ? vals : NULL, n, &added);
                fz_fail_at = 0;
                if (r == -1) {
                    FZ_OK(fail && !added, "put_many oom");
                    m = save;
                    break;
                }
                FZ_OK(r == 0, "put_many rc");
            }
            if (rc < 0) {
                m = save;
                fresh = 0;
            }
            FZ_OK(added == fresh, "batch added");
            if (incr && vk == DYN_FLAT_F64) {
                uint32_t pos = 0, j = 0;
                while (dyn_flat_next(&f, &pos, NULL, vb) && j < m.n) {
                    if (fz_val_eq(vk, fz_load(vb, 8), m.v[j]))
                        m.v[j] = fz_load(vb, 8);
                    j++;
                }
            }
            break;
        }
        case 8: {
            unsigned n = sel % FZ_BATCH, hits = 0;
            for (i = 0; i < n; i++)
                fz_store(keys + i * kw, fz_key(kk, fz_u8(in)), kw);
            {
                size_t got = dyn_flat_get_many(&f, keys, n, vw ? vals : NULL, found);
                for (i = 0; i < n; i++) {
                    int at = fz_find(&m, fz_canon(kk, fz_load(keys + i * kw, kw)));
                    hits += at >= 0;
                    FZ_OK(found[i] == (at >= 0), "get_many found");
                    FZ_OK(!vw || fz_val_eq(vk, fz_load(vals + i * vw, vw), at >= 0 ? m.v[at] : 0), "get_many value");
                }
                FZ_OK(got == hits, "get_many count");
            }
            break;
        }
        case 9: {
            unsigned n = sel % FZ_BATCH, gone = 0, from = fz_u8(in);
            for (i = 0; i < n; i++) {
                uint64_t c2 = m.n && !(from & 1) ? m.k[(from + i * 3) % m.n] : fz_canon(kk, fz_key(kk, (from + i) & 255));
                fz_store(keys + i * kw, c2, kw);
                gone += (unsigned)fz_mdel(&m, c2);
            }
            FZ_OK(dyn_flat_del_many(&f, keys, n) == gone, "del_many");
            break;
        }
        case 10: {
            unsigned x = sel % FZ_ITS;
            if (!itopen[x]) {
                int fail = sel >= 200, r;
                fz_calls = 0;
                fz_fail_at = fail;
                r = dyn_flat_iter_open(&f, &it[x]);
                fz_fail_at = 0;
                FZ_OK(r == 0 || (r == -1 && fail && !it[x].slot), "iterator open");
                itopen[x] = r == 0;
                itlast[x] = 0;
            } else if (sel >= 240) {
                dyn_flat_iter_close(&f, &it[x]);
                itopen[x] = 0;
            }
            break;
        }
        case 11:
        case 12: {
            unsigned x = sel % FZ_ITS, reps = 1 + (sel >> 2) % 16, j;
            for (j = 0; j < reps && itopen[x]; j++) {
                uint32_t at = 0;
                int got;
                while (at < m.n && m.seq[at] <= itlast[x])
                    at++;
                got = dyn_flat_iter_next(&f, &it[x], kb, NULL);
                FZ_OK(got == (at < m.n), "iterator end");
                if (got) {
                    FZ_OK(fz_load(kb, kw) == m.k[at], "iterator key");
                    itlast[x] = m.seq[at];
                } else {
                    itopen[x] = 0;
                }
            }
            break;
        }
        case 13: {
            size_t before = dyn_flat_bytes(&f), want = sel;
            int fail = fz_u8(in) & 3, r;
            fz_calls = 0;
            fz_fail_at = fail;
            r = dyn_flat_reserve(&f, want);
            fz_fail_at = 0;
            if (r == -1) {
                FZ_OK(fail && dyn_flat_bytes(&f) == before, "reserve oom changed capacity");
                break;
            }
            FZ_OK(r == 0, "reserve rc");
            break;
        }
        case 14: {
            size_t before = dyn_flat_bytes(&f);
            int fail = sel & 3, r;
            fz_calls = 0;
            fz_fail_at = fail;
            r = dyn_flat_shrink(&f);
            fz_fail_at = 0;
            if (r)
                FZ_OK(r == -1 && fail && dyn_flat_bytes(&f) == before, "shrink oom");
            break;
        }
        case 15:
            if (sel < 24) {
                dyn_flat_clear(&f);
                m.n = 0;
                for (i = 0; i < FZ_ITS; i++)
                    if (itopen[i]) {
                        FZ_OK(dyn_flat_iter_next(&f, &it[i], kb, NULL) == 0, "iterator after clear");
                        itopen[i] = 0;
                    }
            }
            break;
        case 16: {
            dyn_flat_t c;
            int fail = sel & 3, r;
            fz_calls = 0;
            fz_fail_at = fail;
            r = dyn_flat_clone(&c, &f);
            fz_fail_at = 0;
            if (r) {
                FZ_OK(r == -1 && fail && !c.ent && !c.ix.raw, "clone oom");
                break;
            }
            fz_same(&c, &m, kw, vw, vk, 1);
            FZ_OK(dyn_flat_equal(&c, &f) == 1, "clone equal");
            if (m.n) {
                fz_store(kb, m.k[sel % m.n], kw);
                dyn_flat_del(&c, kb);
                FZ_OK(dyn_flat_equal(&c, &f) == 0, "unequal after del");
            }
            dyn_flat_free(&c);
            break;
        }
        case 17: {
            fz_buf b = { 0 };
            dyn_ds_sink sink = { &b, fz_put_buf };
            dyn_ds_source src = { &b, fz_get_buf, fz_left, fz_charge };
            dyn_flat_t d;
            int fail = sel & 3, r;
            FZ_OK(dyn_flat_encode(&f, &sink) == 0, "encode");
            fz_calls = 0;
            fz_fail_at = fail;
            r = dyn_flat_decode(&d, &src, sel, &fz_mem);
            fz_fail_at = 0;
            if (r) {
                FZ_OK(r == -1 && fail && !d.ent && !d.ix.raw, "decode oom");
            } else {
                fz_same(&d, &m, kw, vw, vk, 1);
                dyn_flat_free(&d);
            }
            free(b.p);
            break;
        }
        default: {
            unsigned n = sel % FZ_BATCH, got;
            got = (unsigned)dyn_flat_copy(&f, keys, vw ? vals : NULL, n);
            FZ_OK(got == (n < m.n ? n : m.n), "copy count");
            for (i = 0; i < got; i++) {
                FZ_OK(fz_load(keys + i * kw, kw) == m.k[i], "copy key");
                FZ_OK(!vw || fz_val_eq(vk, fz_load(vals + i * vw, vw), m.v[i]), "copy value");
            }
            break;
        }
        }
        FZ_OK(dyn_flat_size(&f) == m.n, "size");
        if ((steps & 3u) == 0)
            fz_same(&f, &m, kw, vw, vk, (steps & 31u) == 0);
    }
    fz_same(&f, &m, kw, vw, vk, 1);
    dyn_flat_free(&f);
    for (i = 0; i < FZ_ITS; i++)
        dyn_flat_iter_close(&f, &it[i]);
    FZ_OK(fz_live == 0, "leak");
}

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    fz_in in = { data, size, 0 };
    unsigned mode;
    if (!size || size > 512)
        return 0;
    fz_kernels(data, size);
    mode = fz_u8(&in);
    if (mode % 4 == 0)
        fz_decode(data + 1, size - 1, 0);
    else if (mode % 4 == 1)
        fz_decode(data + 1, size - 1, 1);
    else
        fz_ops(&in);
    return 0;
}
