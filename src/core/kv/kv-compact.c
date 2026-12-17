#include "kv-int.h"
#include "kv-compact.h"

#include <errno.h>
#include <stdlib.h>

/* A sorted run of tables read one at a time; t and it belong to the source and are NULL between tables. */
typedef struct {
    const kv_tab_t* tab;
    uint32_t n, at;
    kv_sst_t* t;
    kv_sst_iter_t* it;
    kv_op_t op;
    uint64_t seq;
} kv_src_t;

/* key holds the range of the output being written: lo bytes, then hi bytes. */
typedef struct {
    const kv_merge_t* m;
    kv_batch_t* edit;
    kv_sstw_t* w;
    uint8_t* key;
    uint64_t first, count, used, written;
    uint16_t lo, hi;
    uint8_t level;
} kv_out_t;

static uint64_t kv_level_bytes(const kv_list_t* l)
{
    uint64_t sum = 0;
    uint32_t i;
    for (i = 0; i < l->n; i++)
        sum += l->tab[i].bytes;
    return sum;
}

/* The next level's tables that intersect [lo, hi]. */
static void kv_overlap(const kv_list_t* l, const uint8_t* lo, size_t nlo, const uint8_t* hi, size_t nhi, kv_plan_t* p)
{
    uint32_t i = kv_ver_lower(l, lo, nlo);
    p->down = i;
    while (i < l->n && kv_cmp(l->tab[i].key, l->tab[i].lo, hi, nhi) <= 0)
        i++;
    p->ndown = i - p->down;
}

static void kv_plan_l0(const kv_ver_t* v, kv_plan_t* p)
{
    const kv_list_t* l = &v->lvl[0];
    const kv_tab_t *lo = &l->tab[0], *hi = &l->tab[0];
    uint32_t i;
    for (i = 1; i < l->n; i++) {
        const kv_tab_t* t = &l->tab[i];
        if (kv_cmp(t->key, t->lo, lo->key, lo->lo) < 0)
            lo = t;
        if (kv_cmp(t->key + t->lo, t->hi, hi->key + hi->lo, hi->hi) > 0)
            hi = t;
    }
    p->level = 0;
    p->up = 0;
    p->nup = l->n;
    kv_overlap(&v->lvl[1], lo->key, lo->lo, hi->key + hi->lo, hi->hi, p);
    p->move = 0;
}

int kv_pick(const kv_ver_t* v, const kv_limits_t* lim, int urgent, uint32_t* turn, kv_plan_t* out)
{
    uint32_t most = urgent ? lim->l0_stop : lim->l0_trigger;
    uint64_t target = lim->level_bytes;
    double best = 0;
    uint32_t level = 0, l;
    int found = 0;
    const kv_tab_t* t;
    if (v->lvl[0].n && v->lvl[0].n >= most) {
        best = (double)v->lvl[0].n / (double)lim->l0_trigger;
        found = 1;
    }
    /* The last level takes whatever reaches it. */
    for (l = 1; l + 1 < KV_LEVELS; l++) {
        uint64_t bytes = kv_level_bytes(&v->lvl[l]), over = urgent && target <= UINT64_MAX / 2 ? target * 2 : target;
        double score = (double)bytes / (double)target;
        if (bytes > over && (!found || score > best)) {
            best = score;
            level = l;
            found = 1;
        }
        target = target > UINT64_MAX / lim->level_mult ? UINT64_MAX : target * lim->level_mult;
    }
    if (!found)
        return 0;
    if (!level) {
        kv_plan_l0(v, out);
        return 1;
    }
    out->level = level;
    out->up = turn[level]++ % v->lvl[level].n;
    out->nup = 1;
    t = &v->lvl[level].tab[out->up];
    kv_overlap(&v->lvl[level + 1], t->key, t->lo, t->key + t->lo, t->hi, out);
    out->move = !out->ndown;
    return 1;
}

uint64_t kv_plan_reserve(const kv_ver_t* v, const kv_limits_t* lim, const kv_plan_t* p)
{
    uint64_t sum = 0, n;
    uint32_t i;
    for (i = 0; i < p->nup; i++)
        sum += v->lvl[p->level].tab[p->up + i].bytes;
    for (i = 0; i < p->ndown; i++)
        sum += v->lvl[p->level + 1].tab[p->down + i].bytes;
    n = sum / lim->table_bytes;
    return n >= (KV_RESERVE_MAX - 4) / 2 ? KV_RESERVE_MAX : n * 2 + 4;
}

static void kv_src_close(kv_src_t* s)
{
    kv_sst_iter_free(s->it);
    kv_sst_close(s->t);
    s->it = NULL;
    s->t = NULL;
}

/* Moves to the next entry of the run; s->it stays NULL once it is used up. */
static int kv_src_next(const kv_merge_t* m, kv_src_t* s)
{
    for (;;) {
        int rc;
        if (!s->it) {
            char* path;
            if (s->at == s->n || !s->tab)
                return KV_OK;
            path = kv_path(m->dir, s->tab[s->at].num, ".sst");
            if (!path)
                return KV_ENOMEM;
            errno = 0;
            rc = kv_sst_open(m->env, path, &s->t);
            if (rc == KV_EIO && errno == ENOENT)
                rc = KV_ECORRUPT;
            free(path);
            if (rc == KV_OK) {
                kv_sst_advise(s->t, 1);
                rc = kv_sst_iter_new(s->t, &s->it);
            }
            if (rc != KV_OK)
                return rc;
        }
        rc = kv_sst_iter_next(s->it, &s->op, &s->seq);
        if (rc == KV_OK)
            return KV_OK;
        kv_src_close(s);
        s->at++;
        if (rc != KV_NOTFOUND)
            return rc;
    }
}

static kv_src_t* kv_src_min(kv_src_t* src, uint32_t n)
{
    kv_src_t* best = NULL;
    uint32_t i;
    for (i = 0; i < n; i++) {
        kv_src_t* s = &src[i];
        int c;
        if (!s->it)
            continue;
        c = best ? kv_cmp(s->op.key, s->op.klen, best->op.key, best->op.klen) : -1;
        if (c < 0 || (!c && s->seq > best->seq))
            best = s;
    }
    return best;
}

/* 1 when no level below out holds a range with key, so a tombstone of it has nothing left to hide. */
static int kv_is_base(const kv_ver_t* v, uint32_t out, const uint8_t* key, size_t klen)
{
    uint32_t l;
    for (l = out + 1; l < KV_LEVELS; l++) {
        const kv_list_t* list = &v->lvl[l];
        uint32_t i = kv_ver_lower(list, key, klen);
        if (i < list->n && kv_cmp(list->tab[i].key, list->tab[i].lo, key, klen) <= 0)
            return 0;
    }
    return 1;
}

static int kv_out_close(kv_out_t* o)
{
    kv_sst_info_t info;
    kv_tab_t t;
    int rc = kv_sstw_done(o->w, &info);
    o->w = NULL;
    if (rc != KV_OK)
        return rc;
    memset(&t, 0, sizeof t);
    t.num = o->first + o->used++;
    t.level = o->level;
    t.entries = info.entries;
    t.bytes = info.bytes;
    t.max_seq = info.max_seq;
    t.key = o->key;
    t.lo = o->lo;
    t.hi = o->hi;
    o->written += info.bytes;
    return kv_edit_table(o->edit, &t);
}

static int kv_out_add(kv_out_t* o, const kv_op_t* op, uint64_t seq)
{
    int rc;
    if (!o->w) {
        char* path = kv_path(o->m->dir, o->first + o->used, ".sst");
        if (!path)
            return KV_ENOMEM;
        rc = kv_sstw_open(o->m->env, path, o->m->sst, &o->w);
        free(path);
        if (rc != KV_OK)
            return rc;
        o->lo = (uint16_t)op->klen;
        if (op->klen)
            memcpy(o->key, op->key, op->klen);
    }
    o->hi = (uint16_t)op->klen;
    if (op->klen)
        memcpy(o->key + o->lo, op->key, op->klen);
    rc = kv_sstw_add(o->w, op, seq);
    return rc;
}

static int kv_merge_run(const kv_merge_t* m, kv_src_t* src, uint32_t n, kv_out_t* o, uint8_t* last)
{
    size_t klen = 0;
    int have = 0, seen_le = 0, rc = KV_OK;
    uint32_t i;
    for (i = 0; rc == KV_OK && i < n; i++)
        rc = kv_src_next(m, &src[i]);
    while (rc == KV_OK) {
        kv_src_t* s = kv_src_min(src, n);
        if (!s)
            break;
        if (!have || kv_cmp(s->op.key, s->op.klen, last, klen)) {
            if (o->w && o->used + 1 < o->count && kv_sstw_size(o->w) >= o->m->table_bytes)
                rc = kv_out_close(o);
            have = 1;
            seen_le = 0;
            klen = s->op.klen;
            if (klen)
                memcpy(last, s->op.key, klen);
        }
        if (rc == KV_OK && !seen_le) {
            int le = s->seq <= m->min_snap;
            if (le)
                seen_le = 1;
            if (s->op.type != KV_OP_DEL || !le || !kv_is_base(m->ver, o->level, last, klen))
                rc = kv_out_add(o, &s->op, s->seq);
        }
        if (rc == KV_OK)
            rc = kv_src_next(m, s);
    }
    if (rc == KV_OK && o->w)
        rc = kv_out_close(o);
    return rc;
}

int kv_merge(const kv_merge_t* m, const kv_plan_t* p, uint64_t first, uint64_t count, kv_batch_t* edit,
    uint64_t* written)
{
    /* Level 0 tables overlap, so each is a source; a deeper level is one run. */
    uint32_t nup = p->level ? 1u : p->nup, n = nup + 1u, i;
    kv_src_t* src = (kv_src_t*)calloc(n, sizeof *src);
    uint8_t* keys = (uint8_t*)malloc((size_t)KV_KEY_MAX * 3);
    kv_out_t o;
    int rc = KV_ENOMEM;
    memset(&o, 0, sizeof o);
    o.m = m;
    o.edit = edit;
    o.first = first;
    o.count = count;
    o.level = (uint8_t)(p->level + 1);
    o.key = keys;
    if (src && keys) {
        for (i = 0; i < nup; i++) {
            src[i].tab = &m->ver->lvl[p->level].tab[p->up + i];
            src[i].n = p->level ? p->nup : 1u;
        }
        src[nup].tab = p->ndown ? &m->ver->lvl[p->level + 1].tab[p->down] : NULL;
        src[nup].n = p->ndown;
        rc = kv_merge_run(m, src, n, &o, keys + (size_t)KV_KEY_MAX * 2);
    }
    kv_sstw_abort(o.w);
    if (src) {
        for (i = 0; i < n; i++)
            kv_src_close(&src[i]);
    }
    free(src);
    free(keys);
    *written = o.written;
    return rc;
}
