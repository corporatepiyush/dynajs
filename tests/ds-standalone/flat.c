#include <math.h>
#include "sa_buf.h"
#include "ds-flat.h"

#define NKINDS_K 5
#define NKINDS_V 6
#define UNI 600u
#define MCAP 1024u

typedef struct {
    uint64_t k, v, seq;
} me;

typedef struct {
    me e[MCAP];
    uint32_t n;
    uint64_t seq;
} model_t;

static const dyn_flat_kind KK[NKINDS_K] = { DYN_FLAT_U32, DYN_FLAT_I32, DYN_FLAT_U64, DYN_FLAT_I64, DYN_FLAT_F64 };
static const dyn_flat_kind VK[NKINDS_V] = { DYN_FLAT_NONE, DYN_FLAT_U32, DYN_FLAT_I32, DYN_FLAT_U64, DYN_FLAT_I64, DYN_FLAT_F64 };

static uint32_t width(dyn_flat_kind k)
{
    return k == DYN_FLAT_NONE ? 0 : (k == DYN_FLAT_U32 || k == DYN_FLAT_I32) ? 4 : 8;
}

static void put_raw(void* p, uint64_t v, uint32_t w)
{
    uint32_t x = (uint32_t)v;
    if (w == 4)
        memcpy(p, &x, 4);
    else if (w == 8)
        memcpy(p, &v, 8);
}

static uint64_t get_raw(const void* p, uint32_t w)
{
    uint32_t x;
    uint64_t v = 0;
    if (w == 4) {
        memcpy(&x, p, 4);
        return x;
    }
    if (w == 8)
        memcpy(&v, p, 8);
    return v;
}

static uint64_t dbits(double d)
{
    uint64_t u;
    memcpy(&u, &d, 8);
    return u;
}

static double bitsd(uint64_t u)
{
    double d;
    memcpy(&d, &u, 8);
    return d;
}

static uint64_t canon(dyn_flat_kind kk, uint64_t k)
{
    if (kk == DYN_FLAT_F64) {
        double d = bitsd(k);
        if (d == 0)
            return 0;
        if (d != d)
            return 0x7FF8000000000000ull;
    }
    return width(kk) == 4 ? (uint32_t)k : k;
}

static uint64_t uni_keys[UNI];

static void universe(dyn_flat_kind kk, uint64_t seed)
{
    static const double special[] = { 0.0, -0.0, 1.0, -1.0, 0.5, 1e308, -1e308, 4.9e-324 };
    dyn_flat_t t;
    uint32_t i, found = 0;
    uint64_t c = 1;
    dyn_flat_init(&t, kk, DYN_FLAT_NONE, seed, NULL);
    while (found < 200 && c < 4000000) {
        uint64_t k = kk == DYN_FLAT_F64 ? dbits((double)c) : c * 2654435761u;
        uint8_t b[8];
        uint64_t h;
        put_raw(b, k, width(kk));
        h = dyn_flat_hash(&t, b);
        if (((h >> 32) & 63) == 0 && (found >= 100 || dyn_fx_fp(h) < 8))
            uni_keys[found++] = canon(kk, k);
        c++;
    }
    SA_OK(found == 200, "colliding universe");
    for (i = found; i < UNI; i++) {
        uint64_t r = sa_rand();
        uni_keys[i] = kk == DYN_FLAT_F64 ? dbits((double)(r % 5000) - 1000) : width(kk) == 4 ? (uint32_t)r : r;
    }
    for (i = 0; i < 8; i++) {
        if (kk == DYN_FLAT_F64)
            uni_keys[200 + i] = dbits(special[i]);
        else
            uni_keys[200 + i] = (i < 4 ? (uint64_t)i : UINT64_MAX - (i - 4)) & (width(kk) == 4 ? 0xFFFFFFFFull : UINT64_MAX);
    }
    uni_keys[208] = kk == DYN_FLAT_F64 ? 0x7FF8000000000001ull : (1ull << (width(kk) * 8 - 1));
    uni_keys[209] = kk == DYN_FLAT_F64 ? 0xFFF0000000000001ull : (1ull << (width(kk) * 8 - 1)) - 1;
    uni_keys[210] = kk == DYN_FLAT_F64 ? 0x7FF0000000000000ull : 7;
    uni_keys[211] = kk == DYN_FLAT_F64 ? 0xFFF0000000000000ull : 8;
}

static uint64_t rand_key(void)
{
    uint64_t r = sa_rand();
    return uni_keys[(r >> 20) % ((r & 1) ? 220 : UNI)];
}

static uint64_t rand_val(dyn_flat_kind vk)
{
    uint64_t r = sa_rand();
    if (vk == DYN_FLAT_NONE)
        return 0;
    if (vk == DYN_FLAT_F64) {
        static const uint64_t s[] = { 0, 0x8000000000000000ull, 0x7FF8000000000000ull, 0x7FF0000000000001ull };
        return (r & 7) == 0 ? s[(r >> 8) & 3] : dbits((double)(int64_t)(r >> 40) / 4);
    }
    if ((r & 15) == 0)
        r = width(vk) == 4 ? 0x7FFFFFF0u + (r >> 60) : 0x7FFFFFFFFFFFFFF0ull + (r >> 60);
    else if ((r & 15) == 1)
        r = UINT64_MAX - (r >> 60);
    else
        r >>= 50;
    return width(vk) == 4 ? (uint32_t)r : r;
}

static int add_ref(dyn_flat_kind vk, uint64_t a, uint64_t d, uint64_t* out)
{
    __int128 x;
    if (vk == DYN_FLAT_F64) {
        *out = dbits(bitsd(a) + bitsd(d));
        return 0;
    }
    if (vk == DYN_FLAT_U32 || vk == DYN_FLAT_U64) {
        x = (__int128)(unsigned __int128)a + (__int128)(unsigned __int128)d;
        if (x > (vk == DYN_FLAT_U32 ? (__int128)UINT32_MAX : (__int128)UINT64_MAX))
            return -2;
    } else {
        int64_t sa = vk == DYN_FLAT_I32 ? (int32_t)(uint32_t)a : (int64_t)a;
        int64_t sd = vk == DYN_FLAT_I32 ? (int32_t)(uint32_t)d : (int64_t)d;
        x = (__int128)sa + sd;
        if (x < (vk == DYN_FLAT_I32 ? INT32_MIN : INT64_MIN) || x > (vk == DYN_FLAT_I32 ? INT32_MAX : INT64_MAX))
            return -2;
    }
    *out = width(vk) == 4 ? (uint32_t)(uint64_t)x : (uint64_t)x;
    return 0;
}

static int m_find(const model_t* m, uint64_t k)
{
    uint32_t i;
    for (i = 0; i < m->n; i++)
        if (m->e[i].k == k)
            return (int)i;
    return -1;
}

static int m_put(model_t* m, uint64_t k, uint64_t v)
{
    int i = m_find(m, k);
    if (i >= 0) {
        m->e[i].v = v;
        return 0;
    }
    if (m->n >= MCAP)
        abort();
    m->e[m->n].k = k;
    m->e[m->n].v = v;
    m->e[m->n].seq = ++m->seq;
    m->n++;
    return 1;
}

static int m_del(model_t* m, uint64_t k)
{
    int i = m_find(m, k);
    if (i < 0)
        return 0;
    memmove(m->e + i, m->e + i + 1, (m->n - (uint32_t)i - 1) * sizeof(me));
    m->n--;
    return 1;
}

static void same(const dyn_flat_t* f, const model_t* m, dyn_flat_kind kk, dyn_flat_kind vk, const char* where)
{
    uint32_t pos = 0, i = 0;
    uint8_t kb[8], vb[8];
    SA_OK(dyn_flat_size(f) == m->n, where);
    SA_OK(dyn_flat_check(f) == 0, where);
    while (dyn_flat_next(f, &pos, kb, vb)) {
        SA_OK(i < m->n && get_raw(kb, width(kk)) == m->e[i].k, where);
        SA_OK(i < m->n && (!width(vk) || get_raw(vb, width(vk)) == m->e[i].v), where);
        i++;
    }
    SA_OK(i == m->n, where);
}

typedef struct {
    dyn_flat_iter_t it;
    uint64_t last;
    int open;
} mit;

static long ck_live, ck_bytes, ck_calls, ck_fail_at;

static void* ck_realloc(void* ud, void* p, size_t old_n, size_t new_n)
{
    size_t* h = p ? (size_t*)p - 2 : NULL;
    size_t* q;
    SA_OK(ud == (void*)&ck_live, "mem ud");
    SA_OK((p ? h[0] : 0) == old_n, "mem old_n");
    if (!new_n) {
        SA_OK(p != NULL, "mem free of NULL");
        ck_live--;
        ck_bytes -= (long)old_n;
        free(h);
        return NULL;
    }
    if (ck_fail_at && ++ck_calls == ck_fail_at)
        return NULL;
    q = (size_t*)malloc(new_n + 16);
    if (!q)
        return NULL;
    memset(q, 0xA5, new_n + 16);
    q[0] = new_n;
    if (p) {
        memcpy(q + 2, p, old_n < new_n ? old_n : new_n);
        memset(h, 0x5A, old_n + 16);
        free(h);
    } else {
        ck_live++;
    }
    ck_bytes += (long)new_n - (long)old_n;
    return q + 2;
}

static void model_run(int ki, int vi, uint32_t steps, uint64_t seed)
{
    static model_t m;
    dyn_flat_kind kk = KK[ki], vk = VK[vi];
    uint32_t kw = width(kk), vw = width(vk), step;
    dyn_ds_mem mem = { ck_realloc, &ck_live };
    dyn_flat_t f;
    mit its[3];
    uint8_t kb[8], vb[8], db[8], karr[8 * 96], varr[8 * 96], found[96];
    uint32_t i;
    memset(&m, 0, sizeof m);
    memset(its, 0, sizeof its);
    universe(kk, seed);
    SA_OK(dyn_flat_init(&f, kk, vk, seed, &mem) == 0, "init");
    for (step = 0; step < steps; step++) {
        uint32_t op = (uint32_t)(sa_rand() % 100), phase = (step / 350) % 3;
        uint64_t k = rand_key(), ck = canon(kk, k), v = rand_val(vk);
        if (phase == 2 && op < 40)
            op = 40;
        put_raw(kb, k, kw);
        put_raw(vb, v, vw);
        if (op < 25) {
            int want = m_put(&m, ck, vw ? v : 0);
            SA_OK(dyn_flat_put(&f, kb, vw ? vb : NULL) == want, "put");
        } else if (op < 32) {
            int at = m_find(&m, ck);
            uint64_t d = rand_val(vk), want = d, out = 0;
            int rc;
            put_raw(db, d, vw);
            if (!vw) {
                SA_OK(dyn_flat_incr(&f, kb, db, NULL) == -4, "incr on set");
                continue;
            }
            rc = at >= 0 ? add_ref(vk, m.e[at].v, d, &want) : 0;
            if (rc == 0)
                rc = m_put(&m, ck, want);
            SA_OK(dyn_flat_incr(&f, kb, db, vb) == rc, "incr rc");
            if (rc >= 0) {
                out = get_raw(vb, vw);
                SA_OK(out == want || (vk == DYN_FLAT_F64 && bitsd(out) != bitsd(out) && bitsd(want) != bitsd(want)), "incr out");
                m.e[m_find(&m, ck)].v = out;
            }
        } else if (op < 40) {
            int at = m_find(&m, ck);
            memset(db, 0xEE, 8);
            SA_OK(dyn_flat_get(&f, kb, db) == (at >= 0), "get");
            SA_OK(dyn_flat_has(&f, kb) == (at >= 0), "has");
            SA_OK(!vw || get_raw(db, vw) == (at >= 0 ? m.e[at].v : get_raw("\xEE\xEE\xEE\xEE\xEE\xEE\xEE\xEE", vw)), "get value");
        } else if (op < 58) {
            if (sa_rand() % 3 && m.n)
                ck = m.e[sa_rand() % m.n].k;
            put_raw(kb, ck, kw);
            SA_OK(dyn_flat_del(&f, kb) == m_del(&m, ck), "del");
        } else if (op < 64) {
            uint32_t n = (uint32_t)(sa_rand() % 96), fresh = 0;
            size_t added = 99;
            for (i = 0; i < n; i++) {
                uint64_t k2 = rand_key(), v2 = rand_val(vk);
                put_raw(karr + i * kw, k2, kw);
                put_raw(varr + i * vw, v2, vw);
                fresh += (uint32_t)m_put(&m, canon(kk, k2), vw ? v2 : 0);
            }
            SA_OK(dyn_flat_put_many(&f, karr, vw ? varr : NULL, n, &added) == 0 && added == fresh, "put_many");
        } else if (op < 70) {
            static model_t save;
            uint32_t n = (uint32_t)(sa_rand() % 40), fresh = 0;
            int rc = vw ? 0 : -4, nodelta = (sa_rand() & 3) == 0;
            size_t added = 99;
            save = m;
            for (i = 0; i < n; i++) {
                uint64_t k2 = canon(kk, (sa_rand() & 1) && i ? get_raw(karr, kw) : rand_key()), d = rand_val(vk), want;
                int at;
                if (nodelta)
                    d = vk == DYN_FLAT_F64 ? dbits(1) : 1;
                put_raw(karr + i * kw, k2, kw);
                put_raw(varr + i * vw, d, vw);
                if (rc < 0)
                    continue;
                at = m_find(&m, k2);
                want = d;
                if (at >= 0)
                    rc = add_ref(vk, m.e[at].v, d, &want);
                if (rc == 0)
                    fresh += (uint32_t)m_put(&m, k2, want);
            }
            if (rc < 0)
                m = save;
            SA_OK(dyn_flat_incr_many(&f, karr, nodelta ? NULL : varr, n, &added) == rc, "incr_many rc");
            SA_OK(added == (rc < 0 ? 0 : fresh), "incr_many added");
            if (vk == DYN_FLAT_F64 && !rc) {
                uint32_t pos = 0, j = 0;
                while (dyn_flat_next(&f, &pos, NULL, vb) && j < m.n) {
                    uint64_t got = get_raw(vb, 8);
                    if (bitsd(m.e[j].v) != bitsd(m.e[j].v) && bitsd(got) != bitsd(got))
                        m.e[j].v = got;
                    j++;
                }
            }
        } else if (op < 76) {
            uint32_t n = (uint32_t)(sa_rand() % 96), hits = 0;
            size_t got;
            for (i = 0; i < n; i++)
                put_raw(karr + i * kw, rand_key(), kw);
            memset(varr, 0xEE, sizeof varr);
            got = (step & 1) ? dyn_flat_get_many(&f, karr, n, vw ? varr : NULL, found) : dyn_flat_has_many(&f, karr, n, found);
            for (i = 0; i < n; i++) {
                int at = m_find(&m, canon(kk, get_raw(karr + i * kw, kw)));
                hits += at >= 0;
                SA_OK(found[i] == (at >= 0), "get_many found");
                if ((step & 1) && vw)
                    SA_OK(get_raw(varr + i * vw, vw) == (at >= 0 ? m.e[at].v : 0), "get_many value");
            }
            SA_OK(got == hits, "get_many count");
        } else if (op < 80) {
            uint32_t n = (uint32_t)(sa_rand() % ((sa_rand() & 3) ? 24 : 96)), gone = 0;
            for (i = 0; i < n; i++) {
                uint64_t k2 = m.n && (sa_rand() & 3) ? m.e[sa_rand() % m.n].k : canon(kk, rand_key());
                put_raw(karr + i * kw, k2, kw);
                gone += (uint32_t)m_del(&m, k2);
            }
            SA_OK(dyn_flat_del_many(&f, karr, n) == gone, "del_many");
        } else if (op < 90) {
            mit* x = &its[sa_rand() % 3];
            if (!x->open) {
                SA_OK(dyn_flat_iter_open(&f, &x->it) == 0, "iter open");
                x->open = 1;
                x->last = 0;
            } else if (sa_rand() % 12 == 0) {
                dyn_flat_iter_close(&f, &x->it);
                x->open = 0;
            } else {
                uint32_t j, reps = 1 + (uint32_t)(sa_rand() % 20);
                for (j = 0; j < reps && x->open; j++) {
                    uint32_t at = 0;
                    int got;
                    while (at < m.n && m.e[at].seq <= x->last)
                        at++;
                    got = dyn_flat_iter_next(&f, &x->it, kb, NULL);
                    SA_OK(got == (at < m.n), "iter more");
                    if (got && at < m.n) {
                        SA_OK(get_raw(kb, kw) == m.e[at].k, "iter key");
                        x->last = m.e[at].seq;
                    } else {
                        SA_OK(dyn_flat_iter_next(&f, &x->it, kb, NULL) == 0, "iter stays done");
                        x->open = 0;
                    }
                }
            }
        } else if (op < 92) {
            size_t extra = sa_rand() % 300;
            size_t before;
            SA_OK(dyn_flat_reserve(&f, extra) == 0, "reserve");
            before = dyn_flat_bytes(&f);
            if (extra > m.n) {
                long c0;
                ck_calls = 0;
                ck_fail_at = 1;
                c0 = ck_calls;
                for (i = 0; i < extra - m.n && i < 20; i++) {
                    uint64_t k2 = (uint64_t)0xABC000 + i + step;
                    if (kk == DYN_FLAT_F64)
                        k2 = dbits((double)k2);
                    k2 = canon(kk, k2);
                    put_raw(kb, k2, kw);
                    SA_OK(dyn_flat_put(&f, kb, NULL) == m_put(&m, k2, 0), "put after reserve");
                }
                SA_OK(ck_calls == c0 && dyn_flat_bytes(&f) == before, "reserve means no allocation");
                ck_fail_at = 0;
            }
        } else if (op < 94) {
            SA_OK(dyn_flat_shrink(&f) == 0, "shrink");
        } else if (op < 95) {
            if ((sa_rand() & 7) == 0) {
                dyn_flat_clear(&f);
                m.n = 0;
                for (i = 0; i < 3; i++)
                    if (its[i].open) {
                        SA_OK(dyn_flat_iter_next(&f, &its[i].it, kb, NULL) == 0, "iter after clear");
                        its[i].open = 0;
                    }
            }
        } else if (op < 97) {
            dyn_flat_t c;
            SA_OK(dyn_flat_clone(&c, &f) == 0, "clone");
            same(&c, &m, kk, vk, "clone content");
            SA_OK(dyn_flat_equal(&c, &f) == 1 && dyn_flat_equal(&f, &c) == 1, "clone equal");
            if (m.n) {
                put_raw(kb, m.e[m.n / 2].k, kw);
                if (vw) {
                    uint64_t nv = m.e[m.n / 2].v ^ (vk == DYN_FLAT_F64 ? 0x0010000000000000ull : 1);
                    int differ = vk != DYN_FLAT_F64 || !(bitsd(nv) == bitsd(m.e[m.n / 2].v) || (bitsd(nv) != bitsd(nv) && bitsd(m.e[m.n / 2].v) != bitsd(m.e[m.n / 2].v)));
                    put_raw(vb, nv, vw);
                    dyn_flat_put(&c, kb, vb);
                    SA_OK(dyn_flat_equal(&c, &f) == !differ, "value differs");
                }
                dyn_flat_del(&c, kb);
                SA_OK(dyn_flat_equal(&c, &f) == 0, "size differs");
                put_raw(db, kk == DYN_FLAT_F64 ? dbits(123456789.5) : 0x7ABCDEF1u, kw);
                dyn_flat_put(&c, db, NULL);
                SA_OK(dyn_flat_equal(&c, &f) == 0, "key differs");
            }
            dyn_flat_free(&c);
        } else if (op < 98) {
            sa_buf b = { 0 }, b2 = { 0 };
            dyn_ds_sink s = sa_sink_mk(&b), s2 = sa_sink_mk(&b2);
            dyn_ds_source src;
            dyn_flat_t d;
            SA_OK(dyn_flat_encode(&f, &s) == 0, "encode");
            SA_OK(b.n == 8 + (size_t)m.n * (kw + vw), "record size");
            src = sa_src_mk(&b);
            SA_OK(dyn_flat_decode(&d, &src, seed ^ step, &mem) == 0, "decode");
            SA_OK(b.r == b.n, "decode consumed all");
            same(&d, &m, kk, vk, "decoded content");
            SA_OK(dyn_flat_encode(&d, &s2) == 0 && b2.n == b.n && !memcmp(b.p, b2.p, b.n), "canonical bytes");
            dyn_flat_free(&d);
            free(b.p);
            free(b2.p);
        } else {
            uint32_t n = (uint32_t)(sa_rand() % 200), got;
            static uint8_t ak[8 * 1024], av[8 * 1024];
            got = (uint32_t)dyn_flat_copy(&f, (step & 1) ? ak : NULL, vw && (step & 2) ? av : NULL, n);
            SA_OK(got == (n < m.n ? n : m.n), "copy count");
            for (i = 0; i < got; i++) {
                if (step & 1)
                    SA_OK(get_raw(ak + i * kw, kw) == m.e[i].k, "copy key");
                if (vw && (step & 2))
                    SA_OK(get_raw(av + i * vw, vw) == m.e[i].v, "copy value");
            }
        }
        if (step % 16 == 0 || m.n < 40)
            same(&f, &m, kk, vk, "state");
        else
            SA_OK(dyn_flat_size(&f) == m.n && dyn_flat_check(&f) == 0, "size/check");
        if (sa_fails > 20)
            break;
    }
    same(&f, &m, kk, vk, "final");
    dyn_flat_free(&f);
    for (i = 0; i < 3; i++)
        dyn_flat_iter_close(&f, &its[i].it);
    SA_OK(ck_live == 0 && ck_bytes == 0, "mem balance");
}

typedef struct {
    uint32_t n, used;
    size_t bytes;
    uint64_t sum;
} snap;

static snap snap_of(const dyn_flat_t* f)
{
    snap s = { 0 };
    uint32_t pos = 0;
    uint64_t k = 0, v = 0;
    s.n = dyn_flat_size(f);
    s.bytes = dyn_flat_bytes(f);
    while (dyn_flat_next(f, &pos, &k, &v))
        s.sum = (s.sum ^ k) * 0x100000001B3ull + v;
    return s;
}

static int unchanged(const dyn_flat_t* f, snap a)
{
    snap b = snap_of(f);
    return dyn_flat_check(f) == 0 && a.n == b.n && a.bytes == b.bytes && a.sum == b.sum;
}

#define STEP(call)                                              \
    do {                                                        \
        snap s_ = snap_of(&f);                                  \
        if ((call) == -1) {                                     \
            SA_OK(unchanged(&f, s_), "oom changed: " #call);    \
            goto out;                                           \
        }                                                       \
    } while (0)

#define STEP_BATCH(call)                                        \
    do {                                                        \
        snap s_ = snap_of(&f);                                  \
        if ((call) == -1) {                                     \
            s_.bytes = dyn_flat_bytes(&f);                      \
            SA_OK(unchanged(&f, s_), "oom changed: " #call);    \
            goto out;                                           \
        }                                                       \
    } while (0)

static int oom_flat(void)
{
    dyn_flat_t f, c, d;
    dyn_flat_iter_t it = { 0, 0 }, more[20];
    sa_buf b = { 0 };
    uint64_t keys[300], vals[300], k, v;
    uint32_t i;
    int rc = -1, have_c = 0, have_d = 0;
    dyn_flat_init(&f, DYN_FLAT_U64, DYN_FLAT_I64, 77, NULL);
    STEP(dyn_flat_iter_open(&f, &it));
    for (i = 0; i < 20; i++)
        STEP(dyn_flat_iter_open(&f, &more[i]));
    for (i = 0; i < 300; i++) {
        keys[i] = i * 11;
        vals[i] = i;
    }
    for (i = 0; i < 100; i++) {
        k = i * 11;
        v = i;
        STEP(dyn_flat_put(&f, &k, &v));
    }
    STEP(dyn_flat_reserve(&f, 130));
    STEP_BATCH(dyn_flat_put_many(&f, keys + 50, vals + 50, 200, NULL));
    for (i = 0; i < 100; i += 2)
        dyn_flat_del(&f, &keys[i]);
    for (i = 1000; i < 1400; i++) {
        k = i;
        STEP(dyn_flat_incr(&f, &k, NULL, NULL));
        if (i % 3 == 0)
            dyn_flat_del(&f, &k);
    }
    for (i = 0; i < 300; i++)
        keys[i] = (i & 1) ? 1001 + i / 2 * 3 : 5000 + i * 3;
    STEP_BATCH(dyn_flat_incr_many(&f, keys, vals, 300, NULL));
    STEP(dyn_flat_shrink(&f));
    {
        snap s_ = snap_of(&f);
        if (dyn_flat_clone(&c, &f) < 0) {
            SA_OK(unchanged(&f, s_) && c.ent == NULL && c.ix.raw == NULL, "oom clone");
            goto out;
        }
    }
    have_c = 1;
    SA_OK(dyn_flat_equal(&c, &f), "oom clone equal");
    {
        dyn_ds_sink sink = sa_sink_mk(&b);
        dyn_ds_source src;
        int r;
        SA_OK(dyn_flat_encode(&f, &sink) == 0, "oom encode");
        src = sa_src_mk(&b);
        r = dyn_flat_decode(&d, &src, 5, NULL);
        if (r) {
            SA_OK(r == -1 && d.ent == NULL && d.ix.raw == NULL, "oom decode");
            goto out;
        }
        have_d = 1;
        SA_OK(dyn_flat_equal(&d, &f), "oom decode equal");
    }
    rc = 0;
out:
    if (have_c)
        dyn_flat_free(&c);
    if (have_d)
        dyn_flat_free(&d);
    free(b.p);
    dyn_flat_free(&f);
    dyn_flat_iter_close(&f, &it);
    return rc;
}

static void edges(void)
{
    dyn_flat_t f, g;
    uint32_t k = 1, v = INT32_MAX, out = 5;
    int64_t keys[6] = { 1, 2, 1, 3, 4, 1 }, d[6] = { 5, 5, 5, 5, 5, INT64_MAX }, one = 1;
    uint32_t i;
    size_t added = 7;
    SA_OK(dyn_flat_init(&f, DYN_FLAT_NONE, DYN_FLAT_U32, 0, NULL) == -2, "key NONE");
    SA_OK(dyn_flat_init(&f, (dyn_flat_kind)6, DYN_FLAT_U32, 0, NULL) == -2, "key 6");
    SA_OK(dyn_flat_init(&f, DYN_FLAT_U32, (dyn_flat_kind)6, 0, NULL) == -2, "val 6");
    dyn_flat_free(&f);
    SA_OK(dyn_flat_init(&f, DYN_FLAT_U32, DYN_FLAT_I32, 0, NULL) == 0 && dyn_flat_bytes(&f) == 0, "lazy");
    SA_OK(!dyn_flat_has(&f, &k) && !dyn_flat_del(&f, &k) && dyn_flat_shrink(&f) == 0 && dyn_flat_check(&f) == 0, "empty ops");
    SA_OK(dyn_flat_reserve(&f, 0) == 0 && dyn_flat_bytes(&f) == 0, "reserve 0");
    SA_OK(dyn_flat_reserve(&f, (size_t)DYN_FLAT_MAX + 1) == -2, "reserve max+1");
    SA_OK(dyn_flat_reserve(&f, SIZE_MAX) == -2, "reserve SIZE_MAX");
    SA_OK(dyn_flat_put_many(&f, NULL, NULL, 0, &added) == 0 && added == 0 && dyn_flat_bytes(&f) == 0, "put_many 0");
    SA_OK(dyn_flat_incr(&f, &k, &v, &out) == 1 && out == (uint32_t)INT32_MAX, "incr insert");
    v = 1;
    SA_OK(dyn_flat_incr(&f, &k, &v, &out) == -2 && out == (uint32_t)INT32_MAX, "incr overflow");
    SA_OK(dyn_flat_get(&f, &k, &out) == 1 && out == (uint32_t)INT32_MAX, "incr overflow unchanged");
    v = (uint32_t)-5;
    SA_OK(dyn_flat_incr(&f, &k, &v, &out) == 0 && out == (uint32_t)(INT32_MAX - 5), "incr negative");
    SA_OK(dyn_flat_incr(&f, &k, NULL, &out) == 0 && out == (uint32_t)(INT32_MAX - 4), "incr default 1");
    dyn_flat_free(&f);
    dyn_flat_init(&f, DYN_FLAT_I64, DYN_FLAT_I64, 3, NULL);
    SA_OK(dyn_flat_put(&f, &keys[1], &one) == 1, "seed row");
    SA_OK(dyn_flat_incr_many(&f, keys, d, 6, &added) == -2 && added == 0, "incr_many overflow");
    SA_OK(dyn_flat_size(&f) == 1 && dyn_flat_check(&f) == 0 && !dyn_flat_has(&f, &keys[0]) && !dyn_flat_has(&f, &keys[3]), "incr_many rolled back new keys");
    SA_OK(dyn_flat_get(&f, &keys[1], &one) == 1 && one == 1, "incr_many rolled back old value");
    SA_OK(dyn_flat_incr_many(&f, keys, d, 5, &added) == 0 && added == 3, "incr_many ok");
    SA_OK(dyn_flat_get(&f, &keys[0], &one) == 1 && one == 10, "incr_many dup key adds twice");
    dyn_flat_clone(&g, &f);
    dyn_flat_free(&g);
    dyn_flat_free(&f);
    dyn_flat_init(&f, DYN_FLAT_F64, DYN_FLAT_F64, 3, NULL);
    {
        double z = 0.0, nz = -0.0, nan1 = bitsd(0x7FF8000000000001ull), nan2 = bitsd(0xFFF0000000000009ull), x = 1.5, y = -0.0, got;
        uint64_t kb;
        uint32_t pos = 0;
        SA_OK(dyn_flat_put(&f, &nz, &y) == 1 && dyn_flat_put(&f, &z, &y) == 0, "-0 is +0");
        SA_OK(dyn_flat_put(&f, &nan1, &x) == 1 && dyn_flat_put(&f, &nan2, &x) == 0, "NaN is one key");
        SA_OK(dyn_flat_next(&f, &pos, &kb, &got) && kb == 0 && signbit(got), "-0 key canonical, -0 value kept");
        dyn_flat_init(&g, DYN_FLAT_F64, DYN_FLAT_F64, 99, NULL);
        got = 0.0;
        dyn_flat_put(&g, &nan2, &x);
        dyn_flat_put(&g, &z, &got);
        SA_OK(dyn_flat_equal(&f, &g) && dyn_flat_equal(&g, &f), "equal ignores order, seed, sign of zero");
        dyn_flat_free(&g);
    }
    dyn_flat_free(&f);
    dyn_flat_init(&f, DYN_FLAT_U32, DYN_FLAT_NONE, 1, NULL);
    for (i = 0; i < 100000; i++)
        dyn_flat_put(&f, &i, NULL);
    {
        size_t full = dyn_flat_bytes(&f);
        for (i = 0; i < 99990; i++)
            dyn_flat_del(&f, &i);
        SA_OK(dyn_flat_size(&f) == 10 && dyn_flat_check(&f) == 0, "mass delete");
        SA_OK(dyn_flat_shrink(&f) == 0 && dyn_flat_bytes(&f) < full / 1000 && dyn_flat_check(&f) == 0, "shrink releases");
        for (i = 0; i < 400000; i++) {
            uint32_t old = i + 99990, neu = i + 100000;
            dyn_flat_del(&f, &old);
            dyn_flat_put(&f, &neu, NULL);
        }
        SA_OK(dyn_flat_size(&f) == 10 && dyn_flat_bytes(&f) < 600 && dyn_flat_check(&f) == 0, "churn plateaus small");
    }
    dyn_flat_free(&f);
    SA_OK(dyn_flat_check(&f) == 0, "freed is empty");
}

static void batch_shapes(void)
{
    enum { N = 200000 };
    uint32_t* keys = (uint32_t*)calloc(N, sizeof(uint32_t));
    if (!keys)
        abort();
    double* d = (double*)calloc(N, sizeof(double));
    if (!d)
        abort();
    dyn_flat_t f;
    uint32_t i, k;
    size_t added = 0;
    double got = 0;
    for (i = 0; i < N; i++) {
        keys[i] = i % 10;
        d[i] = 1;
    }
    dyn_flat_init(&f, DYN_FLAT_U32, DYN_FLAT_F64, 5, NULL);
    SA_OK(dyn_flat_incr_many(&f, keys, NULL, N, &added) == 0 && added == 10, "group-by");
    SA_OK(dyn_flat_bytes(&f) < 1000, "group-by memory follows distinct keys, not rows");
    k = 3;
    SA_OK(dyn_flat_get(&f, &k, &got) && got == N / 10, "group-by count");
    for (i = 0; i < N; i++)
        keys[i] = 100 + i % 7;
    SA_OK(dyn_flat_put_many(&f, keys, d, N, &added) == 0 && added == 7, "put_many dups");
    SA_OK(dyn_flat_bytes(&f) < 2000 && dyn_flat_check(&f) == 0, "put_many dup memory");
    dyn_flat_clear(&f);
    for (i = 0; i < 40; i++) {
        keys[i] = i;
        d[i] = (i & 1) ? -0.0 : 0.0;
    }
    SA_OK(dyn_flat_incr_many(&f, keys, d, 40, &added) == 0 && added == 40, "f64 incr_many new keys");
    for (i = 0; i < 40; i++)
        SA_OK(dyn_flat_get(&f, &keys[i], &got) && got == 0 && !signbit(got) == !(i & 1), "new key keeps the delta's sign of zero");
    free(keys);
    free(d);
    dyn_flat_free(&f);
}

static void limits(void)
{
    dyn_flat_t f;
    uint32_t i, k, v = 1, out = 0, keys[4], one[4] = { 1, 1, 1, 1 };
    size_t added = 9, held;
    dyn_flat_init(&f, DYN_FLAT_U32, DYN_FLAT_U32, 2, NULL);
    SA_OK(f.limit == DYN_FLAT_MAX, "default limit");
    f.limit = UINT32_MAX;
    sa_alloc_calls = 0;
    sa_fail_from = 1;
    SA_OK(dyn_flat_reserve(&f, (size_t)DYN_FLAT_MAX + 1) == -2, "a limit above the maximum counts as the maximum");
    sa_fail_from = 0;
    f.limit = 0;
    k = 1;
    SA_OK(dyn_flat_put(&f, &k, &v) == -2 && dyn_flat_reserve(&f, 0) == 0 && dyn_flat_reserve(&f, 1) == -2, "limit 0");
    SA_OK(dyn_flat_bytes(&f) == 0 && dyn_flat_check(&f) == 0, "limit 0 holds nothing");
    f.limit = 100;
    for (i = 0; i < 100; i++)
        SA_OK(dyn_flat_put(&f, &i, &v) == 1, "fill to limit");
    held = dyn_flat_bytes(&f);
    k = 100;
    SA_OK(dyn_flat_put(&f, &k, &v) == -2 && dyn_flat_incr(&f, &k, NULL, NULL) == -2, "max+1 single");
    k = 7;
    SA_OK(dyn_flat_put(&f, &k, &v) == 0 && dyn_flat_incr(&f, &k, NULL, &out) == 0 && out == 2, "update at limit");
    SA_OK(dyn_flat_reserve(&f, 100) == 0 && dyn_flat_reserve(&f, 101) == -2, "reserve at limit");
    keys[0] = 7;
    keys[1] = 8;
    keys[2] = 500;
    keys[3] = 501;
    SA_OK(dyn_flat_put_many(&f, keys, one, 4, &added) == -2 && added == 0, "put_many over limit");
    SA_OK(dyn_flat_incr_many(&f, keys, NULL, 4, &added) == -2 && added == 0, "incr_many over limit");
    SA_OK(dyn_flat_get(&f, &keys[0], &out) == 1 && out == 2 && dyn_flat_size(&f) == 100 && !dyn_flat_has(&f, &keys[2]), "batch over limit unchanged");
    SA_OK(dyn_flat_incr_many(&f, keys, NULL, 2, &added) == 0 && added == 0, "batch of existing keys at limit");
    SA_OK(dyn_flat_bytes(&f) == held && dyn_flat_check(&f) == 0, "limit failures allocate nothing");
    for (i = 0; i < 20000; i++) {
        uint32_t old = i, neu = i + 100;
        SA_OK(dyn_flat_del(&f, &old) == 1 && dyn_flat_put(&f, &neu, &v) == 1, "churn at limit");
    }
    SA_OK(dyn_flat_size(&f) == 100 && f.cap > 100 && f.cap <= 100 + 25 + 8 && dyn_flat_check(&f) == 0, "churn at limit bounded, with headroom");
    f.limit = 10;
    k = 20000;
    SA_OK(dyn_flat_check(&f) == 0 && dyn_flat_put(&f, &k, &v) == 0, "limit lowered under the live count");
    k = 5;
    SA_OK(dyn_flat_put(&f, &k, &v) == -2 && dyn_flat_size(&f) == 100 && dyn_flat_check(&f) == 0, "no insert above a lowered limit");
    dyn_flat_free(&f);
}

static int same_overflow(const dyn_flat_t* f)
{
    uint32_t pos = 0, g, k, groups = f->ix.gmask + 1u;
    void* raw = malloc(dyn_fx_raw_bytes(groups));
    dyn_fx_t x;
    int same_bits = 1;
    dyn_fx_attach(&x, raw, groups);
    while (dyn_flat_next(f, &pos, &k, NULL))
        dyn_fx_insert(&x, dyn_flat_hash(f, &k), pos - 1u);
    for (g = 0; g < groups; g++)
        same_bits &= x.g[g].ctrl[DYN_FX_OVF] == f->ix.g[g].ctrl[DYN_FX_OVF];
    free(raw);
    return same_bits;
}

static void rollback_and_nan(void)
{
    dyn_flat_t f, g;
    uint32_t i, round, keys[301], k;
    int32_t d[301], v = INT32_MAX;
    double snan = bitsd(0x7FF0000000000001ull), dd[40];
    uint32_t fk[40];
    sa_buf b = { 0 }, b2 = { 0 };
    dyn_ds_sink s = sa_sink_mk(&b), s2 = sa_sink_mk(&b2);
    dyn_flat_init(&f, DYN_FLAT_U32, DYN_FLAT_I32, 11, NULL);
    k = 0;
    dyn_flat_put(&f, &k, &v);
    dyn_flat_reserve(&f, 600);
    for (round = 0; round < 50; round++) {
        for (i = 0; i < 300; i++) {
            keys[i] = 1000 + round * 300 + i;
            d[i] = 1;
        }
        keys[300] = 0;
        d[300] = 1;
        SA_OK(dyn_flat_incr_many(&f, keys, d, 301, NULL) == -2, "overflow batch");
    }
    SA_OK(dyn_flat_size(&f) == 1 && dyn_flat_check(&f) == 0 && same_overflow(&f), "rolled-back batches leave no overflow bits");
    dyn_flat_free(&f);
    for (i = 0; i < 40; i++) {
        fk[i] = i;
        dd[i] = snan;
    }
    dyn_flat_init(&f, DYN_FLAT_U32, DYN_FLAT_F64, 1, NULL);
    dyn_flat_init(&g, DYN_FLAT_U32, DYN_FLAT_F64, 1, NULL);
    dyn_flat_reserve(&f, 100);
    SA_OK(dyn_flat_incr_many(&f, fk, dd, 40, NULL) == 0 && dyn_flat_incr_many(&g, fk, dd, 40, NULL) == 0, "nan batches");
    for (i = 40; i < 44; i++)
        dyn_flat_incr(&f, &i, &snan, NULL);
    for (i = 40; i < 44; i++)
        dyn_flat_incr(&g, &i, &snan, NULL);
    dyn_flat_encode(&f, &s);
    dyn_flat_encode(&g, &s2);
    SA_OK(b.n == b2.n && !memcmp(b.p, b2.p, b.n), "incr NaN bytes do not depend on spare capacity");
    free(b.p);
    free(b2.p);
    dyn_flat_free(&f);
    dyn_flat_free(&g);
}

static void cursors(void)
{
    dyn_flat_t f;
    dyn_flat_iter_t a, b, c, many[100], zero = { 0, 0 };
    uint32_t i, k = 0;
    size_t base;
    dyn_flat_init(&f, DYN_FLAT_U32, DYN_FLAT_NONE, 4, NULL);
    SA_OK(dyn_flat_iter_next(&f, &zero, &k, NULL) == 0, "zeroed handle is closed");
    dyn_flat_iter_close(&f, &zero);
    for (i = 0; i < 10; i++)
        dyn_flat_put(&f, &i, NULL);
    SA_OK(dyn_flat_iter_open(&f, &a) == 0 && dyn_flat_iter_next(&f, &a, &k, NULL) && k == 0, "first cursor");
    dyn_flat_clear(&f);
    for (i = 100; i < 110; i++)
        dyn_flat_put(&f, &i, NULL);
    SA_OK(dyn_flat_iter_open(&f, &b) == 0 && b.slot == a.slot, "slot reused after clear");
    SA_OK(dyn_flat_iter_next(&f, &a, &k, NULL) == 0, "stale handle is done");
    dyn_flat_iter_close(&f, &a);
    SA_OK(dyn_flat_iter_next(&f, &b, &k, NULL) && k == 100, "stale handle did not touch the new cursor");
    base = dyn_flat_bytes(&f);
    for (i = 0; i < 100; i++)
        SA_OK(dyn_flat_iter_open(&f, &many[i]) == 0, "many cursors");
    for (i = 0; i < 100; i += 2)
        dyn_flat_iter_close(&f, &many[i]);
    SA_OK(dyn_flat_check(&f) == 0 && dyn_flat_bytes(&f) > base, "free chain");
    base = dyn_flat_bytes(&f);
    for (i = 0; i < 100; i += 2)
        SA_OK(dyn_flat_iter_open(&f, &many[i]) == 0, "reopen");
    SA_OK(dyn_flat_bytes(&f) == base && dyn_flat_check(&f) == 0, "closed slots are reused");
    for (i = 0; i < 5000; i++) {
        SA_OK(dyn_flat_iter_open(&f, &c) == 0, "churn open");
        dyn_flat_iter_close(&f, &c);
    }
    SA_OK(dyn_flat_bytes(&f) == base, "cursor churn does not grow");
    dyn_flat_free(&f);
    SA_OK(dyn_flat_iter_next(&f, &b, &k, NULL) == 0, "after free");
}

static void swap_kernels(void)
{
    dyn_fx_group g;
    uint32_t round, i, bad = 0;
    for (round = 0; round < 200000; round++) {
        uint8_t b = (uint8_t)(sa_rand() % ((round & 1) ? 256 : 4));
        uint32_t want = 0, native = 0;
        uint64_t m;
        for (i = 0; i < 16; i++)
            g.ctrl[i] = (uint8_t)(sa_rand() % ((round & 2) ? 256 : 4));
        for (i = 0; i < DYN_FX_SLOTS; i++)
            want |= (uint32_t)(g.ctrl[i] == b) << i;
        for (m = dyn_fx_match(&g, b); m; m &= m - 1)
            native |= 1u << dyn_fx_slot(m);
        bad += native != want || dyn_fx_match_swar(&g, b) != want;
    }
    SA_OK(bad == 0, "kernels agree");
    for (i = 1; i < (1u << 28); i = i * 3 + 1)
        SA_OK(dyn_fx_room(dyn_fx_groups_for(i)) >= i && (dyn_fx_groups_for(i) == 1 || dyn_fx_room(dyn_fx_groups_for(i) / 2) < i), "groups_for");
}

static void hostile_decode(void)
{
    dyn_flat_t f, d;
    sa_buf b = { 0 };
    dyn_ds_sink sink = sa_sink_mk(&b);
    dyn_ds_source src;
    uint32_t i, k;
    double fk[3] = { 1, 2, 3 };
    size_t cut, full;
    dyn_flat_init(&f, DYN_FLAT_F64, DYN_FLAT_U32, 1, NULL);
    for (i = 0; i < 3; i++)
        dyn_flat_put(&f, &fk[i], &i);
    dyn_flat_encode(&f, &sink);
    full = b.n;
    for (cut = 0; cut < full; cut++) {
        b.n = cut;
        src = sa_src_mk(&b);
        SA_OK(dyn_flat_decode(&d, &src, 1, NULL) == -3 && d.ent == NULL, "truncated");
    }
    b.n = full;
    for (i = 0; i < 8; i++) {
        uint8_t keep = b.p[i];
        for (k = 0; k < 256; k++) {
            int r;
            b.p[i] = (uint8_t)k;
            src = sa_src_mk(&b);
            r = dyn_flat_decode(&d, &src, 1, NULL);
            if (r == 0) {
                SA_OK(dyn_flat_check(&d) == 0, "mutated header accepted must be valid");
                dyn_flat_free(&d);
            } else {
                SA_OK((r == -3 || r == -2) && d.ent == NULL, "header rc");
            }
            if (i == 0 || i == 3)
                SA_OK((r == 0) == (k == keep), "version and reserved are exact");
        }
        b.p[i] = keep;
    }
    memcpy(b.p + 8 + 12, b.p + 8, 8);
    src = sa_src_mk(&b);
    SA_OK(dyn_flat_decode(&d, &src, 1, NULL) == -3, "duplicate key");
    {
        double nz = -0.0;
        uint64_t snan = 0x7FF0000000000001ull;
        memcpy(b.p + 8 + 12, &nz, 8);
        src = sa_src_mk(&b);
        SA_OK(dyn_flat_decode(&d, &src, 1, NULL) == -3, "-0 key in record");
        memcpy(b.p + 8 + 12, &snan, 8);
        src = sa_src_mk(&b);
        SA_OK(dyn_flat_decode(&d, &src, 1, NULL) == -3, "non-canonical NaN in record");
    }
    memcpy(b.p + 8 + 12, &fk[1], 8);
    src = sa_src_mk(&b);
    b.budget = 8;
    SA_OK(dyn_flat_decode(&d, &src, 1, NULL) == -2 && d.ent == NULL, "over budget");
    b.p[4] = 0xFF;
    b.p[5] = 0xFF;
    b.p[6] = 0xFF;
    b.p[7] = 0x0F;
    src = sa_src_mk(&b);
    sa_alloc_calls = 0;
    SA_OK(dyn_flat_decode(&d, &src, 1, NULL) == -3 && sa_alloc_calls == 0, "huge count rejected before allocation");
    b.p[7] = 0x10;
    b.p[4] = 1;
    b.p[5] = 0;
    b.p[6] = 0;
    src = sa_src_mk(&b);
    SA_OK(dyn_flat_decode(&d, &src, 1, NULL) == -2, "count over max");
    free(b.p);
    dyn_flat_free(&f);
}

static uint32_t lk(uint32_t i)
{
    return i * 2654435761u;
}

#define ROW(op, ns, cnt) printf("  load flat N=%-8u op=%-11s ns/op=%7.2f\n", n, op, (ns) / (double)(cnt))
#define TIMED(op, cnt, body)                 \
    do {                                     \
        double best = 1e30;                  \
        int rep_;                            \
        for (rep_ = 0; rep_ < 5; rep_++) {   \
            double t_ = sa_now_ns();         \
            body;                            \
            t_ = sa_now_ns() - t_;           \
            if (t_ < best)                   \
                best = t_;                   \
        }                                    \
        ROW(op, best, cnt);                  \
    } while (0)

static void load_one(uint32_t n)
{
    uint32_t q = 1u << 20, rounds = q / n ? q / n : 1, i, r, pos;
    uint32_t* hit = (uint32_t*)calloc(q, sizeof(uint32_t));
    uint32_t* miss = (uint32_t*)calloc(q, sizeof(uint32_t));
    uint32_t* keys = (uint32_t*)calloc(n, sizeof(uint32_t));
    double* vals = (double*)calloc(n, sizeof(double));
    double* out = (double*)calloc(n, sizeof(double));
    uint8_t* found = (uint8_t*)malloc(n);
    dyn_flat_t f, c;
    uint64_t sink = 0;
    double v = 1.5, t;
    size_t bytes, rbytes;
    sa_buf b = { 0 };
    for (i = 0; i < q; i++) {
        hit[i] = lk((uint32_t)(sa_rand() % n));
        miss[i] = lk(n + 1000000u + (uint32_t)(sa_rand() % n));
    }
    for (i = 0; i < n; i++) {
        keys[i] = lk(i);
        vals[i] = i;
    }
    dyn_flat_init(&f, DYN_FLAT_U32, DYN_FLAT_F64, 0x1234, NULL);
    TIMED("build", (double)rounds * n, for (r = 0; r < rounds; r++) {
        dyn_flat_clear(&f);
        for (i = 0; i < n; i++)
            dyn_flat_put(&f, &keys[i], &vals[i]);
    });
    bytes = dyn_flat_bytes(&f);
    TIMED("build+resv", (double)rounds * n, for (r = 0; r < rounds; r++) {
        dyn_flat_clear(&f);
        dyn_flat_reserve(&f, n);
        for (i = 0; i < n; i++)
            dyn_flat_put(&f, &keys[i], &vals[i]);
    });
    rbytes = dyn_flat_bytes(&f);
    TIMED("put_many", (double)rounds * n, for (r = 0; r < rounds; r++) {
        dyn_flat_clear(&f);
        dyn_flat_put_many(&f, keys, vals, n, NULL);
    });
    dyn_flat_clear(&f);
    for (i = 0; i < n; i++)
        dyn_flat_put(&f, &keys[i], &vals[i]);
    TIMED("get-hit", q, for (i = 0; i < q; i++) sink += (uint64_t)dyn_flat_get(&f, &hit[i], &v));
    TIMED("get-miss", q, for (i = 0; i < q; i++) sink += (uint64_t)dyn_flat_get(&f, &miss[i], &v));
    TIMED("miss90", q, for (i = 0; i < q; i++) sink += (uint64_t)dyn_flat_get(&f, i % 10 ? &miss[i] : &hit[i], &v));
    TIMED("get-dep", q, {
        uint32_t x = 0;
        for (i = 0; i < q; i++)
            x = (uint32_t)dyn_flat_get(&f, &hit[(i + x * (uint32_t)v % 7) & (q - 1)], &v);
        sink += x;
    });
    TIMED("has-hit", q, for (i = 0; i < q; i++) sink += (uint64_t)dyn_flat_has(&f, &hit[i]));
    TIMED("overwrite", q, for (i = 0; i < q; i++) sink += (uint64_t)dyn_flat_put(&f, &hit[i], &v));
    TIMED("incr", q, for (i = 0; i < q; i++) sink += (uint64_t)dyn_flat_incr(&f, &hit[i], NULL, NULL));
    TIMED("get_many", (double)rounds * n, for (r = 0; r < rounds; r++) sink += dyn_flat_get_many(&f, keys, n, out, found));
    {
        uint32_t* shuf = (uint32_t*)calloc(n, sizeof(uint32_t));
        if (!shuf)
            abort();
        for (i = 0; i < n; i++)
            shuf[i] = lk((uint32_t)(sa_rand() % n));
        TIMED("get_many-rnd", (double)rounds * n, for (r = 0; r < rounds; r++) sink += dyn_flat_get_many(&f, shuf, n, out, found));
        TIMED("get-loop-rnd", (double)rounds * n, for (r = 0; r < rounds; r++) for (i = 0; i < n; i++) sink += (uint64_t)dyn_flat_get(&f, &shuf[i], &out[i]));
        TIMED("has_many", (double)rounds * n, for (r = 0; r < rounds; r++) sink += dyn_flat_has_many(&f, shuf, n, found));
        TIMED("incr_many", (double)rounds * n, for (r = 0; r < rounds; r++) dyn_flat_incr_many(&f, shuf, NULL, n, NULL));
        TIMED("incr-loop", (double)rounds * n, for (r = 0; r < rounds; r++) for (i = 0; i < n; i++) dyn_flat_incr(&f, &shuf[i], NULL, NULL));
        TIMED("put_many-upd", (double)rounds * n, for (r = 0; r < rounds; r++) dyn_flat_put_many(&f, shuf, vals, n, NULL));
        {
            dyn_flat_t u;
            dyn_flat_init(&u, DYN_FLAT_U32, DYN_FLAT_U32, 3, NULL);
            dyn_flat_incr_many(&u, keys, NULL, n, NULL);
            TIMED("incr_many-u32", (double)rounds * n, for (r = 0; r < rounds; r++) dyn_flat_incr_many(&u, shuf, NULL, n, NULL));
            TIMED("incr-loop-u32", (double)rounds * n, for (r = 0; r < rounds; r++) for (i = 0; i < n; i++) dyn_flat_incr(&u, &shuf[i], NULL, NULL));
            dyn_flat_free(&u);
        }
        free(shuf);
    }
    TIMED("iterate", (double)rounds * n, for (r = 0; r < rounds; r++) for (pos = 0; dyn_flat_next(&f, &pos, &i, &v);) sink += i);
    TIMED("iter-cursor", (double)rounds * n, for (r = 0; r < rounds; r++) {
        dyn_flat_iter_t it;
        if (dyn_flat_iter_open(&f, &it))
            abort();
        while (dyn_flat_iter_next(&f, &it, &i, &v))
            sink += i;
        dyn_flat_iter_close(&f, &it);
    });
    TIMED("reserve", (double)rounds * n, for (r = 0; r < rounds; r++) {
        dyn_flat_t e;
        dyn_flat_init(&e, DYN_FLAT_U32, DYN_FLAT_F64, 1, NULL);
        sink += (uint64_t)dyn_flat_reserve(&e, n);
        dyn_flat_free(&e);
    });
    TIMED("copy", (double)rounds * n, for (r = 0; r < rounds; r++) sink += dyn_flat_copy(&f, keys, out, n));
    for (i = 0; i < n; i++)
        keys[i] = lk(i);
    TIMED("clone", (double)rounds * n, for (r = 0; r < rounds; r++) {
        dyn_flat_clone(&c, &f);
        dyn_flat_free(&c);
    });
    dyn_flat_clone(&c, &f);
    TIMED("equal", (double)rounds * n, for (r = 0; r < rounds; r++) sink += (uint64_t)dyn_flat_equal(&f, &c));
    TIMED("check", (double)rounds * n, for (r = 0; r < rounds; r++) sink += (uint64_t)dyn_flat_check(&f));
    TIMED("encode", (double)rounds * n, for (r = 0; r < rounds; r++) {
        dyn_ds_sink s = sa_sink_mk(&b);
        b.n = 0;
        dyn_flat_encode(&f, &s);
    });
    TIMED("decode", (double)rounds * n, for (r = 0; r < rounds; r++) {
        dyn_ds_source s = sa_src_mk(&b);
        dyn_flat_t d;
        if (dyn_flat_decode(&d, &s, 9, NULL))
            abort();
        dyn_flat_free(&d);
    });
    {
        double td = 0, tm = 0, ts = 0, tc = 0;
        for (r = 0; r < rounds; r++) {
            dyn_flat_clone(&c, &f);
            t = sa_now_ns();
            for (i = 0; i < n; i++)
                dyn_flat_del(&c, &keys[(uint32_t)((uint64_t)i * 7919u % n)]);
            td += sa_now_ns() - t;
            dyn_flat_free(&c);
            dyn_flat_clone(&c, &f);
            t = sa_now_ns();
            dyn_flat_del_many(&c, keys, n);
            tm += sa_now_ns() - t;
            dyn_flat_free(&c);
            dyn_flat_clone(&c, &f);
            for (i = 0; i < n; i += 2)
                dyn_flat_del(&c, &keys[i]);
            t = sa_now_ns();
            dyn_flat_shrink(&c);
            ts += sa_now_ns() - t;
            t = sa_now_ns();
            dyn_flat_clear(&c);
            tc += sa_now_ns() - t;
        }
        ROW("del", td, (double)rounds * n);
        ROW("del_many", tm, (double)rounds * n);
        ROW("shrink(half)", ts, (double)rounds * (n / 2));
        ROW("clear", tc, (double)rounds * (n / 2));
    }
    {
        uint32_t ops = n < 65536 ? 1u << 20 : 4 * n, lo = 0, hi = n;
        size_t cbytes, peak = 0;
        double x = 2;
        dyn_flat_clone(&c, &f);
        {
            double best = 1e30;
            uint32_t seg;
            for (seg = 0; seg < 5; seg++) {
                t = sa_now_ns();
                for (i = 0; i < ops; i++, lo++, hi++) {
                    uint32_t a = lk(lo), z = lk(hi);
                    dyn_flat_del(&c, &a);
                    dyn_flat_put(&c, &z, &x);
                    if (!(i & 1023) && dyn_flat_bytes(&c) > peak)
                        peak = dyn_flat_bytes(&c);
                }
                t = sa_now_ns() - t;
                best = t < best ? t : best;
            }
            ROW("churn-pair", best, ops);
        }
        cbytes = dyn_flat_bytes(&c);
        for (i = 0; i < q; i++) {
            hit[i] = lk(lo + (uint32_t)(sa_rand() % n));
        }
        TIMED("churned-hit", q, for (i = 0; i < q; i++) sink += (uint64_t)dyn_flat_get(&c, &hit[i], &v));
        TIMED("churned-miss", q, for (i = 0; i < q; i++) sink += (uint64_t)dyn_flat_get(&c, &miss[i], &v));
        printf("  load flat N=%-8u churn bytes/entry=%.1f peak=%.1f check=%d\n", n, (double)cbytes / n, (double)peak / n, dyn_flat_check(&c));
        dyn_flat_free(&c);
    }
    {
        long rss0 = 0, rss1;
        for (r = 0; r < 30; r++) {
            dyn_flat_clone(&c, &f);
            dyn_flat_clear(&c);
            dyn_flat_init(&c, DYN_FLAT_U32, DYN_FLAT_F64, r, NULL);
            for (i = 0; i < n; i++)
                dyn_flat_put(&c, &keys[i], &vals[i]);
            dyn_flat_free(&c);
            if (r == 2)
                rss0 = sa_peak_rss_kb();
        }
        rss1 = sa_peak_rss_kb();
        printf("  load flat N=%-8u bytes/entry=%.1f reserved=%.1f rss_kb_after3=%ld after30=%ld (sink %llu)\n",
            n, (double)bytes / n, (double)rbytes / n, rss0, rss1, (unsigned long long)(sink & 1));
    }
    free(b.p);
    free(hit);
    free(miss);
    free(keys);
    free(vals);
    free(out);
    free(found);
    dyn_flat_free(&f);
}

static void load_kinds(void)
{
    static const char* kn[] = { "set", "u32", "i32", "u64", "i64", "f64" };
    uint32_t ki, vi, i, n = 262144;
    for (ki = 0; ki < NKINDS_K; ki++)
        for (vi = 0; vi < NKINDS_V; vi++) {
            dyn_flat_t f;
            double t, tb;
            uint64_t sink = 0;
            if ((KK[ki] == DYN_FLAT_I32 || KK[ki] == DYN_FLAT_I64) || (vi == 2 || vi == 4))
                continue;
            dyn_flat_init(&f, KK[ki], VK[vi], 1, NULL);
            t = sa_now_ns();
            for (i = 0; i < n; i++) {
                uint8_t k[8];
                put_raw(k, KK[ki] == DYN_FLAT_F64 ? dbits(i) : lk(i), width(KK[ki]));
                dyn_flat_put(&f, k, NULL);
            }
            tb = (sa_now_ns() - t) / n;
            t = 1e30;
            {
                int rep;
                for (rep = 0; rep < 5; rep++) {
                    double t0 = sa_now_ns();
                    for (i = 0; i < n; i++) {
                        uint8_t k[8];
                        uint32_t j = (i * 40503u) & (n - 1);
                        put_raw(k, KK[ki] == DYN_FLAT_F64 ? dbits(j) : lk(j), width(KK[ki]));
                        sink += (uint64_t)dyn_flat_get(&f, k, NULL);
                    }
                    t0 = sa_now_ns() - t0;
                    t = t0 < t ? t0 : t;
                }
            }
            printf("  load flat kinds %s->%s N=%u build=%.2f get=%.2f bytes/entry=%.1f (%llu)\n", kn[KK[ki]], kn[VK[vi]], n, tb,
                t / n, (double)dyn_flat_bytes(&f) / n, (unsigned long long)(sink & 1));
            dyn_flat_free(&f);
        }
}

static void load_factors(void)
{
    uint32_t sizes[] = { 5370, 5380, 1376000, 1376500 }, s;
    for (s = 0; s < 4; s++) {
        uint32_t n = sizes[s], i, q = 1u << 20;
        uint32_t* hit = (uint32_t*)calloc(q, sizeof(uint32_t));
        dyn_flat_t f;
        double v = 0, th, tm, t;
        uint64_t sink = 0;
        int rep;
        dyn_flat_init(&f, DYN_FLAT_U32, DYN_FLAT_F64, 0x1234, NULL);
        for (i = 0; i < n; i++) {
            uint32_t k = lk(i);
            dyn_flat_put(&f, &k, &v);
        }
        th = tm = 1e30;
        for (rep = 0; rep < 5; rep++) {
            for (i = 0; i < q; i++)
                hit[i] = lk((uint32_t)(sa_rand() % n));
            t = sa_now_ns();
            for (i = 0; i < q; i++)
                sink += (uint64_t)dyn_flat_get(&f, &hit[i], &v);
            t = sa_now_ns() - t;
            th = t < th ? t : th;
            for (i = 0; i < q; i++)
                hit[i] = lk(n + 7 + (uint32_t)(sa_rand() % n));
            t = sa_now_ns();
            for (i = 0; i < q; i++)
                sink += (uint64_t)dyn_flat_get(&f, &hit[i], &v);
            t = sa_now_ns() - t;
            tm = t < tm ? t : tm;
        }
        printf("  load flat factor N=%-8u index_load=%.2f hit=%.2f miss=%.2f bytes/entry=%.1f (%llu)\n", n,
            (double)n / ((f.ix.gmask + 1.0) * DYN_FX_SLOTS), th / q, tm / q, (double)dyn_flat_bytes(&f) / n, (unsigned long long)(sink & 1));
        dyn_flat_free(&f);
        free(hit);
    }
}

int main(int argc, char** argv)
{
    int ki, vi;
    if (argc > 1 && !strcmp(argv[1], "load")) {
        uint32_t i;
        for (i = 0; i < 6; i++)
            load_one(sa_sizes[i]);
        load_factors();
        load_kinds();
        return sa_finish("flat load");
    }
    sa_hook();
    swap_kernels();
    edges();
    batch_shapes();
    cursors();
    limits();
    rollback_and_nan();
    hostile_decode();
    for (ki = 0; ki < NKINDS_K; ki++)
        for (vi = 0; vi < NKINDS_V; vi++)
            model_run(ki, vi, 1400, 0x5EED0000u + (uint64_t)(ki * 7 + vi));
    model_run(0, 1, 14000, 0);
    model_run(4, 5, 14000, 1);
    sa_oom_sweep("flat", oom_flat);
    return sa_finish("flat");
}
