#include "core/dyn-kv.h"
#include "core/kv/kv-cache.h"
#include "core/kv/kv-man.h"

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

static void fs_die(int line)
{
    fprintf(stderr, "fuzz_kv_store: oracle failed at line %d\n", line);
    abort();
}

#define FS(c)                 \
    do {                      \
        if (!(c))             \
            fs_die(__LINE__); \
    } while (0)

typedef struct {
    const uint8_t* p;
    size_t n, at;
} fz_t;

static unsigned fz_u8(fz_t* z)
{
    return z->at < z->n ? z->p[z->at++] : 0u;
}

/* An in-memory directory: every write is durable. */
typedef struct {
    char name[40];
    uint8_t* p;
    size_t len, cap;
    int used, gone, locked, refs;
} mf_t;

#define MF_FILES 256

typedef struct {
    mf_t f[MF_FILES];
    kv_env_t env;
} md_t;

static mf_t* md_find(md_t* d, const char* path)
{
    int i;
    for (i = 0; i < MF_FILES; i++)
        if (d->f[i].used && !d->f[i].gone && !strcmp(d->f[i].name, path))
            return &d->f[i];
    return NULL;
}

static void* md_open(void* ud, const char* path)
{
    md_t* d = (md_t*)ud;
    mf_t* f = md_find(d, path);
    int i;
    for (i = 0; !f && i < MF_FILES; i++)
        if (!d->f[i].used || (d->f[i].gone && !d->f[i].locked && !d->f[i].refs)) {
            f = &d->f[i];
            f->used = 1;
            f->gone = 0;
            f->len = 0;
            snprintf(f->name, sizeof f->name, "%s", path);
        }
    FS(f != NULL && !f->locked);
    f->locked = 1;
    f->refs++;
    return f;
}

static void* md_open_read(void* ud, const char* path)
{
    mf_t* f = md_find((md_t*)ud, path);
    if (!f)
        errno = ENOENT;
    else
        f->refs++;
    return f;
}

static int md_size(void* ud, void* h, uint64_t* out)
{
    (void)ud;
    *out = ((mf_t*)h)->len;
    return 0;
}

static ptrdiff_t md_pread(void* ud, void* h, void* buf, size_t n, uint64_t off)
{
    mf_t* f = (mf_t*)h;
    (void)ud;
    if (off >= f->len)
        return 0;
    if (n > f->len - off)
        n = f->len - (size_t)off;
    memcpy(buf, f->p + off, n);
    return (ptrdiff_t)n;
}

static void md_resize(mf_t* f, size_t len)
{
    if (len > f->cap) {
        size_t cap = len + len + 64;
        uint8_t* p = (uint8_t*)realloc(f->p, cap);
        FS(p != NULL);
        f->p = p;
        f->cap = cap;
    }
    if (len > f->len)
        memset(f->p + f->len, 0, len - f->len);
    f->len = len;
}

static ptrdiff_t md_pwrite(void* ud, void* h, const void* buf, size_t n, uint64_t off)
{
    mf_t* f = (mf_t*)h;
    (void)ud;
    if ((size_t)off + n > f->len)
        md_resize(f, (size_t)off + n);
    if (n)
        memcpy(f->p + off, buf, n);
    return (ptrdiff_t)n;
}

static int md_sync(void* ud, void* h)
{
    (void)ud;
    (void)h;
    return 0;
}

static int md_truncate(void* ud, void* h, uint64_t len)
{
    (void)ud;
    md_resize((mf_t*)h, (size_t)len);
    return 0;
}

static void md_close(void* ud, void* h)
{
    mf_t* f = (mf_t*)h;
    (void)ud;
    FS(f->refs > 0);
    f->refs--;
    f->locked = 0;
}

static int md_sync_dir(void* ud, const char* path)
{
    (void)ud;
    (void)path;
    return 0;
}

static int md_remove(void* ud, const char* path)
{
    mf_t* f = md_find((md_t*)ud, path);
    if (!f) {
        errno = ENOENT;
        return -1;
    }
    f->gone = 1;
    return 0;
}

static int md_rename(void* ud, const char* from, const char* to)
{
    md_t* d = (md_t*)ud;
    mf_t *f = md_find(d, from), *old = md_find(d, to);
    if (!f) {
        errno = ENOENT;
        return -1;
    }
    if (old)
        old->gone = 1;
    snprintf(f->name, sizeof f->name, "%s", to);
    return 0;
}

static int md_live(const md_t* d)
{
    int i, n = 0;
    for (i = 0; i < MF_FILES; i++)
        n += d->f[i].used && !d->f[i].gone;
    return n;
}

static void md_init(md_t* d)
{
    static const kv_env_t proto = { NULL, md_open, md_size, md_pread, md_pwrite, md_sync, md_truncate, md_close,
        md_sync_dir, md_open_read, md_remove, md_rename };
    memset(d, 0, sizeof *d);
    d->env = proto;
    d->env.ud = d;
}

static void md_free(md_t* d)
{
    int i;
    for (i = 0; i < MF_FILES; i++)
        free(d->f[i].p);
}

/* Mode 0 and 1: manifest edits against an independent reading of the format. */
#define REF_TABS 64
#define REF_LEVELS 7

typedef struct {
    uint64_t num, entries, bytes, seq;
    int level, nlo, nhi;
    uint8_t lo[4], hi[4];
} rtab_t;

typedef struct {
    rtab_t t[REF_TABS], gone[REF_TABS];
    uint64_t log[2], last_log, retired, next, seq, pend, npend, dead[REF_TABS];
    int ntab, ngone, nlog, ndead;
} ref_t;

static uint64_t ref_le(const uint8_t* p, int n)
{
    uint64_t v = 0;
    int i;
    for (i = n - 1; i >= 0; i--)
        v = v << 8 | p[i];
    return v;
}

static int ref_cmp(const uint8_t* a, int an, const uint8_t* b, int bn)
{
    int i;
    for (i = 0; i < an && i < bn; i++)
        if (a[i] != b[i])
            return a[i] < b[i] ? -1 : 1;
    return an < bn ? -1 : an > bn;
}

static int ref_find(const ref_t* r, uint64_t num)
{
    int i;
    for (i = 0; i < r->ntab; i++)
        if (r->t[i].num == num)
            return i;
    return -1;
}

/* Level 0 is kept in the order added; a deeper level may not overlap itself. */
static int ref_fits(const ref_t* r, const rtab_t* t)
{
    int i;
    for (i = 0; i < r->ntab; i++) {
        const rtab_t* o = &r->t[i];
        if (o->level != t->level)
            continue;
        if (!t->level && o->seq >= t->seq)
            return 0;
        if (t->level && ref_cmp(t->lo, t->nlo, o->hi, o->nhi) <= 0 && ref_cmp(t->hi, t->nhi, o->lo, o->nlo) >= 0)
            return 0;
    }
    return 1;
}

static int ref_table(ref_t* r, uint64_t num, const uint8_t* v, size_t vlen, int snap)
{
    rtab_t t;
    int i;
    memset(&t, 0, sizeof t);
    if (vlen < 29 || v[0] >= REF_LEVELS)
        return 0;
    t.num = num;
    t.level = v[0];
    t.entries = ref_le(v + 1, 8);
    t.bytes = ref_le(v + 9, 8);
    t.seq = ref_le(v + 17, 8);
    t.nlo = (int)ref_le(v + 25, 2);
    t.nhi = (int)ref_le(v + 27, 2);
    if (vlen != 29u + (size_t)t.nlo + (size_t)t.nhi || !t.entries || !t.bytes || !t.seq || t.seq > (uint64_t)1 << 62)
        return 0;
    /* The harness never writes a key longer than 4 bytes; a longer one is a bent length that matched. */
    if (t.nlo > 4 || t.nhi > 4)
        return -1;
    memcpy(t.lo, v + 29, (size_t)t.nlo);
    memcpy(t.hi, v + 29 + t.nlo, (size_t)t.nhi);
    if (ref_cmp(t.lo, t.nlo, t.hi, t.nhi) > 0 || ref_find(r, num) >= 0)
        return 0;
    for (i = 0; !snap && i < r->ngone; i++) {
        const rtab_t* g = &r->gone[i];
        if (g->num != num)
            continue;
        if (t.level != g->level + 1 || t.entries != g->entries || t.bytes != g->bytes || t.seq != g->seq ||
            ref_cmp(t.lo, t.nlo, g->lo, g->nlo) || ref_cmp(t.hi, t.nhi, g->hi, g->nhi) || !ref_fits(r, &t))
            return 0;
        r->gone[i] = r->gone[--r->ngone];
        r->t[r->ntab++] = t;
        return 1;
    }
    if (snap) {
        if (num >= r->next || t.seq > r->seq)
            return 0;
    } else if (!t.level) {
        if (r->nlog != 2 || r->log[0] != num || t.seq <= r->seq)
            return 0;
    } else if (num < r->pend || num >= r->pend + r->npend || t.seq > r->seq) {
        return 0;
    }
    if (!ref_fits(r, &t))
        return 0;
    if (r->ntab >= REF_TABS)
        return -1;
    r->t[r->ntab++] = t;
    if (!snap && !t.level)
        r->seq = t.seq;
    return 1;
}

/* 1 taken, 0 refused, -1 beyond what the model holds. */
static int ref_op(ref_t* r, const kv_op_t* op, int first, int* snap)
{
    uint64_t num, top = (uint64_t)1 << 62;
    int put = op->type == KV_OP_PUT, at;
    if (op->klen != 9)
        return 0;
    num = ref_le(op->key + 1, 8);
    if (num < 1 || num > top + 1 || (num > top && op->key[0] != 'S'))
        return 0;
    if (op->key[0] == 'S') {
        if (!put || op->vlen != 8 || !first || r->next || r->seq || ref_le(op->val, 8) > top)
            return 0;
        r->next = num;
        r->seq = ref_le(op->val, 8);
        *snap = 1;
        return 1;
    }
    if (op->key[0] == 't') {
        if (put)
            return ref_table(r, num, op->val, op->vlen, *snap);
        at = ref_find(r, num);
        if (*snap || at < 0)
            return 0;
        if (r->ngone >= REF_TABS)
            return -1;
        r->gone[r->ngone++] = r->t[at];
        memmove(r->t + at, r->t + at + 1, (size_t)(r->ntab - at - 1) * sizeof *r->t);
        r->ntab--;
        return 1;
    }
    if (op->key[0] == 'p') {
        uint64_t n;
        if (!put) {
            if (*snap || op->vlen || !r->npend || num != r->pend)
                return 0;
            r->pend = r->npend = 0;
            return 1;
        }
        if (op->vlen != 8 || r->npend)
            return 0;
        n = ref_le(op->val, 8);
        if (!n || n > 65536 || num + n > top + 1 || (*snap ? num + n > r->next : num != r->next))
            return 0;
        r->pend = num;
        r->npend = n;
        if (!*snap)
            r->next = num + n;
        return 1;
    }
    if (op->key[0] != 'l' || op->vlen)
        return 0;
    if (put) {
        if (r->nlog >= 2 || num <= r->last_log || (*snap ? num >= r->next : num < r->next))
            return 0;
        r->log[r->nlog++] = num;
        r->last_log = num;
        if (!*snap)
            r->next = num + 1;
        return 1;
    }
    if (*snap || r->nlog != 2 || r->log[0] != num)
        return 0;
    r->log[0] = r->log[1];
    r->nlog = 1;
    r->retired = num;
    return 1;
}

static int ref_batch(ref_t* r, const kv_batch_t* b)
{
    kv_op_t op;
    size_t at = 0;
    int first = 1, snap = 0, ok = 1, i;
    while (ok == 1 && kv_batch_next(b->p, b->len, &at, &op) > 0) {
        ok = ref_op(r, &op, first, &snap);
        first = 0;
    }
    if (ok == 1 && r->ngone) {
        r->ndead = r->ngone;
        for (i = 0; i < r->ngone; i++)
            r->dead[i] = r->gone[i].num;
    }
    r->ngone = 0;
    return ok;
}

static void ref_same(const ref_t* r, const kv_ver_t* v)
{
    uint32_t l, i, total = 0;
    int k;
    FS(r->nlog == (int)v->nlog && r->last_log == v->last_log && r->retired == v->retired && r->next == v->next &&
        r->seq == v->seq && r->pend == v->pend && r->npend == v->npend && r->ndead == (int)v->ndead);
    for (k = 0; k < r->nlog; k++)
        FS(r->log[k] == v->log[k]);
    for (k = 0; k < r->ndead; k++) {
        int found = 0;
        for (i = 0; i < v->ndead; i++)
            found |= v->dead[i] == r->dead[k];
        FS(found);
    }
    for (l = 0; l < KV_LEVELS; l++) {
        const kv_list_t* list = &v->lvl[l];
        for (i = 0; i < list->n; i++, total++) {
            const kv_tab_t* t = &list->tab[i];
            int at = ref_find(r, t->num);
            const rtab_t* m;
            FS(at >= 0);
            m = &r->t[at];
            FS(m->level == (int)l && t->level == l && !t->fresh && !t->t);
            FS(m->entries == t->entries && m->bytes == t->bytes && m->seq == t->max_seq);
            FS(!ref_cmp(t->key, t->lo, m->lo, m->nlo) && !ref_cmp(t->key + t->lo, t->hi, m->hi, m->nhi));
            if (i && l)
                FS(ref_cmp(list->tab[i - 1].key + list->tab[i - 1].lo, list->tab[i - 1].hi, t->key, t->lo) < 0);
            if (i && !l)
                FS(list->tab[i - 1].max_seq < t->max_seq);
        }
    }
    FS((int)total == r->ntab);
}

static void put_le(uint8_t* p, uint64_t v, int n)
{
    int i;
    for (i = 0; i < n; i++)
        p[i] = (uint8_t)(v >> (8 * i));
}

typedef struct {
    int put;
    uint8_t key[12], val[48];
    size_t klen, vlen;
} gop_t;

static gop_t* gop(gop_t* o, int* n, char kind, uint64_t num, int put)
{
    gop_t* g = &o[(*n)++];
    memset(g, 0, sizeof *g);
    g->put = put;
    g->key[0] = (uint8_t)kind;
    put_le(g->key + 1, num, 8);
    g->klen = 9;
    return g;
}

static void gtab(gop_t* g, int level, uint64_t entries, uint64_t bytes, uint64_t seq, const uint8_t* lo, int nlo,
    const uint8_t* hi, int nhi)
{
    g->val[0] = (uint8_t)level;
    put_le(g->val + 1, entries, 8);
    put_le(g->val + 9, bytes, 8);
    put_le(g->val + 17, seq, 8);
    put_le(g->val + 25, (uint64_t)nlo, 2);
    put_le(g->val + 27, (uint64_t)nhi, 2);
    memcpy(g->val + 29, lo, (size_t)nlo);
    memcpy(g->val + 29 + nlo, hi, (size_t)nhi);
    g->vlen = 29 + (size_t)nlo + (size_t)nhi;
}

/* A table of level >= 0 with a one or two byte range. */
static void gen_table(fz_t* z, gop_t* g, int level, uint64_t seq)
{
    uint8_t lo[2], hi[2];
    unsigned a = fz_u8(z), b = fz_u8(z);
    lo[0] = (uint8_t)('a' + a % 24);
    lo[1] = (uint8_t)b;
    hi[0] = (uint8_t)(lo[0] + (b & 1u));
    hi[1] = (uint8_t)(b + (a >> 6));
    gtab(g, level, 1 + a, 100 + b, seq, lo, 1 + (int)(a >> 7), hi, 1 + (int)(a >> 7));
}

/* One batch a writer could issue next: a log, a flush, a reservation, its outputs, a move or a snapshot. */
static void gen_batch(fz_t* z, const ref_t* r, gop_t* o, int* n)
{
    unsigned what = fz_u8(z), x = fz_u8(z);
    uint64_t next = r->next ? r->next : 1;
    int i;
    *n = 0;
    if (!r->next && (what & 1u)) {
        uint64_t top = 10 + x;
        put_le(gop(o, n, 'S', top, 1)->val, 50 + x, 8);
        o[0].vlen = 8;
        gop(o, n, 'l', 1 + x % 5u, 1);
        gop(o, n, 'l', 7 + x % 3u, 1);
        gen_table(z, gop(o, n, 't', 2, 1), 0, 10);
        gen_table(z, gop(o, n, 't', 3, 1), 0, 11);
        gen_table(z, gop(o, n, 't', 4, 1), 1 + (int)(x % 6u), 9);
        gen_table(z, gop(o, n, 't', 5, 1), 1 + (int)(x % 6u), 8);
        if (x & 64u) {
            put_le(gop(o, n, 'p', top - 3, 1)->val, 3, 8);
            o[*n - 1].vlen = 8;
        }
    } else if (r->nlog < 2) {
        gop(o, n, 'l', next + (x & 3u), 1);
    } else if (what % 6u == 0) {
        gen_table(z, gop(o, n, 't', r->log[0], 1), 0, r->seq + 1 + (x & 7u));
        gop(o, n, 'l', r->log[0], 0);
    } else if (what % 6u == 1 && !r->npend) {
        put_le(gop(o, n, 'p', next, 1)->val, 1 + x % 4u, 8);
        o[0].vlen = 8;
    } else if (what % 6u <= 3 && r->npend) {
        for (i = 0; i < r->ntab && *n < 4; i++)
            if ((x >> (i & 7)) & 1u)
                gop(o, n, 't', r->t[i].num, 0);
        for (i = 0; i < (int)(x % 3u) && (uint64_t)i < r->npend; i++)
            gen_table(z, gop(o, n, 't', r->pend + (uint64_t)i, 1), 1 + (int)(fz_u8(z) % 6u), r->seq);
        gop(o, n, 'p', r->pend, 0);
    } else if (what % 6u == 4 && r->ntab) {
        const rtab_t* t = &r->t[x % (unsigned)r->ntab];
        gop(o, n, 't', t->num, 0);
        gtab(gop(o, n, 't', t->num, 1), t->level + 1, t->entries, t->bytes, t->seq, t->lo, t->nlo, t->hi, t->nhi);
    } else {
        gop(o, n, 'l', r->log[0], 0);
    }
}

/* Mostly the batch as generated, sometimes one op of it bent. */
static void bend(fz_t* z, gop_t* o, int n)
{
    unsigned how = fz_u8(z) & 15u;
    gop_t* g;
    if (!n || how > 8)
        return;
    g = &o[fz_u8(z) % (unsigned)n];
    switch (how) {
    case 0:
        g->key[0] ^= (uint8_t)fz_u8(z);
        break;
    case 1:
        put_le(g->key + 1, ref_le(g->key + 1, 8) + (fz_u8(z) & 7u) - 3u, 8);
        break;
    case 2:
        put_le(g->key + 1, ((uint64_t)1 << 62) + (fz_u8(z) & 3u) - 1u, 8);
        break;
    case 3:
        g->klen = fz_u8(z) % 12u;
        break;
    case 4:
        g->vlen = fz_u8(z) % 34u;
        break;
    case 5:
        g->put = !g->put;
        break;
    case 6: {
        unsigned at = fz_u8(z) % 33u;
        g->val[at] = (uint8_t)fz_u8(z);
        break;
    }
    case 7:
        put_le(g->val + 1 + 8 * (fz_u8(z) % 3u), (fz_u8(z) & 1u) ? 0 : ((uint64_t)1 << 62) + 1, 8);
        break;
    default:
        if (n < 9) {
            o[n] = *g;
            put_le(o[n].key + 1, ref_le(g->key + 1, 8) + 1, 8);
        }
        break;
    }
}

/* Each batch goes on a clone, as a job does it: refused, it must leave the version as it was. */
static void run_edits(fz_t* z)
{
    kv_ver_t v;
    ref_t r, tried;
    int step;
    memset(&v, 0, sizeof v);
    memset(&r, 0, sizeof r);
    for (step = 0; step < 80 && z->at < z->n; step++) {
        gop_t o[10];
        kv_batch_t b;
        kv_ver_t next;
        int n, i, ok, rc;
        gen_batch(z, &r, o, &n);
        bend(z, o, n);
        kv_batch_init(&b);
        for (i = 0; i < n; i++)
            FS((o[i].put ? kv_batch_put(&b, o[i].key, o[i].klen, o[i].val, o[i].vlen)
                         : kv_batch_del(&b, o[i].key, o[i].klen)) == KV_OK);
        tried = r;
        ok = ref_batch(&tried, &b);
        if (ok >= 0) {
            FS(kv_ver_clone(&v, &next) == KV_OK);
            rc = kv_ver_ops(&next, b.p, b.len);
            FS(rc == (ok ? KV_OK : KV_ECORRUPT));
            if (ok) {
                kv_ver_sweep(&next);
                kv_ver_drop(&v);
                v = next;
                r = tried;
            } else {
                kv_ver_discard(&next);
            }
            ref_same(&r, &v);
            if (ok && r.nlog && (fz_u8(z) & 7u) == 0) {
                /* A snapshot rebuilds the same version, with nothing retired or dead. */
                kv_batch_t s;
                kv_ver_t w;
                ref_t clean = r;
                memset(&w, 0, sizeof w);
                kv_batch_init(&s);
                clean.retired = 0;
                clean.ndead = 0;
                clean.last_log = r.log[r.nlog - 1];
                FS(kv_ver_snapshot(&v, &s) == KV_OK && kv_ver_apply(&w, s.p, s.len) == KV_OK);
                ref_same(&clean, &w);
                kv_batch_free(&s);
                kv_ver_free(&w);
            }
        }
        kv_batch_free(&b);
    }
    kv_ver_free(&v);
}

static void run_raw(const uint8_t* p, size_t n)
{
    kv_ver_t v;
    uint32_t i, l;
    int rc;
    uint8_t* copy = (uint8_t*)malloc(n ? n : 1);
    FS(copy != NULL);
    if (n)
        memcpy(copy, p, n);
    memset(&v, 0, sizeof v);
    rc = kv_ver_apply(&v, copy, n);
    FS(rc == KV_OK || rc == KV_ECORRUPT);
    FS(v.nlog <= 2 && (v.nlog == 0 || v.log[v.nlog - 1] == v.last_log));
    for (i = 1; i < v.lvl[0].n; i++)
        FS(v.lvl[0].tab[i].max_seq > v.lvl[0].tab[i - 1].max_seq);
    for (l = 1; l < KV_LEVELS; l++)
        for (i = 1; i < v.lvl[l].n; i++)
            FS(ref_cmp(v.lvl[l].tab[i - 1].key + v.lvl[l].tab[i - 1].lo, v.lvl[l].tab[i - 1].hi, v.lvl[l].tab[i].key,
                   v.lvl[l].tab[i].lo) < 0);
    kv_ver_free(&v);
    free(copy);
}

/* Mode 2: a store against a map. */
#define ST_KEYS 24

typedef struct {
    int set[ST_KEYS];
    unsigned stamp[ST_KEYS];
} map_t;

static size_t st_key(unsigned k, uint8_t* out)
{
    out[0] = (uint8_t)(k / 5);
    out[1] = (uint8_t)k;
    return k % 7 == 0 ? 1 : 2;
}

static size_t st_val(unsigned k, unsigned stamp, uint8_t* out, size_t cap)
{
    size_t n = (k * 37u + stamp * 101u) % cap, i;
    for (i = 0; i < n; i++)
        out[i] = (uint8_t)(k + stamp + i);
    return n;
}

static void st_check(kv_store_t* s, const map_t* m, unsigned k)
{
    uint8_t key[2], want[600];
    size_t klen = st_key(k, key), vlen = 0;
    const uint8_t* val = NULL;
    int rc = kv_store_get(s, key, klen, &val, &vlen);
    if (!m->set[k]) {
        FS(rc == KV_NOTFOUND);
        return;
    }
    FS(rc == KV_OK && vlen == st_val(k, m->stamp[k], want, sizeof want) && (!vlen || !memcmp(val, want, vlen)));
}

static void run_store(fz_t* z)
{
    static const size_t flush[] = { 1, 5000, 13000, 40000 };
    static const size_t cache[] = { 0, 1, 300, 1 << 20 };
    md_t* d = (md_t*)malloc(sizeof *d);
    kv_store_opts_t o;
    kv_store_t* s;
    map_t m;
    unsigned k, stamp = 0, cfg = fz_u8(z), steps;
    FS(d != NULL);
    md_init(d);
    memset(&m, 0, sizeof m);
    memset(&o, 0, sizeof o);
    o.env = &d->env;
    o.flush_bytes = flush[cfg & 3u];
    o.cache_bytes = cache[(cfg >> 2) & 3u];
    o.sst.block = (cfg & 16u) ? 64 : 0;
    o.sst.restart = (cfg & 32u) ? 2 : 0;
    o.l0_trigger = 1 + ((cfg >> 6) & 3u);
    cfg = fz_u8(z);
    o.level_bytes = (cfg & 1u) ? 1 : 900u * (1 + (cfg & 7u));
    o.level_mult = 2 + ((cfg >> 3) & 3u);
    o.table_bytes = (cfg & 32u) ? 1 : 700;
    o.manifest_bytes = (cfg & 64u) ? 1 : 2000;
    FS(kv_store_open("d", &o, &s) == KV_OK);
    for (steps = 0; steps < 90 && z->at < z->n; steps++) {
        unsigned what = fz_u8(z) % 9u;
        if (what < 4) {
            kv_batch_t b;
            unsigned n = 1 + fz_u8(z) % 4u, i;
            kv_batch_init(&b);
            for (i = 0; i < n; i++) {
                uint8_t key[2], val[600];
                size_t klen;
                unsigned c = fz_u8(z);
                k = c % ST_KEYS;
                klen = st_key(k, key);
                if (c >= 192) {
                    FS(kv_batch_del(&b, key, klen) == KV_OK);
                    m.set[k] = 0;
                } else {
                    size_t vlen = st_val(k, ++stamp, val, sizeof val);
                    FS(kv_batch_put(&b, key, klen, val, vlen) == KV_OK);
                    m.set[k] = 1;
                    m.stamp[k] = stamp;
                }
            }
            FS(kv_store_write(s, &b, what & 1u) == KV_OK);
            kv_batch_free(&b);
        } else if (what == 4) {
            FS(kv_store_flush(s) == KV_OK);
        } else if (what == 5) {
            kv_store_info_t info;
            kv_store_info(s, &info);
            FS(kv_store_close(s) == KV_OK);
            FS(kv_store_open("d", &o, &s) == KV_OK);
            /* LOCK, MANIFEST, one log and the tables. */
            FS(md_live(d) == (int)info.tables + 3);
        } else if (what == 8) {
            kv_store_info_t info;
            FS(kv_store_compact(s) == KV_OK);
            kv_store_info(s, &info);
            FS(info.level_tables[0] < o.l0_trigger);
        } else {
            st_check(s, &m, fz_u8(z) % ST_KEYS);
        }
    }
    for (k = 0; k < ST_KEYS; k++)
        st_check(s, &m, k);
    FS(kv_store_close(s) == KV_OK);
    md_free(d);
    free(d);
}

/* Mode 3: the cache against a list in recency order. */
#define CM_MAX 200

typedef struct {
    uint64_t id;
    uint32_t idx;
    size_t charge;
} cm_t;

static void run_cache(fz_t* z)
{
    static const size_t caps[] = { 0, 1, 200, 1000, 5000, 100000 };
    size_t cap = caps[fz_u8(z) % 6u], used = 0;
    uint64_t hits = 0, misses = 0, evictions = 0;
    cm_t m[CM_MAX + 1] = { { 0, 0, 0 } };
    size_t n = 0;
    kv_blk_t* pin[4] = { NULL, NULL, NULL, NULL };
    uint8_t tag[4] = { 0 };
    kv_cache_t* c = kv_cache_new(cap);
    int step, i;
    FS(c != NULL);
    for (step = 0; step < 400 && z->at < z->n; step++) {
        unsigned what = fz_u8(z) % 8u, x = fz_u8(z);
        uint64_t id = 1 + x % 3u;
        uint32_t idx = (x >> 2) % 40u;
        unsigned slot = x % 4u;
        size_t at;
        kv_cache_stats_t st;
        if (what == 7) {
            size_t w = 0, j;
            kv_cache_purge(c, id);
            for (j = 0; j < n; j++)
                if (m[j].id == id)
                    used -= m[j].charge;
                else
                    m[w++] = m[j];
            n = w;
        } else if (what == 6) {
            if (pin[slot]) {
                FS(pin[slot]->data[0] == tag[slot]);
                kv_cache_release(c, pin[slot]);
                pin[slot] = NULL;
            }
        } else {
            kv_blk_t* b = kv_cache_get(c, id, idx);
            for (at = 0; at < n && (m[at].id != id || m[at].idx != idx); at++) {
            }
            FS(!b == (at == n));
            if (b) {
                cm_t e = m[at];
                hits++;
                memmove(m + 1, m, at * sizeof *m);
                m[0] = e;
                FS(b->data[0] == (uint8_t)(id * 50 + idx));
            } else {
                size_t len = 1 + (size_t)fz_u8(z) * 2u;
                misses++;
                size_t charge;
                b = kv_cache_blk(c, len);
                FS(b != NULL && b->cap >= len);
                memset(b->data, (uint8_t)(id * 50 + idx), len);
                charge = sizeof *b + b->cap;
                kv_cache_add(c, b, id, idx);
                if (charge <= cap) {
                    FS(n < CM_MAX);
                    memmove(m + 1, m, n * sizeof *m);
                    m[0].id = id;
                    m[0].idx = idx;
                    m[0].charge = charge;
                    n++;
                    used += charge;
                    while (used > cap) {
                        used -= m[--n].charge;
                        evictions++;
                    }
                }
            }
            if (pin[slot])
                kv_cache_release(c, pin[slot]);
            pin[slot] = b;
            tag[slot] = (uint8_t)(id * 50 + idx);
        }
        kv_cache_stats(c, &st);
        FS(st.hits == hits && st.misses == misses && st.evictions == evictions && st.bytes == used && st.blocks == n);
    }
    for (i = 0; i < 4; i++)
        if (pin[i]) {
            FS(pin[i]->data[0] == tag[i]);
            kv_cache_release(c, pin[i]);
        }
    kv_cache_free(c);
}

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    fz_t z = { data, size, 0 };
    if (size > 4096)
        return 0;
    switch (fz_u8(&z) & 3u) {
    case 0:
        run_edits(&z);
        break;
    case 1:
        run_raw(data + z.at, size - z.at);
        break;
    case 2:
        run_store(&z);
        break;
    default:
        run_cache(&z);
        break;
    }
    return 0;
}
