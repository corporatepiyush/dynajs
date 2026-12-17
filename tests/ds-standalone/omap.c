#include "sa.h"
#include "ds-omap.h"
#include "ds-btree.h"
#include "ds-cbtree.h"
#include "../../src/core/dyn-sat.h"
#include <math.h>
#ifdef __APPLE__
#include <malloc/malloc.h>
#define HEAP_SIZE(p) malloc_size(p)
#else
#include <malloc.h>
#define HEAP_SIZE(p) malloc_usable_size(p)
#endif

typedef struct {
    long live, calls, fail_at;
    size_t bytes;
} cm_t;

static cm_t cm;

static void* cm_realloc(void* ud, void* p, size_t old_n, size_t new_n)
{
    cm_t* m = (cm_t*)ud;
    size_t* h = p ? (size_t*)p - 2 : NULL;
    size_t* q;
    if (h)
        SA_OK(h[0] == old_n, "mem: old_n differs from the size last asked");
    else
        SA_OK(old_n == 0, "mem: old_n for a NULL pointer");
    if (!new_n) {
        if (h) {
            m->live--;
            m->bytes -= h[0];
            free(h);
        }
        return NULL;
    }
    if (++m->calls == m->fail_at)
        return NULL;
    q = (size_t*)malloc(new_n + 2 * sizeof(size_t));
    if (!q)
        return NULL;
    q[0] = new_n;
    memset(q + 2, 0xA5, new_n);
    if (h) {
        memcpy(q + 2, h + 2, h[0] < new_n ? h[0] : new_n);
        m->bytes -= h[0];
        free(h);
    } else {
        m->live++;
    }
    m->bytes += new_n;
    return q + 2;
}

static const dyn_ds_mem cm_mem = { cm_realloc, &cm };

static dyn_omap_opts opts_for(int kind, int vkind, const dyn_ds_mem* mem)
{
    dyn_omap_opts o;
    memset(&o, 0, sizeof(o));
    o.key = (dyn_omap_key_kind)kind;
    o.val = (dyn_omap_val_kind)vkind;
    o.cell_free = sa_release;
    o.mem = mem;
    return o;
}

static dyn_omap_t* mk(int kind, int vkind)
{
    dyn_omap_opts o = opts_for(kind, vkind, &cm_mem);
    dyn_omap_t* t = NULL;
    SA_OK(dyn_omap_new(&t, &o) == 0, "new");
    return t;
}

typedef struct {
    uint64_t k, v;
} ment;

typedef struct {
    ment* e;
    size_t n, cap;
    int kind;
} model_t;

static double as_f(uint64_t r)
{
    double d;
    memcpy(&d, &r, 8);
    return d;
}

static uint64_t of_f(double d)
{
    uint64_t r;
    memcpy(&r, &d, 8);
    return r;
}

static int ncmp(int kind, uint64_t a, uint64_t b)
{
    if (kind == DYN_OMAP_F64) {
        double x = as_f(a), y = as_f(b);
        return x < y ? -1 : x > y;
    }
    if (kind == DYN_OMAP_I64) {
        int64_t x = (int64_t)a, y = (int64_t)b;
        return x < y ? -1 : x > y;
    }
    return a < b ? -1 : a > b;
}

static size_t m_lb(const model_t* m, uint64_t k)
{
    size_t lo = 0, hi = m->n;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        if (ncmp(m->kind, m->e[mid].k, k) < 0)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo;
}

static int m_has(const model_t* m, uint64_t k, size_t* at)
{
    *at = m_lb(m, k);
    return *at < m->n && !ncmp(m->kind, m->e[*at].k, k);
}

static uint64_t canon(int kind, uint64_t k)
{
    return kind == DYN_OMAP_F64 && as_f(k) == 0.0 ? 0 : k;
}

static int m_put(model_t* m, uint64_t k, uint64_t v)
{
    size_t at;
    if (m_has(m, k, &at)) {
        m->e[at].v = v;
        return 1;
    }
    if (m->n == m->cap) {
        m->cap = m->cap ? m->cap * 2 : 64;
        m->e = (ment*)realloc(m->e, m->cap * sizeof(ment));
        if (!m->e)
            abort();
    }
    memmove(m->e + at + 1, m->e + at, (m->n - at) * sizeof(ment));
    m->e[at].k = canon(m->kind, k);
    m->e[at].v = v;
    m->n++;
    return 0;
}

static int m_del(model_t* m, uint64_t k)
{
    size_t at;
    if (!m_has(m, k, &at))
        return 0;
    memmove(m->e + at, m->e + at + 1, (m->n - at - 1) * sizeof(ment));
    m->n--;
    return 1;
}

static void mkval(int vkind, uint64_t v, void* out)
{
    if (vkind == DYN_OMAP_VAL_CELL) {
        dyn_cell_t c = sa_cell(v);
        memcpy(out, &c, sizeof(c));
    } else if (vkind == DYN_OMAP_VAL_F64) {
        double d = (double)v;
        memcpy(out, &d, 8);
    }
}

static uint64_t rdval(int vkind, const void* p)
{
    if (vkind == DYN_OMAP_VAL_CELL) {
        dyn_cell_t c;
        memcpy(&c, p, sizeof(c));
        SA_OK(c.w[1] == 0xC0FFEEull, "cell magic");
        return c.w[0];
    }
    if (vkind == DYN_OMAP_VAL_F64) {
        double d;
        memcpy(&d, p, 8);
        return (uint64_t)d;
    }
    return 0;
}

static void drop_val(int vkind, const void* p)
{
    if (vkind == DYN_OMAP_VAL_CELL) {
        dyn_cell_t c;
        memcpy(&c, p, sizeof(c));
        sa_release(NULL, &c);
    }
}

static uint64_t gen_key(int kind, uint32_t u)
{
    static const double fx[] = { -INFINITY, INFINITY, 0.0, -0.0, 1.7976931348623157e308, -1.7976931348623157e308, 4.9e-324, -4.9e-324, 0.5, -0.5 };
    static const uint64_t ux[] = { 0, 1, UINT64_MAX, UINT64_MAX - 1, 0x7FFFFFFFFFFFFFFFull, 0x8000000000000000ull, 0x8000000000000001ull, 0xFFFFFFFFull };
    uint64_t r = sa_rand();
    if (r % 16 == 0)
        return kind == DYN_OMAP_F64 ? of_f(fx[(r >> 8) % 10]) : ux[(r >> 8) % 8];
    r = (r >> 8) % u;
    if (kind == DYN_OMAP_F64)
        return of_f(((double)r - u / 2.0) * 0.75);
    if (kind == DYN_OMAP_I64)
        return (uint64_t)((int64_t)r - (int64_t)(u / 2));
    return r * 3;
}

static void check_content(dyn_omap_t* t, const model_t* m, int vkind)
{
    dyn_omap_cur c;
    dyn_omap_key k;
    uint8_t v[16];
    size_t i;
    int ok, dir;
    SA_OK(dyn_omap_check(t) == 0, "check");
    SA_OK(dyn_omap_size(t) == m->n, "size");
    for (dir = 0; dir < 2; dir++) {
        ok = dyn_omap_seek(t, dyn_omap_k8(NULL), dir ? DYN_OMAP_LAST : DYN_OMAP_FIRST, &c);
        SA_OK(ok == (m->n != 0), "first/last presence");
        for (i = 0; i < m->n && ok; i++) {
            const ment* e = &m->e[dir ? m->n - 1 - i : i];
            uint64_t got;
            SA_OK(dyn_omap_cur_read(t, &c, &k, v) == 1, "read");
            memcpy(&got, k.p, 8);
            SA_OK(got == e->k, "iterate key");
            SA_OK(vkind == DYN_OMAP_VAL_NONE || rdval(vkind, v) == e->v, "iterate value");
            ok = dyn_omap_cur_step(t, &c, dir ? -1 : 1);
        }
        SA_OK(i == m->n && !ok, "iterate count");
    }
}

static void check_seek(const dyn_omap_t* t, const model_t* m, uint64_t q)
{
    size_t at;
    int has = m_has(m, q, &at), mode;
    for (mode = DYN_OMAP_LT; mode <= DYN_OMAP_GT; mode++) {
        dyn_omap_cur c;
        long want;
        int r = dyn_omap_seek(t, dyn_omap_k8(&q), mode, &c);
        if (mode == DYN_OMAP_LT)
            want = (long)at - 1;
        else if (mode == DYN_OMAP_LE)
            want = has ? (long)at : (long)at - 1;
        else if (mode == DYN_OMAP_GE)
            want = (long)at;
        else
            want = (long)at + has;
        if (want < 0 || want >= (long)m->n)
            SA_OK(r == 0, "seek none");
        else
            SA_OK(r == 1 && c.raw == m->e[want].k, "seek neighbour");
    }
    SA_OK(dyn_omap_rank(t, dyn_omap_k8(&q)) == at, "rank");
}

static void check_count(const dyn_omap_t* t, const model_t* m, uint64_t lo, uint64_t hi, int flags, int open)
{
    size_t a = 0, b = m->n, i;
    uint64_t got;
    dyn_omap_key kl = dyn_omap_k8((open & 1) ? NULL : &lo), kh = dyn_omap_k8((open & 2) ? NULL : &hi);
    if (!(open & 1)) {
        a = m_has(m, lo, &i) && (flags & DYN_OMAP_LO_OPEN) ? i + 1 : i;
    }
    if (!(open & 2)) {
        b = m_has(m, hi, &i) && !(flags & DYN_OMAP_HI_OPEN) ? i + 1 : i;
    }
    got = dyn_omap_count_range(t, kl, kh, flags);
    SA_OK(got == (b > a ? b - a : 0), "count_range");
}

#define BATCH 96

static void model_run(int kind, int vkind, uint32_t u, uint32_t ops, uint32_t every)
{
    dyn_omap_t* t = mk(kind, vkind);
    model_t m = { NULL, 0, 0, 0 };
    uint32_t op, serial = 1;
    size_t vs = vkind == DYN_OMAP_VAL_CELL ? 16 : vkind == DYN_OMAP_VAL_F64 ? 8 : 0;
    dyn_omap_cur cur;
    uint64_t curk = 0;
    int have_cur = 0;
    memset(&cur, 0, sizeof(cur));
    m.kind = kind;
    for (op = 0; op < ops; op++) {
        uint32_t what = (uint32_t)(sa_rand() % 100);
        uint64_t k = gen_key(kind, u);
        uint8_t v[16], old[16];
        size_t at;
        int has = m_has(&m, k, &at), rep = -1;
        if (what < 40) {
            int take = (int)(sa_rand() & 1);
            uint64_t ov = has ? m.e[at].v : 0;
            mkval(vkind, serial, v);
            SA_OK(dyn_omap_put(t, dyn_omap_k8(&k), v, take ? old : NULL, &rep) == 0, "put");
            SA_OK(rep == has, "put replaced flag");
            if (rep && take && vs) {
                SA_OK(rdval(vkind, old) == ov, "put old value");
                drop_val(vkind, old);
            }
            m_put(&m, k, serial++);
        } else if (what < 62) {
            int take = (int)(sa_rand() & 1);
            uint64_t ov = has ? m.e[at].v : 0;
            SA_OK(dyn_omap_del(t, dyn_omap_k8(&k), take ? old : NULL) == has, "del");
            if (has && take && vs) {
                SA_OK(rdval(vkind, old) == ov, "del old value");
                drop_val(vkind, old);
            }
            m_del(&m, k);
        } else if (what < 68) {
            SA_OK(dyn_omap_get(t, dyn_omap_k8(&k), v) == has, "get");
            SA_OK(!has || !vs || rdval(vkind, v) == m.e[at].v, "get value");
        } else if (what < 74) {
            check_seek(t, &m, k);
        } else if (what < 78) {
            uint64_t k2 = gen_key(kind, u);
            check_count(t, &m, k, k2, (int)(sa_rand() % 4), (int)(sa_rand() % 6) == 0 ? (int)(sa_rand() % 4) : 0);
        } else if (what < 80) {
            uint64_t i = sa_rand() % (m.n + 2);
            dyn_omap_cur c;
            int r = dyn_omap_select(t, i, &c);
            SA_OK(r == (i < m.n), "select presence");
            SA_OK(!r || c.raw == m.e[i].k, "select key");
        } else if (what < 82) {
            have_cur = dyn_omap_seek(t, dyn_omap_k8(&k), DYN_OMAP_GE, &cur);
            curk = cur.raw;
        } else if (what < 90 && have_cur) {
            int dir = (sa_rand() & 1) ? 1 : -1, r;
            size_t ci, want;
            int there = m_has(&m, curk, &ci);
            if (sa_rand() & 1)
                SA_OK(dyn_omap_cur_read(t, &cur, NULL, v) == there, "cursor read after mutation");
            r = dyn_omap_cur_step(t, &cur, dir);
            want = dir > 0 ? ci + (size_t)there : ci;
            if (dir > 0 ? want >= m.n : want == 0) {
                SA_OK(r == 0, "cursor end");
            } else {
                if (dir < 0)
                    want--;
                SA_OK(r == 1 && cur.raw == m.e[want].k, "cursor successor");
                curk = m.e[want].k;
            }
        } else if (what < 94) {
            uint64_t ks[BATCH];
            uint8_t vals[BATCH * 16];
            uint32_t n = (uint32_t)(sa_rand() % BATCH), i;
            size_t ins = 0, want = 0;
            for (i = 0; i < n; i++) {
                ks[i] = gen_key(kind, u);
                mkval(vkind, serial + i, vals + i * vs);
            }
            SA_OK(dyn_omap_put_many(t, ks, NULL, vals, n, &ins) == 0, "put_many");
            for (i = 0; i < n; i++)
                want += !m_put(&m, ks[i], serial + i);
            serial += n;
            SA_OK(ins == want, "put_many inserted");
        } else if (what < 96) {
            uint64_t ks[BATCH];
            uint8_t vals[BATCH * 16], found[BATCH];
            uint32_t n = (uint32_t)(sa_rand() % BATCH), i;
            int64_t hits = 0, got;
            for (i = 0; i < n; i++)
                ks[i] = gen_key(kind, u);
            got = dyn_omap_get_many(t, ks, NULL, n, vals, found);
            for (i = 0; i < n; i++) {
                size_t j;
                int h = m_has(&m, ks[i], &j);
                SA_OK(found[i] == h, "get_many found");
                SA_OK(!h || !vs || rdval(vkind, vals + i * vs) == m.e[j].v, "get_many value");
                hits += h;
            }
            SA_OK(got == hits, "get_many hits");
        } else if (what < 99) {
            uint64_t ks[BATCH];
            uint32_t n = (uint32_t)(sa_rand() % BATCH), i;
            int64_t want = 0;
            for (i = 0; i < n; i++)
                ks[i] = m.n && (sa_rand() & 1) ? m.e[sa_rand() % m.n].k : gen_key(kind, u);
            for (i = 0; i < n; i++)
                want += m_del(&m, ks[i]);
            SA_OK(dyn_omap_del_many(t, ks, NULL, n) == want, "del_many");
        } else if (sa_rand() % 8 == 0) {
            dyn_omap_clear(t);
            m.n = 0;
            SA_OK(!dyn_omap_cur_step(t, &cur, 1) && !dyn_omap_cur_read(t, &cur, NULL, NULL), "cursor ends at clear");
            have_cur = 0;
        }
        SA_OK(dyn_omap_size(t) == m.n, "size after op");
        if (op % every == 0)
            check_content(t, &m, vkind);
        if (sa_fails > 5)
            break;
    }
    check_content(t, &m, vkind);
    while (m.n) {
        uint64_t k = m.e[sa_rand() % m.n].k;
        SA_OK(dyn_omap_del(t, dyn_omap_k8(&k), NULL) == 1, "drain del");
        m_del(&m, k);
        if (m.n % every == 0)
            check_content(t, &m, vkind);
    }
    check_content(t, &m, vkind);
    SA_OK(dyn_omap_bytes(t) == cm.bytes, "bytes equals allocator bytes when empty");
    dyn_omap_free(t);
    free(m.e);
    SA_OK(cm.live == 0 && cm.bytes == 0, "model: leak");
    SA_OK(sa_vals == 0, "model: cells");
}

static void edges(void)
{
    static const uint64_t special[3][8] = {
        { 0xFFF0000000000000ull, 0x7FF0000000000000ull, 0, 0x7FEFFFFFFFFFFFFFull, 0xFFEFFFFFFFFFFFFFull, 1, 0x8000000000000001ull, 0x3FF0000000000000ull },
        { 0x8000000000000000ull, 0x7FFFFFFFFFFFFFFFull, 0, UINT64_MAX, 1, 0x7FFFFFFFFFFFFFFEull, 0x8000000000000001ull, 2 },
        { 0, UINT64_MAX, UINT64_MAX - 1, 1, 0x8000000000000000ull, 0x7FFFFFFFFFFFFFFFull, 2, 3 },
    };
    int kind, i, j;
    for (kind = 0; kind < 3; kind++) {
        dyn_omap_t* t = mk(kind, DYN_OMAP_VAL_F64);
        model_t m = { NULL, 0, 0, 0 };
        uint8_t v[8];
        m.kind = kind;
        for (i = 0; i < 20000; i++) {
            uint64_t k = i % 2 ? gen_key(kind, 1u << 20) : (kind == 0 ? of_f((double)i) : (uint64_t)i * 977u);
            mkval(DYN_OMAP_VAL_F64, (uint64_t)i, v);
            SA_OK(dyn_omap_put(t, dyn_omap_k8(&k), v, NULL, NULL) == 0, "edge fill");
            m_put(&m, k, (uint64_t)i);
        }
        for (i = 0; i < 8; i++) {
            mkval(DYN_OMAP_VAL_F64, 9, v);
            SA_OK(dyn_omap_put(t, dyn_omap_k8(&special[kind][i]), v, NULL, NULL) == 0, "edge put");
            m_put(&m, special[kind][i], 9);
        }
        for (i = 0; i < 8; i++) {
            check_seek(t, &m, special[kind][i]);
            SA_OK(dyn_omap_get(t, dyn_omap_k8(&special[kind][i]), v) == 1, "edge get");
            for (j = 0; j < 8; j++) {
                int f;
                for (f = 0; f < 4; f++)
                    check_count(t, &m, special[kind][i], special[kind][j], f, 0);
            }
        }
        check_content(t, &m, DYN_OMAP_VAL_F64);
        for (i = 0; i < 8; i++) {
            SA_OK(dyn_omap_del(t, dyn_omap_k8(&special[kind][i]), NULL) == (m_del(&m, special[kind][i]) ? 1 : 0), "edge del");
            check_seek(t, &m, special[kind][i]);
            SA_OK(dyn_omap_get(t, dyn_omap_k8(&special[kind][i]), v) == 0, "edge gone");
        }
        check_content(t, &m, DYN_OMAP_VAL_F64);
        dyn_omap_free(t);
        free(m.e);
    }
    {
        dyn_omap_t* t = mk(DYN_OMAP_F64, DYN_OMAP_VAL_F64);
        double nan = NAN, pz = 0.0, nz = -0.0, v = 5, out = 0;
        uint64_t ks[3] = { of_f(1), of_f(NAN), of_f(2) }, one = of_f(1);
        dyn_omap_key bad = dyn_omap_k8(&nan), shortk = { &pz, 4 }, none = { NULL, 8 };
        dyn_omap_cur c;
        int rep = 7;
        SA_OK(dyn_omap_put(t, bad, &v, NULL, &rep) == DYN_OMAP_ELIMIT && rep == 0, "NaN put");
        SA_OK(dyn_omap_put(t, shortk, &v, NULL, NULL) == DYN_OMAP_ELIMIT, "short key");
        SA_OK(dyn_omap_put(t, none, &v, NULL, NULL) == DYN_OMAP_ELIMIT, "NULL key");
        SA_OK(dyn_omap_get(t, bad, &out) == DYN_OMAP_ELIMIT, "NaN get");
        SA_OK(dyn_omap_del(t, bad, NULL) == DYN_OMAP_ELIMIT, "NaN del");
        SA_OK(dyn_omap_seek(t, bad, DYN_OMAP_GE, &c) == DYN_OMAP_ELIMIT, "NaN seek");
        SA_OK(dyn_omap_seek(t, dyn_omap_k8(&pz), 6, &c) == DYN_OMAP_ELIMIT, "bad mode");
        SA_OK(dyn_omap_rank(t, bad) == DYN_OMAP_NPOS, "NaN rank");
        SA_OK(dyn_omap_count_range(t, bad, none, 0) == DYN_OMAP_NPOS, "NaN count lo");
        SA_OK(dyn_omap_count_range(t, none, bad, 0) == DYN_OMAP_NPOS, "NaN count hi");
        SA_OK(dyn_omap_put_many(t, ks, NULL, &v, 3, NULL) == DYN_OMAP_ELIMIT && !dyn_omap_size(t), "NaN put_many unchanged");
        SA_OK(dyn_omap_bulk_load(t, ks, NULL, &v, 3) == DYN_OMAP_ELIMIT, "NaN bulk");
        SA_OK(dyn_omap_put(t, dyn_omap_k8(&one), &v, NULL, NULL) == 0, "one");
        SA_OK(dyn_omap_del_many(t, ks, NULL, 3) == DYN_OMAP_ELIMIT && dyn_omap_size(t) == 1, "NaN del_many unchanged");
        SA_OK(dyn_omap_get_many(t, ks, NULL, 3, NULL, NULL) == DYN_OMAP_ELIMIT, "NaN get_many");
        SA_OK(dyn_omap_bulk_load(t, &one, NULL, &v, 1) == DYN_OMAP_ESHAPE, "bulk into non-empty");
        {
            uint32_t off = 0;
            SA_OK(dyn_omap_put_many(t, ks, &off, &v, 1, NULL) == DYN_OMAP_ESHAPE, "off put_many");
            SA_OK(dyn_omap_get_many(t, ks, &off, 1, NULL, NULL) == DYN_OMAP_ESHAPE, "off get_many");
            SA_OK(dyn_omap_del_many(t, ks, &off, 1) == DYN_OMAP_ESHAPE, "off del_many");
        }
        SA_OK(dyn_omap_put(t, dyn_omap_k8(&nz), &v, NULL, &rep) == 0 && !rep, "-0 put");
        SA_OK(dyn_omap_put(t, dyn_omap_k8(&pz), &v, NULL, &rep) == 0 && rep, "+0 is -0");
        SA_OK(dyn_omap_seek(t, dyn_omap_k8(&nz), DYN_OMAP_LE, &c) == 1 && c.raw == 0, "-0 reads back +0");
        dyn_omap_clear(t);
        {
            uint64_t dup[2] = { of_f(1), of_f(1) }, desc[2] = { of_f(2), of_f(1) }, zz[2] = { of_f(-0.0), of_f(0.0) };
            double vs[2] = { 1, 2 };
            SA_OK(dyn_omap_bulk_load(t, dup, NULL, vs, 2) == DYN_OMAP_ELIMIT, "bulk duplicate");
            SA_OK(dyn_omap_bulk_load(t, desc, NULL, vs, 2) == DYN_OMAP_ELIMIT, "bulk descending");
            SA_OK(dyn_omap_bulk_load(t, zz, NULL, vs, 2) == DYN_OMAP_ELIMIT, "bulk -0 +0");
        }
        dyn_omap_free(t);
    }
    {
        dyn_omap_opts o = opts_for(0, 0, &cm_mem);
        dyn_omap_t* t = (dyn_omap_t*)&o;
        int r;
        for (r = 0; r < 8; r++) {
            o = opts_for(0, 0, &cm_mem);
            if (r == 0)
                o.key = DYN_OMAP_BYTES;
            else if (r == 1)
                o.key = DYN_OMAP_F64_BYTES;
            else if (r == 2)
                o.agg = DYN_OMAP_AGG_SUM;
            else if (r == 3)
                o.aux_f64 = 1;
            else if (r == 4)
                o.agg_on_aux = 1;
            else if (r == 5)
                o.dups = 1;
            else if (r == 6)
                o.val = (dyn_omap_val_kind)3;
            else
                o.key = (dyn_omap_key_kind)-1;
            SA_OK(dyn_omap_new(&t, &o) == DYN_OMAP_ESHAPE && !t, "reserved option rejected");
        }
        dyn_omap_free(NULL);
    }
    SA_OK(cm.live == 0, "edges: leak");
}

static void fills(void)
{
    static const char* names[] = { "ascending", "descending", "random", "bulk" };
    int vkind, how;
    for (vkind = 0; vkind < 3; vkind++) {
        double unit = 8.0 + (vkind == DYN_OMAP_VAL_CELL ? 16 : vkind == DYN_OMAP_VAL_F64 ? 8 : 0);
        for (how = 0; how < 4; how++) {
            uint32_t n = 200000, i;
            dyn_omap_t* t = mk(DYN_OMAP_U64, vkind);
            uint8_t v[16];
            double per;
            if (how == 3) {
                uint64_t* ks = (uint64_t*)malloc((size_t)n * 8);
                if (!ks)
                    abort();
                uint8_t* vs = (uint8_t*)calloc(n, 16);
                for (i = 0; i < n; i++)
                    ks[i] = i;
                if (vkind == DYN_OMAP_VAL_CELL) {
                    for (i = 0; i < n; i++)
                        mkval(vkind, i, vs + (size_t)i * 16);
                }
                SA_OK(dyn_omap_bulk_load(t, ks, NULL, vs, n) == 0, "bulk fill");
                free(ks);
                free(vs);
            } else {
                for (i = 0; i < n; i++) {
                    uint64_t k = how == 0 ? i : how == 1 ? n - i : sa_rand();
                    mkval(vkind, i, v);
                    SA_OK(dyn_omap_put(t, dyn_omap_k8(&k), v, NULL, NULL) == 0, "fill put");
                }
            }
            SA_OK(dyn_omap_check(t) == 0, "fill check");
            SA_OK(dyn_omap_bytes(t) == cm.bytes, "bytes equals allocator bytes");
            per = (double)dyn_omap_bytes(t) / (double)dyn_omap_size(t);
            printf("  fill %-10s v=%d bytes/entry %.2f (key+value %.0f, x%.3f)\n", names[how], vkind, per, unit, per / unit);
            SA_OK(per / unit <= (how == 2 ? 1.5 : 1.05), "fill factor target");
            dyn_omap_free(t);
        }
    }
}

static void cursor_live(void)
{
    int round, dir;
    for (round = 0; round < 40; round++) {
        for (dir = -1; dir <= 1; dir += 2) {
            dyn_omap_t* t = mk(DYN_OMAP_I64, DYN_OMAP_VAL_F64);
            model_t m = { NULL, 0, 0, DYN_OMAP_I64 };
            uint32_t n = 1u << (round % 13), i, steps = 0;
            dyn_omap_cur c;
            uint8_t v[8];
            int ok;
            for (i = 0; i < n; i++) {
                uint64_t k = (uint64_t)(int64_t)(i * 4);
                mkval(DYN_OMAP_VAL_F64, i, v);
                dyn_omap_put(t, dyn_omap_k8(&k), v, NULL, NULL);
                m_put(&m, k, i);
            }
            ok = dyn_omap_seek(t, dyn_omap_k8(NULL), dir > 0 ? DYN_OMAP_FIRST : DYN_OMAP_LAST, &c);
            while (ok && steps++ < n * 3 + 64) {
                uint64_t at = c.raw;
                size_t j;
                int there, mode = (int)(sa_rand() % 6);
                uint32_t burst = (uint32_t)(sa_rand() % (round % 5 == 0 ? 200 : 4));
                for (i = 0; i <= burst; i++) {
                    uint64_t k = at;
                    if (mode == 1 && m_has(&m, at, &j))
                        k = at;
                    else if (mode == 2)
                        k = (uint64_t)((int64_t)at + dir * (int64_t)(1 + sa_rand() % 12));
                    else if (mode == 3)
                        k = (uint64_t)((int64_t)at - dir * (int64_t)(1 + sa_rand() % 12));
                    else if (mode >= 4)
                        k = (uint64_t)(int64_t)(sa_rand() % (n * 4 + 4));
                    else
                        break;
                    if (mode == 1 || (sa_rand() & 1)) {
                        dyn_omap_del(t, dyn_omap_k8(&k), NULL);
                        m_del(&m, k);
                    } else {
                        mkval(DYN_OMAP_VAL_F64, 7, v);
                        dyn_omap_put(t, dyn_omap_k8(&k), v, NULL, NULL);
                        m_put(&m, k, 7);
                    }
                }
                there = m_has(&m, at, &j);
                if (sa_rand() & 1)
                    SA_OK(dyn_omap_cur_read(t, &c, NULL, v) == there, "live: read current");
                ok = dyn_omap_cur_step(t, &c, dir);
                if (dir > 0) {
                    size_t want = j + (size_t)there;
                    SA_OK(ok == (want < m.n), "live: forward end");
                    if (ok)
                        SA_OK(c.raw == m.e[want].k && (int64_t)c.raw > (int64_t)at, "live: forward successor");
                } else {
                    SA_OK(ok == (j > 0), "live: backward end");
                    if (ok)
                        SA_OK(c.raw == m.e[j - 1].k && (int64_t)c.raw < (int64_t)at, "live: backward predecessor");
                }
                if (sa_fails > 5)
                    break;
            }
            SA_OK(dyn_omap_check(t) == 0, "live: check");
            dyn_omap_free(t);
            free(m.e);
        }
    }
    {
        dyn_omap_t* t = mk(DYN_OMAP_U64, DYN_OMAP_VAL_NONE);
        dyn_omap_cur c, z;
        uint64_t k = 5, k2 = 9;
        memset(&z, 0, sizeof(z));
        SA_OK(!dyn_omap_cur_step(t, &z, 1) && !dyn_omap_cur_read(t, &z, NULL, NULL), "zeroed cursor");
        SA_OK(!dyn_omap_seek(t, dyn_omap_k8(&k), DYN_OMAP_GE, &c) && !dyn_omap_select(t, 0, &c), "empty seek");
        dyn_omap_put(t, dyn_omap_k8(&k), NULL, NULL, NULL);
        SA_OK(dyn_omap_seek(t, dyn_omap_k8(&k), DYN_OMAP_GE, &c) == 1, "seek one");
        dyn_omap_del(t, dyn_omap_k8(&k), NULL);
        SA_OK(!dyn_omap_cur_read(t, &c, NULL, NULL) && !dyn_omap_cur_step(t, &c, 1), "emptied tree");
        dyn_omap_put(t, dyn_omap_k8(&k2), NULL, NULL, NULL);
        SA_OK(dyn_omap_cur_step(t, &c, 1) == 1 && c.raw == 9, "key added ahead after emptying");
        dyn_omap_free(t);
    }
    SA_OK(cm.live == 0, "cursor: leak");
}

static void bulk(void)
{
    static const uint32_t sizes[] = { 0, 1, 2, 3, 4, 5, 8, 9, 16, 17, 32, 33, 62, 63, 64, 125, 126, 127, 128, 252, 253,
        4031, 4032, 4033, 4096, 8064, 8065, 100000, 258048, 258049 };
    size_t s;
    int vkind;
    for (vkind = 0; vkind < 3; vkind++) {
        for (s = 0; s < sizeof(sizes) / sizeof(sizes[0]); s++) {
            uint32_t n = sizes[s], i;
            size_t vs = vkind == DYN_OMAP_VAL_CELL ? 16 : vkind == DYN_OMAP_VAL_F64 ? 8 : 0;
            uint64_t* ks = (uint64_t*)malloc((size_t)n * 8 + 8);
            if (!ks)
                abort();
            uint8_t* vals = (uint8_t*)calloc((size_t)n + 1, 16);
            dyn_omap_t* t = mk(DYN_OMAP_F64, vkind);
            model_t m = { NULL, 0, 0, DYN_OMAP_F64 };
            for (i = 0; i < n; i++) {
                ks[i] = of_f(2.0 * i - (double)n);
                mkval(vkind, i, vals + i * vs);
            }
            SA_OK(dyn_omap_bulk_load(t, ks, NULL, vals, n) == 0, "bulk");
            for (i = 0; i < n; i++)
                m_put(&m, ks[i], i);
            check_content(t, &m, vkind);
            for (i = 0; i < 200 && n; i++) {
                uint64_t k = of_f(2.0 * (double)(sa_rand() % n) - (double)n + 1.0);
                uint8_t v[16];
                mkval(vkind, 5, v);
                SA_OK(dyn_omap_put(t, dyn_omap_k8(&k), v, NULL, NULL) == 0, "put after bulk");
                m_put(&m, k, 5);
                k = m.e[sa_rand() % m.n].k;
                SA_OK(dyn_omap_del(t, dyn_omap_k8(&k), NULL) == 1, "del after bulk");
                m_del(&m, k);
            }
            check_content(t, &m, vkind);
            dyn_omap_free(t);
            free(m.e);
            free(ks);
            free(vals);
        }
    }
    SA_OK(cm.live == 0 && sa_vals == 0, "bulk: leak");
}

typedef struct {
    uint8_t* p;
    size_t n, cap, fail_after;
} out_t;

typedef struct {
    const uint8_t* p;
    size_t n, r;
    uint64_t budget;
} in_t;

static int o_put(void* ud, const uint8_t* p, size_t n)
{
    out_t* o = (out_t*)ud;
    if (o->fail_after && o->n + n > o->fail_after)
        return -1;
    if (o->n + n > o->cap) {
        o->cap = (o->n + n) * 2;
        o->p = (uint8_t*)realloc(o->p, o->cap);
    }
    memcpy(o->p + o->n, p, n);
    o->n += n;
    return 0;
}

static int i_get(void* ud, uint8_t* p, size_t n)
{
    in_t* s = (in_t*)ud;
    if (n > s->n - s->r)
        return -1;
    memcpy(p, s->p + s->r, n);
    s->r += n;
    return 0;
}

static size_t i_left(void* ud)
{
    in_t* s = (in_t*)ud;
    return s->n - s->r;
}

static int i_charge(void* ud, uint64_t n)
{
    in_t* s = (in_t*)ud;
    if (n > s->budget)
        return -1;
    s->budget -= n;
    return 0;
}

static int cell_enc(void* ud, const dyn_cell_t* c, const dyn_ds_sink* s)
{
    uint8_t b[2];
    (void)ud;
    b[0] = (uint8_t)c->w[0];
    b[1] = (uint8_t)(c->w[0] >> 8);
    return s->put(s->ud, b, 2);
}

static int cell_dec_rc;

static int cell_dec(void* ud, dyn_cell_t* out, const dyn_ds_source* s)
{
    uint64_t v;
    (void)ud;
    if (cell_dec_rc)
        return cell_dec_rc;
    if (dyn_ds_src_le(s, 2, &v))
        return DYN_OMAP_ECORRUPT;
    *out = sa_cell(v);
    return 0;
}

static const dyn_omap_cell_codec codec = { cell_enc, cell_dec, NULL };

static int dec(dyn_omap_t** t, const uint8_t* p, size_t n, int kind, int vkind, uint64_t budget, size_t* used)
{
    in_t in = { p, n, 0, budget };
    dyn_ds_source s = { &in, i_get, i_left, i_charge };
    dyn_omap_opts o = opts_for(kind, vkind, &cm_mem);
    int rc = dyn_omap_decode(t, &s, &o, &codec);
    if (used)
        *used = in.r;
    return rc;
}

static out_t enc(const dyn_omap_t* t)
{
    out_t o = { NULL, 0, 0, 0 };
    dyn_ds_sink s = { &o, o_put };
    SA_OK(dyn_omap_encode(t, &s, &codec) == 0, "encode");
    return o;
}

static void codec_tests(void)
{
    static const uint8_t golden[] = { 0x4F, 1, 1, 2, 2, 0, 0, 0,
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 7, 0, 0, 0, 0, 0, 0, 0,
        0, 0, 0, 0, 0, 0, 0xF0, 0x3F, 0, 0, 0, 0, 0, 0, 0, 0x40 };
    int kind, vkind;
    {
        dyn_omap_t* t = mk(DYN_OMAP_I64, DYN_OMAP_VAL_F64);
        int64_t a = 7, b = -1;
        double one = 1, two = 2;
        out_t o;
        dyn_omap_put(t, dyn_omap_k8(&a), &two, NULL, NULL);
        dyn_omap_put(t, dyn_omap_k8(&b), &one, NULL, NULL);
        o = enc(t);
        SA_OK(o.n == sizeof(golden) && !memcmp(o.p, golden, o.n), "golden record");
        free(o.p);
        dyn_omap_free(t);
    }
    for (kind = 0; kind < 3; kind++) {
        for (vkind = 0; vkind < 3; vkind++) {
            static const uint32_t sizes[] = { 0, 1, 5, 64, 200, 5000 };
            size_t s;
            for (s = 0; s < 6; s++) {
                dyn_omap_t *t = mk(kind, vkind), *u = NULL;
                model_t m = { NULL, 0, 0, 0 };
                out_t o, o2;
                size_t used, cut, i;
                uint8_t v[16], *copy;
                m.kind = kind;
                while (m.n < sizes[s]) {
                    uint64_t k = gen_key(kind, 1u << 16);
                    uint64_t val = m.n & 0xFFFF;
                    mkval(vkind, val, v);
                    dyn_omap_put(t, dyn_omap_k8(&k), v, NULL, NULL);
                    m_put(&m, k, val);
                }
                o = enc(t);
                SA_OK(dec(&u, o.p, o.n, kind, vkind, 1u << 24, &used) == 0 && used == o.n, "decode own record");
                if (u) {
                    check_content(u, &m, vkind);
                    o2 = enc(u);
                    SA_OK(o2.n == o.n && !memcmp(o2.p, o.p, o.n), "re-encode identical");
                    free(o2.p);
                    dyn_omap_free(u);
                }
                for (cut = 0; cut < o.n; cut += o.n > 2000 ? 97 : 1) {
                    SA_OK(dec(&u, o.p, cut, kind, vkind, 1u << 24, NULL) == DYN_OMAP_ECORRUPT && !u, "truncated record");
                }
                SA_OK(dec(&u, o.p, o.n, (kind + 1) % 3, vkind, 1u << 24, NULL) == DYN_OMAP_ESHAPE && !u, "key kind mismatch");
                SA_OK(dec(&u, o.p, o.n, kind, (vkind + 1) % 3, 1u << 24, NULL) == DYN_OMAP_ESHAPE && !u, "value kind mismatch");
                if (sizes[s]) {
                    uint64_t need = (uint64_t)sizes[s] * (8 + (vkind == DYN_OMAP_VAL_CELL ? 16 : vkind == DYN_OMAP_VAL_F64 ? 8 : 0));
                    SA_OK(dec(&u, o.p, o.n, kind, vkind, need - 1, NULL) == DYN_OMAP_ELIMIT && !u, "over budget");
                    SA_OK(dec(&u, o.p, o.n, kind, vkind, need, NULL) == 0, "exact budget");
                    dyn_omap_free(u);
                }
                copy = (uint8_t*)malloc(o.n);
                if (!copy)
                    abort();
                for (i = 0; i < 600; i++) {
                    size_t at = sa_rand() % o.n;
                    int rc;
                    memcpy(copy, o.p, o.n);
                    copy[at] ^= (uint8_t)(1u << (sa_rand() % 8));
                    rc = dec(&u, copy, o.n, kind, vkind, 1u << 24, &used);
                    SA_OK(rc == 0 ? u != NULL : u == NULL, "flip: out matches rc");
                    if (!rc) {
                        SA_OK(dyn_omap_check(u) == 0, "flip: accepted tree is valid");
                        o2 = enc(u);
                        SA_OK(o2.n == used && !memcmp(o2.p, copy, used), "flip: accepted record is canonical");
                        free(o2.p);
                        dyn_omap_free(u);
                    }
                }
                if (vkind == DYN_OMAP_VAL_CELL && sizes[s]) {
                    cell_dec_rc = DYN_OMAP_ENOMEM;
                    SA_OK(dec(&u, o.p, o.n, kind, vkind, 1u << 24, NULL) == DYN_OMAP_ENOMEM && !u, "cell decoder OOM");
                    cell_dec_rc = DYN_OMAP_ELIMIT;
                    SA_OK(dec(&u, o.p, o.n, kind, vkind, 1u << 24, NULL) == DYN_OMAP_ELIMIT && !u, "cell decoder over budget");
                    cell_dec_rc = -77;
                    SA_OK(dec(&u, o.p, o.n, kind, vkind, 1u << 24, NULL) == DYN_OMAP_ECORRUPT && !u, "cell decoder error");
                    cell_dec_rc = 0;
                }
                {
                    out_t bad = { NULL, 0, 0, 0 };
                    dyn_ds_sink sink = { &bad, o_put };
                    bad.fail_after = o.n > 1 ? o.n - 1 : 1;
                    SA_OK(dyn_omap_encode(t, &sink, &codec) == -1, "sink failure");
                    free(bad.p);
                    if (vkind == DYN_OMAP_VAL_CELL)
                        SA_OK(dyn_omap_encode(t, &sink, NULL) == DYN_OMAP_ESHAPE, "cell encode without codec");
                }
                free(copy);
                free(o.p);
                free(m.e);
                dyn_omap_free(t);
            }
        }
    }
    {
        uint8_t bomb[24] = { 0x4F, 1, 0, 1, 0, 0, 0, 0x10 };
        dyn_omap_t* u = NULL;
        uint64_t nanrec = 0x7FF8000000000000ull, negz = 0x8000000000000000ull;
        long calls = cm.calls;
        SA_OK(dec(&u, bomb, sizeof(bomb), 0, 1, UINT64_MAX, NULL) == DYN_OMAP_ECORRUPT && !u, "bomb: 2^28 entries in 16 bytes");
        SA_OK(cm.calls - calls <= 1, "bomb allocates nothing past the struct");
        bomb[7] = 0x20;
        SA_OK(dec(&u, bomb, sizeof(bomb), 0, 1, UINT64_MAX, NULL) == DYN_OMAP_ELIMIT && !u, "count above the limit");
        bomb[4] = 1;
        bomb[7] = 0;
        bomb[3] = 0;
        memcpy(bomb + 8, &nanrec, 8);
        SA_OK(dec(&u, bomb, 16, 0, 0, 1u << 20, NULL) == DYN_OMAP_ECORRUPT && !u, "NaN in a record");
        memcpy(bomb + 8, &negz, 8);
        SA_OK(dec(&u, bomb, 16, 0, 0, 1u << 20, NULL) == DYN_OMAP_ECORRUPT && !u, "-0 in a record");
        bomb[0] = 0x50;
        SA_OK(dec(&u, bomb, 16, 0, 0, 1u << 20, NULL) == DYN_OMAP_ECORRUPT && !u, "bad magic");
        bomb[0] = 0x4F;
        bomb[1] = 2;
        SA_OK(dec(&u, bomb, 16, 0, 0, 1u << 20, NULL) == DYN_OMAP_ECORRUPT && !u, "bad version");
    }
    SA_OK(cm.live == 0 && sa_vals == 0, "codec: leak");
}

typedef struct {
    size_t n;
    uint64_t sum;
} snap_t;

static snap_t snap(const dyn_omap_t* t)
{
    snap_t s = { 0, 1469598103934665603ull };
    dyn_omap_cur c;
    int ok = dyn_omap_seek(t, dyn_omap_k8(NULL), DYN_OMAP_FIRST, &c);
    while (ok) {
        uint8_t v[16];
        dyn_cell_t cell;
        memset(v, 0, sizeof(v));
        dyn_omap_cur_read(t, &c, NULL, v);
        memcpy(&cell, v, sizeof(cell));
        s.sum = (s.sum ^ c.raw) * 1099511628211ull;
        s.sum = (s.sum ^ cell.w[0]) * 1099511628211ull;
        s.n++;
        ok = dyn_omap_cur_step(t, &c, 1);
    }
    SA_OK(s.n == dyn_omap_size(t), "snapshot count");
    return s;
}

enum { OP_PUT, OP_PUT_MANY, OP_BULK, OP_DECODE, OP_NEW };

typedef struct {
    const char* name;
    int op;
    uint32_t base, stride, nbatch;
    uint64_t key;
    int bulked;
} oom_case;

static void oom_one(const oom_case* oc, const dyn_ds_mem* mem)
{
    long k, failed = 0;
    for (k = 1; k < 100000; k++) {
        dyn_omap_opts o = opts_for(DYN_OMAP_U64, DYN_OMAP_VAL_CELL, mem);
        dyn_omap_t *t = NULL, *u = NULL;
        uint32_t i, n = oc->base;
        uint64_t* ks = (uint64_t*)malloc(dyn_sat_mul((size_t)n + oc->nbatch + 1, 8));
        uint8_t* vals = (uint8_t*)calloc((size_t)n + oc->nbatch + 1, 16);
        out_t rec = { NULL, 0, 0, 0 };
        snap_t before, after;
        long vals0;
        int rc = 0, rep = 0;
        uint8_t one[16];
        SA_OK(dyn_omap_new(&t, &o) == 0, "oom base new");
        for (i = 0; i < n; i++) {
            ks[i] = (uint64_t)(i + 1) * oc->stride;
            mkval(DYN_OMAP_VAL_CELL, i, vals + (size_t)i * 16);
        }
        if (oc->bulked || oc->op == OP_BULK) {
            if (oc->op != OP_BULK)
                SA_OK(dyn_omap_bulk_load(t, ks, NULL, vals, n) == 0, "oom base bulk");
        } else {
            for (i = 0; i < n; i++)
                SA_OK(dyn_omap_put(t, dyn_omap_k8(&ks[i]), vals + (size_t)i * 16, NULL, NULL) == 0, "oom base put");
        }
        if (oc->op == OP_DECODE)
            rec = enc(t);
        before = snap(t);
        if (oc->op == OP_PUT_MANY)
            for (i = 0; i < oc->nbatch; i++) {
                ks[i] = i % 7 == 3 ? (uint64_t)(1 + sa_rand() % (n + 1)) * oc->stride : i % 11 == 5 ? oc->key : oc->key + i * 5;
                mkval(DYN_OMAP_VAL_CELL, 100000 + i, vals + (size_t)i * 16);
            }
        if (oc->op == OP_PUT)
            mkval(DYN_OMAP_VAL_CELL, 4242, one);
        vals0 = sa_vals;
        sa_alloc_calls = 0;
        cm.calls = 0;
        if (mem)
            cm.fail_at = k;
        else
            sa_fail_at = k;
        if (oc->op == OP_PUT)
            rc = dyn_omap_put(t, dyn_omap_k8(&oc->key), one, NULL, &rep);
        else if (oc->op == OP_PUT_MANY)
            rc = dyn_omap_put_many(t, ks, NULL, vals, oc->nbatch, NULL);
        else if (oc->op == OP_BULK)
            rc = dyn_omap_bulk_load(t, ks, NULL, vals, n);
        else if (oc->op == OP_DECODE) {
            in_t in = { rec.p, rec.n, 0, 1u << 30 };
            dyn_ds_source src = { &in, i_get, i_left, i_charge };
            rc = dyn_omap_decode(&u, &src, &o, &codec);
        } else
            rc = dyn_omap_new(&u, &o);
        cm.fail_at = 0;
        sa_fail_at = 0;
        if (dyn_omap_check(t) != 0) {
            fprintf(stderr, "  case %s k=%ld rc=%d size=%zu\n", oc->name, k, rc, dyn_omap_size(t));
            SA_OK(0, "oom: check");
        }
        if (rc) {
            failed++;
            SA_OK(rc == DYN_OMAP_ENOMEM, "oom: error code");
            SA_OK(!u, "oom: no object on failure");
            after = snap(t);
            SA_OK(after.n == before.n && after.sum == before.sum, "oom: content unchanged");
            SA_OK(sa_vals == vals0, "oom: cells neither released nor leaked");
        } else if (u) {
            SA_OK(dyn_omap_check(u) == 0, "oom: result check");
        }
        if (rc) {
            if (oc->op == OP_PUT)
                drop_val(DYN_OMAP_VAL_CELL, one);
            if (oc->op == OP_PUT_MANY)
                for (i = 0; i < oc->nbatch; i++)
                    drop_val(DYN_OMAP_VAL_CELL, vals + (size_t)i * 16);
            if (oc->op == OP_BULK)
                for (i = 0; i < n; i++)
                    drop_val(DYN_OMAP_VAL_CELL, vals + (size_t)i * 16);
        }
        dyn_omap_free(u);
        dyn_omap_free(t);
        free(rec.p);
        free(ks);
        free(vals);
        SA_OK(sa_vals == 0, "oom: cells at end");
        SA_OK(cm.live == 0 && sa_live_allocs == 0, "oom: allocations at end");
        if (!rc || sa_fails > 5)
            break;
    }
    SA_OK(k < 100000, "oom: sweep completes");
    printf("  oom %-28s %s: %ld fault points\n", oc->name, mem ? "mem " : "hook", failed);
}

static void oom(void)
{
    static const oom_case cases[] = {
        { "new", OP_NEW, 0, 1, 0, 0, 0 },
        { "put into empty", OP_PUT, 0, 1, 0, 5, 0 },
        { "put grows root 4", OP_PUT, 4, 10, 0, 5, 0 },
        { "put grows root 32", OP_PUT, 32, 10, 0, 5, 0 },
        { "put splits the root leaf", OP_PUT, 63, 10, 0, 5, 0 },
        { "put appends past full leaf", OP_PUT, 63, 10, 0, 100000, 0 },
        { "put splits to height 2", OP_PUT, 4032, 10, 0, 20005, 1 },
        { "append splits to height 2", OP_PUT, 4032, 10, 0, 100000, 1 },
        { "prepend into full tree", OP_PUT, 4032, 10, 0, 0, 1 },
        { "put replaces", OP_PUT, 100, 10, 0, 50, 0 },
        { "put_many into full tree", OP_PUT_MANY, 4032, 10, 300, 20001, 1 },
        { "put_many into empty", OP_PUT_MANY, 0, 10, 300, 20001, 0 },
        { "bulk_load 1", OP_BULK, 1, 3, 0, 0, 0 },
        { "bulk_load 10000", OP_BULK, 10000, 3, 0, 0, 0 },
        { "decode 5000", OP_DECODE, 5000, 3, 0, 0, 1 },
    };
    size_t i;
    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        oom_one(&cases[i], &cm_mem);
        oom_one(&cases[i], NULL);
    }
    {
        dyn_omap_t* t = mk(DYN_OMAP_U64, DYN_OMAP_VAL_NONE);
        uint64_t k;
        long calls;
        for (k = 0; k < 50000; k++)
            dyn_omap_put(t, dyn_omap_k8(&k), NULL, NULL, NULL);
        calls = cm.calls;
        cm.fail_at = calls + 1;
        for (k = 0; k < 50000; k++) {
            uint64_t d = (k * 48271u) % 50000u;
            SA_OK(dyn_omap_del(t, dyn_omap_k8(&d), NULL) == 1, "del under a failing allocator");
            if (d % 997 == 0)
                SA_OK(dyn_omap_check(t) == 0, "del check");
        }
        SA_OK(cm.calls == calls && !dyn_omap_size(t), "del never allocates");
        cm.fail_at = 0;
        dyn_omap_free(t);
    }
}

static size_t lm_live, lm_peak;

static void* lm_malloc(size_t n)
{
    void* p = malloc(n);
    if (p) {
        lm_live += HEAP_SIZE(p);
        if (lm_live > lm_peak)
            lm_peak = lm_live;
    }
    return p;
}

static void lm_free(void* p)
{
    if (p)
        lm_live -= HEAP_SIZE(p);
    free(p);
}

static void* lm_realloc(void* p, size_t n)
{
    size_t old = p ? HEAP_SIZE(p) : 0;
    void* q = realloc(p, n);
    if (q) {
        lm_live += HEAP_SIZE(q);
        lm_live -= old;
        if (lm_live > lm_peak)
            lm_peak = lm_live;
    }
    return q;
}

enum { L_PUT, L_PUTSEQ, L_GET, L_MISS, L_GETMANY, L_REPL, L_SEEK, L_RANK, L_SELECT, L_COUNT, L_ITER, L_RITER, L_PUTMANY,
    L_DELMANY, L_DEL, L_BULK, L_ENC, L_DEC, L_CLEAR, L_N };

static const char* lnames[L_N] = { "put-random", "put-ascending", "get-hit", "get-miss", "get_many", "put-replace",
    "seek-ge", "rank", "select", "count_range", "iterate", "iterate-rev", "put_many", "del_many", "del-random",
    "bulk_load", "encode", "decode", "clear" };

static double best[3][L_N], bytes_per[3], bulk_per;
static volatile uint64_t blackhole;

static void keep(int who, int op, double ns, double ops)
{
    double v = ns / ops;
    if (best[who][op] == 0 || v < best[who][op])
        best[who][op] = v;
}

#define LB 1024u
#define LP (1u << 20)

static uint32_t lperm[LP];

#define LQ() lperm[at++ & (LP - 1u)]

static void load_omap(const double* pool, const double* spool, uint32_t n, uint32_t reps)
{
    double acc[L_N] = { 0 }, t0;
    double* miss = (double*)malloc((size_t)n * 8);
    uint32_t r, i, at = 0;
    uint64_t sink = 0;
    dyn_omap_opts o = opts_for(DYN_OMAP_F64, DYN_OMAP_VAL_CELL, NULL);
    dyn_cell_t* vals = (dyn_cell_t*)calloc((size_t)n + LB, sizeof(dyn_cell_t));
    o.cell_free = NULL;
    for (r = 0; r < reps; r++) {
        const double *ks = pool + (size_t)(r % (LP / n)) * n, *sorted = spool + (size_t)(r % (LP / n)) * n;
        dyn_omap_t *t = NULL, *u = NULL;
        dyn_omap_cur c;
        dyn_cell_t v = { { 1, 2 } }, got;
        size_t before = lm_live;
        out_t rec = { NULL, 0, 0, 0 };
        int ok;
        for (i = 0; i < n; i++)
            miss[i] = ks[LQ()] + 1.0;
        dyn_omap_new(&t, &o);
        t0 = sa_now_ns();
        for (i = 0; i < n; i++)
            dyn_omap_put(t, dyn_omap_k8(&ks[i]), &v, NULL, NULL);
        acc[L_PUT] += sa_now_ns() - t0;
        bytes_per[0] = (double)(lm_live - before) / n;
        t0 = sa_now_ns();
        for (i = 0; i < n; i++) {
            sink += (uint64_t)dyn_omap_get(t, dyn_omap_k8(&ks[LQ()]), &got);
            sink += got.w[0];
        }
        acc[L_GET] += sa_now_ns() - t0;
        t0 = sa_now_ns();
        for (i = 0; i < n; i++)
            sink += (uint64_t)dyn_omap_get(t, dyn_omap_k8(&miss[i]), &got);
        acc[L_MISS] += sa_now_ns() - t0;
        t0 = sa_now_ns();
        for (i = 0; i < n; i += LB) {
            uint32_t g = n - i < LB ? n - i : LB;
            sink += (uint64_t)dyn_omap_get_many(t, ks + i, NULL, g, vals, NULL);
        }
        acc[L_GETMANY] += sa_now_ns() - t0;
        t0 = sa_now_ns();
        for (i = 0; i < n; i++)
            dyn_omap_put(t, dyn_omap_k8(&ks[i]), &v, NULL, NULL);
        acc[L_REPL] += sa_now_ns() - t0;
        t0 = sa_now_ns();
        for (i = 0; i < n; i++)
            sink += (uint64_t)dyn_omap_seek(t, dyn_omap_k8(&miss[i]), DYN_OMAP_GE, &c);
        acc[L_SEEK] += sa_now_ns() - t0;
        t0 = sa_now_ns();
        for (i = 0; i < n; i++)
            sink += dyn_omap_rank(t, dyn_omap_k8(&miss[i]));
        acc[L_RANK] += sa_now_ns() - t0;
        t0 = sa_now_ns();
        for (i = 0; i < n; i++)
            sink += (uint64_t)dyn_omap_select(t, (i * 7919u) % n, &c);
        acc[L_SELECT] += sa_now_ns() - t0;
        t0 = sa_now_ns();
        for (i = 0; i < n; i++)
            sink += dyn_omap_count_range(t, dyn_omap_k8(&ks[i]), dyn_omap_k8(&miss[i]), 0);
        acc[L_COUNT] += sa_now_ns() - t0;
        t0 = sa_now_ns();
        for (ok = dyn_omap_seek(t, dyn_omap_k8(NULL), DYN_OMAP_FIRST, &c); ok; ok = dyn_omap_cur_step(t, &c, 1)) {
            dyn_omap_cur_read(t, &c, NULL, &got);
            sink += c.raw + got.w[0];
        }
        acc[L_ITER] += sa_now_ns() - t0;
        t0 = sa_now_ns();
        for (ok = dyn_omap_seek(t, dyn_omap_k8(NULL), DYN_OMAP_LAST, &c); ok; ok = dyn_omap_cur_step(t, &c, -1)) {
            dyn_omap_cur_read(t, &c, NULL, &got);
            sink += c.raw + got.w[0];
        }
        acc[L_RITER] += sa_now_ns() - t0;
        t0 = sa_now_ns();
        dyn_omap_encode(t, &(dyn_ds_sink){ &rec, o_put }, &codec);
        acc[L_ENC] += sa_now_ns() - t0;
        {
            in_t in = { rec.p, rec.n, 0, UINT64_MAX };
            dyn_ds_source src = { &in, i_get, i_left, i_charge };
            t0 = sa_now_ns();
            sink += (uint64_t)dyn_omap_decode(&u, &src, &o, &codec);
            acc[L_DEC] += sa_now_ns() - t0;
            if (u)
                sa_vals -= (long)dyn_omap_size(u);
        }
        free(rec.p);
        t0 = sa_now_ns();
        dyn_omap_clear(u);
        acc[L_CLEAR] += sa_now_ns() - t0;
        t0 = sa_now_ns();
        for (i = 0; i < n; i++)
            sink += (uint64_t)dyn_omap_del(t, dyn_omap_k8(&ks[(i * 7u) % n]), NULL);
        acc[L_DEL] += sa_now_ns() - t0;
        t0 = sa_now_ns();
        for (i = 0; i < n; i++)
            dyn_omap_put(t, dyn_omap_k8(&sorted[i]), &v, NULL, NULL);
        acc[L_PUTSEQ] += sa_now_ns() - t0;
        dyn_omap_clear(t);
        before = lm_live;
        t0 = sa_now_ns();
        sink += (uint64_t)dyn_omap_bulk_load(t, sorted, NULL, vals, n);
        acc[L_BULK] += sa_now_ns() - t0;
        bulk_per = (double)(lm_live - before) / n;
        dyn_omap_clear(t);
        t0 = sa_now_ns();
        for (i = 0; i < n; i += LB) {
            uint32_t g = n - i < LB ? n - i : LB;
            dyn_omap_put_many(t, ks + i, NULL, vals, g, NULL);
        }
        acc[L_PUTMANY] += sa_now_ns() - t0;
        t0 = sa_now_ns();
        for (i = 0; i < n; i += LB) {
            uint32_t g = n - i < LB ? n - i : LB;
            sink += (uint64_t)dyn_omap_del_many(t, ks + i, NULL, g);
        }
        acc[L_DELMANY] += sa_now_ns() - t0;
        dyn_omap_free(u);
        dyn_omap_free(t);
    }
    for (i = 0; i < L_N; i++)
        keep(0, (int)i, acc[i], (double)n * reps);
    blackhole += sink;
    free(vals);
    free(miss);
}

static void load_btree(const double* pool, const double* spool, uint32_t n, uint32_t reps)
{
    double acc[L_N] = { 0 }, t0;
    double* miss = (double*)malloc((size_t)n * 8);
    uint32_t r, i, at = 0;
    uint64_t sink = 0;
    for (r = 0; r < reps; r++) {
        const double *ks = pool + (size_t)(r % (LP / n)) * n, *sorted = spool + (size_t)(r % (LP / n)) * n;
        size_t before = lm_live;
        dyn_btree_t* t = dyn_btree_new();
        dyn_cell_t v = { { 1, 2 } }, old;
        dyn_btree_iter it;
        const dyn_cell_t* pv;
        double k;
        int rep, ok;
        for (i = 0; i < n; i++)
            miss[i] = ks[LQ()] + 1.0;
        t0 = sa_now_ns();
        for (i = 0; i < n; i++)
            dyn_btree_set(t, ks[i], &v, &old, &rep);
        acc[L_PUT] += sa_now_ns() - t0;
        bytes_per[1] = (double)(lm_live - before) / n;
        t0 = sa_now_ns();
        for (i = 0; i < n; i++) {
            pv = dyn_btree_get(t, ks[LQ()]);
            sink += pv ? pv->w[0] : 0;
        }
        acc[L_GET] += sa_now_ns() - t0;
        t0 = sa_now_ns();
        for (i = 0; i < n; i++)
            sink += dyn_btree_get(t, miss[i]) != NULL;
        acc[L_MISS] += sa_now_ns() - t0;
        t0 = sa_now_ns();
        for (i = 0; i < n; i++)
            dyn_btree_set(t, ks[i], &v, &old, &rep);
        acc[L_REPL] += sa_now_ns() - t0;
        t0 = sa_now_ns();
        for (i = 0; i < n; i++)
            sink += (uint64_t)dyn_btree_ceil(t, miss[i], &k);
        acc[L_SEEK] += sa_now_ns() - t0;
        t0 = sa_now_ns();
        for (ok = dyn_btree_iter_begin(t, &it); ok; ok = dyn_btree_iter_next(&it)) {
            dyn_btree_iter_get(&it, &k, &pv);
            sink += (uint64_t)k + pv->w[0];
        }
        acc[L_ITER] += sa_now_ns() - t0;
        t0 = sa_now_ns();
        for (i = 0; i < n; i++)
            sink += (uint64_t)dyn_btree_del(t, ks[(i * 7u) % n], &old);
        acc[L_DEL] += sa_now_ns() - t0;
        dyn_btree_free(t, NULL, NULL);
        t = dyn_btree_new();
        t0 = sa_now_ns();
        for (i = 0; i < n; i++)
            dyn_btree_set(t, sorted[i], &v, &old, &rep);
        acc[L_PUTSEQ] += sa_now_ns() - t0;
        t0 = sa_now_ns();
        dyn_btree_free(t, NULL, NULL);
        acc[L_CLEAR] += sa_now_ns() - t0;
    }
    for (i = 0; i < L_N; i++)
        if (acc[i] > 0)
            keep(1, (int)i, acc[i], (double)n * reps);
    blackhole += sink;
    free(miss);
}

static void load_cbt(const double* pool, const double* spool, uint32_t n, uint32_t reps)
{
    double acc[L_N] = { 0 }, t0;
    double* miss = (double*)malloc((size_t)n * 8);
    uint32_t r, i, at = 0;
    uint64_t sink = 0;
    dyn_ds_ops kops, vops;
    memset(&kops, 0, sizeof(kops));
    memset(&vops, 0, sizeof(vops));
    kops.size = 8;
    kops.cmp = dyn_ds_cmp_f64;
    vops.size = 16;
    for (r = 0; r < reps; r++) {
        const double *ks = pool + (size_t)(r % (LP / n)) * n, *sorted = spool + (size_t)(r % (LP / n)) * n;
        size_t before = lm_live;
        dyn_cbt_t* t = dyn_cbt_new(&kops, &vops);
        dyn_cell_t v = { { 1, 2 } };
        const void *pk, *dummy;
        void* pv;
        for (i = 0; i < n; i++)
            miss[i] = ks[LQ()] + 1.0;
        t0 = sa_now_ns();
        for (i = 0; i < n; i++)
            dyn_cbt_put(t, &ks[i], &v);
        acc[L_PUT] += sa_now_ns() - t0;
        bytes_per[2] = (double)(lm_live - before) / n;
        t0 = sa_now_ns();
        for (i = 0; i < n; i++) {
            dyn_cell_t* g = (dyn_cell_t*)dyn_cbt_get(t, &ks[LQ()]);
            sink += g ? g->w[0] : 0;
        }
        acc[L_GET] += sa_now_ns() - t0;
        t0 = sa_now_ns();
        for (i = 0; i < n; i++)
            sink += dyn_cbt_get(t, &miss[i]) != NULL;
        acc[L_MISS] += sa_now_ns() - t0;
        t0 = sa_now_ns();
        for (i = 0; i < n; i++)
            dyn_cbt_put(t, &ks[i], &v);
        acc[L_REPL] += sa_now_ns() - t0;
        t0 = sa_now_ns();
        for (i = 0; i < n; i++) {
            pk = dyn_cbt_bound(t, &miss[i], 0);
            sink += pk != NULL;
        }
        acc[L_SEEK] += sa_now_ns() - t0;
        t0 = sa_now_ns();
        for (i = 0; i < n; i++)
            sink += dyn_cbt_rank(t, &miss[i]);
        acc[L_RANK] += sa_now_ns() - t0;
        t0 = sa_now_ns();
        for (i = 0; i < n; i++)
            sink += (uint64_t)dyn_cbt_at(t, (i * 7919u) % n, &dummy, &pv);
        acc[L_SELECT] += sa_now_ns() - t0;
        t0 = sa_now_ns();
        for (i = 0; i < n; i++)
            sink += (uint64_t)dyn_cbt_remove(t, &ks[(i * 7u) % n]);
        acc[L_DEL] += sa_now_ns() - t0;
        t0 = sa_now_ns();
        for (i = 0; i < n; i++)
            dyn_cbt_put(t, &sorted[i], &v);
        acc[L_PUTSEQ] += sa_now_ns() - t0;
        t0 = sa_now_ns();
        dyn_cbt_free(t);
        acc[L_CLEAR] += sa_now_ns() - t0;
    }
    for (i = 0; i < L_N; i++)
        if (acc[i] > 0)
            keep(2, (int)i, acc[i], (double)n * reps);
    blackhole += sink;
    free(miss);
}

static int cmp_d(const void* a, const void* b)
{
    double x = *(const double*)a, y = *(const double*)b;
    return x < y ? -1 : x > y;
}

static void kind_bytes(uint32_t n, const double* pool)
{
    int vkind;
    for (vkind = 0; vkind < 3; vkind += 2) {
        dyn_omap_opts o = opts_for(DYN_OMAP_F64, vkind, NULL);
        dyn_omap_t* t = NULL;
        double v = 1, t0, put, get;
        uint32_t i, r, reps = n >= 100000 ? 1 : 100000 / n;
        size_t before = lm_live;
        double per = 0;
        uint64_t sink = 0;
        put = get = 0;
        for (r = 0; r < reps; r++) {
            const double* ks = pool + (size_t)(r % (LP / n)) * n;
            uint32_t at = r * n;
            dyn_omap_new(&t, &o);
            before = lm_live;
            t0 = sa_now_ns();
            for (i = 0; i < n; i++)
                dyn_omap_put(t, dyn_omap_k8(&ks[i]), &v, NULL, NULL);
            put += sa_now_ns() - t0;
            per = (double)(lm_live - before) / n;
            t0 = sa_now_ns();
            for (i = 0; i < n; i++)
                sink += (uint64_t)dyn_omap_get(t, dyn_omap_k8(&ks[LQ()]), NULL);
            get += sa_now_ns() - t0;
            dyn_omap_free(t);
        }
        blackhole += sink;
        printf("  load %-8s N=%-8u put %.1f ns get %.1f ns bytes/entry %.1f\n", vkind ? "f64map" : "set", n,
            put / reps / n, get / reps / n, per);
    }
}

static void load(void)
{
    size_t s;
    dyn_ds_set_allocator(lm_malloc, lm_realloc, lm_free);
    printf("  load columns: ns per element (omap / ds-btree / ds-cbtree; 0.0 = no such operation), best of 3 interleaved rounds;\n"
           "  load f64 keys, 16-byte cells, fresh keys per round, random query order; bytes are malloc_size of the heap\n");
    for (s = 0; s < sizeof(sa_sizes) / sizeof(sa_sizes[0]); s++) {
        uint32_t n = sa_sizes[s], i, reps = n >= 100000 ? 1 : 200000 / n, round;
        double* ks = (double*)malloc((size_t)LP * 8);
        if (!ks)
            abort();
        double* sorted = (double*)malloc((size_t)LP * 8);
        if (!sorted)
            abort();
        for (i = 0; i < LP; i++) {
            ks[i] = (double)(sa_rand() >> 12) * 2.0;
            lperm[i] = (uint32_t)(sa_rand() % n);
        }
        memcpy(sorted, ks, (size_t)LP * 8);
        for (i = 0; i + n <= LP; i += n) {
            uint32_t j;
            qsort(sorted + i, n, 8, cmp_d);
            for (j = 1; j < n; j++)
                if (sorted[i + j] <= sorted[i + j - 1])
                    sorted[i + j] = nextafter(sorted[i + j - 1], INFINITY);
        }
        memset(best, 0, sizeof(best));
        for (round = 0; round < 3; round++) {
            load_omap(ks, sorted, n, reps);
            load_btree(ks, sorted, n, reps);
            load_cbt(ks, sorted, n, reps);
        }
        printf("  load N=%u\n", n);
        for (i = 0; i < L_N; i++)
            printf("  load   %-14s %9.1f %9.1f %9.1f\n", lnames[i], best[0][i], best[1][i], best[2][i]);
        printf("  load   %-14s %9.1f %9.1f %9.1f\n", "bytes/entry", bytes_per[0], bytes_per[1], bytes_per[2]);
        printf("  load   %-14s %9.1f\n", "bulk bytes", bulk_per);
        kind_bytes(n, ks);
        printf("  load   process peak RSS so far %ld KiB\n", sa_peak_rss_kb());
        free(ks);
        free(sorted);
    }
    {
        uint32_t n = 65536, i, round;
        dyn_omap_opts o = opts_for(DYN_OMAP_U64, DYN_OMAP_VAL_F64, NULL);
        long first = 0;
        for (round = 0; round < 30; round++) {
            dyn_omap_t* t = NULL;
            double v = 1;
            dyn_omap_new(&t, &o);
            for (i = 0; i < n; i++) {
                uint64_t k = sa_rand();
                dyn_omap_put(t, dyn_omap_k8(&k), &v, NULL, NULL);
            }
            for (i = 0; i < n * 4u; i++) {
                uint64_t k = sa_rand() % n;
                if (sa_rand() & 1)
                    dyn_omap_put(t, dyn_omap_k8(&k), &v, NULL, NULL);
                else
                    dyn_omap_del(t, dyn_omap_k8(&k), NULL);
            }
            dyn_omap_free(t);
            if (!round)
                first = sa_peak_rss_kb();
        }
        printf("  load 30 build/churn/drop rounds N=%u: peak RSS after round 1 %ld KiB, after round 30 %ld KiB, live heap %zu\n",
            n, first, sa_peak_rss_kb(), lm_live);
    }
    dyn_ds_set_allocator(sa_malloc, sa_realloc, sa_free);
}

int main(int argc, char** argv)
{
    int kind, vkind;
    sa_hook();
    if (argc > 1 && !strcmp(argv[1], "load")) {
        load();
        return 0;
    }
    for (kind = 0; kind < 3; kind++)
        for (vkind = 0; vkind < 3; vkind++) {
            model_run(kind, vkind, 40, 6000, 16);
            model_run(kind, vkind, 600, 8000, 97);
        }
    for (kind = 0; kind < 3; kind++) {
        model_run(kind, DYN_OMAP_VAL_CELL, 20000, 60000, 2003);
        model_run(kind, DYN_OMAP_VAL_NONE, 200000, 150000, 20011);
    }
    edges();
    fills();
    cursor_live();
    bulk();
    codec_tests();
    oom();
    return sa_finish("ds-omap");
}
