#include "../core/ds/ds-common.h"
#include "../core/ds/ds-alloc.h"
#include "../core/ds/ds-patricia.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

#define FZ_KB 32
#define FZ_MAXM 640

typedef struct {
    uint8_t k[FZ_KB];
    uint32_t bits;
    uint64_t v;
} fz_ent;

typedef struct {
    const uint8_t* p;
    size_t n, i;
} fz_in;

typedef struct {
    uint8_t* p;
    size_t n, cap;
} fz_buf;

typedef struct {
    const uint8_t* p;
    size_t n, i;
    uint64_t budget;
} fz_src;

static long fz_calls, fz_fail_at, fz_live;
static fz_ent fz_m[FZ_MAXM];
static uint32_t fz_mn;
static long fz_ref;

static int fz_deny(void)
{
    return fz_fail_at && ++fz_calls == fz_fail_at;
}

static void* fz_malloc(size_t n)
{
    void* p;
    if (fz_deny())
        return NULL;
    p = malloc(n);
    fz_live += p != NULL;
    return p;
}

static void* fz_realloc(void* old, size_t n)
{
    int fresh = !old;
    void* p;
    if (fz_deny())
        return NULL;
    p = realloc(old, n);
    fz_live += fresh && p;
    return p;
}

static void fz_release_mem(void* p)
{
    fz_live -= p != NULL;
    free(p);
}

static void fz_arm(unsigned sel)
{
    fz_calls = 0;
    fz_fail_at = (sel & 3) == 3 ? 1 + (long)(sel >> 2 & 7) : 0;
}

static void fz_die(const char* why)
{
    fprintf(stderr, "fuzz_ds_radix oracle: %s\n", why);
    abort();
}

static unsigned fz_u8(fz_in* in)
{
    return in->i < in->n ? in->p[in->i++] : 0u;
}

static int fz_put(void* ud, const uint8_t* p, size_t n)
{
    fz_buf* b = (fz_buf*)ud;
    if (fz_deny())
        return -1;
    if (b->n + n > b->cap) {
        size_t c = b->cap ? b->cap : 256;
        uint8_t* q;
        while (c < b->n + n)
            c *= 2;
        q = (uint8_t*)realloc(b->p, c);
        if (!q)
            return -1;
        b->p = q;
        b->cap = c;
    }
    if (n)
        memcpy(b->p + b->n, p, n);
    b->n += n;
    return 0;
}

static int fz_get(void* ud, uint8_t* p, size_t n)
{
    fz_src* s = (fz_src*)ud;
    if (n > s->n - s->i)
        return -1;
    if (n)
        memcpy(p, s->p + s->i, n);
    s->i += n;
    return 0;
}

static size_t fz_left(void* ud)
{
    fz_src* s = (fz_src*)ud;
    return s->n - s->i;
}

static int fz_charge(void* ud, uint64_t n)
{
    fz_src* s = (fz_src*)ud;
    if (n > s->budget)
        return -1;
    s->budget -= n;
    return 0;
}

static dyn_ds_source fz_source(fz_src* s, const uint8_t* p, size_t n, uint64_t budget)
{
    dyn_ds_source r = { s, fz_get, fz_left, fz_charge };
    s->p = p;
    s->n = n;
    s->i = 0;
    s->budget = budget;
    return r;
}

static void fz_copy_ref(void* dst, const void* src, void* ud)
{
    (void)ud;
    memcpy(dst, src, 8);
    fz_ref++;
}

static void fz_drop_ref(void* e, void* ud)
{
    (void)e;
    (void)ud;
    fz_ref--;
}

static int fz_bit(const uint8_t* k, uint32_t i)
{
    return k[i >> 3] >> (7 - (i & 7)) & 1;
}

static uint32_t fz_common_bits(const uint8_t* a, uint32_t ab, const uint8_t* b, uint32_t bb)
{
    uint32_t i = 0, lim = ab < bb ? ab : bb;
    while (i + 8 <= lim && a[i >> 3] == b[i >> 3])
        i += 8;
    while (i < lim && fz_bit(a, i) == fz_bit(b, i))
        i++;
    return i;
}

static int fz_cmp(const uint8_t* a, uint32_t ab, const uint8_t* b, uint32_t bb)
{
    uint32_t c = fz_common_bits(a, ab, b, bb);
    if (c < ab && c < bb)
        return fz_bit(a, c) - fz_bit(b, c);
    return ab < bb ? -1 : ab > bb;
}

static uint32_t fz_lower(const uint8_t* k, uint32_t bits, int* found)
{
    uint32_t lo = 0, hi = fz_mn;
    *found = 0;
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        int c = fz_cmp(fz_m[mid].k, fz_m[mid].bits, k, bits);
        if (!c) {
            *found = 1;
            return mid;
        }
        if (c < 0)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo;
}

static void fz_mput(const uint8_t* k, uint32_t bits, uint64_t v)
{
    int found;
    uint32_t at = fz_lower(k, bits, &found);
    if (!found) {
        if (fz_mn == FZ_MAXM)
            fz_die("model overflow");
        memmove(&fz_m[at + 1], &fz_m[at], sizeof(fz_ent) * (fz_mn - at));
        memset(&fz_m[at], 0, sizeof(fz_ent));
        memcpy(fz_m[at].k, k, (bits + 7) / 8);
        fz_m[at].bits = bits;
        fz_mn++;
    }
    fz_m[at].v = v;
}

static void fz_comb_key(uint8_t* k, uint32_t* bits, uint32_t p, unsigned shape)
{
    memset(k, 0, FZ_KB);
    if (shape & 1) {
        *bits = p;
    } else {
        k[p >> 3] = (uint8_t)(0x80 >> (p & 7));
        *bits = p + 1;
    }
}

static void fz_key_of(fz_in* in, uint8_t* k, uint32_t* bits)
{
    static const uint8_t al[4] = { 0, 'a', 'b', 0xff };
    unsigned a = fz_u8(in), b = fz_u8(in), i, n;
    memset(k, 0, FZ_KB);
    switch (a >> 6) {
    case 0:
        n = (a & 7) % 5;
        for (i = 0; i < n; i++)
            k[i] = al[(b >> (2 * i)) & 3];
        *bits = n * 8;
        break;
    case 1:
        *bits = (a & 63) % 25;
        k[0] = (uint8_t)b;
        k[1] = (uint8_t)(b * 37);
        k[2] = (uint8_t)(a * 11);
        if (*bits < 24)
            k[*bits >> 3] &= (uint8_t)(0xFF00 >> (*bits & 7));
        for (i = (*bits + 7) / 8; i < 3; i++)
            k[i] = 0;
        break;
    case 2:
        fz_comb_key(k, bits, b % 200, a);
        if ((a & 62) == 62) {
            k[29] = (uint8_t)b;
            *bits = 240;
        }
        break;
    default:
        n = 18 + (a & 7);
        for (i = 0; i < n; i++)
            k[i] = (uint8_t)"shared/prefix/keys/in/the/radix"[i];
        k[n - 1] = al[b & 3];
        k[16] = al[(b >> 2) & 3];
        if (b & 0x80)
            k[n - 2] = (uint8_t)(b >> 4);
        *bits = n * 8;
        break;
    }
}

typedef struct {
    uint32_t i, end, stop;
    int values;
} fz_walk_t;

static int fz_visit(const uint8_t* key, uint32_t bits, void* val, void* ud)
{
    fz_walk_t* w = (fz_walk_t*)ud;
    uint64_t v = 0;
    if (w->i >= w->end || fz_m[w->i].bits != bits || memcmp(fz_m[w->i].k, key, (bits + 7) / 8))
        fz_die("walk order or key differs from the model");
    if (w->values) {
        memcpy(&v, val, 8);
        if (v != fz_m[w->i].v)
            fz_die("walk value differs");
    }
    w->i++;
    return w->stop && !--w->stop ? 7 : 0;
}

static uint32_t fz_prefix_count(const uint8_t* pre, uint32_t pbits)
{
    uint32_t i, n = 0;
    for (i = 0; i < fz_mn; i++)
        n += fz_m[i].bits >= pbits && fz_common_bits(fz_m[i].k, fz_m[i].bits, pre, pbits) == pbits;
    return n;
}

static void fz_walk_check(const dyn_patricia_t* t, const uint8_t* pre, uint32_t pbits, uint32_t stop, int values)
{
    fz_walk_t w;
    uint32_t lo, hi;
    int found, rc;
    lo = fz_lower(pre, pbits, &found);
    for (hi = lo; hi < fz_mn && fz_m[hi].bits >= pbits && fz_common_bits(fz_m[hi].k, fz_m[hi].bits, pre, pbits) == pbits; hi++)
        ;
    w.i = lo;
    w.end = hi;
    w.stop = stop;
    w.values = values;
    rc = dyn_patricia_walk(t, pre, pbits, fz_visit, &w);
    if (stop && stop <= hi - lo) {
        if (rc != 7 || w.i != lo + stop)
            fz_die("walk did not stop where asked");
    } else if (rc || w.i != hi)
        fz_die("walk visited the wrong count");
    if (dyn_patricia_count_prefix(t, pre, pbits) != hi - lo)
        fz_die("count_prefix differs from the model");
}

static void fz_full_check(const dyn_patricia_t* t, int values)
{
    if (dyn_patricia_size(t) != fz_mn)
        fz_die("size differs from the model");
    fz_walk_check(t, (const uint8_t*)"", 0, 0, values);
    if (dyn_patricia_check(t) != 0)
        fz_die("check() found a broken invariant");
}

static void fz_point(const dyn_patricia_t* t, const uint8_t* k, uint32_t bits, int values)
{
    int found;
    uint32_t at = fz_lower(k, bits, &found), i, m = 0, best = UINT32_MAX;
    void* got = dyn_patricia_get(t, k, bits);
    uint64_t v;
    if ((got != NULL) != found)
        fz_die("get presence differs");
    if (got && values && (memcpy(&v, got, 8), v != fz_m[at].v))
        fz_die("get value differs");
    for (i = 0; i < fz_mn; i++)
        if (fz_m[i].bits <= bits && fz_common_bits(fz_m[i].k, fz_m[i].bits, k, bits) == fz_m[i].bits && (best == UINT32_MAX || fz_m[i].bits > fz_m[best].bits))
            best = i;
    got = dyn_patricia_longest_prefix(t, k, bits, &m);
    if ((got != NULL) != (best != UINT32_MAX) || (got && m != fz_m[best].bits))
        fz_die("longest_prefix differs");
    if (got && values && (memcpy(&v, got, 8), v != fz_m[best].v))
        fz_die("longest_prefix value differs");
}

static dyn_patricia_t* fz_new(const dyn_ds_ops* ops, int counted);

static void fz_roundtrip(const dyn_patricia_t* t, const dyn_ds_ops* ops, unsigned sel, int values)
{
    fz_buf b = { 0 }, b2 = { 0 };
    dyn_ds_sink k = { &b, fz_put }, k2 = { &b2, fz_put };
    fz_src s;
    dyn_ds_source src;
    dyn_patricia_t* u;
    int rc;
    fz_arm(sel);
    rc = dyn_patricia_encode(t, &k, values);
    fz_fail_at = 0;
    if (rc) {
        if (rc != -1 || (sel & 3) != 3)
            fz_die("encode failed without a sink failure");
        free(b.p);
        return;
    }
    u = fz_new(ops, sel >> 7);
    if (!u)
        fz_die("new");
    src = fz_source(&s, b.p, b.n, (sel & 4) ? (uint64_t)(sel >> 3) * 64 : UINT64_MAX);
    fz_arm(sel >> 1);
    rc = dyn_patricia_decode(u, &src, values);
    fz_fail_at = 0;
    if (!rc) {
        if (s.i != b.n || dyn_patricia_size(u) != fz_mn || (values && !dyn_patricia_equal(t, u)) || dyn_patricia_check(u))
            fz_die("decode(encode(x)) differs from x");
        if (dyn_patricia_encode(u, &k2, values) || b2.n != b.n || memcmp(b2.p, b.p, b.n))
            fz_die("encode is not stable across a round trip");
    } else if (dyn_patricia_size(u) || dyn_patricia_check(u) || (rc != -1 && !(rc == -3 && (sel & 4))))
        fz_die("failed decode left state or called a valid record corrupt");
    dyn_patricia_free(u);
    free(b.p);
    free(b2.p);
}

static dyn_patricia_t* fz_new(const dyn_ds_ops* ops, int counted)
{
    return counted ? dyn_patricia_new_counted(ops) : dyn_patricia_new(ops);
}

static void fz_ops(fz_in* in, unsigned mode, int counted)
{
    dyn_ds_ops ops;
    dyn_patricia_t* t;
    dyn_patricia_cursor cur;
    unsigned count = 0, bulk = 0;
    int values = mode != 0, pod = mode == 1;
    memset(&ops, 0, sizeof(ops));
    memset(&cur, 0, sizeof(cur));
    ops.size = values ? 8 : 0;
    if (mode == 2) {
        ops.copy = fz_copy_ref;
        ops.release = fz_drop_ref;
    }
    fz_mn = 0;
    fz_ref = 0;
    t = fz_new(&ops, counted);
    if (!t)
        fz_die("new");
    while (in->i < in->n && count++ < 24) {
        unsigned op = fz_u8(in), sel = fz_u8(in);
        uint8_t k[FZ_KB];
        uint32_t bits;
        uint64_t v = (uint64_t)count << 8 | sel;
        int found, rc;
        fz_key_of(in, k, &bits);
        fz_lower(k, bits, &found);
        switch (op % 12) {
        case 0:
        case 1:
            if (fz_mn == FZ_MAXM)
                break;
            fz_arm(sel);
            rc = op % 12 ? dyn_patricia_put_cursor(t, &cur, k, bits, &v) : dyn_patricia_put(t, k, bits, &v);
            fz_fail_at = 0;
            if (rc >= 0) {
                if (rc != !found)
                    fz_die("put result differs");
                fz_mput(k, bits, v);
            } else if (rc != -1 || (sel & 3) != 3)
                fz_die("put failed without an allocation failure");
            break;
        case 2: {
            uint32_t at = fz_lower(k, bits, &found);
            rc = dyn_patricia_remove(t, k, bits);
            if (rc != found)
                fz_die("remove result differs");
            if (found) {
                memmove(&fz_m[at], &fz_m[at + 1], sizeof(fz_ent) * (fz_mn - at - 1));
                fz_mn--;
            }
            break;
        }
        case 3:
            fz_point(t, k, bits, values);
            if (dyn_patricia_has_prefix(t, k, bits) != (fz_prefix_count(k, bits) != 0))
                fz_die("has_prefix differs");
            break;
        case 4: {
            uint32_t pbits = sel % (bits + 1);
            uint8_t pre[FZ_KB];
            memcpy(pre, k, FZ_KB);
            if (pbits & 7)
                pre[pbits >> 3] &= (uint8_t)(0xFF00 >> (pbits & 7));
            fz_walk_check(t, pre, pbits, op >> 4, values);
            break;
        }
        case 5: {
            dyn_patricia_t* c;
            fz_arm(sel);
            c = dyn_patricia_clone(t);
            fz_fail_at = 0;
            if (c) {
                fz_full_check(c, values);
                if (!dyn_patricia_equal(t, c) || !dyn_patricia_equal(c, t))
                    fz_die("clone is not equal");
                if (fz_mn && dyn_patricia_remove(c, fz_m[sel % fz_mn].k, fz_m[sel % fz_mn].bits) != 1)
                    fz_die("clone lost a key");
                if (fz_mn && (dyn_patricia_equal(t, c) || dyn_patricia_equal(c, t)))
                    fz_die("equal ignores a missing key");
                dyn_patricia_free(c);
            } else if ((sel & 3) != 3)
                fz_die("clone failed without an allocation failure");
            break;
        }
        case 6:
            fz_roundtrip(t, &ops, sel, pod);
            break;
        case 7: {
            uint32_t i, m = sel >= 0xf0 ? 66 + (sel & 15) : 1 + sel % 6, shape = op >> 4;
            if (bulk++) {
                fz_point(t, k, bits, values);
                break;
            }
            for (i = 0; i < m && fz_mn < FZ_MAXM; i++) {
                fz_comb_key(k, &bits, i, shape);
                rc = shape & 2 ? dyn_patricia_put_cursor(t, &cur, k, bits, &v) : dyn_patricia_put(t, k, bits, &v);
                if (rc < 0)
                    fz_die("comb put failed");
                fz_mput(k, bits, v);
            }
            fz_comb_key(k, &bits, m, shape);
            k[27] = (uint8_t)sel;
            fz_point(t, k, 240, values);
            break;
        }
        case 8:
            if (sel == 0x5A) {
                dyn_patricia_clear(t);
                fz_mn = 0;
            } else if (values && found) {
                rc = dyn_patricia_put(t, k, bits, dyn_patricia_get(t, k, bits));
                if (rc != 0)
                    fz_die("self put");
            }
            break;
        case 9:
            fz_arm(sel);
            rc = dyn_patricia_check(t);
            fz_fail_at = 0;
            if (rc != 0 && !(rc == -1 && (sel & 3) == 3))
                fz_die("check() found a broken invariant");
            break;
        default:
            fz_point(t, k, bits, values);
            break;
        }
        if (dyn_patricia_size(t) != fz_mn)
            fz_die("size differs from the model");
        if (count == 12)
            fz_full_check(t, values);
    }
    fz_full_check(t, values);
    dyn_patricia_free(t);
    dyn_patricia_cursor_free(&cur);
    if (fz_ref != 0)
        fz_die("value references do not balance");
}

static void fz_raw(const uint8_t* p, size_t n, int values)
{
    dyn_ds_ops ops;
    fz_src s;
    dyn_ds_source src = fz_source(&s, p, n, (uint64_t)1 << 20);
    fz_buf b = { 0 };
    dyn_ds_sink k = { &b, fz_put };
    dyn_patricia_t* t;
    int rc;
    memset(&ops, 0, sizeof(ops));
    ops.size = values ? 8 : 0;
    t = dyn_patricia_new(&ops);
    if (!t)
        fz_die("new");
    rc = dyn_patricia_decode(t, &src, values);
    if (dyn_patricia_check(t))
        fz_die("decoded trie is broken");
    if (!rc) {
        if (dyn_patricia_encode(t, &k, values) || b.n != s.i || memcmp(b.p, p, b.n))
            fz_die("re-encode differs from the consumed record");
    } else if (rc != -3 || dyn_patricia_size(t))
        fz_die("a rejected record left state");
    dyn_patricia_free(t);
    free(b.p);
}

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    fz_in in = { data, size, 1 };
    if (size < 2 || size > 512)
        return 0;
    dyn_ds_set_allocator(fz_malloc, fz_realloc, fz_release_mem);
    fz_fail_at = 0;
    fz_live = 0;
    if ((data[0] & 3) == 3)
        fz_raw(data + 1, size - 1, data[0] >> 2 & 1);
    else
        fz_ops(&in, data[0] & 3, data[0] >> 2 & 1);
    if (fz_live)
        fz_die("allocations leaked");
    dyn_ds_set_allocator(NULL, NULL, NULL);
    return 0;
}
