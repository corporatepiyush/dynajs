#include "../core/ds/ds-common.h"
#include "../core/ds/ds-alloc.h"
#include "../core/ds/ds-interner.h"
#include "../core/ds/ds-consistent-hash.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

#define FZ_MAXK 64
#define FZ_KLEN 6
#define FZ_MAXN 16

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

typedef struct {
    char k[FZ_KLEN];
    uint32_t n, w;
} fz_key;

static long fz_calls, fz_fail_at;
static fz_key fz_m[FZ_MAXK];
static uint32_t fz_mn;

static void* fz_malloc(size_t n)
{
    if (fz_fail_at && ++fz_calls == fz_fail_at)
        return NULL;
    return malloc(n);
}

static void* fz_realloc(void* p, size_t n)
{
    if (fz_fail_at && ++fz_calls == fz_fail_at)
        return NULL;
    return realloc(p, n);
}

static void fz_arm(fz_in* in, unsigned sel)
{
    fz_calls = 0;
    fz_fail_at = (sel & 3) == 3 ? 1 + (long)(sel >> 2 & 7) : 0;
    (void)in;
}

static unsigned fz_u8(fz_in* in)
{
    return in->i < in->n ? in->p[in->i++] : 0u;
}

static void fz_die(const char* cls, const char* why)
{
    fprintf(stderr, "fuzz_ds_strs oracle [%s]: %s\n", cls, why);
    abort();
}

static int fz_put(void* ud, const uint8_t* p, size_t n)
{
    fz_buf* b = (fz_buf*)ud;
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

static void fz_key_of(fz_in* in, char* k, uint32_t* n)
{
    static const char al[4] = { 0, 'a', 'b', (char)0xff };
    unsigned b = fz_u8(in), i;
    *n = b % FZ_KLEN;
    for (i = 0; i < *n; i++)
        k[i] = al[(b >> (2 + (i & 3)) ^ i) & 3];
}

static int64_t fz_model_find(const char* k, uint32_t n)
{
    uint32_t i;
    for (i = 0; i < fz_mn; i++)
        if (fz_m[i].n == n && !memcmp(fz_m[i].k, k, n))
            return i;
    return -1;
}

static void fz_in_check(const dyn_interner_t* t, int full)
{
    uint64_t bytes = 0;
    uint32_t i;
    if (t->n != fz_mn)
        fz_die("interner", "count differs from the model");
    if (!full)
        return;
    for (i = 0; i < fz_mn; i++) {
        uint32_t len = 0;
        const char* p = dyn_interner_get(t, i, &len);
        if (!p || len != fz_m[i].n || memcmp(p, fz_m[i].k, len) || p[len])
            fz_die("interner", "string of an id differs");
        if (dyn_interner_intern((dyn_interner_t*)t, fz_m[i].k, fz_m[i].n, 0) != i)
            fz_die("interner", "lookup of a stored string differs");
        bytes += len + 1;
    }
    if (t->a.bytes != bytes)
        fz_die("interner", "arena byte count differs from the stored strings");
}

static void fz_in_roundtrip(const dyn_interner_t* t, unsigned sel)
{
    fz_buf b = { 0 };
    fz_src s;
    dyn_ds_sink k = { &b, fz_put };
    dyn_ds_source src;
    dyn_interner_t u;
    int rc;
    memset(&u, 0, sizeof(u));
    if (dyn_interner_encode(t, &k) < 0)
        fz_die("interner", "encode into a growable sink failed");
    src = fz_source(&s, b.p, b.n, (sel & 4) ? (uint64_t)(sel >> 3) * 16 : UINT64_MAX);
    fz_calls = 0;
    fz_fail_at = (sel & 3) == 3 ? 1 + (long)(sel >> 3 & 7) : 0;
    rc = dyn_interner_decode(&u, &src);
    fz_fail_at = 0;
    if (rc == 0) {
        if (!dyn_interner_equal(t, &u) || s.i != b.n)
            fz_die("interner", "decode(encode(x)) differs from x");
    } else if (u.n || u.a.chunks || u.s || (rc == -3 && !(sel & 4)))
        fz_die("interner", "failed decode left state or called a valid record corrupt");
    dyn_interner_free(&u);
    free(b.p);
}

static void fz_interner_ops(fz_in* in)
{
    dyn_interner_t t;
    unsigned ops = 0;
    memset(&t, 0, sizeof(t));
    fz_mn = 0;
    while (in->i < in->n && ops++ < 64) {
        unsigned op = fz_u8(in), sel = fz_u8(in);
        char k[FZ_KLEN];
        uint32_t kn;
        int64_t id, want;
        fz_key_of(in, k, &kn);
        want = fz_model_find(k, kn);
        switch (op % 8) {
        case 0:
        case 1:
            fz_arm(in, sel);
            id = dyn_interner_intern(&t, k, kn, 1);
            fz_fail_at = 0;
            if (id == DYN_INTERNER_NOMEM) {
                if (want >= 0)
                    fz_die("interner", "a hit reported out of memory");
            } else if (want >= 0 ? id != want : id != (int64_t)fz_mn)
                fz_die("interner", "intern id differs from the model");
            else if (want < 0) {
                if (fz_mn == FZ_MAXK)
                    fz_die("interner", "model overflow");
                memcpy(fz_m[fz_mn].k, k, kn);
                fz_m[fz_mn++].n = kn;
            }
            break;
        case 2:
            if (dyn_interner_intern(&t, k, kn, 0) != (want >= 0 ? want : DYN_INTERNER_NONE))
                fz_die("interner", "lookup differs from the model");
            break;
        case 3: {
            uint8_t buf[3 * FZ_KLEN];
            uint32_t off[4] = { 0 };
            int32_t out[3];
            unsigned j;
            for (j = 0; j < 3; j++) {
                fz_key_of(in, (char*)buf + off[j], &kn);
                off[j + 1] = off[j] + kn;
            }
            dyn_interner_lookup_many(&t, buf, off, 3, out);
            for (j = 0; j < 3; j++) {
                int64_t w = fz_model_find((const char*)buf + off[j], off[j + 1] - off[j]);
                if (out[j] != (int32_t)w)
                    fz_die("interner", "lookup_many differs from the model");
            }
            break;
        }
        case 4:
            fz_in_roundtrip(&t, sel);
            break;
        case 5: {
            dyn_interner_t c;
            memset(&c, 0, sizeof(c));
            fz_arm(in, sel);
            id = dyn_interner_clone(&c, &t);
            fz_fail_at = 0;
            if (id == 0 ? !dyn_interner_equal(&c, &t) : (c.n || c.a.chunks))
                fz_die("interner", "clone differs or a failed clone kept state");
            dyn_interner_free(&c);
            break;
        }
        case 6:
            if (sel & 1) {
                uint32_t g = t.gen;
                dyn_interner_clear(&t);
                fz_mn = 0;
                if (t.gen != g + 1)
                    fz_die("interner", "clear did not move gen");
            } else
                dyn_interner_shrink(&t);
            break;
        default:
            if (sel == 0xA5) {
                uint32_t n = t.n;
                uint64_t b = t.a.bytes;
                t.n = DYN_INTERNER_MAX_IDS;
                id = dyn_interner_intern(&t, "limit-probe", 11, 1);
                t.n = n;
                if (id != DYN_INTERNER_LIMIT || t.a.bytes != b)
                    fz_die("interner", "the id limit is not a clean LIMIT");
            }
            break;
        }
        fz_in_check(&t, (ops & 7) == 0 || op % 8 == 4);
    }
    fz_in_check(&t, 1);
    dyn_interner_free(&t);
}

static int fz_pt_cmp(const void* a, const void* b)
{
    const dyn_chash_pt *x = (const dyn_chash_pt*)a, *y = (const dyn_chash_pt*)b;
    const fz_key *nx = &fz_m[x->node], *ny = &fz_m[y->node];
    uint32_t m = nx->n < ny->n ? nx->n : ny->n;
    int c;
    if (x->h != y->h)
        return x->h < y->h ? -1 : 1;
    c = m ? memcmp(nx->k, ny->k, m) : 0;
    return c ? c : (nx->n > ny->n) - (nx->n < ny->n);
}

static dyn_chash_pt fz_pts[4 * 3 * FZ_MAXN + 1];
static uint32_t fz_pk;
static int fz_rdirty;

static uint32_t fz_model_ring(uint32_t rep, uint64_t seed)
{
    uint32_t i, r, k = 0;
    for (i = 0; i < fz_mn; i++)
        for (r = 0; r < rep * fz_m[i].w; r++) {
            char buf[FZ_KLEN + 16];
            int l;
            memcpy(buf, fz_m[i].k, fz_m[i].n);
            l = snprintf(buf + fz_m[i].n, 16, "#%u", r);
            fz_pts[k].h = dyn_ds_xxh64(buf, fz_m[i].n + (size_t)l, seed);
            fz_pts[k++].node = i;
        }
    qsort(fz_pts, k, sizeof(dyn_chash_pt), fz_pt_cmp);
    return k;
}

static void fz_ch_check(dyn_chash_t* c, fz_in* in, int full)
{
    uint32_t i, k, rep = c->replicas;
    int64_t at;
    if (c->nn != fz_mn)
        fz_die("chash", "node count differs from the model");
    for (i = 0, at = dyn_chash_seq_find(c, 0, 0); i < fz_mn; i++) {
        if (at != (int64_t)i || c->nodes[i].len != fz_m[i].n || memcmp(c->nodes[i].name, fz_m[i].k, fz_m[i].n) || c->nodes[i].weight != fz_m[i].w)
            fz_die("chash", "insertion order or weight differs from the model");
        at = dyn_chash_seq_find(c, c->nodes[i].seq + 1, 0);
    }
    if (at != -1 || (fz_mn && dyn_chash_seq_find(c, UINT32_MAX, 1) != (int64_t)fz_mn - 1))
        fz_die("chash", "seq cursor walks past the model");
    for (i = fz_mn, at = dyn_chash_seq_find(c, UINT32_MAX, 1); i-- > 0;) {
        if (at != (int64_t)i)
            fz_die("chash", "reverse seq cursor differs from the model");
        at = dyn_chash_seq_find(c, c->nodes[i].seq - 1, 1);
    }
    if (at != -1)
        fz_die("chash", "reverse seq cursor walks past the model");
    if (!full && c->nr > 24)
        return;
    if (fz_rdirty) {
        fz_pk = fz_model_ring(rep, c->seed);
        fz_rdirty = 0;
    }
    k = fz_pk;
    if (k != c->nr)
        fz_die("chash", "ring point count differs from the model");
    for (i = 0; i < k; i++)
        if (c->ring[i].h != fz_pts[i].h || c->ring[i].node != fz_pts[i].node)
            fz_die("chash", "ring differs from the brute-force ring");
    for (i = 0; i < 4; i++) {
        char key[FZ_KLEN];
        uint32_t kn, got, lo;
        uint64_t h;
        fz_key_of(in, key, &kn);
        h = dyn_ds_xxh64(key, kn, c->seed);
        dyn_chash_get_many(c, (const uint8_t*)key, (uint32_t[]) { 0, kn }, 1, &got);
        for (lo = 0, at = k; lo < (uint32_t)at;) {
            uint32_t mid = (lo + (uint32_t)at) >> 1;
            if (fz_pts[mid].h < h)
                lo = mid + 1;
            else
                at = mid;
        }
        if (got != (k ? fz_pts[lo == k ? 0 : lo].node : UINT32_MAX))
            fz_die("chash", "get_many owner differs from the brute-force ring");
    }
}

static int fz_ring_same(const dyn_chash_t* a, const dyn_chash_t* b)
{
    uint32_t i;
    if (a->nr != b->nr)
        return 0;
    for (i = 0; i < a->nr; i++)
        if (a->ring[i].h != b->ring[i].h || a->ring[i].node != b->ring[i].node)
            return 0;
    return 1;
}

static void fz_ch_roundtrip(dyn_chash_t* c, unsigned sel)
{
    fz_buf b = { 0 }, b2 = { 0 };
    fz_src s;
    dyn_ds_sink k = { &b, fz_put }, k2 = { &b2, fz_put };
    dyn_ds_source src;
    dyn_chash_t u;
    int rc;
    if (dyn_chash_encode(c, &k) < 0)
        fz_die("chash", "encode into a growable sink failed");
    src = fz_source(&s, b.p, b.n, (sel & 4) ? (uint64_t)(sel >> 3) * 64 : UINT64_MAX);
    fz_calls = 0;
    fz_fail_at = (sel & 3) == 3 ? 1 + (long)(sel >> 3 & 7) : 0;
    rc = dyn_chash_decode(&u, &src);
    fz_fail_at = 0;
    if (rc == 0) {
        if (!dyn_chash_equal(c, &u) || !fz_ring_same(c, &u) || s.i != b.n)
            fz_die("chash", "decode(encode(x)) differs from x");
        if (dyn_chash_encode(&u, &k2) < 0 || b2.n != b.n || memcmp(b2.p, b.p, b.n))
            fz_die("chash", "encode is not stable across a round trip");
    } else if (u.nn || u.ring || (rc == -3 && !(sel & 4)))
        fz_die("chash", "failed decode left state or called a valid record corrupt");
    dyn_chash_free(&u);
    free(b.p);
    free(b2.p);
}

static void fz_chash_ops(fz_in* in, unsigned hdr)
{
    dyn_chash_t c;
    unsigned ops = 0;
    dyn_chash_init(&c, 1 + (hdr >> 2 & 3));
    c.seed = (hdr & 0x10) ? 0x9E3779B97F4A7C15ull * (hdr >> 5) : 0;
    c.jon = (uint8_t)(hdr >> 7 & 1);
    c.jdirty = 1;
    fz_mn = 0;
    fz_rdirty = 1;
    while (in->i < in->n && ops++ < 48) {
        unsigned op = fz_u8(in), sel = fz_u8(in);
        char k[FZ_KLEN];
        uint32_t kn, w = 1 + sel % 3;
        int64_t want;
        int rc;
        fz_key_of(in, k, &kn);
        want = fz_model_find(k, kn);
        switch (op % 6) {
        case 0:
        case 1:
            if (want < 0 && fz_mn == FZ_MAXN)
                break;
            fz_arm(in, sel >> 2);
            rc = dyn_chash_set_node(&c, k, kn, w);
            fz_fail_at = 0;
            if (rc == 0) {
                fz_rdirty = 1;
                if (want >= 0)
                    fz_m[want].w = w;
                else {
                    memcpy(fz_m[fz_mn].k, k, kn);
                    fz_m[fz_mn].n = kn;
                    fz_m[fz_mn++].w = w;
                }
            } else if (rc != -1)
                fz_die("chash", "set_node failed without an allocation failure");
            break;
        case 2:
            fz_arm(in, sel >> 2);
            rc = dyn_chash_remove_node(&c, k, kn);
            fz_fail_at = 0;
            if (rc == 1) {
                if (want < 0)
                    fz_die("chash", "removed a node the model lacks");
                memmove(&fz_m[want], &fz_m[want + 1], sizeof(fz_key) * (fz_mn - (uint32_t)want - 1));
                fz_mn--;
                fz_rdirty = 1;
            } else if (rc == 0 ? want >= 0 : rc != -1)
                fz_die("chash", "remove_node result differs from the model");
            break;
        case 3:
            fz_ch_roundtrip(&c, sel);
            break;
        case 4: {
            dyn_chash_t d;
            fz_arm(in, sel >> 2);
            rc = dyn_chash_clone(&d, &c);
            fz_fail_at = 0;
            if (rc == 0 ? !dyn_chash_equal(&d, &c) || !fz_ring_same(&d, &c) : (d.nn || d.ring != NULL))
                fz_die("chash", "clone differs or a failed clone kept state");
            dyn_chash_free(&d);
            break;
        }
        default:
            if (sel == 0x5A) {
                uint32_t g = c.gen;
                dyn_chash_clear(&c);
                fz_mn = 0;
                fz_rdirty = 1;
                if (c.gen == g || c.nr)
                    fz_die("chash", "clear kept points or gen");
            } else if (sel == 0x3C && c.next_seq < DYN_CHASH_SEQ_MAX - 1)
                c.next_seq = DYN_CHASH_SEQ_MAX - 1;
            break;
        }
        fz_ch_check(&c, in, (ops & 7) == 0);
    }
    fz_ch_check(&c, in, 1);
    dyn_chash_free(&c);
}

static void fz_raw(const uint8_t* p, size_t n, int which)
{
    fz_src s;
    dyn_ds_source src = fz_source(&s, p, n, (uint64_t)1 << 20);
    fz_buf b = { 0 };
    dyn_ds_sink k = { &b, fz_put };
    if (which) {
        dyn_chash_t c;
        if (dyn_chash_decode(&c, &src) == 0) {
            if (c.nr > DYN_CHASH_MAX_POINTS)
                fz_die("chash", "decoded ring past the point cap");
            fz_ch_roundtrip(&c, 0);
            dyn_chash_free(&c);
        } else if (c.nn || c.ring)
            fz_die("chash", "a rejected record left state");
    } else {
        dyn_interner_t t;
        memset(&t, 0, sizeof(t));
        if (dyn_interner_decode(&t, &src) == 0) {
            if (dyn_interner_encode(&t, &k) < 0 || b.n != s.i || memcmp(b.p, p, b.n))
                fz_die("interner", "re-encode differs from the consumed record");
            fz_in_roundtrip(&t, 0);
            dyn_interner_free(&t);
        } else if (t.n || t.a.chunks)
            fz_die("interner", "a rejected record left state");
    }
    free(b.p);
}

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    fz_in in = { data, size, 1 };
    unsigned hdr;
    if (size < 2 || size > 512)
        return 0;
    dyn_ds_set_allocator(fz_malloc, fz_realloc, free);
    fz_fail_at = 0;
    hdr = data[1];
    in.i = 2;
    switch (data[0] & 3) {
    case 0:
        fz_interner_ops(&in);
        break;
    case 1:
        fz_chash_ops(&in, hdr);
        break;
    default:
        fz_raw(data + 2, size - 2, data[0] & 1);
        break;
    }
    dyn_ds_set_allocator(NULL, NULL, NULL);
    return 0;
}
