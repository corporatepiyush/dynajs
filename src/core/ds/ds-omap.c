#include "ds-internal.h"
#include "ds-alloc.h"
#include "ds-omap.h"

#ifndef OMAP_FAN
#define OMAP_FAN 64u
#endif
#ifndef OMAP_WIN
#define OMAP_WIN 16u
#endif
#ifndef OMAP_MAX_ITEMS
#define OMAP_MAX_ITEMS DYN_DS_MAX_ITEMS
#endif
#ifndef OMAP_LEAF_SET
#define OMAP_LEAF_SET 126u
#endif
#ifndef OMAP_LEAF_MAP
#define OMAP_LEAF_MAP 63u
#endif
#define OMAP_NIL 0u
#define OMAP_ROOT_CAP 4u
#define OMAP_DEPTH 40
#define OMAP_GROUP 16u
#define OMAP_TOP 0x8000000000000000ULL
#define OMAP_REC_MAGIC 0x4Fu
#define OMAP_REC_VERSION 1u
#define OMAP_MIN_KIDS (OMAP_FAN * 3u / 8u > 2u ? OMAP_FAN * 3u / 8u : 2u)
#define OMAP_MERGE_KIDS (OMAP_FAN - OMAP_FAN / 8u)
#if defined(__GNUC__) || defined(__clang__)
#define OMAP_INLINE inline __attribute__((always_inline))
#define OMAP_PREFETCH(p) __builtin_prefetch(p)
#else
#define OMAP_INLINE inline
#define OMAP_PREFETCH(p) ((void)(p))
#endif

typedef struct {
    uint16_t n, cap;
    uint32_t prev, next, pad;
    uint64_t k[];
} omap_leaf;

typedef struct {
    uint32_t n, pad;
    uint64_t sep[OMAP_FAN - 1u];
    uint32_t kid[OMAP_FAN];
    uint32_t cnt[OMAP_FAN];
} omap_inner;

typedef struct {
    uint32_t id[OMAP_DEPTH];
    uint32_t ci[OMAP_DEPTH];
} omap_path;

struct dyn_omap {
    void** tab;
    uint32_t root, height, size, kind;
    uint32_t vsize, lcap, head, tail;
    uint32_t tcap, tlen, tfree, nfree;
    uint32_t vkind, nnodes;
    uint64_t flip, epoch, gen;
    size_t bytes;
    dyn_cell_free_fn cell_free;
    void* ud;
    dyn_ds_mem mem;
};

static void* omap_default_realloc(void* ud, void* p, size_t old_n, size_t new_n)
{
    (void)ud;
    (void)old_n;
    if (!new_n) {
        dyn_ds_free(p);
        return NULL;
    }
    return p ? dyn_ds_realloc(p, new_n) : dyn_ds_malloc(new_n);
}

static void* omap_alloc(dyn_omap_t* t, size_t n)
{
    return t->mem.realloc(t->mem.ud, NULL, 0, n);
}

static void omap_release(dyn_omap_t* t, void* p, size_t n)
{
    if (p)
        t->mem.realloc(t->mem.ud, p, n, 0);
}

static OMAP_INLINE omap_leaf* omap_lf(const dyn_omap_t* t, uint32_t id)
{
    return (omap_leaf*)t->tab[id];
}

static OMAP_INLINE omap_inner* omap_in(const dyn_omap_t* t, uint32_t id)
{
    return (omap_inner*)t->tab[id];
}

static OMAP_INLINE size_t omap_leaf_size(const dyn_omap_t* t, uint32_t cap)
{
    return sizeof(omap_leaf) + (size_t)cap * (8u + t->vsize);
}

static OMAP_INLINE uint8_t* omap_val(const dyn_omap_t* t, const omap_leaf* lf, uint32_t i)
{
    return (uint8_t*)DS_UNCONST(lf) + sizeof(omap_leaf) + (size_t)lf->cap * 8u + (size_t)i * t->vsize;
}

static const uint8_t omap_zero16[16];

static OMAP_INLINE void omap_vcopy(const dyn_omap_t* t, void* dst, const void* src)
{
    if (t->vsize == 16u)
        memcpy(dst, src, 16);
    else if (t->vsize == 8u)
        memcpy(dst, src, 8);
}

static OMAP_INLINE uint32_t omap_min_leaf(const dyn_omap_t* t)
{
    uint32_t m = t->lcap * 3u / 8u;
    return m > 2u ? m : 2u;
}

static OMAP_INLINE uint32_t omap_lb(const uint64_t* k, uint32_t cap, uint64_t x)
{
    uint32_t base = 0, len = cap, c = 0, i;
    while (len > OMAP_WIN) {
        uint32_t half = len >> 1;
        base = k[base + half - 1u] < x ? base + half : base;
        len -= half;
    }
    if (cap >= OMAP_WIN) {
        if (base > cap - OMAP_WIN)
            base = cap - OMAP_WIN;
        for (i = 0; i < OMAP_WIN; i++)
            c += k[base + i] < x;
    } else {
        for (i = 0; i < len; i++)
            c += k[base + i] < x;
    }
    return base + c;
}

static OMAP_INLINE uint32_t omap_child(const omap_inner* in, uint64_t x)
{
    if (x == UINT64_MAX)
        return in->n - 1u;
    return omap_lb(in->sep, OMAP_FAN - 1u, x + 1u);
}

static OMAP_INLINE int omap_ord(const dyn_omap_t* t, const void* p, uint64_t* out)
{
    uint64_t raw;
    memcpy(&raw, p, 8);
    if (t->kind == DYN_OMAP_F64) {
        double d;
        memcpy(&d, &raw, 8);
        if (d != d) {
            *out = 0;
            return -1;
        }
        if (d == 0.0)
            raw = 0;
        *out = raw ^ ((0u - (raw >> 63)) | OMAP_TOP);
    } else {
        *out = raw ^ t->flip;
    }
    return 0;
}

static OMAP_INLINE uint64_t omap_raw(const dyn_omap_t* t, uint64_t ord)
{
    if (t->kind == DYN_OMAP_F64)
        return ord ^ ((0u - (~ord >> 63)) | OMAP_TOP);
    return ord ^ t->flip;
}

static int omap_key_ord(const dyn_omap_t* t, dyn_omap_key k, uint64_t* out)
{
    if (!k.p || k.n != 8u)
        return -1;
    return omap_ord(t, k.p, out);
}

static void omap_fill_max(uint64_t* k, uint32_t from, uint32_t to)
{
    for (; from < to; from++)
        k[from] = UINT64_MAX;
}

static void omap_leaf_move(const dyn_omap_t* t, omap_leaf* d, uint32_t di, const omap_leaf* s, uint32_t si, uint32_t n)
{
    memmove(d->k + di, s->k + si, (size_t)n * 8u);
    if (t->vsize)
        memmove(omap_val(t, d, di), omap_val(t, s, si), (size_t)n * t->vsize);
}

static OMAP_INLINE void omap_leaf_insert(const dyn_omap_t* t, omap_leaf* lf, uint32_t pos, uint64_t x, const void* val)
{
    uint32_t n = lf->n;
    memmove(lf->k + pos + 1, lf->k + pos, (size_t)(n - pos) * 8u);
    lf->k[pos] = x;
    if (t->vsize) {
        memmove(omap_val(t, lf, pos + 1u), omap_val(t, lf, pos), (size_t)(n - pos) * t->vsize);
        omap_vcopy(t, omap_val(t, lf, pos), val);
    }
    lf->n = (uint16_t)(n + 1u);
}

static int omap_reserve_ids(dyn_omap_t* t, uint32_t need)
{
    uint32_t cap;
    void** nt;
    if (t->tcap >= t->tlen && t->nfree + (t->tcap - t->tlen) >= need)
        return 0;
    cap = t->tcap ? t->tcap : 4u;
    while (t->nfree + (cap - t->tlen) < need)
        cap += cap < 1024u ? cap : cap / 2u;
    nt = (void**)t->mem.realloc(t->mem.ud, t->tab, (size_t)t->tcap * sizeof(void*), (size_t)cap * sizeof(void*));
    if (!nt)
        return -1;
    t->bytes += (size_t)(cap - t->tcap) * sizeof(void*);
    t->tab = nt;
    t->tcap = cap;
    return 0;
}

static uint32_t omap_bind(dyn_omap_t* t, void* node, size_t n)
{
    uint32_t id = t->tfree;
    if (id != OMAP_NIL) {
        t->tfree = (uint32_t)(uintptr_t)t->tab[id];
        t->nfree--;
    } else {
        id = t->tlen++;
    }
    t->tab[id] = node;
    t->bytes += n;
    t->nnodes++;
    return id;
}

static void omap_unbind(dyn_omap_t* t, uint32_t id, size_t n)
{
    omap_release(t, t->tab[id], n);
    t->tab[id] = (void*)(uintptr_t)t->tfree;
    t->tfree = id;
    t->nfree++;
    t->bytes -= n;
    t->nnodes--;
}

static void omap_leaf_init(omap_leaf* lf, uint32_t cap)
{
    lf->n = 0;
    lf->cap = (uint16_t)cap;
    lf->prev = OMAP_NIL;
    lf->next = OMAP_NIL;
    lf->pad = 0;
    omap_fill_max(lf->k, 0, cap);
}

static void omap_inner_init(omap_inner* in)
{
    memset(in, 0, sizeof(*in));
    omap_fill_max(in->sep, 0, OMAP_FAN - 1u);
}

static void omap_free_sub(dyn_omap_t* t, uint32_t id, uint32_t level)
{
    uint32_t i;
    if (level) {
        omap_inner* in = omap_in(t, id);
        for (i = 0; i < in->n; i++)
            omap_free_sub(t, in->kid[i], level - 1u);
        omap_unbind(t, id, sizeof(omap_inner));
    } else {
        omap_unbind(t, id, omap_leaf_size(t, omap_lf(t, id)->cap));
    }
}

static void omap_free_nodes(dyn_omap_t* t)
{
    if (t->root != OMAP_NIL)
        omap_free_sub(t, t->root, t->height);
    omap_release(t, t->tab, (size_t)t->tcap * sizeof(void*));
    t->bytes -= (size_t)t->tcap * sizeof(void*);
    t->tab = NULL;
    t->tcap = 0;
    t->tlen = 1;
    t->tfree = OMAP_NIL;
    t->nfree = 0;
    t->root = t->head = t->tail = OMAP_NIL;
    t->height = 0;
    t->size = 0;
}

static void omap_free_cells(dyn_omap_t* t, size_t limit)
{
    uint32_t id, i;
    if (t->vkind != DYN_OMAP_VAL_CELL || !t->cell_free)
        return;
    for (id = t->head; id != OMAP_NIL && limit; id = omap_lf(t, id)->next) {
        omap_leaf* lf = omap_lf(t, id);
        for (i = 0; i < lf->n && limit; i++, limit--) {
            dyn_cell_t c;
            memcpy(&c, omap_val(t, lf, i), sizeof(c));
            t->cell_free(t->ud, &c);
        }
    }
}

static OMAP_INLINE void omap_drop_cell(const dyn_omap_t* t, const void* v)
{
    if (t->vkind == DYN_OMAP_VAL_CELL && t->cell_free) {
        dyn_cell_t c;
        memcpy(&c, v, sizeof(c));
        t->cell_free(t->ud, &c);
    }
}

int dyn_omap_new(dyn_omap_t** out, const dyn_omap_opts* o)
{
    dyn_ds_mem mem = { omap_default_realloc, NULL };
    dyn_omap_t* t;
    *out = NULL;
    if ((int)o->key < DYN_OMAP_F64 || (int)o->key > DYN_OMAP_U64 || (int)o->val < DYN_OMAP_VAL_NONE
        || (int)o->val > DYN_OMAP_VAL_F64 || (int)o->agg != DYN_OMAP_AGG_NONE || o->aux_f64 || o->agg_on_aux || o->dups)
        return DYN_OMAP_ESHAPE;
    if (o->mem)
        mem = *o->mem;
    t = (dyn_omap_t*)mem.realloc(mem.ud, NULL, 0, sizeof(*t));
    if (!t)
        return DYN_OMAP_ENOMEM;
    memset(t, 0, sizeof(*t));
    t->mem = mem;
    t->kind = (uint32_t)o->key;
    t->vkind = (uint32_t)o->val;
    t->vsize = o->val == DYN_OMAP_VAL_CELL ? 16u : o->val == DYN_OMAP_VAL_F64 ? 8u : 0u;
    t->lcap = t->vsize ? OMAP_LEAF_MAP : OMAP_LEAF_SET;
    t->flip = o->key == DYN_OMAP_I64 ? OMAP_TOP : 0;
    t->cell_free = o->cell_free;
    t->ud = o->ud;
    t->tlen = 1;
    t->bytes = sizeof(*t);
    *out = t;
    return DYN_OMAP_OK;
}

void dyn_omap_clear(dyn_omap_t* t)
{
    omap_free_cells(t, SIZE_MAX);
    omap_free_nodes(t);
    t->epoch++;
    t->gen++;
}

void dyn_omap_free(dyn_omap_t* t)
{
    dyn_ds_mem mem;
    if (!t)
        return;
    dyn_omap_clear(t);
    mem = t->mem;
    mem.realloc(mem.ud, t, sizeof(*t), 0);
}

size_t dyn_omap_size(const dyn_omap_t* t)
{
    return t->size;
}

size_t dyn_omap_bytes(const dyn_omap_t* t)
{
    return t->bytes;
}

static OMAP_INLINE uint32_t omap_descend(const dyn_omap_t* t, uint64_t x, omap_path* p)
{
    uint32_t id = t->root, d;
    for (d = 0; d < t->height; d++) {
        const omap_inner* in = omap_in(t, id);
        uint32_t i = omap_child(in, x);
        if (p) {
            p->id[d] = id;
            p->ci[d] = i;
        }
        id = in->kid[i];
    }
    return id;
}

static OMAP_INLINE void omap_bump(dyn_omap_t* t, const omap_path* p, uint32_t levels, uint32_t delta)
{
    uint32_t d;
    for (d = 0; d < levels; d++)
        omap_in(t, p->id[d])->cnt[p->ci[d]] += delta;
}

static int omap_shift_out(dyn_omap_t* t, const omap_path* p, uint32_t lid)
{
    omap_inner* par = omap_in(t, p->id[t->height - 1u]);
    uint32_t ci = p->ci[t->height - 1u], need = t->lcap / 8u > 2u ? t->lcap / 8u : 2u, m;
    omap_leaf* lf = omap_lf(t, lid);
    if (ci + 1u < par->n) {
        omap_leaf* r = omap_lf(t, par->kid[ci + 1u]);
        if (t->lcap - r->n >= need) {
            m = (t->lcap - r->n) / 2u;
            omap_leaf_move(t, r, m, r, 0, r->n);
            omap_leaf_move(t, r, 0, lf, lf->n - m, m);
            r->n = (uint16_t)(r->n + m);
            omap_fill_max(lf->k, lf->n - m, lf->n);
            lf->n = (uint16_t)(lf->n - m);
            par->sep[ci] = r->k[0];
            par->cnt[ci] -= m;
            par->cnt[ci + 1u] += m;
            return 1;
        }
    }
    if (ci > 0) {
        omap_leaf* l = omap_lf(t, par->kid[ci - 1u]);
        if (t->lcap - l->n >= need) {
            m = (t->lcap - l->n) / 2u;
            omap_leaf_move(t, l, l->n, lf, 0, m);
            l->n = (uint16_t)(l->n + m);
            omap_leaf_move(t, lf, 0, lf, m, lf->n - m);
            omap_fill_max(lf->k, lf->n - m, lf->n);
            lf->n = (uint16_t)(lf->n - m);
            par->sep[ci - 1u] = lf->k[0];
            par->cnt[ci - 1u] += m;
            par->cnt[ci] -= m;
            return 1;
        }
    }
    return 0;
}

static void omap_inner_put(omap_inner* in, uint32_t ci, uint64_t sep, uint32_t kid, uint32_t lcnt, uint32_t rcnt)
{
    uint32_t n = in->n;
    memmove(in->sep + ci + 1, in->sep + ci, (size_t)(n - 1u - ci) * 8u);
    memmove(in->kid + ci + 2, in->kid + ci + 1, (size_t)(n - 1u - ci) * 4u);
    memmove(in->cnt + ci + 2, in->cnt + ci + 1, (size_t)(n - 1u - ci) * 4u);
    in->sep[ci] = sep;
    in->kid[ci + 1u] = kid;
    in->cnt[ci] = lcnt;
    in->cnt[ci + 1u] = rcnt;
    in->n = n + 1u;
}

static uint32_t omap_sum(const uint32_t* c, uint32_t n)
{
    uint32_t i, s = 0;
    for (i = 0; i < n; i++)
        s += c[i];
    return s;
}

static uint64_t omap_inner_split(omap_inner* in, omap_inner* r, uint32_t ci, uint64_t sep, uint32_t kid,
    uint32_t lcnt, uint32_t rcnt, uint32_t keep)
{
    uint64_t seps[OMAP_FAN];
    uint32_t kids[OMAP_FAN + 1u], cnts[OMAP_FAN + 1u], rest = OMAP_FAN + 1u - keep;
    memcpy(seps, in->sep, (size_t)ci * 8u);
    seps[ci] = sep;
    memcpy(seps + ci + 1, in->sep + ci, (size_t)(OMAP_FAN - 1u - ci) * 8u);
    memcpy(kids, in->kid, (size_t)(ci + 1u) * 4u);
    kids[ci + 1u] = kid;
    memcpy(kids + ci + 2, in->kid + ci + 1, (size_t)(OMAP_FAN - 1u - ci) * 4u);
    memcpy(cnts, in->cnt, (size_t)ci * 4u);
    cnts[ci] = lcnt;
    cnts[ci + 1u] = rcnt;
    memcpy(cnts + ci + 2, in->cnt + ci + 1, (size_t)(OMAP_FAN - 1u - ci) * 4u);
    in->n = keep;
    memcpy(in->sep, seps, (size_t)(keep - 1u) * 8u);
    omap_fill_max(in->sep, keep - 1u, OMAP_FAN - 1u);
    memcpy(in->kid, kids, (size_t)keep * 4u);
    memcpy(in->cnt, cnts, (size_t)keep * 4u);
    r->n = rest;
    memcpy(r->sep, seps + keep, (size_t)(rest - 1u) * 8u);
    memcpy(r->kid, kids + keep, (size_t)rest * 4u);
    memcpy(r->cnt, cnts + keep, (size_t)rest * 4u);
    return seps[keep - 1u];
}

static int omap_split_insert(dyn_omap_t* t, const omap_path* p, uint32_t lid, uint32_t pos, uint64_t x, const void* val)
{
    void* fresh[OMAP_DEPTH + 2];
    uint32_t need = 1, d = t->height, i, used = 0, L = t->lcap, keep, rid, sep_kid, lcnt, rcnt, moved;
    size_t lsize = omap_leaf_size(t, L);
    omap_leaf *lf = omap_lf(t, lid), *r;
    int append = lf->next == OMAP_NIL && pos == lf->n, prepend = lf->prev == OMAP_NIL && pos == 0;
    uint64_t sep;
    while (d > 0 && omap_in(t, p->id[d - 1u])->n == OMAP_FAN) {
        need++;
        d--;
    }
    if (d == 0)
        need++;
    if (omap_reserve_ids(t, need) < 0)
        return DYN_OMAP_ENOMEM;
    for (i = 0; i < need; i++) {
        fresh[i] = omap_alloc(t, i ? sizeof(omap_inner) : lsize);
        if (!fresh[i]) {
            for (used = 0; used < i; used++)
                omap_release(t, fresh[used], used ? sizeof(omap_inner) : lsize);
            return DYN_OMAP_ENOMEM;
        }
    }
    r = (omap_leaf*)fresh[used++];
    omap_leaf_init(r, L);
    rid = omap_bind(t, r, lsize);
    keep = append ? L : prepend ? 1u : (L + 1u) / 2u;
    moved = pos < keep ? L - (keep - 1u) : L - keep;
    omap_leaf_move(t, r, 0, lf, L - moved, moved);
    r->n = (uint16_t)moved;
    omap_fill_max(lf->k, L - moved, L);
    lf->n = (uint16_t)(L - moved);
    if (pos < keep)
        omap_leaf_insert(t, lf, pos, x, val);
    else
        omap_leaf_insert(t, r, pos - keep, x, val);
    r->prev = lid;
    r->next = lf->next;
    if (r->next != OMAP_NIL)
        omap_lf(t, r->next)->prev = rid;
    else
        t->tail = rid;
    lf->next = rid;
    sep = r->k[0];
    sep_kid = rid;
    lcnt = lf->n;
    rcnt = r->n;
    for (d = t->height; d > 0; d--) {
        omap_inner *in = omap_in(t, p->id[d - 1u]), *ni;
        uint32_t ci = p->ci[d - 1u], ikeep, nid;
        if (in->n < OMAP_FAN) {
            omap_inner_put(in, ci, sep, sep_kid, lcnt, rcnt);
            omap_bump(t, p, d - 1u, 1u);
            t->size++;
            return DYN_OMAP_OK;
        }
        ni = used < need ? (omap_inner*)fresh[used++] : NULL;
        if (!ni)
            return DYN_OMAP_ENOMEM;
        omap_inner_init(ni);
        nid = omap_bind(t, ni, sizeof(omap_inner));
        ikeep = append ? OMAP_FAN - 1u : prepend ? 2u : (OMAP_FAN + 1u) / 2u;
        sep = omap_inner_split(in, ni, ci, sep, sep_kid, lcnt, rcnt, ikeep);
        sep_kid = nid;
        lcnt = omap_sum(in->cnt, in->n);
        rcnt = omap_sum(ni->cnt, ni->n);
    }
    {
        omap_inner* root = used < need ? (omap_inner*)fresh[used++] : NULL;
        if (!root)
            return DYN_OMAP_ENOMEM;
        omap_inner_init(root);
        root->n = 2;
        root->sep[0] = sep;
        root->kid[0] = t->root;
        root->kid[1] = sep_kid;
        root->cnt[0] = lcnt;
        root->cnt[1] = rcnt;
        t->root = omap_bind(t, root, sizeof(omap_inner));
        t->height++;
        t->size++;
    }
    return DYN_OMAP_OK;
}

static int omap_first_leaf(dyn_omap_t* t, uint32_t cap, uint64_t x, const void* val)
{
    size_t n = omap_leaf_size(t, cap);
    omap_leaf* lf;
    if (omap_reserve_ids(t, 1) < 0)
        return DYN_OMAP_ENOMEM;
    lf = (omap_leaf*)omap_alloc(t, n);
    if (!lf)
        return DYN_OMAP_ENOMEM;
    omap_leaf_init(lf, cap);
    omap_leaf_insert(t, lf, 0, x, val);
    t->root = t->head = t->tail = omap_bind(t, lf, n);
    t->size = 1;
    return DYN_OMAP_OK;
}

static int omap_grow_root(dyn_omap_t* t)
{
    omap_leaf *lf = omap_lf(t, t->root), *nl;
    uint32_t cap = lf->cap * 2u < t->lcap ? lf->cap * 2u : t->lcap;
    size_t n = omap_leaf_size(t, cap), old = omap_leaf_size(t, lf->cap);
    nl = (omap_leaf*)omap_alloc(t, n);
    if (!nl)
        return DYN_OMAP_ENOMEM;
    omap_leaf_init(nl, cap);
    omap_leaf_move(t, nl, 0, lf, 0, lf->n);
    nl->n = lf->n;
    omap_release(t, lf, old);
    t->tab[t->root] = nl;
    t->bytes += n - old;
    return DYN_OMAP_OK;
}

static int omap_put_ord(dyn_omap_t* t, uint64_t x, const void* val, void* old, int* replaced)
{
    omap_path p;
    omap_leaf* lf;
    uint32_t lid, pos;
    int rc;
    *replaced = 0;
    if (t->root == OMAP_NIL) {
        rc = omap_first_leaf(t, t->lcap < OMAP_ROOT_CAP ? t->lcap : OMAP_ROOT_CAP, x, val);
        if (!rc)
            t->epoch++;
        return rc;
    }
    lid = omap_descend(t, x, &p);
    lf = omap_lf(t, lid);
    pos = omap_lb(lf->k, lf->cap, x);
    if (pos < lf->n && lf->k[pos] == x) {
        omap_vcopy(t, old, omap_val(t, lf, pos));
        omap_vcopy(t, omap_val(t, lf, pos), val);
        *replaced = 1;
        return DYN_OMAP_OK;
    }
    if (t->size >= OMAP_MAX_ITEMS)
        return DYN_OMAP_ELIMIT;
    if (lf->n == lf->cap) {
        if (lf->cap < t->lcap) {
            rc = omap_grow_root(t);
            if (rc)
                return rc;
            lf = omap_lf(t, lid);
        } else {
            int edge = (lf->next == OMAP_NIL && pos == lf->n) || (lf->prev == OMAP_NIL && pos == 0);
            if (!edge && t->height && omap_shift_out(t, &p, lid)) {
                lid = omap_descend(t, x, &p);
                lf = omap_lf(t, lid);
                pos = omap_lb(lf->k, lf->cap, x);
            } else {
                rc = omap_split_insert(t, &p, lid, pos, x, val);
                if (!rc)
                    t->epoch++;
                return rc;
            }
        }
    }
    omap_leaf_insert(t, lf, pos, x, val);
    omap_bump(t, &p, t->height, 1u);
    t->size++;
    t->epoch++;
    return DYN_OMAP_OK;
}

int dyn_omap_put(dyn_omap_t* t, dyn_omap_key k, const void* val, void* old, int* replaced)
{
    uint64_t x;
    uint8_t prev[16] = { 0 };
    int rc, rep;
    if (replaced)
        *replaced = 0;
    if (omap_key_ord(t, k, &x))
        return DYN_OMAP_ELIMIT;
    rc = omap_put_ord(t, x, val, prev, &rep);
    if (rc || !rep)
        return rc;
    if (replaced)
        *replaced = 1;
    if (old)
        omap_vcopy(t, old, prev);
    else
        omap_drop_cell(t, prev);
    return DYN_OMAP_OK;
}

int dyn_omap_get(const dyn_omap_t* t, dyn_omap_key k, void* val)
{
    uint64_t x;
    const omap_leaf* lf;
    uint32_t pos;
    if (omap_key_ord(t, k, &x))
        return DYN_OMAP_ELIMIT;
    if (t->root == OMAP_NIL)
        return 0;
    lf = omap_lf(t, omap_descend(t, x, NULL));
    pos = omap_lb(lf->k, lf->cap, x);
    if (pos >= lf->n || lf->k[pos] != x)
        return 0;
    if (val)
        omap_vcopy(t, val, omap_val(t, lf, pos));
    return 1;
}

static void omap_fix_leaf(dyn_omap_t* t, omap_inner* par, uint32_t ci)
{
    uint32_t li = ci ? ci - 1u : ci, ri = li + 1u, lid = par->kid[li], rid = par->kid[ri];
    omap_leaf *l = omap_lf(t, lid), *r = omap_lf(t, rid);
    uint32_t total = (uint32_t)l->n + r->n, want, m;
    if (total <= t->lcap - t->lcap / 8u) {
        omap_leaf_move(t, l, l->n, r, 0, r->n);
        l->n = (uint16_t)total;
        l->next = r->next;
        if (l->next != OMAP_NIL)
            omap_lf(t, l->next)->prev = lid;
        else
            t->tail = lid;
        omap_unbind(t, rid, omap_leaf_size(t, r->cap));
        par->cnt[li] = total;
        memmove(par->sep + li, par->sep + li + 1, (size_t)(par->n - 2u - li) * 8u);
        memmove(par->kid + ri, par->kid + ri + 1, (size_t)(par->n - 1u - ri) * 4u);
        memmove(par->cnt + ri, par->cnt + ri + 1, (size_t)(par->n - 1u - ri) * 4u);
        par->n--;
        par->sep[par->n - 1u] = UINT64_MAX;
        return;
    }
    want = total / 2u;
    if (l->n < want) {
        m = want - l->n;
        omap_leaf_move(t, l, l->n, r, 0, m);
        omap_leaf_move(t, r, 0, r, m, r->n - m);
        omap_fill_max(r->k, r->n - m, r->n);
        r->n = (uint16_t)(r->n - m);
        l->n = (uint16_t)want;
    } else {
        m = l->n - want;
        omap_leaf_move(t, r, m, r, 0, r->n);
        omap_leaf_move(t, r, 0, l, want, m);
        omap_fill_max(l->k, want, l->n);
        r->n = (uint16_t)(r->n + m);
        l->n = (uint16_t)want;
    }
    par->sep[li] = r->k[0];
    par->cnt[li] = l->n;
    par->cnt[ri] = r->n;
}

static void omap_fix_inner(dyn_omap_t* t, omap_inner* par, uint32_t ci)
{
    uint32_t li = ci ? ci - 1u : ci, ri = li + 1u, rid = par->kid[ri];
    omap_inner *l = omap_in(t, par->kid[li]), *r = omap_in(t, rid);
    uint64_t seps[2u * OMAP_FAN];
    uint32_t kids[2u * OMAP_FAN], cnts[2u * OMAP_FAN];
    uint32_t ln = l->n, rn = r->n, total = ln + rn, want;
    memcpy(seps, l->sep, (size_t)(ln - 1u) * 8u);
    seps[ln - 1u] = par->sep[li];
    memcpy(seps + ln, r->sep, (size_t)(rn - 1u) * 8u);
    memcpy(kids, l->kid, (size_t)ln * 4u);
    memcpy(kids + ln, r->kid, (size_t)rn * 4u);
    memcpy(cnts, l->cnt, (size_t)ln * 4u);
    memcpy(cnts + ln, r->cnt, (size_t)rn * 4u);
    want = total <= OMAP_MERGE_KIDS ? total : total / 2u;
    l->n = want;
    memcpy(l->sep, seps, (size_t)(want - 1u) * 8u);
    omap_fill_max(l->sep, want - 1u, OMAP_FAN - 1u);
    memcpy(l->kid, kids, (size_t)want * 4u);
    memcpy(l->cnt, cnts, (size_t)want * 4u);
    par->cnt[li] = omap_sum(cnts, want);
    if (want == total) {
        omap_unbind(t, rid, sizeof(omap_inner));
        memmove(par->sep + li, par->sep + li + 1, (size_t)(par->n - 2u - li) * 8u);
        memmove(par->kid + ri, par->kid + ri + 1, (size_t)(par->n - 1u - ri) * 4u);
        memmove(par->cnt + ri, par->cnt + ri + 1, (size_t)(par->n - 1u - ri) * 4u);
        par->n--;
        par->sep[par->n - 1u] = UINT64_MAX;
        return;
    }
    r->n = total - want;
    memcpy(r->sep, seps + want, (size_t)(r->n - 1u) * 8u);
    omap_fill_max(r->sep, r->n - 1u, OMAP_FAN - 1u);
    memcpy(r->kid, kids + want, (size_t)r->n * 4u);
    memcpy(r->cnt, cnts + want, (size_t)r->n * 4u);
    par->sep[li] = seps[want - 1u];
    par->cnt[ri] = omap_sum(cnts + want, r->n);
}

static int omap_del_ord(dyn_omap_t* t, uint64_t x, void* old)
{
    omap_path p;
    omap_leaf* lf;
    uint32_t pos, d, n;
    if (t->root == OMAP_NIL)
        return 0;
    lf = omap_lf(t, omap_descend(t, x, &p));
    pos = omap_lb(lf->k, lf->cap, x);
    n = lf->n;
    if (pos >= n || lf->k[pos] != x)
        return 0;
    omap_vcopy(t, old, omap_val(t, lf, pos));
    omap_leaf_move(t, lf, pos, lf, pos + 1u, n - pos - 1u);
    lf->k[n - 1u] = UINT64_MAX;
    lf->n = (uint16_t)(n - 1u);
    t->size--;
    t->epoch++;
    omap_bump(t, &p, t->height, UINT32_MAX);
    if (!t->height) {
        if (!lf->n)
            omap_free_nodes(t);
        return 1;
    }
    if (lf->n >= omap_min_leaf(t))
        return 1;
    d = t->height - 1u;
    omap_fix_leaf(t, omap_in(t, p.id[d]), p.ci[d]);
    while (d > 0 && omap_in(t, p.id[d])->n < OMAP_MIN_KIDS) {
        d--;
        omap_fix_inner(t, omap_in(t, p.id[d]), p.ci[d]);
    }
    while (t->height && omap_in(t, t->root)->n == 1u) {
        uint32_t id = t->root;
        t->root = omap_in(t, id)->kid[0];
        omap_unbind(t, id, sizeof(omap_inner));
        t->height--;
    }
    return 1;
}

int dyn_omap_del(dyn_omap_t* t, dyn_omap_key k, void* old)
{
    uint64_t x;
    uint8_t prev[16];
    if (omap_key_ord(t, k, &x))
        return DYN_OMAP_ELIMIT;
    if (!omap_del_ord(t, x, prev))
        return 0;
    if (old)
        omap_vcopy(t, old, prev);
    else
        omap_drop_cell(t, prev);
    return 1;
}

static void omap_cur_set(const dyn_omap_t* t, dyn_omap_cur* c, uint32_t lid, uint32_t slot)
{
    c->epoch = t->epoch;
    c->gen = t->gen;
    c->ord = omap_lf(t, lid)->k[slot];
    c->raw = omap_raw(t, c->ord);
    c->leaf = lid;
    c->slot = slot;
}

static int omap_seek_ord(const dyn_omap_t* t, uint64_t x, int mode, dyn_omap_cur* c)
{
    uint32_t lid, pos;
    const omap_leaf* lf;
    int found;
    if (t->root == OMAP_NIL)
        return 0;
    lid = omap_descend(t, x, NULL);
    lf = omap_lf(t, lid);
    pos = omap_lb(lf->k, lf->cap, x);
    found = pos < lf->n && lf->k[pos] == x;
    if (mode == DYN_OMAP_GE || mode == DYN_OMAP_GT) {
        if (mode == DYN_OMAP_GT && found)
            pos++;
        if (pos >= lf->n) {
            lid = lf->next;
            pos = 0;
            if (lid == OMAP_NIL)
                return 0;
        }
    } else {
        if (mode == DYN_OMAP_LE && found)
            pos++;
        if (!pos) {
            lid = lf->prev;
            if (lid == OMAP_NIL)
                return 0;
            pos = omap_lf(t, lid)->n;
        }
        pos--;
    }
    omap_cur_set(t, c, lid, pos);
    return 1;
}

int dyn_omap_seek(const dyn_omap_t* t, dyn_omap_key k, int mode, dyn_omap_cur* c)
{
    uint64_t x;
    if (mode < DYN_OMAP_LT || mode > DYN_OMAP_LAST)
        return DYN_OMAP_ELIMIT;
    if (mode == DYN_OMAP_FIRST || mode == DYN_OMAP_LAST) {
        if (t->root == OMAP_NIL)
            return 0;
        if (mode == DYN_OMAP_FIRST)
            omap_cur_set(t, c, t->head, 0);
        else
            omap_cur_set(t, c, t->tail, omap_lf(t, t->tail)->n - 1u);
        return 1;
    }
    if (omap_key_ord(t, k, &x))
        return DYN_OMAP_ELIMIT;
    return omap_seek_ord(t, x, mode, c);
}

int dyn_omap_cur_step(const dyn_omap_t* t, dyn_omap_cur* c, int dir)
{
    const omap_leaf* lf;
    uint32_t lid = c->leaf, slot = c->slot;
    if (lid == OMAP_NIL || c->gen != t->gen)
        return 0;
    if (c->epoch != t->epoch)
        return omap_seek_ord(t, c->ord, dir > 0 ? DYN_OMAP_GT : DYN_OMAP_LT, c);
    lf = omap_lf(t, lid);
    if (dir > 0) {
        if (++slot >= lf->n) {
            lid = lf->next;
            slot = 0;
            if (lid == OMAP_NIL)
                return 0;
        }
    } else {
        if (!slot) {
            lid = lf->prev;
            if (lid == OMAP_NIL)
                return 0;
            slot = omap_lf(t, lid)->n;
        }
        slot--;
    }
    omap_cur_set(t, c, lid, slot);
    return 1;
}

int dyn_omap_cur_read(const dyn_omap_t* t, dyn_omap_cur* c, dyn_omap_key* k, void* val)
{
    const omap_leaf* lf;
    if (c->leaf == OMAP_NIL || c->gen != t->gen)
        return 0;
    if (c->epoch != t->epoch) {
        uint32_t lid, pos;
        if (t->root == OMAP_NIL)
            return 0;
        lid = omap_descend(t, c->ord, NULL);
        lf = omap_lf(t, lid);
        pos = omap_lb(lf->k, lf->cap, c->ord);
        if (pos >= lf->n || lf->k[pos] != c->ord)
            return 0;
        c->leaf = lid;
        c->slot = pos;
        c->epoch = t->epoch;
    }
    lf = omap_lf(t, c->leaf);
    if (k) {
        k->p = &c->raw;
        k->n = 8;
    }
    if (val)
        omap_vcopy(t, val, omap_val(t, lf, c->slot));
    return 1;
}

static uint64_t omap_rank_ord(const dyn_omap_t* t, uint64_t x)
{
    uint32_t id = t->root, d, i;
    uint64_t r = 0;
    const omap_leaf* lf;
    if (id == OMAP_NIL)
        return 0;
    for (d = 0; d < t->height; d++) {
        const omap_inner* in = omap_in(t, id);
        i = omap_child(in, x);
        r += omap_sum(in->cnt, i);
        id = in->kid[i];
    }
    lf = omap_lf(t, id);
    return r + omap_lb(lf->k, lf->cap, x);
}

uint64_t dyn_omap_rank(const dyn_omap_t* t, dyn_omap_key k)
{
    uint64_t x;
    if (omap_key_ord(t, k, &x))
        return DYN_OMAP_NPOS;
    return omap_rank_ord(t, x);
}

int dyn_omap_select(const dyn_omap_t* t, uint64_t i, dyn_omap_cur* c)
{
    uint32_t id = t->root, d, j, r;
    if (i >= t->size)
        return 0;
    r = (uint32_t)i;
    for (d = 0; d < t->height; d++) {
        const omap_inner* in = omap_in(t, id);
        for (j = 0; r >= in->cnt[j]; j++)
            r -= in->cnt[j];
        id = in->kid[j];
    }
    omap_cur_set(t, c, id, r);
    return 1;
}

uint64_t dyn_omap_count_range(const dyn_omap_t* t, dyn_omap_key lo, dyn_omap_key hi, int flags)
{
    uint64_t x, a = 0, b = t->size;
    if (lo.p) {
        if (omap_key_ord(t, lo, &x))
            return DYN_OMAP_NPOS;
        if (flags & DYN_OMAP_LO_OPEN)
            a = x == UINT64_MAX ? t->size : omap_rank_ord(t, x + 1u);
        else
            a = omap_rank_ord(t, x);
    }
    if (hi.p) {
        if (omap_key_ord(t, hi, &x))
            return DYN_OMAP_NPOS;
        if (flags & DYN_OMAP_HI_OPEN)
            b = omap_rank_ord(t, x);
        else
            b = x == UINT64_MAX ? t->size : omap_rank_ord(t, x + 1u);
    }
    return b > a ? b - a : 0;
}

static int omap_build(dyn_omap_t* t, uint32_t n)
{
    uint32_t cap = t->lcap, nl = (uint32_t)(((uint64_t)n + t->lcap - 1u) / t->lcap), total, m, i, j, level = 0;
    uint32_t* ids;
    size_t idsz = (size_t)nl * 4u;
    if (!n)
        return DYN_OMAP_OK;
    if (nl == 1u) {
        cap = t->lcap < OMAP_ROOT_CAP ? t->lcap : OMAP_ROOT_CAP;
        while (cap < n)
            cap = cap * 2u < t->lcap ? cap * 2u : t->lcap;
    }
    total = m = nl;
    while (m > 1u) {
        m = (m + OMAP_FAN - 1u) / OMAP_FAN;
        total += m;
    }
    ids = (uint32_t*)omap_alloc(t, idsz);
    if (!ids)
        return DYN_OMAP_ENOMEM;
    if (omap_reserve_ids(t, total) < 0)
        goto oom;
    for (i = 0; i < nl; i++) {
        omap_leaf* lf = (omap_leaf*)omap_alloc(t, omap_leaf_size(t, cap));
        if (!lf)
            goto oom;
        omap_leaf_init(lf, cap);
        lf->n = (uint16_t)(n / nl + (i < n % nl));
        ids[i] = omap_bind(t, lf, omap_leaf_size(t, cap));
        if (i) {
            lf->prev = ids[i - 1u];
            omap_lf(t, ids[i - 1u])->next = ids[i];
        } else {
            t->head = ids[0];
        }
        t->tail = ids[i];
    }
    m = nl;
    while (m > 1u) {
        uint32_t np = (m + OMAP_FAN - 1u) / OMAP_FAN, at = 0;
        for (i = 0; i < np; i++) {
            omap_inner* in = (omap_inner*)omap_alloc(t, sizeof(*in));
            uint32_t take = m / np + (i < m % np);
            if (!in)
                goto oom;
            omap_inner_init(in);
            in->n = take;
            for (j = 0; j < take; j++)
                in->kid[j] = ids[at++];
            ids[i] = omap_bind(t, in, sizeof(*in));
        }
        m = np;
        level++;
    }
    t->root = ids[0];
    t->height = level;
    t->size = n;
    omap_release(t, ids, idsz);
    return DYN_OMAP_OK;
oom:
    for (i = 1; i < t->tlen; i++) {
        size_t sz = i <= nl ? omap_leaf_size(t, cap) : sizeof(omap_inner);
        omap_release(t, t->tab[i], sz);
        t->bytes -= sz;
        t->nnodes--;
    }
    omap_release(t, ids, idsz);
    t->tlen = 1;
    omap_free_nodes(t);
    return DYN_OMAP_ENOMEM;
}

static uint32_t omap_seal(dyn_omap_t* t, uint32_t id, uint32_t level, uint64_t* min)
{
    omap_inner* in;
    uint32_t i, total = 0;
    if (!level) {
        *min = omap_lf(t, id)->k[0];
        return omap_lf(t, id)->n;
    }
    in = omap_in(t, id);
    for (i = 0; i < in->n; i++) {
        uint64_t m = 0;
        in->cnt[i] = omap_seal(t, in->kid[i], level - 1u, &m);
        total += in->cnt[i];
        if (i)
            in->sep[i - 1u] = m;
        else
            *min = m;
    }
    return total;
}

static int omap_check_batch(const dyn_omap_t* t, const void* keys, size_t n, int ascending)
{
    const uint8_t* k = (const uint8_t*)keys;
    uint64_t x, prev = 0;
    size_t i;
    for (i = 0; i < n; i++) {
        if (omap_ord(t, k + i * 8u, &x))
            return -1;
        if (ascending && i && x <= prev)
            return -1;
        prev = x;
    }
    return 0;
}

int dyn_omap_bulk_load(dyn_omap_t* t, const void* keys, const uint32_t* off, const void* vals, size_t n)
{
    const uint8_t *k = (const uint8_t*)keys, *v = (const uint8_t*)vals;
    uint32_t id, i;
    uint64_t min = 0;
    int rc;
    if (off || t->size)
        return DYN_OMAP_ESHAPE;
    if (n > OMAP_MAX_ITEMS || omap_check_batch(t, keys, n, 1))
        return DYN_OMAP_ELIMIT;
    if (!n)
        return DYN_OMAP_OK;
    rc = omap_build(t, (uint32_t)n);
    if (rc)
        return rc;
    for (id = t->head; id != OMAP_NIL; id = omap_lf(t, id)->next) {
        omap_leaf* lf = omap_lf(t, id);
        for (i = 0; i < lf->n; i++, k += 8)
            (void)omap_ord(t, k, &lf->k[i]);
        if (t->vsize) {
            memcpy(omap_val(t, lf, 0), v, (size_t)lf->n * t->vsize);
            v += (size_t)lf->n * t->vsize;
        }
    }
    omap_seal(t, t->root, t->height, &min);
    t->epoch++;
    return DYN_OMAP_OK;
}

int dyn_omap_put_many(dyn_omap_t* t, const void* keys, const uint32_t* off, const void* vals, size_t n, size_t* inserted)
{
    const uint8_t *k = (const uint8_t*)keys, *v = (const uint8_t*)vals;
    uint8_t *log, *flag;
    size_t i, vs = t->vsize, logsz, added = 0;
    uint64_t x = 0;
    int rc = DYN_OMAP_OK, rep;
    if (inserted)
        *inserted = 0;
    if (off)
        return DYN_OMAP_ESHAPE;
    if (n > OMAP_MAX_ITEMS || n > SIZE_MAX / 17u || omap_check_batch(t, keys, n, 0))
        return DYN_OMAP_ELIMIT;
    if (!n)
        return DYN_OMAP_OK;
    logsz = n * (vs + 1u);
    log = (uint8_t*)omap_alloc(t, logsz);
    if (!log)
        return DYN_OMAP_ENOMEM;
    flag = log + n * vs;
    for (i = 0; i < n; i++) {
        (void)omap_ord(t, k + i * 8u, &x);
        rc = omap_put_ord(t, x, vs ? v + i * vs : omap_zero16, log + i * vs, &rep);
        if (rc)
            break;
        flag[i] = (uint8_t)rep;
        added += !rep;
    }
    if (rc) {
        while (i-- > 0) {
            uint8_t drop[16];
            (void)omap_ord(t, k + i * 8u, &x);
            if (flag[i])
                (void)omap_put_ord(t, x, log + i * vs, drop, &rep);
            else
                (void)omap_del_ord(t, x, drop);
        }
    } else {
        if (t->vkind == DYN_OMAP_VAL_CELL)
            for (i = 0; i < n; i++)
                if (flag[i])
                    omap_drop_cell(t, log + i * vs);
        if (inserted)
            *inserted = added;
    }
    omap_release(t, log, logsz);
    return rc;
}

int64_t dyn_omap_get_many(const dyn_omap_t* t, const void* keys, const uint32_t* off, size_t n, void* vals, uint8_t* found)
{
    const uint8_t* k = (const uint8_t*)keys;
    static const uint8_t zero[16];
    uint8_t* out = (uint8_t*)vals;
    size_t i;
    int64_t hits = 0;
    if (off)
        return DYN_OMAP_ESHAPE;
    if (omap_check_batch(t, keys, n, 0))
        return DYN_OMAP_ELIMIT;
    for (i = 0; i < n; i += OMAP_GROUP) {
        uint64_t x[OMAP_GROUP];
        uint32_t id[OMAP_GROUP], j, d, g = n - i < OMAP_GROUP ? (uint32_t)(n - i) : OMAP_GROUP;
        for (j = 0; j < g; j++) {
            (void)omap_ord(t, k + (i + j) * 8u, &x[j]);
            id[j] = t->root;
        }
        for (d = 0; d < t->height; d++) {
            for (j = 0; j < g; j++) {
                const omap_inner* in = omap_in(t, id[j]);
                uintptr_t next;
                id[j] = in->kid[omap_child(in, x[j])];
                next = (uintptr_t)t->tab[id[j]];
                OMAP_PREFETCH((const void*)next);
                OMAP_PREFETCH((const void*)(next + 128u));
                OMAP_PREFETCH((const void*)(next + 256u));
                OMAP_PREFETCH((const void*)(next + 384u));
            }
        }
        for (j = 0; j < g; j++) {
            const omap_leaf* lf = NULL;
            uint32_t pos = 0;
            int hit = 0;
            if (t->root != OMAP_NIL) {
                lf = omap_lf(t, id[j]);
                pos = omap_lb(lf->k, lf->cap, x[j]);
                hit = pos < lf->n && lf->k[pos] == x[j];
            }
            if (found)
                found[i + j] = (uint8_t)hit;
            if (out)
                omap_vcopy(t, out + (i + j) * t->vsize, hit ? (const void*)omap_val(t, lf, pos) : (const void*)zero);
            hits += hit;
        }
    }
    return hits;
}

int64_t dyn_omap_del_many(dyn_omap_t* t, const void* keys, const uint32_t* off, size_t n)
{
    const uint8_t* k = (const uint8_t*)keys;
    size_t i;
    int64_t removed = 0;
    uint64_t x = 0;
    if (off)
        return DYN_OMAP_ESHAPE;
    if (omap_check_batch(t, keys, n, 0))
        return DYN_OMAP_ELIMIT;
    for (i = 0; i < n; i++) {
        uint8_t prev[16] = { 0 };
        (void)omap_ord(t, k + i * 8u, &x);
        if (omap_del_ord(t, x, prev)) {
            omap_drop_cell(t, prev);
            removed++;
        }
    }
    return removed;
}

int dyn_omap_encode(const dyn_omap_t* t, const dyn_ds_sink* s, const dyn_omap_cell_codec* cc)
{
    dyn_ds_wbuf w;
    uint32_t id, i;
    if (t->vkind == DYN_OMAP_VAL_CELL && (!cc || !cc->enc))
        return DYN_OMAP_ESHAPE;
    dyn_ds_wbuf_init(&w, s);
    dyn_ds_wbuf_put(&w, OMAP_REC_MAGIC, 1);
    dyn_ds_wbuf_put(&w, OMAP_REC_VERSION, 1);
    dyn_ds_wbuf_put(&w, t->kind, 1);
    dyn_ds_wbuf_put(&w, t->vkind, 1);
    dyn_ds_wbuf_put(&w, t->size, 4);
    for (id = t->head; id != OMAP_NIL; id = omap_lf(t, id)->next) {
        const omap_leaf* lf = omap_lf(t, id);
        for (i = 0; i < lf->n; i++)
            dyn_ds_wbuf_put(&w, omap_raw(t, lf->k[i]), 8);
    }
    if (t->vkind == DYN_OMAP_VAL_F64) {
        for (id = t->head; id != OMAP_NIL; id = omap_lf(t, id)->next) {
            const omap_leaf* lf = omap_lf(t, id);
            for (i = 0; i < lf->n; i++) {
                uint64_t bits;
                memcpy(&bits, omap_val(t, lf, i), 8);
                dyn_ds_wbuf_put(&w, bits, 8);
            }
        }
    }
    if (dyn_ds_wbuf_end(&w))
        return -1;
    if (t->vkind == DYN_OMAP_VAL_CELL) {
        for (id = t->head; id != OMAP_NIL; id = omap_lf(t, id)->next) {
            const omap_leaf* lf = omap_lf(t, id);
            for (i = 0; i < lf->n; i++) {
                dyn_cell_t c;
                memcpy(&c, omap_val(t, lf, i), sizeof(c));
                if (cc->enc(cc->ud, &c, s))
                    return -1;
            }
        }
    }
    return DYN_OMAP_OK;
}

static int omap_decode_body(dyn_omap_t* t, const dyn_ds_source* s, const dyn_omap_cell_codec* cc)
{
    uint32_t id, i;
    uint64_t v = 0, x = 0, prev = 0;
    size_t seen = 0, cells = 0;
    int rc;
    for (id = t->head; id != OMAP_NIL; id = omap_lf(t, id)->next) {
        omap_leaf* lf = omap_lf(t, id);
        for (i = 0; i < lf->n; i++, seen++) {
            if (dyn_ds_src_le(s, 8, &v) || omap_ord(t, &v, &x) || omap_raw(t, x) != v || (seen && x <= prev))
                return DYN_OMAP_ECORRUPT;
            lf->k[i] = x;
            prev = x;
        }
    }
    for (id = t->head; id != OMAP_NIL; id = omap_lf(t, id)->next) {
        const omap_leaf* lf = omap_lf(t, id);
        for (i = 0; i < lf->n; i++) {
            if (t->vkind == DYN_OMAP_VAL_F64) {
                if (dyn_ds_src_le(s, 8, &v))
                    return DYN_OMAP_ECORRUPT;
                memcpy(omap_val(t, lf, i), &v, 8);
            } else if (t->vkind == DYN_OMAP_VAL_CELL) {
                dyn_cell_t c;
                rc = cc->dec(cc->ud, &c, s);
                if (rc) {
                    omap_free_cells(t, cells);
                    return rc == DYN_OMAP_ENOMEM || rc == DYN_OMAP_ELIMIT ? rc : DYN_OMAP_ECORRUPT;
                }
                memcpy(omap_val(t, lf, i), &c, sizeof(c));
                cells++;
            }
        }
    }
    return DYN_OMAP_OK;
}

int dyn_omap_decode(dyn_omap_t** out, const dyn_ds_source* s, const dyn_omap_opts* o, const dyn_omap_cell_codec* cc)
{
    dyn_omap_t* t;
    uint64_t magic, version, kind, vkind, n, min = 0;
    int rc;
    *out = NULL;
    if (dyn_ds_src_le(s, 1, &magic) || dyn_ds_src_le(s, 1, &version) || dyn_ds_src_le(s, 1, &kind)
        || dyn_ds_src_le(s, 1, &vkind) || dyn_ds_src_le(s, 4, &n))
        return DYN_OMAP_ECORRUPT;
    if (magic != OMAP_REC_MAGIC || version != OMAP_REC_VERSION)
        return DYN_OMAP_ECORRUPT;
    if (kind != (uint64_t)o->key || vkind != (uint64_t)o->val)
        return DYN_OMAP_ESHAPE;
    if (o->val == DYN_OMAP_VAL_CELL && (!cc || !cc->dec))
        return DYN_OMAP_ESHAPE;
    if (n > OMAP_MAX_ITEMS)
        return DYN_OMAP_ELIMIT;
    rc = dyn_omap_new(&t, o);
    if (rc)
        return rc;
    if (n * (t->vkind == DYN_OMAP_VAL_F64 ? 16u : 8u) > s->left(s->ud))
        rc = DYN_OMAP_ECORRUPT;
    else if (s->charge(s->ud, n * (8u + t->vsize)))
        rc = DYN_OMAP_ELIMIT;
    else
        rc = omap_build(t, (uint32_t)n);
    if (!rc) {
        rc = omap_decode_body(t, s, cc);
        if (rc)
            omap_free_nodes(t);
    }
    if (rc) {
        dyn_omap_free(t);
        return rc;
    }
    if (t->root != OMAP_NIL)
        omap_seal(t, t->root, t->height, &min);
    *out = t;
    return DYN_OMAP_OK;
}

typedef struct {
    const dyn_omap_t* t;
    uint32_t last, nodes;
    uint64_t count;
    size_t bytes;
} omap_walk;

static int omap_walk_sub(omap_walk* w, uint32_t id, uint32_t level, const uint64_t* lo, const uint64_t* hi, int edge)
{
    const dyn_omap_t* t = w->t;
    uint32_t i;
    int root = id == t->root;
    if (id == OMAP_NIL || id >= t->tlen)
        return -1;
    w->nodes++;
    if (!level) {
        const omap_leaf* lf = omap_lf(t, id);
        if (!lf->n || lf->n > lf->cap || lf->cap > t->lcap || (!root && lf->cap != t->lcap))
            return -1;
        if (!root && !edge && lf->n < omap_min_leaf(t))
            return -1;
        if (lf->prev != w->last || (w->last == OMAP_NIL ? t->head != id : omap_lf(t, w->last)->next != id))
            return -1;
        for (i = 0; i < lf->n; i++) {
            if ((i && lf->k[i] <= lf->k[i - 1u]) || (lo && lf->k[i] < *lo) || (hi && lf->k[i] >= *hi))
                return -1;
        }
        for (; i < lf->cap; i++)
            if (lf->k[i] != UINT64_MAX)
                return -1;
        w->last = id;
        w->count += lf->n;
        w->bytes += omap_leaf_size(t, lf->cap);
        return 0;
    }
    {
        const omap_inner* in = omap_in(t, id);
        if (in->n < 2u || in->n > OMAP_FAN || (!root && !edge && in->n < OMAP_MIN_KIDS))
            return -1;
        for (i = 0; i + 1u < in->n; i++)
            if ((i && in->sep[i] <= in->sep[i - 1u]) || (lo && in->sep[i] <= *lo) || (hi && in->sep[i] >= *hi))
                return -1;
        for (i = in->n - 1u; i < OMAP_FAN - 1u; i++)
            if (in->sep[i] != UINT64_MAX)
                return -1;
        w->bytes += sizeof(*in);
        for (i = 0; i < in->n; i++) {
            uint64_t before = w->count;
            int first = i == 0, last = i + 1u == in->n;
            int mask = (first ? edge & 1 : 0) | (last ? edge & 2 : 0);
            if (omap_walk_sub(w, in->kid[i], level - 1u, first ? lo : &in->sep[i - 1u], last ? hi : &in->sep[i], mask))
                return -1;
            if (w->count - before != in->cnt[i])
                return -1;
        }
    }
    return 0;
}

int dyn_omap_check(const dyn_omap_t* t)
{
    omap_walk w = { t, OMAP_NIL, 0, 0, 0 };
    if (t->root == OMAP_NIL)
        return t->size || t->head != OMAP_NIL || t->tail != OMAP_NIL || t->height || t->nnodes || t->tlen != 1u
                || t->bytes != sizeof(*t) + (size_t)t->tcap * sizeof(void*)
            ? DYN_OMAP_ECORRUPT
            : DYN_OMAP_OK;
    if (t->height >= OMAP_DEPTH || omap_walk_sub(&w, t->root, t->height, NULL, NULL, 3))
        return DYN_OMAP_ECORRUPT;
    if (w.count != t->size || w.last != t->tail || omap_lf(t, w.last)->next != OMAP_NIL || w.nodes != t->nnodes
        || w.nodes + t->nfree + 1u != t->tlen
        || w.bytes + sizeof(*t) + (size_t)t->tcap * sizeof(void*) != t->bytes)
        return DYN_OMAP_ECORRUPT;
    return DYN_OMAP_OK;
}
