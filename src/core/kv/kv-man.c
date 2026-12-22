#include "kv-int.h"
#include "kv-man.h"

#include <stdlib.h>

static void kv_edit_key(uint8_t* key, char kind, uint64_t num)
{
    key[0] = (uint8_t)kind;
    dyn_st64le(key + 1, num);
}

static int kv_edit_put(kv_batch_t* b, char kind, uint64_t num, const void* val, size_t vlen)
{
    uint8_t key[9];
    kv_edit_key(key, kind, num);
    return kv_batch_put(b, key, sizeof key, val, vlen);
}

static int kv_edit_del(kv_batch_t* b, char kind, uint64_t num)
{
    uint8_t key[9];
    kv_edit_key(key, kind, num);
    return kv_batch_del(b, key, sizeof key);
}

int kv_edit_log(kv_batch_t* b, uint64_t num)
{
    return kv_edit_put(b, 'l', num, NULL, 0);
}

int kv_edit_retire(kv_batch_t* b, uint64_t num)
{
    return kv_edit_del(b, 'l', num);
}

int kv_edit_table(kv_batch_t* b, const kv_tab_t* t)
{
    size_t keys = (size_t)t->lo + t->hi, n = KV_TAB_VAL + keys;
    uint8_t* val = (uint8_t*)malloc(n);
    int rc;
    if (!val)
        return KV_ENOMEM;
    val[0] = t->level;
    dyn_st64le(val + 1, t->entries);
    dyn_st64le(val + 9, t->bytes);
    dyn_st64le(val + 17, t->max_seq);
    dyn_st16le(val + 25, t->lo);
    dyn_st16le(val + 27, t->hi);
    if (keys)
        memcpy(val + KV_TAB_VAL, t->key, keys);
    rc = kv_edit_put(b, 't', t->num, val, n);
    free(val);
    return rc;
}

int kv_edit_drop(kv_batch_t* b, uint64_t num)
{
    return kv_edit_del(b, 't', num);
}

int kv_edit_reserve(kv_batch_t* b, uint64_t first, uint64_t count)
{
    uint8_t val[8];
    dyn_st64le(val, count);
    return kv_edit_put(b, 'p', first, val, sizeof val);
}

int kv_edit_release(kv_batch_t* b, uint64_t first)
{
    return kv_edit_del(b, 'p', first);
}

int kv_ver_snapshot(const kv_ver_t* v, kv_batch_t* b)
{
    uint8_t seq[8];
    uint32_t i, l;
    int rc;
    dyn_st64le(seq, v->seq);
    rc = kv_edit_put(b, 'S', v->next, seq, sizeof seq);
    for (i = 0; rc == KV_OK && i < v->nlog; i++)
        rc = kv_edit_log(b, v->log[i]);
    for (l = 0; l < KV_LEVELS; l++)
        for (i = 0; rc == KV_OK && i < v->lvl[l].n; i++)
            rc = kv_edit_table(b, &v->lvl[l].tab[i]);
    if (rc == KV_OK && v->npend)
        rc = kv_edit_reserve(b, v->pend, v->npend);
    return rc;
}

static int kv_list_reserve(kv_list_t* l, uint32_t need)
{
    uint32_t cap = l->cap ? l->cap : 8u;
    kv_tab_t* p;
    if (need <= l->cap)
        return KV_OK;
    while (cap < need) {
        if (cap > UINT32_MAX / 4u / sizeof *p)
            return KV_ENOMEM;
        cap *= 2u;
    }
    p = (kv_tab_t*)realloc(l->tab, cap * sizeof *p);
    if (!p)
        return KV_ENOMEM;
    l->tab = p;
    l->cap = cap;
    return KV_OK;
}

static void kv_list_cut(kv_list_t* l, uint32_t at)
{
    memmove(l->tab + at, l->tab + at + 1, (l->n - at - 1) * sizeof *l->tab);
    l->n--;
}

/* 1 with the place of num, else 0. */
static int kv_ver_where(const kv_ver_t* v, uint64_t num, uint32_t* level, uint32_t* at)
{
    uint32_t l, i;
    for (l = 0; l < KV_LEVELS; l++)
        for (i = 0; i < v->lvl[l].n; i++)
            if (v->lvl[l].tab[i].num == num) {
                *level = l;
                *at = i;
                return 1;
            }
    return 0;
}

kv_tab_t* kv_ver_find(const kv_ver_t* v, uint64_t num)
{
    uint32_t l = 0, i = 0;
    return kv_ver_where(v, num, &l, &i) ? &v->lvl[l].tab[i] : NULL;
}

uint32_t kv_ver_lower(const kv_list_t* l, const void* key, size_t klen)
{
    uint32_t lo = 0, hi = l->n;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        const kv_tab_t* t = &l->tab[mid];
        if (kv_cmp(t->key + t->lo, t->hi, key, klen) < 0)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo;
}

/* The place of t in its level, KV_ECORRUPT when a writer could not have put it there. */
static int kv_ver_place(const kv_ver_t* v, const kv_tab_t* t, uint32_t* at)
{
    const kv_list_t* l = &v->lvl[t->level];
    uint32_t i;
    if (!t->level) {
        if (l->n && t->max_seq <= l->tab[l->n - 1].max_seq)
            return KV_ECORRUPT;
        *at = l->n;
        return KV_OK;
    }
    i = kv_ver_lower(l, t->key, t->lo);
    if (i < l->n && kv_cmp(t->key + t->lo, t->hi, l->tab[i].key, l->tab[i].lo) >= 0)
        return KV_ECORRUPT;
    *at = i;
    return KV_OK;
}

static int kv_ver_insert(kv_ver_t* v, const kv_tab_t* t)
{
    kv_list_t* l = &v->lvl[t->level];
    uint32_t at = 0;
    int rc = kv_ver_place(v, t, &at);
    if (rc == KV_OK)
        rc = kv_list_reserve(l, l->n + 1);
    if (rc != KV_OK)
        return rc;
    memmove(l->tab + at + 1, l->tab + at, (l->n - at) * sizeof *l->tab);
    l->tab[at] = *t;
    l->n++;
    return KV_OK;
}

/* A table removed by this batch and added one level down keeps its file, reader and keys. */
static int kv_ver_move(kv_ver_t* v, const kv_tab_t* t, uint32_t at)
{
    kv_tab_t old = v->gone.tab[at];
    int rc;
    if (t->level != old.level + 1u || t->entries != old.entries || t->bytes != old.bytes ||
        t->max_seq != old.max_seq || t->lo != old.lo || t->hi != old.hi ||
        (t->lo + t->hi && memcmp(t->key, old.key, (size_t)t->lo + t->hi)))
        return KV_ECORRUPT;
    old.level = t->level;
    rc = kv_ver_insert(v, &old);
    if (rc == KV_OK)
        kv_list_cut(&v->gone, at);
    return rc;
}

static int kv_ver_add(kv_ver_t* v, uint64_t num, const uint8_t* val, size_t vlen, int snap)
{
    kv_tab_t t;
    uint32_t l = 0, i = 0;
    size_t keys;
    int rc;
    if (vlen < KV_TAB_VAL || val[0] >= KV_LEVELS)
        return KV_ECORRUPT;
    memset(&t, 0, sizeof t);
    t.num = num;
    t.level = val[0];
    t.entries = dyn_ld64le(val + 1);
    t.bytes = dyn_ld64le(val + 9);
    t.max_seq = dyn_ld64le(val + 17);
    t.lo = dyn_ld16le(val + 25);
    t.hi = dyn_ld16le(val + 27);
    keys = (size_t)t.lo + t.hi;
    if (vlen != KV_TAB_VAL + keys || !t.entries || !t.bytes || !t.max_seq || t.max_seq > KV_NUM_MAX ||
        kv_cmp(val + KV_TAB_VAL, t.lo, val + KV_TAB_VAL + t.lo, t.hi) > 0 || kv_ver_where(v, num, &l, &i))
        return KV_ECORRUPT;
    t.key = (uint8_t*)DYN_UNCONST(val + KV_TAB_VAL);
    for (i = 0; !snap && i < v->gone.n; i++)
        if (v->gone.tab[i].num == num)
            return kv_ver_move(v, &t, i);
    if (snap) {
        if (num >= v->next || t.max_seq > v->seq)
            return KV_ECORRUPT;
    } else if (!t.level) {
        /* A flush: the table of the oldest log, added while a newer log takes the writes. */
        if (v->nlog != 2 || num != v->log[0] || t.max_seq <= v->seq)
            return KV_ECORRUPT;
    } else if (num < v->pend || num - v->pend >= v->npend || t.max_seq > v->seq) {
        return KV_ECORRUPT;
    }
    t.key = (uint8_t*)malloc(keys + 1);
    if (!t.key)
        return KV_ENOMEM;
    memcpy(t.key, val + KV_TAB_VAL, keys);
    t.fresh = 1;
    rc = kv_ver_insert(v, &t);
    if (rc != KV_OK)
        free(t.key);
    else if (!snap && !t.level)
        v->seq = t.max_seq;
    return rc;
}

static int kv_ver_remove(kv_ver_t* v, uint64_t num)
{
    uint32_t l = 0, i = 0;
    int rc;
    if (!kv_ver_where(v, num, &l, &i))
        return KV_ECORRUPT;
    rc = kv_list_reserve(&v->gone, v->gone.n + 1);
    if (rc != KV_OK)
        return rc;
    /* Room now, so the sweep cannot fail. */
    if (v->gone.n + 1 > v->cdead) {
        uint32_t cap = v->gone.cap;
        uint64_t* p = (uint64_t*)realloc(v->dead, cap * sizeof *p);
        if (!p)
            return KV_ENOMEM;
        v->dead = p;
        v->cdead = cap;
    }
    v->gone.tab[v->gone.n++] = v->lvl[l].tab[i];
    kv_list_cut(&v->lvl[l], i);
    return KV_OK;
}

static int kv_ver_log(kv_ver_t* v, int put, uint64_t num, size_t vlen, int snap)
{
    if (vlen)
        return KV_ECORRUPT;
    if (put) {
        if (v->nlog == KV_LOGS_MAX || num <= v->last_log || (snap ? num >= v->next : num < v->next))
            return KV_ECORRUPT;
        v->log[v->nlog++] = v->last_log = num;
        if (!snap)
            v->next = num + 1;
        return KV_OK;
    }
    /* Only the oldest log retires, and never the only one. */
    if (snap || v->nlog != 2 || num != v->log[0])
        return KV_ECORRUPT;
    v->log[0] = v->log[1];
    v->nlog = 1;
    v->retired = num;
    return KV_OK;
}

static int kv_ver_pend(kv_ver_t* v, int put, uint64_t first, const uint8_t* val, size_t vlen, int snap)
{
    uint64_t n;
    if (!put) {
        if (snap || vlen || !v->npend || first != v->pend)
            return KV_ECORRUPT;
        v->npend = v->pend = 0;
        return KV_OK;
    }
    if (vlen != 8 || v->npend)
        return KV_ECORRUPT;
    n = dyn_ld64le(val);
    if (!n || n > KV_RESERVE_MAX || first + n > KV_NUM_MAX + 1 || (snap ? first + n > v->next : first != v->next))
        return KV_ECORRUPT;
    v->pend = first;
    v->npend = n;
    if (!snap)
        v->next = first + n;
    return KV_OK;
}

static int kv_ver_op(kv_ver_t* v, const kv_op_t* op, int first, int* snap)
{
    uint64_t num;
    int put = op->type == KV_OP_PUT;
    if (op->klen != 9)
        return KV_ECORRUPT;
    num = dyn_ld64le(op->key + 1);
    if (!num || num > KV_NUM_MAX + 1 || (num > KV_NUM_MAX && op->key[0] != 'S'))
        return KV_ECORRUPT;
    switch (op->key[0]) {
    case 'S':
        if (!put || op->vlen != 8 || !first || v->next || v->seq || dyn_ld64le(op->val) > KV_NUM_MAX)
            return KV_ECORRUPT;
        v->next = num;
        v->seq = dyn_ld64le(op->val);
        *snap = 1;
        return KV_OK;
    case 't':
        if (put)
            return kv_ver_add(v, num, op->val, op->vlen, *snap);
        return *snap ? KV_ECORRUPT : kv_ver_remove(v, num);
    case 'l':
        return kv_ver_log(v, put, num, op->vlen, *snap);
    case 'p':
        return kv_ver_pend(v, put, num, op->val, op->vlen, *snap);
    default:
        return KV_ECORRUPT;
    }
}

int kv_ver_ops(kv_ver_t* v, const uint8_t* ops, size_t n)
{
    size_t at = 0;
    kv_op_t op;
    int r, first = 1, snap = 0;
    while ((r = kv_batch_next(ops, n, &at, &op)) > 0) {
        int rc = kv_ver_op(v, &op, first, &snap);
        if (rc != KV_OK)
            return rc;
        first = 0;
    }
    return r ? KV_ECORRUPT : KV_OK;
}

static void kv_tab_release(kv_tab_t* t)
{
    kv_sst_close(t->t);
    free(t->key);
}

void kv_ver_sweep(kv_ver_t* v)
{
    uint32_t i, l;
    if (v->gone.n)
        v->ndead = 0;
    for (i = 0; i < v->gone.n; i++) {
        v->dead[v->ndead++] = v->gone.tab[i].num;
        kv_tab_release(&v->gone.tab[i]);
    }
    v->gone.n = 0;
    for (l = 0; l < KV_LEVELS; l++)
        for (i = 0; i < v->lvl[l].n; i++)
            v->lvl[l].tab[i].fresh = 0;
}

int kv_ver_apply(kv_ver_t* v, const uint8_t* ops, size_t n)
{
    int rc = kv_ver_ops(v, ops, n);
    if (rc == KV_OK)
        kv_ver_sweep(v);
    return rc;
}

int kv_ver_clone(const kv_ver_t* v, kv_ver_t* out)
{
    uint32_t l;
    *out = *v;
    memset(out->lvl, 0, sizeof out->lvl);
    memset(&out->gone, 0, sizeof out->gone);
    out->dead = NULL;
    out->cdead = out->ndead = 0;
    if (v->ndead) {
        out->dead = (uint64_t*)malloc(v->ndead * sizeof *out->dead);
        if (!out->dead)
            return KV_ENOMEM;
        memcpy(out->dead, v->dead, v->ndead * sizeof *out->dead);
        out->cdead = out->ndead = v->ndead;
    }
    for (l = 0; l < KV_LEVELS; l++) {
        const kv_list_t* a = &v->lvl[l];
        if (!a->n)
            continue;
        if (kv_list_reserve(&out->lvl[l], a->n) != KV_OK) {
            kv_ver_drop(out);
            return KV_ENOMEM;
        }
        memcpy(out->lvl[l].tab, a->tab, a->n * sizeof *a->tab);
        out->lvl[l].n = a->n;
    }
    return KV_OK;
}

void kv_ver_drop(kv_ver_t* v)
{
    uint32_t l;
    for (l = 0; l < KV_LEVELS; l++)
        free(v->lvl[l].tab);
    free(v->gone.tab);
    free(v->dead);
    memset(v, 0, sizeof *v);
}

void kv_ver_discard(kv_ver_t* v)
{
    uint32_t l, i;
    for (l = 0; l < KV_LEVELS; l++)
        for (i = 0; i < v->lvl[l].n; i++)
            if (v->lvl[l].tab[i].fresh)
                kv_tab_release(&v->lvl[l].tab[i]);
    for (i = 0; i < v->gone.n; i++)
        if (v->gone.tab[i].fresh)
            kv_tab_release(&v->gone.tab[i]);
    kv_ver_drop(v);
}

void kv_ver_free(kv_ver_t* v)
{
    uint32_t l, i;
    for (l = 0; l < KV_LEVELS; l++)
        for (i = 0; i < v->lvl[l].n; i++)
            kv_tab_release(&v->lvl[l].tab[i]);
    for (i = 0; i < v->gone.n; i++)
        kv_tab_release(&v->gone.tab[i]);
    kv_ver_drop(v);
}
