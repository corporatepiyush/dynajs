#include "ds-internal.h"
#include "ds-heap.h"
#include "ds-patricia.h"
#include "ds-chunk.h"

#define PT_NIL UINT32_MAX
#define PT_INL 16u
#define PT_PATH 64u
#define PT_CS 10u
#define PT_CM ((1u << PT_CS) - 1)
#define PT_STK 64u

typedef struct {
    uint32_t c[2];
    uint32_t bits;
    uint32_t v;
} ds_ptn;

struct dyn_patricia {
    dyn_ds_ops vops;
    dyn_chunk_t na, sa, ca;
    uint32_t root;
    int counted;
    size_t size;
    size_t kheap;
    uint64_t gen;
};

typedef struct {
    const dyn_patricia_t* t;
    uint32_t top, x, last, sp, low;
    int lost;
    uint32_t stk[PT_STK];
} pt_it;

#define PN(t, x) ((ds_ptn*)(void*)((uint32_t)(x) >> PT_CS ? (t)->na.ch[(uint32_t)(x) >> PT_CS] : (t)->na.c0) + ((uint32_t)(x) & PT_CM))
#define PT_ID(p) ((uint32_t)(uintptr_t)(p))
#define PT_PTR(i) ((void*)(uintptr_t)(i))
#define PC(t, x) (*(uint32_t*)(void*)dyn_chunk_at(&(t)->ca, (x)))

static int pt_bit(const uint8_t* key, uint32_t i)
{
    return (key[i >> 3] >> (7 - (i & 7))) & 1;
}

static uint32_t pt_common(const uint8_t* a, uint32_t abits, const uint8_t* b, uint32_t bbits)
{
    uint32_t lim = abits < bbits ? abits : bbits, i = 0;
    while (lim - i >= 64) {
        uint64_t x, y;
        memcpy(&x, a + (i >> 3), 8);
        memcpy(&y, b + (i >> 3), 8);
        if (x != y)
            break;
        i += 64;
    }
    while (lim - i >= 8 && a[i >> 3] == b[i >> 3])
        i += 8;
    while (i < lim && pt_bit(a, i) == pt_bit(b, i))
        i++;
    return i;
}

static uint8_t* pt_slot(const dyn_patricia_t* t, uint32_t v)
{
    return dyn_chunk_at(&t->sa, v);
}

static const uint8_t* pt_key(const dyn_patricia_t* t, uint32_t x)
{
    uint8_t* s = pt_slot(t, PN(t, x)->v);
    uint8_t* p;
    if (((size_t)PN(t, x)->bits + 7) / 8 <= PT_INL)
        return s;
    memcpy(&p, s, sizeof(p));
    return p;
}

static void* pt_val(const dyn_patricia_t* t, uint32_t x)
{
    return pt_slot(t, PN(t, x)->v) + PT_INL;
}

static int pt_eq(const uint8_t* a, const uint8_t* b, uint32_t bits)
{
    size_t full = bits >> 3;
    if (full && memcmp(a, b, full) != 0)
        return 0;
    if (bits & 7) {
        uint8_t m = (uint8_t)(0xFF << (8 - (bits & 7)));
        return ((a[full] ^ b[full]) & m) == 0;
    }
    return 1;
}

static uint32_t pt_node(dyn_patricia_t* t, uint32_t bits)
{
    uint32_t id = dyn_chunk_alloc(&t->na);
    if (id == PT_NIL)
        return PT_NIL;
    PN(t, id)->c[0] = PN(t, id)->c[1] = PT_NIL;
    PN(t, id)->bits = bits;
    PN(t, id)->v = PT_NIL;
    if (t->counted) {
        if (id >= t->ca.len && dyn_chunk_alloc(&t->ca) == PT_NIL) {
            dyn_chunk_release(&t->na, id);
            return PT_NIL;
        }
        PC(t, id) = 0;
    }
    return id;
}

static void pt_node_free(dyn_patricia_t* t, uint32_t id)
{
    PN(t, id)->v = PT_NIL;
    dyn_chunk_release(&t->na, id);
}

static int pt_attach(dyn_patricia_t* t, uint32_t id, const uint8_t* key, const void* val)
{
    uint32_t bits = PN(t, id)->bits, v;
    size_t kb = ((size_t)bits + 7) / 8;
    uint8_t *heap = NULL, *s, *kp;
    if (kb > PT_INL && !(heap = (uint8_t*)DYN_DS_MALLOC(kb)))
        return -1;
    v = dyn_chunk_alloc(&t->sa);
    if (v == PT_NIL) {
        DYN_DS_FREE(heap);
        return -1;
    }
    s = pt_slot(t, v);
    kp = s;
    if (heap) {
        memcpy(s, &heap, sizeof(heap));
        kp = heap;
    }
    if (kb) {
        memcpy(kp, key, kb);
        if (bits & 7)
            kp[kb - 1] &= (uint8_t)(0xFF << (8 - (bits & 7)));
    }
    ds_ops_copy(&t->vops, s + PT_INL, val);
    PN(t, id)->v = v;
    if (heap)
        t->kheap += kb;
    return 0;
}

static void pt_detach(dyn_patricia_t* t, uint32_t id)
{
    uint32_t v = PN(t, id)->v;
    uint8_t* s = pt_slot(t, v);
    ds_ops_release(&t->vops, s + PT_INL);
    if (((size_t)PN(t, id)->bits + 7) / 8 > PT_INL) {
        uint8_t* p;
        memcpy(&p, s, sizeof(p));
        DYN_DS_FREE(p);
        t->kheap -= ((size_t)PN(t, id)->bits + 7) / 8;
    }
    dyn_chunk_release(&t->sa, v);
    PN(t, id)->v = PT_NIL;
}

static uint32_t* pt_link(dyn_patricia_t* t, uint32_t p, int side)
{
    return p == PT_NIL ? &t->root : &PN(t, p)->c[side];
}

dyn_patricia_t* dyn_patricia_new(const dyn_ds_ops* val)
{
    dyn_patricia_t* t = (dyn_patricia_t*)DYN_DS_CALLOC(1, sizeof(*t));
    if (!t)
        return NULL;
    ds_ops_init(&t->vops, val);
    dyn_chunk_init(&t->sa, PT_INL + ds_align8(t->vops.size), PT_CS, 8, 1u << PT_CS);
    dyn_chunk_init(&t->na, sizeof(ds_ptn), PT_CS, 8, 1u << PT_CS);
    dyn_chunk_init(&t->ca, sizeof(uint32_t), PT_CS, 8, 1u << PT_CS);
    t->root = PT_NIL;
    return t;
}

dyn_patricia_t* dyn_patricia_new_counted(const dyn_ds_ops* val)
{
    dyn_patricia_t* t = dyn_patricia_new(val);
    if (t)
        t->counted = 1;
    return t;
}

static void pt_clear(dyn_patricia_t* t)
{
    uint32_t i;
    for (i = 0; i < t->na.len; i++)
        if (PN(t, i)->v != PT_NIL)
            pt_detach(t, i);
    dyn_chunk_destroy(&t->na);
    dyn_chunk_destroy(&t->sa);
    dyn_chunk_destroy(&t->ca);
    t->root = PT_NIL;
    t->size = 0;
}

void dyn_patricia_free(dyn_patricia_t* t)
{
    if (!t)
        return;
    pt_clear(t);
    DYN_DS_FREE(t);
}

size_t dyn_patricia_size(const dyn_patricia_t* t)
{
    return t->size;
}

static int pt_push(dyn_patricia_cursor* cur, uint32_t x)
{
    if (!cur)
        return 0;
    if (cur->n == cur->cap) {
        uint32_t nc = cur->cap ? cur->cap * 2 : 64;
        void** np = (void**)DYN_DS_REALLOC(cur->path, sizeof(void*) * nc);
        if (!np)
            return -1;
        cur->path = np;
        cur->cap = nc;
    }
    cur->path[cur->n++] = PT_PTR(x);
    return 0;
}

static void pt_push_tail(dyn_patricia_cursor* cur, uint32_t a, uint32_t b)
{
    if (!cur)
        return;
    if (pt_push(cur, a) < 0 || (b != PT_NIL && pt_push(cur, b) < 0))
        cur->n = 0;
}

static void pt_count_add(dyn_patricia_t* t, const uint8_t* key, const uint32_t* anc, uint32_t na, uint32_t target)
{
    uint32_t i, y = t->root;
    for (i = 0; i < na; i++)
        PC(t, anc[i])++;
    if (na)
        y = PN(t, anc[na - 1])->c[pt_bit(key, PN(t, anc[na - 1])->bits)];
    while (y != target) {
        const ds_ptn* n = PN(t, y);
        PC(t, y)++;
        y = n->c[pt_bit(key, n->bits)];
    }
    PC(t, y)++;
}

static int pt_put_from(dyn_patricia_t* t, uint32_t p, int side, const uint8_t* key, uint32_t bits, const void* val, dyn_patricia_cursor* cur)
{
    uint32_t x = *pt_link(t, p, side), r = PT_NIL, cpl, pth[PT_PATH], d = 0, j, na = 0;
    if (x == PT_NIL) {
        cpl = bits;
    } else {
        r = x;
        for (;;) {
            uint32_t c;
            if (d < PT_PATH)
                pth[d] = r;
            d++;
            if (PN(t, r)->bits >= bits)
                break;
            c = PN(t, r)->c[pt_bit(key, PN(t, r)->bits)];
            if (c == PT_NIL)
                break;
            r = c;
        }
        while (PN(t, r)->v == PT_NIL)
            r = PN(t, r)->c[0];
        cpl = pt_common(pt_key(t, r), PN(t, r)->bits, key, bits);
    }
    if (d && d <= PT_PATH) {
        for (j = 0; j < d && PN(t, pth[j])->bits <= cpl && PN(t, pth[j])->bits < bits; j++)
            if (pt_push(cur, pth[j]) < 0)
                return -1;
        if (p == PT_NIL)
            na = j;
        if (j) {
            p = pth[j - 1];
            side = pt_bit(key, PN(t, p)->bits);
        }
    }
    for (;;) {
        x = *pt_link(t, p, side);
        if (x == PT_NIL) {
            uint32_t id = pt_node(t, bits);
            if (id == PT_NIL)
                return -1;
            if (pt_attach(t, id, key, val) < 0) {
                pt_node_free(t, id);
                return -1;
            }
            *pt_link(t, p, side) = id;
            t->size++;
            if (t->counted)
                pt_count_add(t, key, pth, na, id);
            pt_push_tail(cur, id, PT_NIL);
            return 1;
        }
        if (PN(t, x)->bits > cpl) {
            int ob = pt_bit(pt_key(t, r), cpl);
            uint32_t mid = pt_node(t, cpl), leaf = PT_NIL;
            if (mid == PT_NIL)
                return -1;
            if (cpl == bits) {
                if (pt_attach(t, mid, key, val) < 0) {
                    pt_node_free(t, mid);
                    return -1;
                }
            } else {
                leaf = pt_node(t, bits);
                if (leaf == PT_NIL || pt_attach(t, leaf, key, val) < 0) {
                    if (leaf != PT_NIL)
                        pt_node_free(t, leaf);
                    pt_node_free(t, mid);
                    return -1;
                }
                PN(t, mid)->c[!ob] = leaf;
            }
            PN(t, mid)->c[ob] = x;
            if (t->counted)
                PC(t, mid) = PC(t, x);
            *pt_link(t, p, side) = mid;
            t->size++;
            if (t->counted)
                pt_count_add(t, key, pth, na, leaf != PT_NIL ? leaf : mid);
            pt_push_tail(cur, mid, leaf);
            return 1;
        }
        if (PN(t, x)->bits == bits) {
            int added = PN(t, x)->v == PT_NIL;
            if (added) {
                if (pt_attach(t, x, key, val) < 0)
                    return -1;
                t->size++;
                if (t->counted)
                    pt_count_add(t, key, pth, na, x);
            } else {
                void* dv = pt_val(t, x);
                if (dv != val) {
                    ds_ops_release(&t->vops, dv);
                    ds_ops_copy(&t->vops, dv, val);
                }
            }
            pt_push_tail(cur, x, PT_NIL);
            return added;
        }
        if (pt_push(cur, x) < 0)
            return -1;
        p = x;
        side = pt_bit(key, PN(t, x)->bits);
    }
}

int dyn_patricia_put(dyn_patricia_t* t, const uint8_t* key, uint32_t bits, const void* val)
{
    if (bits > DYN_PATRICIA_MAX_BITS)
        return -2;
    return pt_put_from(t, PT_NIL, 0, key, bits, val, NULL);
}

int dyn_patricia_put_cursor(dyn_patricia_t* t, dyn_patricia_cursor* cur, const uint8_t* key, uint32_t bits, const void* val)
{
    uint32_t p = PT_NIL;
    int side = 0, r;
    size_t kb = ((size_t)bits + 7) / 8;
    if (bits > DYN_PATRICIA_MAX_BITS)
        return -2;
    if (cur->owner != t || cur->gen != t->gen) {
        cur->owner = t;
        cur->gen = t->gen;
        cur->n = 0;
    }
    if (cur->n) {
        uint32_t c = pt_common(cur->key, cur->kbits, key, bits);
        while (cur->n) {
            uint32_t x = PT_ID(cur->path[cur->n - 1]), nb = PN(t, x)->bits;
            if (nb <= c) {
                if (nb == bits) {
                    cur->n--;
                    if (cur->n) {
                        p = PT_ID(cur->path[cur->n - 1]);
                        side = pt_bit(key, PN(t, p)->bits);
                    }
                } else {
                    p = x;
                    side = pt_bit(key, nb);
                }
                break;
            }
            cur->n--;
        }
    }
    r = pt_put_from(t, p, side, key, bits, val, cur);
    if (r < 0) {
        cur->n = 0;
        return r;
    }
    if (kb > cur->kcap) {
        uint8_t* nk = (uint8_t*)DYN_DS_REALLOC(cur->key, kb);
        if (!nk) {
            cur->n = 0;
            return r;
        }
        cur->key = nk;
        cur->kcap = (uint32_t)kb;
    }
    if (kb)
        memcpy(cur->key, key, kb);
    cur->kbits = bits;
    return r;
}

void dyn_patricia_cursor_free(dyn_patricia_cursor* cur)
{
    DYN_DS_FREE(cur->path);
    DYN_DS_FREE(cur->key);
    memset(cur, 0, sizeof(*cur));
}

void* dyn_patricia_get(const dyn_patricia_t* t, const uint8_t* key, uint32_t bits)
{
    uint32_t x = t->root;
    while (x != PT_NIL) {
        const ds_ptn* n = PN(t, x);
        if (n->bits >= bits) {
            if (n->bits != bits || n->v == PT_NIL || !pt_eq(pt_key(t, x), key, bits))
                return NULL;
            return pt_val(t, x);
        }
        x = n->c[pt_bit(key, n->bits)];
    }
    return NULL;
}

void* dyn_patricia_longest_prefix(const dyn_patricia_t* t, const uint8_t* key, uint32_t bits, uint32_t* matched_bits)
{
    uint32_t x = t->root, last = PT_NIL, best, cpl, cand[PT_PATH], nc = 0;
    while (x != PT_NIL) {
        const ds_ptn* n = PN(t, x);
        if (n->bits > bits)
            break;
        if (n->v != PT_NIL) {
            last = x;
            if (nc < PT_PATH)
                cand[nc] = x;
            nc++;
        }
        if (n->bits == bits)
            break;
        x = n->c[pt_bit(key, n->bits)];
    }
    if (last == PT_NIL)
        return NULL;
    cpl = pt_common(pt_key(t, last), PN(t, last)->bits, key, bits);
    best = last;
    if (cpl < PN(t, last)->bits && nc <= PT_PATH) {
        best = PT_NIL;
        for (; nc > 1 && best == PT_NIL; nc--)
            if (PN(t, cand[nc - 2])->bits <= cpl)
                best = cand[nc - 2];
        if (best == PT_NIL)
            return NULL;
    } else if (cpl < PN(t, last)->bits) {
        best = PT_NIL;
        x = t->root;
        while (x != PT_NIL && PN(t, x)->bits <= cpl) {
            if (PN(t, x)->v != PT_NIL)
                best = x;
            x = PN(t, x)->c[pt_bit(key, PN(t, x)->bits)];
        }
        if (best == PT_NIL)
            return NULL;
    }
    if (matched_bits)
        *matched_bits = PN(t, best)->bits;
    return pt_val(t, best);
}

static void pt_count_sub(dyn_patricia_t* t, const uint8_t* key, const uint32_t* anc, uint32_t na, uint32_t target)
{
    uint32_t i, y = t->root;
    if (na <= PT_PATH) {
        for (i = 0; i < na; i++)
            PC(t, anc[i])--;
    } else {
        while (y != target) {
            const ds_ptn* n = PN(t, y);
            PC(t, y)--;
            y = n->c[pt_bit(key, n->bits)];
        }
    }
    PC(t, target)--;
}

static inline __attribute__((always_inline)) int pt_remove_as(dyn_patricia_t* t, const uint8_t* key, uint32_t bits, const int counted)
{
    uint32_t x = t->root, p = PT_NIL, gp = PT_NIL, child, pth[PT_PATH], d = 0;
    int ps = 0, gs = 0;
    while (x != PT_NIL && PN(t, x)->bits < bits) {
        if (counted)
            pth[d++ & (PT_PATH - 1)] = x;
        gp = p;
        gs = ps;
        p = x;
        ps = pt_bit(key, PN(t, x)->bits);
        x = PN(t, x)->c[ps];
    }
    if (x == PT_NIL || PN(t, x)->bits != bits || PN(t, x)->v == PT_NIL || !pt_eq(pt_key(t, x), key, bits))
        return 0;
    t->gen++;
    if (counted)
        pt_count_sub(t, key, pth, d, x);
    pt_detach(t, x);
    t->size--;
    if (t->size == 0) {
        pt_clear(t);
        return 1;
    }
    if (PN(t, x)->c[0] != PT_NIL && PN(t, x)->c[1] != PT_NIL)
        return 1;
    child = PN(t, x)->c[0] != PT_NIL ? PN(t, x)->c[0] : PN(t, x)->c[1];
    *pt_link(t, p, ps) = child;
    pt_node_free(t, x);
    if (child == PT_NIL && p != PT_NIL && PN(t, p)->v == PT_NIL) {
        *pt_link(t, gp, gs) = PN(t, p)->c[!ps];
        pt_node_free(t, p);
    }
    return 1;
}

static __attribute__((noinline)) int pt_remove_counted(dyn_patricia_t* t, const uint8_t* key, uint32_t bits)
{
    return pt_remove_as(t, key, bits, 1);
}

int dyn_patricia_remove(dyn_patricia_t* t, const uint8_t* key, uint32_t bits)
{
    return t->counted ? pt_remove_counted(t, key, bits) : pt_remove_as(t, key, bits, 0);
}

static void pt_it_init(pt_it* it, const dyn_patricia_t* t, uint32_t top)
{
    it->t = t;
    it->top = it->x = top;
    it->last = PT_NIL;
    it->sp = it->low = 0;
    it->lost = 0;
}

static void pt_it_push(pt_it* it, uint32_t y)
{
    it->stk[it->sp++ & (PT_STK - 1)] = y;
    if (it->sp - it->low > PT_STK) {
        it->low++;
        it->lost = 1;
    }
}

static void pt_it_refill(pt_it* it)
{
    const uint8_t* key = pt_key(it->t, it->last);
    uint32_t y = it->top;
    it->lost = 0;
    while (y != it->last) {
        const ds_ptn* n = PN(it->t, y);
        int s = pt_bit(key, n->bits);
        if (!s && n->c[1] != PT_NIL)
            pt_it_push(it, n->c[1]);
        y = n->c[s];
    }
}

static inline uint32_t pt_it_next(pt_it* it)
{
    for (;;) {
        uint32_t x = it->x;
        const ds_ptn* n;
        if (x == PT_NIL) {
            if (it->sp == it->low) {
                if (it->lost)
                    pt_it_refill(it);
                if (it->sp == it->low)
                    return PT_NIL;
            }
            x = it->stk[--it->sp & (PT_STK - 1)];
        }
        n = PN(it->t, x);
        if (n->c[0] == PT_NIL) {
            it->x = n->c[1];
        } else {
            if (n->c[1] != PT_NIL)
                pt_it_push(it, n->c[1]);
            it->x = n->c[0];
        }
        if (n->v != PT_NIL) {
            it->last = x;
            return x;
        }
    }
}

static uint32_t pt_subtree(const dyn_patricia_t* t, const uint8_t* prefix, uint32_t bits)
{
    uint32_t x = t->root;
    while (x != PT_NIL) {
        if (PN(t, x)->bits >= bits) {
            uint32_t r = x;
            while (PN(t, r)->v == PT_NIL)
                r = PN(t, r)->c[0];
            return pt_common(pt_key(t, r), PN(t, r)->bits, prefix, bits) < bits ? PT_NIL : x;
        }
        x = PN(t, x)->c[pt_bit(prefix, PN(t, x)->bits)];
    }
    return PT_NIL;
}

int dyn_patricia_walk(const dyn_patricia_t* t, const uint8_t* prefix, uint32_t bits, dyn_patricia_visit fn, void* ud)
{
    uint32_t x = pt_subtree(t, prefix, bits);
    pt_it it;
    int r;
    pt_it_init(&it, t, x);
    while ((x = pt_it_next(&it)) != PT_NIL)
        if ((r = fn(pt_key(t, x), PN(t, x)->bits, pt_val(t, x), ud)) != 0)
            return r;
    return 0;
}

int dyn_patricia_has_prefix(const dyn_patricia_t* t, const uint8_t* prefix, uint32_t bits)
{
    return pt_subtree(t, prefix, bits) != PT_NIL;
}

size_t dyn_patricia_count_prefix(const dyn_patricia_t* t, const uint8_t* prefix, uint32_t bits)
{
    uint32_t x = pt_subtree(t, prefix, bits);
    pt_it it;
    size_t n = 0;
    if (x == PT_NIL || t->counted)
        return x == PT_NIL ? 0 : PC(t, x);
    pt_it_init(&it, t, x);
    while (pt_it_next(&it) != PT_NIL)
        n++;
    return n;
}

void dyn_patricia_clear(dyn_patricia_t* t)
{
    pt_clear(t);
    t->gen++;
}

uint64_t dyn_patricia_mem(const dyn_patricia_t* t)
{
    return (uint64_t)sizeof(*t) + dyn_chunk_bytes(&t->na) + dyn_chunk_bytes(&t->sa) + dyn_chunk_bytes(&t->ca) + t->kheap;
}

static int pt_chunk_clone(dyn_chunk_t* d, const dyn_chunk_t* s)
{
    uint32_t full = 1u << s->shift, k, nch = (uint32_t)(((uint64_t)s->cap + full - 1) >> s->shift);
    *d = *s;
    d->c0 = NULL;
    d->ch = NULL;
    d->nch = d->tcap = 0;
    if (!nch) {
        d->len = 0;
        return 0;
    }
    d->ch = (uint8_t**)DYN_DS_CALLOC(nch, sizeof(uint8_t*));
    if (!d->ch)
        return -1;
    d->nch = d->tcap = nch;
    for (k = 0; k < nch; k++) {
        size_t ents = k || s->cap > full ? full : s->cap, base = (size_t)k * full;
        size_t used = s->len > base ? s->len - base : 0;
        d->ch[k] = (uint8_t*)DYN_DS_MALLOC(ents * s->esz);
        if (!d->ch[k])
            return -1;
        memcpy(d->ch[k], s->ch[k], (used < ents ? used : ents) * s->esz);
    }
    d->c0 = d->ch[0];
    return 0;
}

static int pt_clone_slot(dyn_patricia_t* t, const dyn_patricia_t* src, uint32_t id)
{
    uint8_t* s = pt_slot(t, PN(t, id)->v);
    const uint8_t* from = pt_slot(src, PN(t, id)->v);
    size_t kb = ((size_t)PN(t, id)->bits + 7) / 8;
    if (kb > PT_INL) {
        uint8_t* heap = (uint8_t*)DYN_DS_MALLOC(kb);
        if (!heap)
            return -1;
        memcpy(heap, pt_key(src, id), kb);
        memcpy(s, &heap, sizeof(heap));
        t->kheap += kb;
    }
    ds_ops_copy(&t->vops, s + PT_INL, from + PT_INL);
    return 0;
}

static void pt_drop_chunks(dyn_patricia_t* t)
{
    dyn_chunk_destroy(&t->na);
    dyn_chunk_destroy(&t->sa);
    dyn_chunk_destroy(&t->ca);
    DYN_DS_FREE(t);
}

dyn_patricia_t* dyn_patricia_clone(const dyn_patricia_t* src)
{
    dyn_patricia_t* t;
    uint32_t i, j;
    if (src->vops.release && !src->vops.copy)
        return NULL;
    t = (dyn_patricia_t*)DYN_DS_MALLOC(sizeof(*t));
    if (!t)
        return NULL;
    *t = *src;
    t->kheap = 0;
    t->gen = 0;
    dyn_chunk_init(&t->sa, src->sa.esz, PT_CS, 8, 1u << PT_CS);
    dyn_chunk_init(&t->ca, sizeof(uint32_t), PT_CS, 8, 1u << PT_CS);
    if (pt_chunk_clone(&t->na, &src->na) < 0 || pt_chunk_clone(&t->sa, &src->sa) < 0 || pt_chunk_clone(&t->ca, &src->ca) < 0) {
        pt_drop_chunks(t);
        return NULL;
    }
    for (i = 0; i < t->na.len; i++) {
        if (PN(t, i)->v == PT_NIL || pt_clone_slot(t, src, i) == 0)
            continue;
        for (j = 0; j < i; j++)
            if (PN(t, j)->v != PT_NIL)
                pt_detach(t, j);
        pt_drop_chunks(t);
        return NULL;
    }
    return t;
}

static int pt_val_eq(const dyn_ds_ops* o, const void* a, const void* b)
{
    if (o->eq)
        return o->eq(a, b, o->ud);
    if (o->cmp)
        return o->cmp(a, b, o->ud) == 0;
    return !o->size || memcmp(a, b, o->size) == 0;
}

int dyn_patricia_equal(const dyn_patricia_t* a, const dyn_patricia_t* b)
{
    pt_it ia, ib;
    uint32_t x, y;
    if (a->size != b->size || a->vops.size != b->vops.size)
        return 0;
    pt_it_init(&ia, a, a->root);
    pt_it_init(&ib, b, b->root);
    while ((x = pt_it_next(&ia)) != PT_NIL) {
        y = pt_it_next(&ib);
        if (PN(a, x)->bits != PN(b, y)->bits || !pt_eq(pt_key(a, x), pt_key(b, y), PN(a, x)->bits) || !pt_val_eq(&a->vops, pt_val(a, x), pt_val(b, y)))
            return 0;
    }
    return 1;
}

int dyn_patricia_encode(const dyn_patricia_t* t, const dyn_ds_sink* s, int values)
{
    dyn_ds_wbuf w;
    pt_it it;
    uint32_t x;
    size_t take = values ? t->vops.size : 0;
    if (values && (t->vops.copy || t->vops.release))
        return -4;
    dyn_ds_wbuf_init(&w, s);
    dyn_ds_wbuf_put(&w, t->size, 4);
    pt_it_init(&it, t, t->root);
    while (!w.err && (x = pt_it_next(&it)) != PT_NIL) {
        uint32_t bits = PN(t, x)->bits;
        dyn_ds_wbuf_put(&w, bits, 4);
        dyn_ds_wbuf_bytes(&w, pt_key(t, x), ((size_t)bits + 7) / 8);
        if (take)
            dyn_ds_wbuf_bytes(&w, (const uint8_t*)pt_val(t, x), take);
    }
    return dyn_ds_wbuf_end(&w);
}

static int pt_follows(const uint8_t* prev, uint32_t pbits, const uint8_t* key, uint32_t bits)
{
    uint32_t c = pt_common(prev, pbits, key, bits);
    if (c == pbits)
        return bits > pbits;
    return c < bits && pt_bit(key, c);
}

typedef struct {
    uint8_t* p;
    size_t cap;
} pt_buf;

static int pt_buf_fit(pt_buf* b, size_t n)
{
    size_t nc = b->cap ? b->cap : 64;
    uint8_t* np;
    if (b->p && n <= b->cap)
        return 0;
    while (nc < n)
        nc *= 2;
    np = (uint8_t*)DYN_DS_REALLOC(b->p, nc);
    if (!np)
        return -1;
    b->p = np;
    b->cap = nc;
    return 0;
}

static int pt_read_entry(const dyn_ds_source* s, pt_buf* key, uint32_t* bits, uint8_t* cell, size_t take)
{
    uint64_t b;
    size_t kb;
    if (dyn_ds_src_le(s, 4, &b) < 0 || b > DYN_PATRICIA_MAX_BITS)
        return -3;
    kb = (size_t)((b + 7) / 8);
    if (kb > s->left(s->ud) || (kb > PT_INL && s->charge(s->ud, kb) < 0))
        return -3;
    if (pt_buf_fit(key, kb) < 0)
        return -1;
    if (kb && s->get(s->ud, key->p, kb) < 0)
        return -3;
    if ((b & 7) && (key->p[kb - 1] & (0xFFu >> (b & 7))))
        return -3;
    if (take && s->get(s->ud, cell, take) < 0)
        return -3;
    *bits = (uint32_t)b;
    return 0;
}

int dyn_patricia_decode(dyn_patricia_t* t, const dyn_ds_source* s, int values)
{
    uint64_t n, i;
    size_t vs = t->vops.size, take = values ? vs : 0;
    pt_buf key = { NULL, 0 }, prev = { NULL, 0 };
    dyn_patricia_cursor cur;
    uint8_t* cell;
    uint32_t bits = 0, pbits = 0;
    int rc = 0;
    if (t->size || (values && (t->vops.copy || t->vops.release)))
        return -4;
    if (dyn_ds_src_le(s, 4, &n) < 0 || n > s->left(s->ud) / (4 + take))
        return -3;
    if (s->charge(s->ud, n * (2 * (sizeof(ds_ptn) + (t->counted ? sizeof(uint32_t) : 0)) + PT_INL + ds_align8(vs))) < 0)
        return -3;
    if (!n)
        return 0;
    memset(&cur, 0, sizeof(cur));
    cell = (uint8_t*)DYN_DS_CALLOC(1, vs ? vs : 1);
    if (!cell)
        return -1;
    for (i = 0; i < n && !rc; i++) {
        pt_buf swap;
        rc = pt_read_entry(s, &key, &bits, cell, take);
        if (rc)
            break;
        if (i && !pt_follows(prev.p, pbits, key.p, bits))
            rc = -3;
        else if (dyn_patricia_put_cursor(t, &cur, key.p, bits, cell) < 0)
            rc = -1;
        swap = prev;
        prev = key;
        key = swap;
        pbits = bits;
    }
    if (rc)
        dyn_patricia_clear(t);
    dyn_patricia_cursor_free(&cur);
    DYN_DS_FREE(key.p);
    DYN_DS_FREE(prev.p);
    DYN_DS_FREE(cell);
    return rc;
}

static uint32_t pt_free_slots(const dyn_chunk_t* a, uint8_t* seen)
{
    uint32_t id = a->freeh, n = 0;
    while (id != PT_NIL) {
        if (id >= a->len || seen[id])
            return PT_NIL;
        seen[id] = 1;
        n++;
        memcpy(&id, dyn_chunk_at(a, id), sizeof(id));
    }
    return n;
}

static int pt_check_node(const dyn_patricia_t* t, uint32_t x, uint32_t* rep, uint8_t* vseen, size_t* nval, size_t* kh)
{
    const ds_ptn* n = PN(t, x);
    uint32_t sum = 0;
    int s;
    if (n->bits > DYN_PATRICIA_MAX_BITS || (t->counted && x >= t->ca.len))
        return -3;
    if (n->v != PT_NIL) {
        const uint8_t* k;
        size_t kb = ((size_t)n->bits + 7) / 8;
        if (n->v >= t->sa.len || vseen[n->v])
            return -3;
        vseen[n->v] = 1;
        k = pt_key(t, x);
        if ((n->bits & 7) && (k[kb - 1] & (0xFFu >> (n->bits & 7))))
            return -3;
        if (kb > PT_INL)
            *kh += kb;
        rep[x] = x;
        sum = (uint32_t)t->counted;
        ++*nval;
    } else {
        if (n->c[0] == PT_NIL || n->c[1] == PT_NIL)
            return -3;
        rep[x] = rep[n->c[0]];
    }
    for (s = 0; s < 2; s++) {
        uint32_t c = n->c[s], k;
        if (c == PT_NIL)
            continue;
        if (PN(t, c)->bits <= n->bits)
            return -3;
        k = rep[c];
        if (pt_common(pt_key(t, rep[x]), n->bits, pt_key(t, k), n->bits) < n->bits || pt_bit(pt_key(t, k), n->bits) != s)
            return -3;
        if (t->counted)
            sum += PC(t, c);
    }
    return !t->counted || PC(t, x) == sum ? 0 : -3;
}

static int pt_check_all(const dyn_patricia_t* t, uint32_t* ord, uint32_t* rep, uint8_t* seen, uint8_t* vseen)
{
    uint32_t len = t->na.len, head = 0, tail = 0, nfree, vfree, i;
    size_t nval = 0, kh = 0;
    int s;
    nfree = pt_free_slots(&t->na, seen);
    vfree = pt_free_slots(&t->sa, vseen);
    if (nfree == PT_NIL || vfree == PT_NIL)
        return -3;
    if (t->root != PT_NIL) {
        if (t->root >= len || seen[t->root])
            return -3;
        seen[t->root] = 1;
        ord[tail++] = t->root;
    }
    while (head < tail) {
        const ds_ptn* n = PN(t, ord[head]);
        head++;
        for (s = 0; s < 2; s++) {
            uint32_t c = n->c[s];
            if (c == PT_NIL)
                continue;
            if (c >= len || seen[c])
                return -3;
            seen[c] = 1;
            ord[tail++] = c;
        }
    }
    for (i = tail; i-- > 0;)
        if (pt_check_node(t, ord[i], rep, vseen, &nval, &kh))
            return -3;
    if (nval != t->size || kh != t->kheap || (t->root == PT_NIL ? t->size != 0 : t->counted && PC(t, t->root) != t->size))
        return -3;
    return (size_t)nfree + tail == len && (size_t)vfree + nval == t->sa.len ? 0 : -3;
}

int dyn_patricia_check(const dyn_patricia_t* t)
{
    size_t len = (size_t)t->na.len + 1, vlen = (size_t)t->sa.len + 1;
    uint32_t* ord = (uint32_t*)DYN_DS_MALLOC(len * sizeof(*ord));
    uint32_t* rep = (uint32_t*)DYN_DS_MALLOC(len * sizeof(*rep));
    uint8_t* seen = (uint8_t*)DYN_DS_CALLOC(len, 1);
    uint8_t* vseen = (uint8_t*)DYN_DS_CALLOC(vlen, 1);
    int rc = ord && rep && seen && vseen ? pt_check_all(t, ord, rep, seen, vseen) : -1;
    DYN_DS_FREE(ord);
    DYN_DS_FREE(rep);
    DYN_DS_FREE(seen);
    DYN_DS_FREE(vseen);
    return rc;
}
