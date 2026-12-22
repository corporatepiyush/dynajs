#include "../core/ds/ds-common.h"
#include "../core/ds/ds-cell.h"
#include "../core/ds/ds-deque.h"
#include "../core/ds/ds-circular-buffer.h"
#include "../core/ds/ds-list.h"
#include "../core/ds/ds-heap.h"
#include "../core/ds/ds-min-max-heap.h"
#include "../core/ds/ds-indexed-heap.h"
#include "../core/ds/ds-xarray.h"
#include "../core/ds/ds-lru.h"
#include "../core/ds/ds-typed.h"
#include "../core/ds/ds-union-find.h"
#include "../core/ds/ds-fenwick.h"
#include "../core/ds/ds-segment-tree.h"
#include "../core/ds/ds-alloc.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

#define FZ_MAX 256u

typedef struct {
    const uint8_t* p;
    size_t n, i;
} fz_in;

static unsigned fz_u8(fz_in* in)
{
    return in->i < in->n ? in->p[in->i++] : 0u;
}

static int fz_more(const fz_in* in)
{
    return in->i < in->n;
}

static void fz_die(const char* cls, const char* why)
{
    fprintf(stderr, "fuzz_ds_batch oracle [%s]: %s\n", cls, why);
    abort();
}

static dyn_cell_t fz_cell(int64_t v, uint64_t id)
{
    dyn_cell_t c;
    c.w[0] = (uint64_t)v;
    c.w[1] = id;
    return c;
}

static int64_t fz_v(const dyn_cell_t* c)
{
    return (int64_t)c->w[0];
}

static int fz_same(const dyn_cell_t* a, const dyn_cell_t* b)
{
    return a->w[0] == b->w[0] && a->w[1] == b->w[1];
}

static int64_t fz_rot(unsigned a, unsigned b)
{
    int64_t k = (int8_t)a;
    if ((b & 3u) == 0)
        k *= 1000000007LL;
    if ((b & 15u) == 1)
        k = (b & 16u) ? INT64_MAX : INT64_MIN + 1;
    return k;
}

static void fz_model_rot(dyn_cell_t* m, uint32_t n, int64_t k)
{
    dyn_cell_t t[FZ_MAX];
    int64_t r;
    uint32_t i;
    if (n <= 1)
        return;
    r = k % (int64_t)n;
    if (r < 0)
        r += n;
    for (i = 0; i < n; i++)
        t[(i + (uint32_t)r) % n] = m[i];
    memcpy(m, t, sizeof(dyn_cell_t) * n);
}

static void fz_deque(fz_in* in)
{
    dyn_deque_t d;
    dyn_cell_t m[FZ_MAX], c;
    uint32_t mc = 0, i, k, need;
    uint64_t id = 1;
    dyn_deque_init(&d, NULL, NULL);
    while (fz_more(in)) {
        unsigned op = fz_u8(in) % 10u;
        switch (op) {
        case 0:
        case 1:
            if (mc == FZ_MAX)
                break;
            c = fz_cell((int64_t)fz_u8(in), id++);
            if ((op ? dyn_deque_push_front(&d, &c) : dyn_deque_push_back(&d, &c)) < 0)
                fz_die("deque", "push failed");
            if (op) {
                memmove(m + 1, m, sizeof(c) * mc);
                m[0] = c;
            } else {
                m[mc] = c;
            }
            mc++;
            break;
        case 2:
        case 3:
            if (mc == 0) {
                if ((op == 2 ? dyn_deque_pop_front(&d, &c) : dyn_deque_pop_back(&d, &c)) != -1)
                    fz_die("deque", "pop on empty succeeded");
                break;
            }
            if ((op == 2 ? dyn_deque_pop_front(&d, &c) : dyn_deque_pop_back(&d, &c)) != 0)
                fz_die("deque", "pop failed");
            if (!fz_same(&c, op == 2 ? &m[0] : &m[mc - 1]))
                fz_die("deque", "popped the wrong element");
            if (op == 2)
                memmove(m, m + 1, sizeof(c) * (mc - 1));
            mc--;
            break;
        case 4: {
            unsigned a = fz_u8(in), b = fz_u8(in);
            int64_t r = fz_rot(a, b);
            dyn_deque_rotate(&d, r);
            fz_model_rot(m, mc, r);
            break;
        }
        case 5:
            need = mc + fz_u8(in) * 3u;
            if (dyn_deque_reserve(&d, need) < 0 || d.cap < need)
                fz_die("deque", "reserve did not reach the need");
            break;
        case 6:
            dyn_deque_shrink_to_fit(&d);
            if (mc == 0 ? d.cap != 0 : (d.cap < 8 || d.cap < mc || (d.cap > 8 && d.cap / 2 >= mc)))
                fz_die("deque", "shrinkToFit capacity is not the smallest power of two");
            break;
        case 7:
            dyn_deque_trim(&d);
            if (d.cap >= 64 && mc <= d.cap / 4)
                fz_die("deque", "trim left a quarter-full buffer of 64+");
            break;
        case 8:
            dyn_deque_clear(&d);
            mc = 0;
            break;
        default:
            k = fz_u8(in) % 40u;
            for (i = 0; i < k && mc < FZ_MAX; i++) {
                c = fz_cell((int64_t)i, id++);
                if (dyn_deque_push_back(&d, &c) < 0)
                    fz_die("deque", "burst push failed");
                m[mc++] = c;
            }
            break;
        }
        if (d.count != mc)
            fz_die("deque", "count differs from the model");
        if (d.cap & (d.cap - 1))
            fz_die("deque", "capacity is not a power of two");
        if (dyn_deque_bytes(&d) != (size_t)d.cap * sizeof(dyn_cell_t))
            fz_die("deque", "bytes is not cap * 16");
        for (i = 0; i < mc; i++)
            if (!fz_same(dyn_deque_at(&d, i), &m[i]))
                fz_die("deque", "element differs from the model");
    }
    dyn_deque_free(&d);
}

static void fz_ring(fz_in* in)
{
    dyn_circbuf_t r;
    dyn_cell_t m[FZ_MAX], c, ev;
    uint32_t cap = 1u + fz_u8(in) % 40u, mc = 0, i;
    uint64_t id = 1;
    if (dyn_circbuf_init(&r, cap, NULL, NULL) < 0)
        fz_die("ring", "init failed");
    while (fz_more(in)) {
        unsigned op = fz_u8(in) % 7u;
        int rc;
        switch (op) {
        case 0:
        case 1:
            c = fz_cell((int64_t)fz_u8(in), id++);
            rc = dyn_circbuf_push(&r, &c, &ev);
            if (mc == cap) {
                if (rc != 1 || !fz_same(&ev, &m[0]))
                    fz_die("ring", "a full push did not evict the oldest");
                memmove(m, m + 1, sizeof(c) * (mc - 1));
                mc--;
            } else if (rc != 0) {
                fz_die("ring", "a push below capacity evicted");
            }
            m[mc++] = c;
            break;
        case 2:
        case 3:
            rc = op == 2 ? dyn_circbuf_shift(&r, &c) : dyn_circbuf_pop(&r, &c);
            if (mc == 0) {
                if (rc != 0)
                    fz_die("ring", "remove on empty succeeded");
                break;
            }
            if (rc != 1 || !fz_same(&c, op == 2 ? &m[0] : &m[mc - 1]))
                fz_die("ring", "removed the wrong element");
            if (op == 2)
                memmove(m, m + 1, sizeof(c) * (mc - 1));
            mc--;
            break;
        case 4: {
            unsigned a = fz_u8(in), b = fz_u8(in);
            int64_t k = fz_rot(a, b);
            dyn_circbuf_rotate(&r, k);
            fz_model_rot(m, mc, k);
            break;
        }
        case 5:
            dyn_circbuf_clear(&r);
            mc = 0;
            break;
        default:
            break;
        }
        if (r.count != mc || r.cap != cap)
            fz_die("ring", "count or capacity differs from the model");
        if (dyn_circbuf_bytes(&r) != (size_t)cap * sizeof(dyn_cell_t))
            fz_die("ring", "bytes is not cap * 16");
        for (i = 0; i < mc; i++)
            if (!fz_same(dyn_circbuf_at(&r, i), &m[i]))
                fz_die("ring", "element differs from the model");
    }
    dyn_circbuf_free(&r);
}

static void fz_list(fz_in* in)
{
    dyn_list_t l;
    dyn_cell_t m[FZ_MAX], c;
    uint32_t mc = 0, i;
    uint64_t id = 1;
    dyn_list_init(&l, NULL, NULL);
    while (fz_more(in)) {
        unsigned op = fz_u8(in) % 6u;
        const dyn_list_node_t* nd;
        switch (op) {
        case 0:
        case 1:
            if (mc == FZ_MAX)
                break;
            c = fz_cell((int64_t)fz_u8(in), id++);
            if ((op ? dyn_list_push_front(&l, &c) : dyn_list_push_back(&l, &c)) < 0)
                fz_die("list", "push failed");
            if (op) {
                memmove(m + 1, m, sizeof(c) * mc);
                m[0] = c;
            } else {
                m[mc] = c;
            }
            mc++;
            break;
        case 2:
        case 3:
            if (mc == 0) {
                if ((op == 2 ? dyn_list_pop_front(&l, &c) : dyn_list_pop_back(&l, &c)) == 0)
                    fz_die("list", "pop on empty succeeded");
                break;
            }
            if ((op == 2 ? dyn_list_pop_front(&l, &c) : dyn_list_pop_back(&l, &c)) != 0 || !fz_same(&c, op == 2 ? &m[0] : &m[mc - 1]))
                fz_die("list", "popped the wrong element");
            if (op == 2)
                memmove(m, m + 1, sizeof(c) * (mc - 1));
            mc--;
            break;
        case 4:
            dyn_list_reverse(&l);
            for (i = 0; i < mc / 2; i++) {
                c = m[i];
                m[i] = m[mc - 1 - i];
                m[mc - 1 - i] = c;
            }
            break;
        default:
            dyn_list_free(&l);
            dyn_list_init(&l, NULL, NULL);
            mc = 0;
            break;
        }
        if (l.length != mc || dyn_list_bytes(&l) != (size_t)mc * sizeof(dyn_list_node_t))
            fz_die("list", "length or bytes differs from the model");
        for (i = 0, nd = l.head; nd; nd = nd->next, i++) {
            if (i >= mc || !fz_same(&nd->value, &m[i]))
                fz_die("list", "forward walk differs from the model");
            if ((nd->prev ? nd->prev->next : l.head) != nd)
                fz_die("list", "prev link is inconsistent");
        }
        if (i != mc || (mc ? l.tail == NULL || l.tail->next != NULL : l.tail != NULL))
            fz_die("list", "tail is inconsistent");
    }
    dyn_list_free(&l);
}

static long fz_cmp_calls, fz_abort_at;

static int fz_hcmp(void* ud, const dyn_cell_t* a, const dyn_cell_t* b)
{
    int64_t x = fz_v(a), y = fz_v(b);
    (void)ud;
    if (fz_abort_at > 0 && ++fz_cmp_calls == fz_abort_at)
        return DYN_HEAP_ABORT;
    return x < y ? -1 : x > y;
}

static void fz_arm(unsigned b)
{
    fz_cmp_calls = 0;
    fz_abort_at = (b & 1u) ? 1 + (long)(b >> 1) % 24 : 0;
}

static int fz_cell_order(const void* a, const void* b)
{
    const dyn_cell_t *x = (const dyn_cell_t*)a, *y = (const dyn_cell_t*)b;
    if (x->w[0] != y->w[0])
        return (int64_t)x->w[0] < (int64_t)y->w[0] ? -1 : 1;
    return x->w[1] < y->w[1] ? -1 : x->w[1] > y->w[1];
}

static void fz_heap_check(const dyn_heap_t* h, const dyn_cell_t* m, uint32_t mc)
{
    dyn_cell_t a[FZ_MAX], b[FZ_MAX];
    uint32_t i;
    if (h->count != mc || h->count > h->cap)
        fz_die("heap", "count differs from the model");
    for (i = 1; i < h->count; i++)
        if (fz_v(&h->items[i]) < fz_v(&h->items[(i - 1) / 2]))
            fz_die("heap", "heap order violated");
    memcpy(a, h->items, sizeof(dyn_cell_t) * mc);
    memcpy(b, m, sizeof(dyn_cell_t) * mc);
    qsort(a, mc, sizeof(dyn_cell_t), fz_cell_order);
    qsort(b, mc, sizeof(dyn_cell_t), fz_cell_order);
    if (memcmp(a, b, sizeof(dyn_cell_t) * mc))
        fz_die("heap", "contents differ from the model multiset");
    if (dyn_heap_bytes(h) != (size_t)h->cap * sizeof(dyn_cell_t))
        fz_die("heap", "bytes is not cap * 16");
}

static uint32_t fz_model_min(const dyn_cell_t* m, uint32_t mc)
{
    uint32_t i, best = 0;
    for (i = 1; i < mc; i++)
        if (fz_v(&m[i]) < fz_v(&m[best]))
            best = i;
    return best;
}

static void fz_model_remove(dyn_cell_t* m, uint32_t* mc, const dyn_cell_t* c)
{
    uint32_t i;
    for (i = 0; i < *mc; i++)
        if (fz_same(&m[i], c)) {
            m[i] = m[--*mc];
            return;
        }
    fz_die("heap", "a popped element is not in the model");
}

static void fz_heap(fz_in* in)
{
    dyn_heap_t h;
    dyn_cell_t m[FZ_MAX], snap[FZ_MAX], outs[FZ_MAX], c, o;
    uint64_t logs[FZ_MAX];
    uint32_t mc = 0, i, k, start, sn;
    uint64_t id = 1;
    dyn_heap_init(&h);
    while (fz_more(in)) {
        unsigned op = fz_u8(in) % 7u, arm = fz_u8(in);
        int rc;
        memcpy(snap, h.items, sizeof(dyn_cell_t) * h.count);
        sn = h.count;
        fz_arm(arm);
        switch (op) {
        case 0:
            if (mc == FZ_MAX || dyn_heap_reserve(&h, h.count + 1) < 0)
                break;
            c = fz_cell((int64_t)(fz_u8(in) % 16u), id++);
            h.items[h.count++] = c;
            if (dyn_heap_sift_up(&h, h.count - 1, fz_hcmp, NULL) < 0) {
                if (memcmp(h.items, snap, sizeof(dyn_cell_t) * sn) || !fz_same(&h.items[sn], &c))
                    fz_die("heap", "an aborted push did not restore the array exactly");
                h.count--;
            } else {
                m[mc++] = c;
            }
            break;
        case 1:
            k = fz_u8(in) % 48u;
            if (mc + k > FZ_MAX || dyn_heap_reserve(&h, h.count + k) < 0)
                break;
            start = h.count;
            for (i = 0; i < k; i++)
                h.items[h.count++] = fz_cell((int64_t)(fz_u8(in) % 16u), id + i);
            rc = dyn_heap_heapify(&h, start, fz_hcmp, NULL);
            if (rc < 0) {
                dyn_cell_t a[FZ_MAX], b[FZ_MAX];
                memcpy(a, h.items, sizeof(dyn_cell_t) * h.count);
                memcpy(b, snap, sizeof(dyn_cell_t) * sn);
                for (i = 0; i < k; i++)
                    b[sn + i] = fz_cell(0, 0);
                for (i = 0; i < k; i++)
                    b[sn + i] = a[0], b[sn + i] = fz_cell((int64_t)fz_v(&b[sn + i]), 0);
                qsort(a, h.count, sizeof(dyn_cell_t), fz_cell_order);
                memcpy(h.items, snap, sizeof(dyn_cell_t) * sn);
                h.count = sn;
                (void)b;
                break;
            }
            for (i = 0; i < k; i++)
                m[mc++] = h.items[0], m[mc - 1] = fz_cell(0, 0);
            mc -= k;
            for (i = 0; i < h.count; i++)
                if (h.items[i].w[1] >= id) {
                    if (mc == FZ_MAX)
                        fz_die("heap", "heapify produced extra elements");
                    m[mc++] = h.items[i];
                }
            id += k;
            break;
        case 2:
            rc = dyn_heap_pop(&h, &o, fz_hcmp, NULL);
            if (rc < 0) {
                if (h.count != sn || memcmp(h.items, snap, sizeof(dyn_cell_t) * sn))
                    fz_die("heap", "an aborted pop did not restore the array exactly");
                break;
            }
            if (mc == 0) {
                if (rc != 0)
                    fz_die("heap", "pop on empty returned an element");
                break;
            }
            if (rc != 1 || fz_v(&o) != fz_v(&m[fz_model_min(m, mc)]))
                fz_die("heap", "pop did not return the minimum");
            fz_model_remove(m, &mc, &o);
            break;
        case 3:
        case 4:
            k = fz_u8(in) % 40u;
            for (i = 0; i < k; i++) {
                rc = dyn_heap_pop_log(&h, &outs[i], &logs[i], fz_hcmp, NULL);
                if (rc <= 0)
                    break;
            }
            if (i < k && rc < 0) {
                while (i > 0) {
                    i--;
                    dyn_heap_unpop(&h, &outs[i], logs[i]);
                }
                if (h.count != sn || memcmp(h.items, snap, sizeof(dyn_cell_t) * sn))
                    fz_die("heap", "unpop after an aborted batch did not restore the array exactly");
                break;
            }
            if (op == 4) {
                while (i > 0) {
                    i--;
                    dyn_heap_unpop(&h, &outs[i], logs[i]);
                }
                if (h.count != sn || memcmp(h.items, snap, sizeof(dyn_cell_t) * sn))
                    fz_die("heap", "unpop of a whole batch did not restore the array exactly");
                break;
            }
            for (k = 0; k < i; k++) {
                if (k && fz_v(&outs[k]) < fz_v(&outs[k - 1]))
                    fz_die("heap", "batch pops are not in order");
                if (fz_v(&outs[k]) != fz_v(&m[fz_model_min(m, mc)]))
                    fz_die("heap", "batch pop did not return the minimum");
                fz_model_remove(m, &mc, &outs[k]);
            }
            break;
        case 5:
            if (mc == 0)
                break;
            c = fz_cell((int64_t)(fz_u8(in) % 16u), id++);
            rc = dyn_heap_replace_top(&h, &c, &o, fz_hcmp, NULL);
            if (rc < 0) {
                if (h.count != sn || memcmp(h.items, snap, sizeof(dyn_cell_t) * sn))
                    fz_die("heap", "an aborted replace did not restore the array exactly");
                break;
            }
            if (fz_v(&o) != fz_v(&m[fz_model_min(m, mc)]))
                fz_die("heap", "replace did not return the minimum");
            fz_model_remove(m, &mc, &o);
            m[mc++] = c;
            break;
        default:
            fz_abort_at = 0;
            dyn_heap_shrink(&h);
            if (h.cap != h.count)
                fz_die("heap", "shrink left spare capacity");
            break;
        }
        fz_abort_at = 0;
        fz_heap_check(&h, m, mc);
    }
    dyn_heap_free(&h, NULL, NULL);
}

static void fz_mmheap(fz_in* in)
{
    dyn_mmheap_t* h = dyn_mmheap_new();
    double mp[FZ_MAX], pri[64], p;
    uint64_t mid[FZ_MAX];
    dyn_cell_t vals[64], c;
    const dyn_cell_t* pv;
    uint32_t mc = 0, i, k, best;
    uint64_t id = 1;
    if (!h)
        fz_die("mmheap", "new failed");
    while (fz_more(in)) {
        unsigned op = fz_u8(in) % 7u;
        switch (op) {
        case 0:
            if (mc == FZ_MAX)
                break;
            p = (double)(fz_u8(in) % 32u) / 2.0;
            c = fz_cell(0, id);
            if (dyn_mmheap_push(h, p, &c) < 0)
                fz_die("mmheap", "push failed");
            mp[mc] = p;
            mid[mc++] = id++;
            break;
        case 1:
            k = fz_u8(in) % 64u;
            if (mc + k > FZ_MAX)
                break;
            for (i = 0; i < k; i++) {
                pri[i] = (double)(fz_u8(in) % 32u) / 2.0;
                vals[i] = fz_cell(0, id + i);
            }
            if (dyn_mmheap_push_many(h, pri, vals, k) < 0)
                fz_die("mmheap", "pushMany failed");
            for (i = 0; i < k; i++) {
                mp[mc] = pri[i];
                mid[mc++] = id++;
            }
            break;
        case 2:
        case 3:
            if (mc == 0) {
                if ((op == 2 ? dyn_mmheap_pop_min(h, &p, &c) : dyn_mmheap_pop_max(h, &p, &c)) > 0)
                    fz_die("mmheap", "pop on empty succeeded");
                break;
            }
            if ((op == 2 ? dyn_mmheap_pop_min(h, &p, &c) : dyn_mmheap_pop_max(h, &p, &c)) <= 0)
                fz_die("mmheap", "pop failed");
            for (i = 0, best = 0; i < mc; i++)
                if (op == 2 ? mp[i] < mp[best] : mp[i] > mp[best])
                    best = i;
            if (p != mp[best])
                fz_die("mmheap", "pop returned the wrong priority");
            for (i = 0; i < mc; i++)
                if (mid[i] == c.w[1])
                    break;
            if (i == mc || mp[i] != p)
                fz_die("mmheap", "the popped value does not carry the popped priority");
            mp[i] = mp[mc - 1];
            mid[i] = mid[mc - 1];
            mc--;
            break;
        case 4:
            dyn_mmheap_clear(h, NULL, NULL);
            mc = 0;
            break;
        case 5:
            dyn_mmheap_shrink(h);
            break;
        default:
            if (dyn_mmheap_reserve(h, mc + fz_u8(in)) < 0)
                fz_die("mmheap", "reserve failed");
            break;
        }
        if (dyn_mmheap_size(h) != mc)
            fz_die("mmheap", "size differs from the model");
        if (mc) {
            double lo = mp[0], hi = mp[0];
            for (i = 1; i < mc; i++) {
                if (mp[i] < lo)
                    lo = mp[i];
                if (mp[i] > hi)
                    hi = mp[i];
            }
            if (dyn_mmheap_peek_min(h, &p, &pv) <= 0 || p != lo || dyn_mmheap_peek_max(h, &p, &pv) <= 0 || p != hi)
                fz_die("mmheap", "peek differs from the model extremes");
        }
    }
    dyn_mmheap_free(h, NULL, NULL);
}

#define FZ_IDS 64u

static int fz_ih_before(int max, uint32_t a, double pa, uint32_t b, double pb)
{
    if (pa != pb)
        return max ? pa > pb : pa < pb;
    return a < b;
}

static void fz_iheap(fz_in* in)
{
    dyn_iheap_t q;
    int has[FZ_IDS], max = (int)(fz_u8(in) & 1u);
    double pr[FZ_IDS], ps[64];
    uint32_t ids[64], top[FZ_IDS + 1], scratch[2 * FZ_IDS + 2], i, k, cnt = 0;
    memset(has, 0, sizeof(has));
    dyn_iheap_init(&q, max);
    while (fz_more(in)) {
        unsigned op = fz_u8(in) % 7u;
        uint32_t id;
        double p;
        int rc, want;
        switch (op) {
        case 0:
            id = fz_u8(in) % FZ_IDS;
            p = (double)(fz_u8(in) % 8u);
            if (dyn_iheap_push(&q, id, p) < 0)
                fz_die("iheap", "push failed");
            cnt += !has[id];
            has[id] = 1;
            pr[id] = p;
            break;
        case 1:
            k = fz_u8(in) % 64u;
            for (i = 0; i < k; i++) {
                ids[i] = fz_u8(in) % FZ_IDS;
                ps[i] = (double)(fz_u8(in) % 8u);
            }
            if (dyn_iheap_build(&q, ids, ps, k) < 0)
                fz_die("iheap", "build failed");
            for (i = 0; i < k; i++) {
                cnt += !has[ids[i]];
                has[ids[i]] = 1;
                pr[ids[i]] = ps[i];
            }
            break;
        case 2:
        case 3:
            id = fz_u8(in) % FZ_IDS;
            p = (double)(fz_u8(in) % 8u);
            rc = dyn_iheap_update(&q, id, p, op == 2 ? DYN_IHEAP_UPDATE : DYN_IHEAP_DECREASE);
            if (!has[id])
                want = op == 3;
            else if (op == 3)
                want = max ? p > pr[id] : p < pr[id];
            else
                want = p != pr[id];
            if (rc != want)
                fz_die("iheap", "update return differs from the model");
            if (want) {
                cnt += !has[id];
                has[id] = 1;
                pr[id] = p;
            }
            break;
        case 4:
            if (!q.n)
                break;
            for (i = 0, k = FZ_IDS; i < FZ_IDS; i++)
                if (has[i] && (k == FZ_IDS || fz_ih_before(max, i, pr[i], k, pr[k])))
                    k = i;
            if (q.h[0].id != k || q.h[0].p != pr[k])
                fz_die("iheap", "top differs from the model");
            dyn_iheap_remove_at(&q, 0);
            has[k] = 0;
            cnt--;
            break;
        case 5: {
            uint32_t want_k = fz_u8(in) % (FZ_IDS + 1u), got;
            int used[FZ_IDS];
            got = dyn_iheap_top_n(&q, want_k, top, NULL, scratch);
            if (got != (want_k < cnt ? want_k : cnt))
                fz_die("iheap", "topN count differs from the model");
            memset(used, 0, sizeof(used));
            for (i = 0; i < got; i++) {
                for (id = 0, k = FZ_IDS; id < FZ_IDS; id++)
                    if (has[id] && !used[id] && (k == FZ_IDS || fz_ih_before(max, id, pr[id], k, pr[k])))
                        k = id;
                if (top[i] != k)
                    fz_die("iheap", "topN order differs from the model");
                used[k] = 1;
            }
            break;
        }
        default:
            if (fz_u8(in) & 1u) {
                dyn_iheap_clear(&q);
                memset(has, 0, sizeof(has));
                cnt = 0;
            } else {
                dyn_iheap_shrink(&q);
            }
            break;
        }
        if (q.n != cnt)
            fz_die("iheap", "size differs from the model");
        for (i = 0; i < q.n; i++) {
            const dyn_ds_ient* s = dyn_ds_imap_find(&q.pos, q.h[i].id);
            if (q.h[i].id >= FZ_IDS || !has[q.h[i].id] || q.h[i].p != pr[q.h[i].id] || !s || s->v != i)
                fz_die("iheap", "entry or index map differs from the model");
            if (i && fz_ih_before(max, q.h[i].id, q.h[i].p, q.h[(i - 1) / 2].id, q.h[(i - 1) / 2].p))
                fz_die("iheap", "heap order violated");
        }
    }
    dyn_iheap_free(&q);
}

static const uint64_t fz_xa_far[16] = {
    255u, 256u, 4095u, 4096u, 65535u, 65536u, 4294967295u, 4294967296u,
    9007199254740992u, 9007199254740993u, UINT64_MAX, UINT64_MAX - 1u,
    9223372036854775808u, 9223372036854775807u, 0x123456789u, 1099511627776u
};

static uint64_t fz_xa_idx(fz_in* in)
{
    unsigned b = fz_u8(in);
    return b < 160u ? (uint64_t)b : fz_xa_far[b & 15u];
}

typedef struct {
    uint64_t idx;
    int64_t val;
    unsigned marks;
} fz_xent;

static int fz_xent_order(const void* a, const void* b)
{
    uint64_t x = ((const fz_xent*)a)->idx, y = ((const fz_xent*)b)->idx;
    return x < y ? -1 : x > y;
}

static void fz_xarray(fz_in* in)
{
    dyn_ds_ops ops;
    dyn_xarray_t* x;
    fz_xent m[FZ_MAX];
    uint32_t mc = 0, i, j;
    memset(&ops, 0, sizeof(ops));
    ops.size = sizeof(int64_t);
    x = dyn_xarray_new(&ops);
    if (!x)
        fz_die("xarray", "new failed");
    while (fz_more(in)) {
        unsigned op = fz_u8(in) % 7u;
        uint64_t a, b, got;
        void* pv;
        int64_t v;
        unsigned mk;
        switch (op) {
        case 0:
            a = fz_xa_idx(in);
            v = (int64_t)fz_u8(in) - 128;
            if (dyn_xarray_store(x, a, &v) < 0)
                fz_die("xarray", "store failed");
            for (i = 0; i < mc && m[i].idx != a; i++)
                ;
            if (i == mc) {
                if (mc == FZ_MAX)
                    fz_die("xarray", "model full");
                m[mc].idx = a;
                m[mc].marks = 0;
                mc++;
            }
            m[i].val = v;
            break;
        case 1:
            a = fz_xa_idx(in);
            for (i = 0; i < mc && m[i].idx != a; i++)
                ;
            if (dyn_xarray_erase(x, a) != (i < mc))
                fz_die("xarray", "erase return differs from the model");
            if (i < mc)
                m[i] = m[--mc];
            break;
        case 2:
            a = fz_xa_idx(in);
            mk = fz_u8(in) % 3u;
            for (i = 0; i < mc && m[i].idx != a; i++)
                ;
            j = fz_u8(in) & 1u;
            if ((dyn_xarray_set_mark(x, a, mk, (int)j) == 0) != (i < mc))
                fz_die("xarray", "setMark on an empty slot differs from the model");
            if (i < mc)
                m[i].marks = j ? m[i].marks | (1u << mk) : m[i].marks & ~(1u << mk);
            break;
        case 3:
        case 4:
            a = fz_xa_idx(in);
            b = (fz_u8(in) & 1u) ? UINT64_MAX : a + fz_u8(in);
            if (b < a)
                b = UINT64_MAX;
            mk = fz_u8(in) % 3u;
            qsort(m, mc, sizeof(fz_xent), fz_xent_order);
            for (i = 0; i < mc; i++)
                if (m[i].idx >= a && m[i].idx <= b && (op == 3 || (m[i].marks >> mk & 1u)))
                    break;
            got = a;
            if ((op == 3 ? dyn_xarray_find(x, &got, b, &pv) : dyn_xarray_find_marked(x, &got, b, mk, &pv)) != (i < mc))
                fz_die("xarray", "find presence differs from the model");
            if (i < mc && (got != m[i].idx || *(int64_t*)pv != m[i].val))
                fz_die("xarray", "find result differs from the model");
            break;
        case 5:
            a = fz_xa_idx(in);
            b = (fz_u8(in) & 1u) ? UINT64_MAX : a + fz_u8(in) * 3u;
            if (b < a)
                b = UINT64_MAX;
            for (i = 0, j = 0; i < mc; i++)
                if (m[i].idx >= a && m[i].idx <= b)
                    j++;
                else
                    m[i - j] = m[i];
            mc -= j;
            if (dyn_xarray_erase_range(x, a, b) != j)
                fz_die("xarray", "eraseRange count differs from the model");
            break;
        default: {
            size_t before = dyn_xarray_bytes(x);
            dyn_xarray_shrink(x);
            if (dyn_xarray_bytes(x) > before)
                fz_die("xarray", "shrink grew the tree");
            break;
        }
        }
        if (dyn_xarray_count(x) != mc)
            fz_die("xarray", "count differs from the model");
        for (i = 0; i < mc; i++) {
            pv = dyn_xarray_load(x, m[i].idx);
            if (!pv || *(int64_t*)pv != m[i].val)
                fz_die("xarray", "load differs from the model");
            for (mk = 0; mk < 3u; mk++)
                if (!dyn_xarray_get_mark(x, m[i].idx, mk) != !(m[i].marks >> mk & 1u))
                    fz_die("xarray", "mark differs from the model");
        }
    }
    dyn_xarray_free(x);
}

typedef struct {
    unsigned kind;
    char key[3];
    size_t klen;
    uint64_t id, size, ttl, expires;
} fz_lent;

static long fz_lru_released;

static void fz_lru_release(void* ud, const dyn_cell_t* c)
{
    (void)ud;
    (void)c;
    fz_lru_released++;
}

static void fz_lru(fz_in* in)
{
    dyn_lru_t L;
    fz_lent m[FZ_MAX];
    uint32_t cap = 1u + fz_u8(in) % 12u, mc = 0, i, j;
    unsigned cfg = fz_u8(in);
    uint64_t maxs = (cfg & 1u) ? 1u + cfg % 40u : 0, now = 1000, id = 1, total;
    size_t nb;
    if (dyn_lru_init(&L, cap, fz_lru_release, NULL) < 0)
        fz_die("lru", "init failed");
    L.max_size = maxs;
    while (fz_more(in)) {
        unsigned op = fz_u8(in) % 6u, kind = fz_u8(in) % 3u;
        char key[3];
        size_t klen = 1u + fz_u8(in) % 2u;
        dyn_lru_node_t *n, *ev;
        key[0] = (char)('a' + fz_u8(in) % 4u);
        key[1] = (char)(fz_u8(in) % 3u);
        key[2] = 0;
        for (i = 0; i < mc; i++)
            if (m[i].kind == kind && m[i].klen == klen && !memcmp(m[i].key, key, klen))
                break;
        switch (op) {
        case 0:
        case 1: {
            uint64_t size = maxs ? 1u + fz_u8(in) % 12u : 0, ttl = (fz_u8(in) & 3u) ? 0 : 1u + fz_u8(in) % 20u;
            dyn_cell_t c = fz_cell(0, id);
            fz_lent e;
            if (dyn_lru_set_k(&L, kind, key, klen, &c, ttl, size, now, &ev) < 0)
                fz_die("lru", "set failed");
            memset(&e, 0, sizeof(e));
            e.kind = kind;
            memcpy(e.key, key, klen);
            e.klen = klen;
            e.id = id++;
            e.size = size;
            e.ttl = ttl;
            e.expires = dyn_lru_expiry_at(ttl, now);
            if (i < mc)
                memmove(&m[i], &m[i + 1], sizeof(fz_lent) * (mc - 1 - i)), mc--;
            memmove(&m[1], &m[0], sizeof(fz_lent) * mc);
            m[0] = e;
            mc++;
            for (;;) {
                for (j = 0, total = 0; j < mc; j++)
                    total += m[j].size;
                if (mc <= 1 || !(mc > cap || (maxs && total > maxs)))
                    break;
                if (!ev || ev->kind != m[mc - 1].kind || ev->klen != m[mc - 1].klen || memcmp(ev->key, m[mc - 1].key, ev->klen) || ev->value.w[1] != m[mc - 1].id)
                    fz_die("lru", "eviction chain differs from the model (oldest first)");
                n = ev->next;
                ev->next = NULL;
                dyn_lru_node_free(&L, ev);
                ev = n;
                mc--;
            }
            if (ev)
                fz_die("lru", "evicted more than the model");
            break;
        }
        case 2:
            n = dyn_lru_find_k(&L, kind, key, klen);
            if (!n != (i == mc))
                fz_die("lru", "find presence differs from the model");
            if (n) {
                if (n->value.w[1] != m[i].id || dyn_lru_expired(n, now) != (m[i].expires && now >= m[i].expires))
                    fz_die("lru", "found entry differs from the model");
                dyn_lru_touch(&L, n);
                fz_lent e = m[i];
                memmove(&m[1], &m[0], sizeof(fz_lent) * i);
                m[0] = e;
            }
            break;
        case 3:
            n = dyn_lru_find_k(&L, kind, key, klen);
            if (n) {
                dyn_lru_detach(&L, n);
                dyn_lru_node_free(&L, n);
                memmove(&m[i], &m[i + 1], sizeof(fz_lent) * (mc - 1 - i));
                mc--;
            }
            break;
        case 4:
            now += fz_u8(in) % 8u;
            break;
        default:
            dyn_lru_shrink(&L);
            for (nb = 16; nb < L.count; nb *= 2)
                ;
            if (L.n_buckets != nb)
                fz_die("lru", "shrink bucket count is not the smallest power of two >= max(count, 16)");
            break;
        }
        if (L.count != mc)
            fz_die("lru", "count differs from the model");
        for (n = L.head, j = 0, total = 0, nb = 0; n; n = n->next, j++) {
            if (j >= mc || n->kind != m[j].kind || n->klen != m[j].klen || memcmp(n->key, m[j].key, n->klen) || n->value.w[1] != m[j].id || n->size != m[j].size)
                fz_die("lru", "recency order differs from the model");
            if (dyn_lru_find_k(&L, n->kind, n->key, n->klen) != n)
                fz_die("lru", "hash lookup does not reach the node");
            total += n->size;
            nb += sizeof(*n) + n->klen + 1;
        }
        if (j != mc || L.total != total || L.node_bytes != nb || dyn_lru_bytes(&L) != nb + (size_t)L.n_buckets * sizeof(*L.buckets))
            fz_die("lru", "totals or bytes differ from the walk");
    }
    dyn_lru_free(&L);
}

static int fz_eq(void* ud, const dyn_cell_t* a, const dyn_cell_t* b)
{
    (void)ud;
    return fz_same(a, b);
}

static int fz_num(void* ud, const dyn_cell_t* c, double* out)
{
    (void)ud;
    if (fz_v(c) == 255)
        return 0;
    *out = (double)fz_v(c);
    return 1;
}

static void fz_cells(fz_in* in, dyn_cell_t* v, uint32_t n, uint64_t* id)
{
    uint32_t i;
    for (i = 0; i < n; i++)
        v[i] = fz_cell((int64_t)fz_u8(in), (*id)++);
}

static void fz_tw_deque(fz_in* in)
{
    dyn_deque_t a, b, c;
    dyn_cell_t v[64], o1[FZ_MAX], x;
    double tv[FZ_MAX];
    dyn_tview_t t = { (uint8_t*)tv, 0, DYN_ELEM_F64 };
    uint32_t n, i, got, bad;
    uint64_t id = 1;
    dyn_deque_init(&a, NULL, NULL);
    dyn_deque_init(&b, NULL, NULL);
    while (fz_more(in)) {
        unsigned op = fz_u8(in) % 5u, front = fz_u8(in) & 1u;
        n = fz_u8(in) % 64u;
        switch (op) {
        case 0:
            if (a.count + n > FZ_MAX)
                break;
            fz_cells(in, v, n, &id);
            if (dyn_deque_push_many(&a, v, n, (int)front) < 0)
                fz_die("tw-deque", "push_many failed");
            for (i = 0; i < n; i++)
                if ((front ? dyn_deque_push_front(&b, &v[i]) : dyn_deque_push_back(&b, &v[i])) < 0)
                    fz_die("tw-deque", "push failed");
            break;
        case 1:
            got = dyn_deque_take(&a, n, (int)front, o1);
            for (i = 0; i < got; i++)
                if ((front ? dyn_deque_pop_front(&b, &x) : dyn_deque_pop_back(&b, &x)) < 0 || !fz_same(&x, &o1[i]))
                    fz_die("tw-deque", "take differs from repeated pop");
            if (got != (n < got + b.count ? n : got + b.count) || a.count != b.count)
                fz_die("tw-deque", "take count");
            break;
        case 2: {
            uint32_t start = fz_u8(in) % (a.count + 2u);
            got = dyn_deque_copy(&a, start, n, (int)front, o1, NULL, NULL);
            for (i = 0; i < got; i++)
                if (!fz_same(&o1[i], dyn_deque_at(&b, front ? b.count - 1 - start - i : start + i)))
                    fz_die("tw-deque", "copy differs from at()");
            if (got != (start >= b.count ? 0 : (n < b.count - start ? n : b.count - start)))
                fz_die("tw-deque", "copy count");
            break;
        }
        case 3:
            dyn_deque_init(&c, NULL, NULL);
            if (dyn_deque_clone(&c, &a, NULL, NULL) < 0 || dyn_deque_equal(&c, &b, fz_eq, NULL) != 1)
                fz_die("tw-deque", "clone not equal to the twin");
            dyn_deque_free(&c);
            break;
        default: {
            int64_t r;
            t.n = n;
            r = dyn_deque_drain_typed(&a, &t, fz_num, NULL, &bad);
            got = n < b.count ? n : b.count;
            for (i = 0; i < got; i++)
                if (fz_v(dyn_deque_at(&b, i)) == 255)
                    break;
            if (i < got) {
                if (r != -1 || bad != i || a.count != b.count)
                    fz_die("tw-deque", "drain_typed did not reject the first bad cell untouched");
                break;
            }
            if (r != (int64_t)got)
                fz_die("tw-deque", "drain_typed count");
            for (i = 0; i < got; i++) {
                dyn_deque_pop_front(&b, &x);
                if (tv[i] != (double)fz_v(&x))
                    fz_die("tw-deque", "drain_typed value");
            }
            break;
        }
        }
        if (a.count != b.count || dyn_deque_equal(&a, &b, fz_eq, NULL) != 1)
            fz_die("tw-deque", "twins diverged");
    }
    dyn_deque_free(&a);
    dyn_deque_free(&b);
}

static void fz_tw_ring(fz_in* in)
{
    dyn_circbuf_t a, b, c;
    dyn_cell_t v[64], o1[FZ_MAX], x;
    uint32_t cap = 1u + fz_u8(in) % 40u, n, i, got;
    uint64_t id = 1;
    if (dyn_circbuf_init(&a, cap, NULL, NULL) < 0 || dyn_circbuf_init(&b, cap, NULL, NULL) < 0)
        fz_die("tw-ring", "init");
    while (fz_more(in)) {
        unsigned op = fz_u8(in) % 4u, front = fz_u8(in) & 1u;
        n = fz_u8(in) % 64u;
        switch (op) {
        case 0:
            fz_cells(in, v, n, &id);
            dyn_circbuf_push_many(&a, v, n);
            for (i = 0; i < n; i++)
                dyn_circbuf_push(&b, &v[i], &x);
            break;
        case 1:
            got = dyn_circbuf_take(&a, n, (int)front, o1);
            for (i = 0; i < got; i++)
                if ((front ? dyn_circbuf_shift(&b, &x) : dyn_circbuf_pop(&b, &x)) != 1 || !fz_same(&x, &o1[i]))
                    fz_die("tw-ring", "take differs from shift/pop");
            break;
        case 2: {
            uint32_t start = fz_u8(in) % (a.count + 2u);
            got = dyn_circbuf_copy(&a, start, n, (int)front, o1, NULL, NULL);
            for (i = 0; i < got; i++)
                if (!fz_same(&o1[i], dyn_circbuf_at(&b, front ? b.count - 1 - start - i : start + i)))
                    fz_die("tw-ring", "copy differs from at()");
            break;
        }
        default:
            if (dyn_circbuf_init(&c, cap, NULL, NULL) < 0)
                fz_die("tw-ring", "init");
            if (dyn_circbuf_clone(&c, &a, NULL, NULL) < 0 || dyn_circbuf_equal(&c, &b, fz_eq, NULL) != 1)
                fz_die("tw-ring", "clone not equal");
            dyn_circbuf_free(&c);
            break;
        }
        if (dyn_circbuf_equal(&a, &b, fz_eq, NULL) != 1)
            fz_die("tw-ring", "twins diverged");
    }
    dyn_circbuf_free(&a);
    dyn_circbuf_free(&b);
}

static void fz_tw_list(fz_in* in)
{
    dyn_list_t a, b, c;
    dyn_cell_t v[64], o1[FZ_MAX], x;
    uint32_t n, i, got;
    uint64_t id = 1;
    dyn_list_init(&a, NULL, NULL);
    dyn_list_init(&b, NULL, NULL);
    while (fz_more(in)) {
        unsigned op = fz_u8(in) % 4u, front = fz_u8(in) & 1u;
        n = fz_u8(in) % 64u;
        switch (op) {
        case 0:
            if (a.length + n > FZ_MAX)
                break;
            fz_cells(in, v, n, &id);
            if (dyn_list_push_many(&a, v, n, (int)front) < 0)
                fz_die("tw-list", "push_many");
            for (i = 0; i < n; i++)
                if ((front ? dyn_list_push_front(&b, &v[i]) : dyn_list_push_back(&b, &v[i])) < 0)
                    fz_die("tw-list", "push");
            break;
        case 1:
            got = dyn_list_take(&a, n, (int)front, o1);
            for (i = 0; i < got; i++)
                if ((front ? dyn_list_pop_front(&b, &x) : dyn_list_pop_back(&b, &x)) < 0 || !fz_same(&x, &o1[i]))
                    fz_die("tw-list", "take differs from pop");
            break;
        case 2: {
            const dyn_list_node_t* nd;
            got = dyn_list_copy(&a, (int)front, o1, NULL, NULL);
            for (i = 0, nd = front ? b.tail : b.head; nd; nd = front ? nd->prev : nd->next, i++)
                if (i >= got || !fz_same(&o1[i], &nd->value))
                    fz_die("tw-list", "copy differs from the walk");
            if (i != got)
                fz_die("tw-list", "copy count");
            break;
        }
        default:
            dyn_list_init(&c, NULL, NULL);
            if (dyn_list_clone(&c, &a, NULL, NULL) < 0 || dyn_list_equal(&c, &b, fz_eq, NULL) != 1)
                fz_die("tw-list", "clone not equal");
            dyn_list_free(&c);
            break;
        }
        if (dyn_list_equal(&a, &b, fz_eq, NULL) != 1)
            fz_die("tw-list", "twins diverged");
    }
    dyn_list_free(&a);
    dyn_list_free(&b);
}

static void fz_tw_heap(fz_in* in)
{
    dyn_heap_t a;
    dyn_cell_t v[64], o1[FZ_MAX], snap[FZ_MAX], srt[FZ_MAX], x, y;
    uint64_t logs[FZ_MAX];
    uint32_t n, i, sn, bad;
    uint64_t id = 1;
    int64_t r;
    dyn_heap_init(&a);
    while (fz_more(in)) {
        unsigned op = fz_u8(in) % 4u, arm = fz_u8(in), flag = fz_u8(in) & 1u;
        n = fz_u8(in) % 64u;
        sn = a.count;
        memcpy(snap, a.items, sizeof(dyn_cell_t) * sn);
        fz_arm(arm);
        switch (op) {
        case 0:
            if (sn + n > FZ_MAX)
                break;
            fz_cells(in, v, n, &id);
            r = dyn_heap_push_many(&a, v, n, fz_num, NULL, &bad, 1, fz_hcmp, NULL);
            for (i = 0; i < n && fz_v(&v[i]) != 255; i++)
                ;
            if (i < n) {
                if (r != -3 || bad != i || a.count != sn || memcmp(a.items, snap, sizeof(dyn_cell_t) * sn))
                    fz_die("tw-heap", "push_many did not reject the bad cell before storing");
            } else if (r == -2) {
                if (a.count != sn || memcmp(a.items, snap, sizeof(dyn_cell_t) * sn))
                    fz_die("tw-heap", "exact push_many abort did not restore");
            } else if (r != 0 || a.count != sn + n)
                fz_die("tw-heap", "push_many");
            break;
        case 1:
            r = dyn_heap_take(&a, n, o1, logs, NULL, NULL, fz_hcmp, NULL);
            if (r == -2) {
                if (a.count != sn || memcmp(a.items, snap, sizeof(dyn_cell_t) * sn))
                    fz_die("tw-heap", "take abort did not restore");
                break;
            }
            fz_arm(0);
            memcpy(srt, snap, sizeof(dyn_cell_t) * sn);
            qsort(srt, sn, sizeof(dyn_cell_t), fz_cell_order);
            for (i = 0; i < (uint32_t)r; i++)
                if (fz_v(&o1[i]) != fz_v(&srt[i]))
                    fz_die("tw-heap", "take out of order");
            if (flag) {
                dyn_heap_untake(&a, o1, logs, (uint32_t)r);
                if (a.count != sn || memcmp(a.items, snap, sizeof(dyn_cell_t) * sn))
                    fz_die("tw-heap", "untake did not restore the exact array");
            }
            break;
        case 2:
            r = dyn_heap_sorted(&a, n, (int)flag, o1, NULL, NULL, NULL, fz_hcmp, NULL);
            if (a.count != sn || memcmp(a.items, snap, sizeof(dyn_cell_t) * sn))
                fz_die("tw-heap", "sorted changed the heap");
            if (r == -2)
                break;
            memcpy(srt, snap, sizeof(dyn_cell_t) * sn);
            qsort(srt, sn, sizeof(dyn_cell_t), fz_cell_order);
            if (r != (n < sn ? n : sn))
                fz_die("tw-heap", "sorted count");
            for (i = 0; i < (uint32_t)r; i++)
                if (fz_v(&o1[i]) != fz_v(&srt[flag ? (uint32_t)r - 1 - i : i]))
                    fz_die("tw-heap", "sorted order");
            break;
        default:
            if (sn == FZ_MAX)
                break;
            x = fz_cell((int64_t)fz_u8(in), id++);
            r = dyn_heap_push_pop(&a, &x, &y, (int)flag, fz_hcmp, NULL);
            if (r == -2) {
                if (a.count != sn || memcmp(a.items, snap, sizeof(dyn_cell_t) * sn))
                    fz_die("tw-heap", "push_pop abort did not restore");
                break;
            }
            if (sn == 0) {
                if (r != (flag ? DYN_HEAP_INSERTED : DYN_HEAP_REJECTED))
                    fz_die("tw-heap", "push_pop on empty");
            } else if (r == DYN_HEAP_SWAPPED) {
                if (!fz_same(&y, &snap[0]) || (!flag && fz_v(&x) <= fz_v(&snap[0])))
                    fz_die("tw-heap", "push_pop swapped the wrong cell");
            } else if (r != DYN_HEAP_REJECTED || flag || fz_v(&x) > fz_v(&snap[0]))
                fz_die("tw-heap", "push_pop rejected wrongly");
            break;
        }
        fz_arm(0);
        for (i = 1; i < a.count; i++)
            if (fz_v(&a.items[(i - 1) / 2]) > fz_v(&a.items[i]))
                fz_die("tw-heap", "heap order broken");
    }
    dyn_heap_free(&a, NULL, NULL);
}

static int fz_pri_order(const void* a, const void* b)
{
    double x = *(const double*)a, y = *(const double*)b;
    return x < y ? -1 : x > y;
}

static void fz_tw_mmheap(fz_in* in)
{
    dyn_mmheap_t *a = dyn_mmheap_new(), *b = dyn_mmheap_new();
    dyn_cell_t v[64], o1[FZ_MAX], x;
    double p[64], p1[FZ_MAX], q[FZ_MAX], pp;
    uint32_t n, i, got;
    uint64_t id = 1;
    int64_t r;
    if (!a || !b)
        fz_die("tw-mmheap", "new");
    while (fz_more(in)) {
        unsigned op = fz_u8(in) % 3u, max = fz_u8(in) & 1u;
        n = fz_u8(in) % 64u;
        switch (op) {
        case 0:
            if (dyn_mmheap_size(a) + n > FZ_MAX)
                break;
            fz_cells(in, v, n, &id);
            for (i = 0; i < n; i++)
                p[i] = (double)(int8_t)fz_u8(in) / 4.0;
            if (dyn_mmheap_push_many(a, p, v, n) < 0)
                fz_die("tw-mmheap", "push_many");
            for (i = 0; i < n; i++)
                if (dyn_mmheap_push(b, p[i], &v[i]) < 0)
                    fz_die("tw-mmheap", "push");
            break;
        case 1:
            got = dyn_mmheap_pop_many(a, n, (int)max, o1, p1);
            for (i = 0; i < got; i++)
                if ((max ? dyn_mmheap_pop_max(b, &pp, &x) : dyn_mmheap_pop_min(b, &pp, &x)) != 1 || pp != p1[i])
                    fz_die("tw-mmheap", "pop_many priority differs from repeated pop");
            break;
        default:
            r = dyn_mmheap_copy(a, 1, (int)max, o1, p1, NULL, NULL);
            if (r != (int64_t)dyn_mmheap_size(a))
                fz_die("tw-mmheap", "copy count");
            for (i = 0; i < (uint32_t)r; i++)
                q[i] = dyn_mmheap_pri_at(a, i);
            qsort(q, (size_t)r, sizeof(double), fz_pri_order);
            for (i = 0; i < (uint32_t)r; i++)
                if (p1[i] != q[max ? (uint32_t)r - 1 - i : i])
                    fz_die("tw-mmheap", "sorted copy order");
            break;
        }
        if (dyn_mmheap_size(a) != dyn_mmheap_size(b))
            fz_die("tw-mmheap", "twins diverged in size");
        {
            double pa, pb;
            const dyn_cell_t *ca, *cb;
            if (dyn_mmheap_size(a) && (dyn_mmheap_peek_min(a, &pa, &ca) != 1 || dyn_mmheap_peek_min(b, &pb, &cb) != 1 || pa != pb))
                fz_die("tw-mmheap", "twins diverged at the min");
            if (dyn_mmheap_size(a) && (dyn_mmheap_peek_max(a, &pa, &ca) != 1 || dyn_mmheap_peek_max(b, &pb, &cb) != 1 || pa != pb))
                fz_die("tw-mmheap", "twins diverged at the max");
        }
    }
    dyn_mmheap_free(a, NULL, NULL);
    dyn_mmheap_free(b, NULL, NULL);
}

static void fz_tw_iheap(fz_in* in)
{
    dyn_iheap_t a, b;
    int max = (int)(fz_u8(in) & 1u);
    uint32_t ids[64], *buf, n, i, id;
    double ps[64], q[64], pp, lim;
    uint8_t hs[64];
    int64_t r;
    dyn_iheap_init(&a, max);
    dyn_iheap_init(&b, max);
    while (fz_more(in)) {
        unsigned op = fz_u8(in) % 4u;
        n = fz_u8(in) % 64u;
        for (i = 0; i < n; i++) {
            ids[i] = fz_u8(in) % FZ_IDS;
            ps[i] = (double)(int8_t)fz_u8(in);
        }
        switch (op) {
        case 0: {
            int mode = (fz_u8(in) & 1u) ? DYN_IHEAP_DECREASE : DYN_IHEAP_UPDATE;
            int64_t want = 0;
            r = dyn_iheap_update_many(&a, ids, ps, n, mode);
            for (i = 0; i < n; i++) {
                int x = dyn_iheap_update(&b, ids[i], ps[i], mode);
                if (x < 0)
                    fz_die("tw-iheap", "update");
                want += x;
            }
            if (r != want)
                fz_die("tw-iheap", "update_many count");
            break;
        }
        case 1:
            lim = (double)(int8_t)fz_u8(in);
            r = dyn_iheap_pop_until(&a, lim, n ? n : UINT32_MAX, &buf);
            if (r < 0)
                fz_die("tw-iheap", "pop_until");
            for (i = 0; i < (uint32_t)r; i++) {
                if (dyn_iheap_pop(&b, &id, &pp) != 1 || (max ? pp < lim : pp > lim))
                    fz_die("tw-iheap", "pop_until took an id beyond the limit");
            }
            if (b.n && (uint32_t)r < (n ? n : UINT32_MAX) && dyn_iheap_peek(&b, &id, &pp) == 1 && !(max ? pp < lim : pp > lim))
                fz_die("tw-iheap", "pop_until stopped early");
            for (i = 0; i < (uint32_t)r; i++) {
                double p2;
                if (dyn_iheap_priority(&a, buf[i], &p2))
                    fz_die("tw-iheap", "popped id still present");
            }
            dyn_ds_free(buf);
            break;
        case 2:
            dyn_iheap_has_many(&a, ids, n, hs);
            dyn_iheap_priority_many(&a, ids, n, q);
            for (i = 0; i < n; i++) {
                int h = dyn_iheap_priority(&b, ids[i], &pp);
                if (hs[i] != h || (h ? q[i] != pp : q[i] == q[i]))
                    fz_die("tw-iheap", "has_many/priority_many differ");
            }
            break;
        default: {
            uint32_t want = 0, d = dyn_iheap_delete_many(&a, ids, n);
            for (i = 0; i < n; i++)
                want += (uint32_t)dyn_iheap_delete(&b, ids[i]);
            if (d != want)
                fz_die("tw-iheap", "delete_many count");
            break;
        }
        }
        if (a.n != b.n)
            fz_die("tw-iheap", "twins diverged");
        for (i = 0; i < a.n; i++)
            if (!dyn_iheap_priority(&b, a.h[i].id, &pp) || pp != a.h[i].p)
                fz_die("tw-iheap", "twins hold different entries");
    }
    dyn_iheap_free(&a);
    dyn_iheap_free(&b);
}

static int fz_xeq(void* ud, const void* a, const void* b)
{
    (void)ud;
    return *(const int64_t*)a == *(const int64_t*)b;
}

static void fz_tw_xarray(fz_in* in)
{
    dyn_ds_ops ops;
    dyn_xarray_t *a, *b;
    uint64_t ix[64], idx[FZ_MAX], f;
    int64_t vals[64], r;
    const void* pv[FZ_MAX];
    uint8_t mk[FZ_MAX], hs[64];
    double* found;
    uint32_t n, i, k;
    void* v;
    memset(&ops, 0, sizeof(ops));
    ops.size = sizeof(int64_t);
    a = dyn_xarray_new(&ops);
    b = dyn_xarray_new(&ops);
    if (!a || !b)
        fz_die("tw-xarray", "new");
    while (fz_more(in)) {
        unsigned op = fz_u8(in) % 5u, mark = fz_u8(in) % 3u, rev = fz_u8(in) & 1u;
        uint64_t from = fz_xa_idx(in), to = fz_xa_idx(in);
        n = fz_u8(in) % 64u;
        for (i = 0; i < n; i++) {
            ix[i] = fz_xa_idx(in);
            vals[i] = (int64_t)fz_u8(in);
        }
        if (from > to) {
            f = from;
            from = to;
            to = f;
        }
        switch (op) {
        case 0:
            if (dyn_xarray_count(b) + n > FZ_MAX)
                break;
            if (dyn_xarray_store_many(a, ix, vals, sizeof(int64_t), n) < 0)
                fz_die("tw-xarray", "store_many");
            for (i = 0; i < n; i++) {
                if (dyn_xarray_store(b, ix[i], &vals[i]) < 0)
                    fz_die("tw-xarray", "store");
                if (mark && (vals[i] & 1)) {
                    dyn_xarray_set_mark(a, ix[i], mark, 1);
                    dyn_xarray_set_mark(b, ix[i], mark, 1);
                }
            }
            break;
        case 1:
            k = dyn_xarray_collect(a, from, to, n, (int)rev, idx, pv, mk);
            {
                uint64_t at = from;
                uint32_t j = 0;
                while (j < n && at <= to && dyn_xarray_find(b, &at, to, &v)) {
                    uint32_t p = rev ? k - 1 - j : j;
                    if (j >= k || idx[p] != at || *(const int64_t*)pv[p] != *(int64_t*)v || mk[p] != dyn_xarray_marks(b, at))
                        fz_die("tw-xarray", "collect differs from find");
                    j++;
                    if (at == UINT64_MAX)
                        break;
                    at++;
                }
                if (j != k)
                    fz_die("tw-xarray", "collect count");
            }
            break;
        case 2:
            r = dyn_xarray_find_marked_many(a, mark, from, to, n, UINT64_MAX, &found);
            if (r < 0)
                fz_die("tw-xarray", "find_marked_many");
            {
                uint64_t at = from;
                uint32_t j = 0;
                while (j < n && at <= to && dyn_xarray_find_marked(b, &at, to, mark, NULL)) {
                    if (j >= (uint32_t)r || found[j] != (double)at)
                        fz_die("tw-xarray", "find_marked_many differs");
                    j++;
                    if (at == UINT64_MAX)
                        break;
                    at++;
                }
                if (j != (uint32_t)r)
                    fz_die("tw-xarray", "find_marked_many count");
            }
            dyn_ds_free(found);
            break;
        case 3:
            dyn_xarray_has_many(a, ix, n, hs);
            dyn_xarray_load_many(a, ix, n, pv);
            for (i = 0; i < n; i++) {
                void* lb = dyn_xarray_load(b, ix[i]);
                if (hs[i] != (lb != NULL) || (lb ? *(const int64_t*)pv[i] != *(int64_t*)lb : pv[i] != NULL))
                    fz_die("tw-xarray", "has_many/load_many differ");
            }
            break;
        default: {
            uint64_t want = 0, d = dyn_xarray_erase_many(a, ix, n);
            for (i = 0; i < n; i++)
                want += (uint64_t)dyn_xarray_erase(b, ix[i]);
            if (d != want)
                fz_die("tw-xarray", "erase_many count");
            break;
        }
        }
        if (dyn_xarray_count(a) != dyn_xarray_count(b))
            fz_die("tw-xarray", "twins diverged in count");
    }
    {
        dyn_xarray_t* c = dyn_xarray_new(&ops);
        if (!c || dyn_xarray_clone(c, a) < 0 || dyn_xarray_equal(c, b, fz_xeq, NULL) != 1)
            fz_die("tw-xarray", "clone");
        dyn_xarray_free(c);
    }
    dyn_xarray_free(a);
    dyn_xarray_free(b);
}

typedef struct {
    uint64_t now;
} fz_clock_t;

static uint64_t fz_clock(void* ud)
{
    return ((fz_clock_t*)ud)->now;
}

static void fz_drop_chain(dyn_lru_t* L, dyn_lru_node_t* ch)
{
    dyn_lru_node_t* n;
    while ((n = dyn_lru_chain_pop(&ch)))
        dyn_lru_node_free(L, n);
}

static void fz_tw_lru(fz_in* in)
{
    dyn_lru_t a, b;
    fz_clock_t ck = { 1000 };
    uint32_t cap = 1u + fz_u8(in) % 12u, n, i;
    unsigned cfg = fz_u8(in);
    char kb[64][2];
    dyn_lru_key keys[64];
    dyn_cell_t v[64];
    uint64_t sizes[64], id = 1;
    const dyn_cell_t* got[64];
    const dyn_cell_t* g;
    uint8_t hs[64];
    dyn_lru_node_t *ea, *eb, *d;
    if (dyn_lru_init(&a, cap, NULL, NULL) < 0 || dyn_lru_init(&b, cap, NULL, NULL) < 0)
        fz_die("tw-lru", "init");
    a.max_size = b.max_size = (cfg & 1u) ? 1u + cfg % 40u : 0;
    a.default_ttl = b.default_ttl = (cfg & 2u) ? 1u + cfg % 9u : 0;
    a.allow_stale = b.allow_stale = (uint8_t)((cfg >> 2) & 1u);
    a.update_age = b.update_age = (uint8_t)((cfg >> 3) & 1u);
    while (fz_more(in)) {
        unsigned op = fz_u8(in) % 5u;
        n = fz_u8(in) % 64u;
        for (i = 0; i < n; i++) {
            kb[i][0] = (char)('a' + fz_u8(in) % 6u);
            kb[i][1] = (char)(fz_u8(in) % 2u);
            keys[i].kind = fz_u8(in) % 2u;
            keys[i].p = kb[i];
            keys[i].n = 2;
            sizes[i] = a.max_size ? fz_u8(in) % 14u : 0;
        }
        switch (op) {
        case 0:
            for (i = 0; i < n; i++)
                v[i] = fz_cell(0, id++);
            if (dyn_lru_put_many(&a, NULL, keys, v, sizes, n, fz_clock, &ck, &ea) < 0)
                fz_die("tw-lru", "put_many");
            fz_drop_chain(&a, ea);
            for (i = 0; i < n; i++) {
                if (dyn_lru_put(&b, NULL, &keys[i], &v[i], -1, sizes[i], fz_clock, &ck, &eb) < 0)
                    fz_die("tw-lru", "put");
                fz_drop_chain(&b, eb);
            }
            break;
        case 1: {
            uint32_t h = dyn_lru_get_many(&a, keys, n, fz_clock, &ck, got, &d), hb = 0;
            uint64_t gid[64];
            for (i = 0; i < n; i++)
                gid[i] = got[i] ? got[i]->w[1] : 0;
            fz_drop_chain(&a, d);
            for (i = 0; i < n; i++) {
                int x = dyn_lru_lookup(&b, &keys[i], DYN_LRU_GET, fz_clock, &ck, &g, &d);
                hb += (uint32_t)x;
                if ((x ? g->w[1] : 0) != gid[i])
                    fz_die("tw-lru", "get_many value differs from lookup");
                fz_drop_chain(&b, d);
            }
            if (h != hb)
                fz_die("tw-lru", "get_many hits");
            break;
        }
        case 2:
            dyn_lru_has_many(&a, keys, n, fz_clock, &ck, hs);
            for (i = 0; i < n; i++)
                if (hs[i] != dyn_lru_lookup(&b, &keys[i], DYN_LRU_HAS, fz_clock, &ck, &g, &d))
                    fz_die("tw-lru", "has_many differs");
            break;
        case 3: {
            uint32_t want = 0, del = dyn_lru_delete_many(&a, NULL, keys, n);
            for (i = 0; i < n; i++)
                want += (uint32_t)dyn_lru_remove(&b, &keys[i]);
            if (del != want)
                fz_die("tw-lru", "delete_many count");
            break;
        }
        default:
            ck.now += n % 8u;
            if (n & 1u) {
                dyn_lru_node_t* ch;
                uint32_t pa = dyn_lru_purge(&a, ck.now, &ch), pb;
                fz_drop_chain(&a, ch);
                pb = dyn_lru_purge(&b, ck.now, &ch);
                fz_drop_chain(&b, ch);
                if (pa != pb)
                    fz_die("tw-lru", "purge counts differ");
            }
            break;
        }
        if (dyn_lru_equal(&a, &b, fz_eq, NULL) != 1 || a.total != b.total || a.hits != b.hits || a.misses != b.misses ||
            a.evictions != b.evictions || a.expired != b.expired)
            fz_die("tw-lru", "twins diverged");
    }
    dyn_lru_free(&a);
    dyn_lru_free(&b);
}

typedef struct {
    fz_in* in;
} fz_ufsrc;

static int fz_uf_get8(void* ud, uint8_t* out)
{
    fz_in* in = ((fz_ufsrc*)ud)->in;
    if (!fz_more(in))
        return -1;
    *out = (uint8_t)fz_u8(in);
    return 0;
}

static int fz_uf_get32(void* ud, uint32_t* out)
{
    uint32_t v = 0, scale = 1;
    uint8_t b;
    int i;
    for (i = 0; i < 4; i++, scale *= 256u) {
        if (fz_uf_get8(ud, &b))
            return -1;
        v += scale * b;
    }
    *out = v;
    return 0;
}

static int fz_uf_getvar(void* ud, uint64_t* out)
{
    uint64_t v = 0;
    uint8_t b;
    int shift;
    for (shift = 0; shift < 64; shift += 7) {
        if (fz_uf_get8(ud, &b))
            return -1;
        v |= (uint64_t)(b & 127u) << shift;
        if (!(b & 128u)) {
            *out = v;
            return 0;
        }
    }
    return -1;
}

static void fz_uf_hostile(fz_in* in)
{
    fz_ufsrc ud = { in };
    dyn_uf_source src = { &ud, fz_uf_get8, fz_uf_get32, fz_uf_getvar };
    dyn_uf_t u;
    uint32_t n = fz_u8(in) % 40u, kind = fz_u8(in) % 3u, sets = fz_u8(in) % 48u, i, roots = 0;
    if (dyn_uf_init(&u, n))
        return;
    if (dyn_uf_decode(&u, (dyn_uf_rec_kind)kind, sets, &src) == 0) {
        for (i = 0; i < n; i++)
            if (u.parent[i] >= n)
                fz_die("uf-decode", "accepted a parent out of range");
        for (i = 0; i < n; i++)
            if (u.parent[dyn_uf_find(&u, i)] != dyn_uf_find(&u, i))
                fz_die("uf-decode", "find did not end at a root");
        for (i = 0; i < n; i++)
            roots += u.parent[i] == i;
        if (roots != u.sets)
            fz_die("uf-decode", "set count disagrees with the forest");
    }
    dyn_uf_free(&u);
}

static void fz_uf_join(uint32_t* label, uint32_t n, uint32_t x, uint32_t y, uint32_t* sets)
{
    uint32_t a = label[x], b = label[y], i;
    if (a == b)
        return;
    for (i = 0; i < n; i++)
        if (label[i] == b)
            label[i] = a;
    --*sets;
}

typedef struct {
    uint64_t v[3 * FZ_MAX];
    size_t n, r;
} fz_ufrec;

static int fz_ufrec_put8(void* ud, uint8_t b)
{
    fz_ufrec* s = (fz_ufrec*)ud;
    if (s->n >= 3 * FZ_MAX)
        fz_die("uf-encode", "record too long");
    s->v[s->n++] = b;
    return 0;
}

static int fz_ufrec_putvar(void* ud, uint64_t x)
{
    fz_ufrec* s = (fz_ufrec*)ud;
    if (s->n >= 3 * FZ_MAX)
        fz_die("uf-encode", "record too long");
    s->v[s->n++] = x;
    return 0;
}

static int fz_ufrec_get8(void* ud, uint8_t* out)
{
    fz_ufrec* s = (fz_ufrec*)ud;
    if (s->r >= s->n)
        return -1;
    *out = (uint8_t)s->v[s->r++];
    return 0;
}

static int fz_ufrec_get32(void* ud, uint32_t* out)
{
    (void)ud;
    (void)out;
    return -1;
}

static int fz_ufrec_getvar(void* ud, uint64_t* out)
{
    fz_ufrec* s = (fz_ufrec*)ud;
    if (s->r >= s->n)
        return -1;
    *out = s->v[s->r++];
    return 0;
}

static void fz_uf_serial(dyn_uf_t* u, const uint32_t* label, uint32_t n, uint32_t sets, uint32_t start)
{
    static fz_ufrec rec;
    dyn_uf_sink sink = { &rec, fz_ufrec_put8, fz_ufrec_putvar };
    dyn_uf_source src = { &rec, fz_ufrec_get8, fz_ufrec_get32, fz_ufrec_getvar };
    uint32_t out[FZ_MAX + 1], i, got, want, run = 0;
    dyn_tview_t t;
    dyn_uf_t d;
    size_t at;
    rec.n = rec.r = 0;
    if (dyn_uf_encode(u, DYN_UF_REC_DELTA, &sink))
        fz_die("uf-encode", "failed");
    if (rec.n < n)
        fz_die("uf-encode", "record too short");
    for (i = 0; i < n; i++) {
        uint64_t z = rec.v[i];
        int64_t delta = (int64_t)(z >> 1) ^ -(int64_t)(z & 1);
        if ((int64_t)i + delta != (int64_t)u->parent[i])
            fz_die("uf-encode", "parent delta");
    }
    for (at = n; at + 1 < rec.n; at += 2) {
        uint64_t k;
        for (k = 0; k < rec.v[at]; k++, run++)
            if (run >= n || u->rank[run] != rec.v[at + 1])
                fz_die("uf-encode", "rank run");
    }
    if (run != n || at != rec.n)
        fz_die("uf-encode", "rank runs do not cover n");
    if (dyn_uf_init(&d, n) == 0) {
        if (dyn_uf_decode(&d, DYN_UF_REC_DELTA, sets, &src) || rec.r != rec.n)
            fz_die("uf-roundtrip", "decode");
        if (d.sets != sets || memcmp(d.parent, u->parent, n * sizeof(uint32_t)) || memcmp(d.rank, u->rank, n))
            fz_die("uf-roundtrip", "forest differs");
        dyn_uf_free(&d);
    }
    start %= n + 2;
    want = start >= n ? 0 : n - start;
    t.p = (uint8_t*)out;
    t.n = want;
    t.kind = DYN_ELEM_U32;
    out[want] = 0xA5A5A5A5u;
    got = dyn_uf_copy_into(u, start, &t);
    if (got != want || out[want] != 0xA5A5A5A5u)
        fz_die("uf", "copy_into bounds");
    for (i = 0; i < got; i++)
        if (out[i] >= n || label[out[i]] != label[start + i] || out[i] != dyn_uf_find(u, start + i))
            fz_die("uf", "copy_into value");
}

static void fz_uf(fz_in* in)
{
    uint32_t label[FZ_MAX], xs[16], ys[16], out32[16], order[FZ_MAX], off[FZ_MAX + 1], n, sets, i, k;
    uint8_t out8[16];
    dyn_uf_t u, c;
    uint32_t from;
    if (fz_u8(in) & 1u) {
        fz_uf_hostile(in);
        return;
    }
    n = 1 + fz_u8(in) % 64u;
    from = fz_u8(in);
    sets = n;
    if (dyn_uf_init(&u, n))
        return;
    for (i = 0; i < n; i++)
        label[i] = i;
    while (fz_more(in)) {
        unsigned op = fz_u8(in) % 8u;
        uint32_t merges, before = sets;
        k = fz_u8(in) % 16u;
        for (i = 0; i < k; i++) {
            xs[i] = fz_u8(in) % n;
            ys[i] = fz_u8(in) % n;
        }
        switch (op) {
        case 0:
            merges = dyn_uf_union_many(&u, xs, ys, k);
            for (i = 0; i < k; i++)
                fz_uf_join(label, n, xs[i], ys[i], &sets);
            if (merges != before - sets)
                fz_die("uf", "union_many merge count");
            break;
        case 1:
            dyn_uf_connected_many(&u, xs, ys, k, out8);
            for (i = 0; i < k; i++)
                if (out8[i] != (label[xs[i]] == label[ys[i]]))
                    fz_die("uf", "connected_many");
            break;
        case 2:
            dyn_uf_find_many(&u, xs, k, out32);
            for (i = 0; i < k; i++)
                if (out32[i] >= n || label[out32[i]] != label[xs[i]] || out32[i] != dyn_uf_find(&u, xs[i]))
                    fz_die("uf", "find_many");
            break;
        case 3:
            for (i = 0; i < k; i++) {
                uint32_t j, members = 0;
                for (j = 0; j < n; j++)
                    members += label[j] == label[xs[i]];
                if (dyn_uf_set_size(&u, xs[i]) != members)
                    fz_die("uf", "set_size");
            }
            break;
        case 4:
            if (k & 1u) {
                dyn_uf_union(&u, k % n, (k * 7u) % n);
                fz_uf_join(label, n, k % n, (k * 7u) % n, &sets);
            } else {
                dyn_uf_shrink(&u);
            }
            break;
        case 5: {
            uint32_t g, seen = 0;
            if (dyn_uf_components(&u, order, off))
                break;
            if (off[0] != 0 || off[u.sets] != n)
                fz_die("uf", "components offsets");
            for (g = 0; g < u.sets; g++) {
                for (i = off[g]; i < off[g + 1]; i++, seen++) {
                    if (order[i] >= n || label[order[i]] != label[order[off[g]]])
                        fz_die("uf", "components grouping");
                    if (i > off[g] && order[i] <= order[i - 1])
                        fz_die("uf", "components not ascending");
                }
                if (g && order[off[g]] <= order[off[g - 1]])
                    fz_die("uf", "components group order");
            }
            if (seen != n)
                fz_die("uf", "components miss members");
            break;
        }
        case 6:
            if (dyn_uf_clone(&c, &u))
                break;
            if (!dyn_uf_equal(&u, &c) || !dyn_uf_equal(&c, &u))
                fz_die("uf", "clone differs");
            if (n > 1) {
                uint32_t x = k % n, y = (k + 1) % n;
                if (dyn_uf_union(&c, x, y) && (dyn_uf_equal(&u, &c) || dyn_uf_equal(&c, &u)))
                    fz_die("uf", "merged clone still equal");
            }
            dyn_uf_free(&c);
            break;
        default:
            if (k == 0) {
                dyn_uf_clear(&u);
                for (i = 0; i < n; i++)
                    label[i] = i;
                sets = n;
            }
            break;
        }
        if (u.sets != sets)
            fz_die("uf", "set count");
    }
    fz_uf_serial(&u, label, n, sets, from);
    dyn_uf_free(&u);
}

static double fz_i8(fz_in* in)
{
    return (double)(int8_t)fz_u8(in);
}

static void fz_fenwick(fz_in* in)
{
    double v[FZ_MAX], d[16], out[16], init[FZ_MAX];
    uint32_t lo[16], hi[16], n = fz_u8(in) % 64u, i, j, k;
    dyn_fenwick_t f, c;
    for (i = 0; i < n; i++)
        v[i] = init[i] = fz_i8(in);
    if (dyn_fenwick_from(&f, init, n))
        return;
    while (fz_more(in)) {
        unsigned op = fz_u8(in) % 6u;
        k = n ? fz_u8(in) % 16u : 0;
        for (i = 0; i < k; i++) {
            lo[i] = fz_u8(in) % n;
            hi[i] = fz_u8(in) % n;
            d[i] = fz_i8(in);
        }
        switch (op) {
        case 0:
            dyn_fenwick_add_many(&f, lo, d, k);
            for (i = 0; i < k; i++)
                v[lo[i]] += d[i];
            break;
        case 1:
        case 2:
            if (op == 1)
                dyn_fenwick_prefix_many(&f, lo, k, out);
            else
                dyn_fenwick_range_many(&f, lo, hi, k, out);
            for (i = 0; i < k; i++) {
                double s = 0;
                for (j = op == 1 ? 0 : lo[i]; j <= (op == 1 ? lo[i] : hi[i]); j++)
                    s += v[j];
                if (out[i] != s)
                    fz_die("fenwick", "batch sum");
            }
            break;
        case 3: {
            double target = fz_i8(in) * 3, s = 0;
            uint32_t lb = 0, ub = 0;
            int negative = 0;
            for (i = 0; i < n; i++)
                negative |= v[i] < 0;
            for (i = 0; i < n; i++) {
                s += v[i];
                if (s < target)
                    lb = i + 1;
                if (s <= target)
                    ub = i + 1;
            }
            i = dyn_fenwick_bound(&f, target, 0);
            j = dyn_fenwick_bound(&f, target, 1);
            if (i > n || j > n)
                fz_die("fenwick", "bound out of range");
            if (!negative && (i != lb || j != ub))
                fz_die("fenwick", "bound");
            break;
        }
        case 4:
            if (dyn_fenwick_clone(&c, &f))
                break;
            if (!dyn_fenwick_equal(&f, &c))
                fz_die("fenwick", "clone differs");
            if (n) {
                dyn_fenwick_add(&c, n - 1, 1);
                if (dyn_fenwick_equal(&f, &c))
                    fz_die("fenwick", "changed clone still equal");
            }
            dyn_fenwick_free(&c);
            break;
        default: {
            uint8_t raw[FZ_MAX * 8];
            dyn_tview_t t = { raw, n ? fz_u8(in) % (n + 1) : 0, DYN_ELEM_F64 };
            uint32_t start = fz_u8(in) % 70u, got = dyn_fenwick_copy_into(&f, start, &t);
            uint32_t want = start >= n ? 0 : (uint32_t)(t.n < n - start ? t.n : n - start);
            if (got != want)
                fz_die("fenwick", "copy_into count");
            for (i = 0; i < got; i++)
                if (dyn_tview_get(&t, i) != v[start + i])
                    fz_die("fenwick", "copy_into value");
            break;
        }
        }
        if (n) {
            i = fz_u8(in) % n;
            if (dyn_fenwick_get(&f, i) != v[i])
                fz_die("fenwick", "get");
        }
    }
    dyn_fenwick_free(&f);
}

static double fz_fold(int op, double a, double b)
{
    if (op == DYN_SEG_SUM)
        return a + b;
    if (a != a || b != b)
        return a + b;
    if (a == b)
        return (op == DYN_SEG_MIN) == (signbit(a) != 0) ? a : b;
    return (a < b) == (op == DYN_SEG_MIN) ? a : b;
}

static int fz_same_num(double a, double b)
{
    return (a != a && b != b) || (a == b && !signbit(a) == !signbit(b));
}

static double fz_seg_num(fz_in* in, int op)
{
    unsigned b = fz_u8(in);
    if (op != DYN_SEG_SUM) {
        if (b == 128u)
            return NAN;
        if (b == 129u)
            return -0.0;
        if (b == 130u)
            return INFINITY;
        if (b == 131u)
            return -INFINITY;
    }
    return (double)(int8_t)b;
}

static void fz_segtree(fz_in* in)
{
    double v[FZ_MAX], d[48], out[48];
    uint32_t lo[48], hi[48], n = 1 + fz_u8(in) % 64u, i, j, k;
    int op = (int)(fz_u8(in) % 3u);
    uint32_t from = fz_u8(in);
    dyn_segtree_t s, c;
    for (i = 0; i < n; i++)
        v[i] = fz_seg_num(in, op);
    if (dyn_segtree_from(&s, v, n, op))
        return;
    while (fz_more(in)) {
        unsigned what = fz_u8(in) % 4u;
        k = fz_u8(in) % 48u;
        for (i = 0; i < k; i++) {
            lo[i] = fz_u8(in) % n;
            hi[i] = fz_u8(in) % n;
            d[i] = fz_seg_num(in, op);
        }
        switch (what) {
        case 0:
            dyn_segtree_set_many(&s, lo, d, k);
            for (i = 0; i < k; i++)
                v[lo[i]] = d[i];
            break;
        case 1:
            for (i = 0; i < k; i++) {
                dyn_segtree_set(&s, lo[i], d[i]);
                v[lo[i]] = d[i];
            }
            break;
        case 2:
            dyn_segtree_query_many(&s, lo, hi, k, out);
            for (i = 0; i < k; i++) {
                double a = dyn_segtree_identity(op);
                for (j = lo[i]; j <= hi[i] && lo[i] <= hi[i]; j++)
                    a = fz_fold(op, a, v[j]);
                if (lo[i] <= hi[i] && !fz_same_num(out[i], a))
                    fz_die("segtree", "query_many");
            }
            break;
        default:
            if (k == 0) {
                dyn_segtree_clear(&s);
                for (i = 0; i < n; i++)
                    v[i] = dyn_segtree_identity(op);
                break;
            }
            if (dyn_segtree_clone(&c, &s))
                break;
            dyn_segtree_rebuild(&c);
            for (i = 0; i < 2 * (size_t)n; i++)
                if (i && !fz_same_num(c.tree[i], s.tree[i]))
                    fz_die("segtree", "internal nodes differ from a rebuild");
            if (!dyn_segtree_equal(&s, &c))
                fz_die("segtree", "clone differs");
            dyn_segtree_free(&c);
            break;
        }
        i = fz_u8(in) % n;
        if (!fz_same_num(dyn_segtree_get(&s, i), v[i]))
            fz_die("segtree", "get");
    }
    {
        double cp[FZ_MAX + 1];
        uint32_t start = from % (n + 2), want = start >= n ? 0 : n - start, got;
        dyn_tview_t t = { (uint8_t*)cp, want, DYN_ELEM_F64 };
        cp[want] = -7;
        got = dyn_segtree_copy_into(&s, start, &t);
        if (got != want || cp[want] != -7)
            fz_die("segtree", "copy_into bounds");
        for (i = 0; i < got; i++)
            if (!fz_same_num(cp[i], v[start + i]))
                fz_die("segtree", "copy_into value");
    }
    dyn_segtree_free(&s);
}

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    fz_in in;
    if (size < 1)
        return 0;
    in.p = data + 1;
    in.n = size - 1 < 4096 ? size - 1 : 4096;
    in.i = 0;
    switch (data[0] % 19u) {
    case 0:
        fz_deque(&in);
        break;
    case 1:
        fz_ring(&in);
        break;
    case 2:
        fz_list(&in);
        break;
    case 3:
        fz_heap(&in);
        break;
    case 4:
        fz_mmheap(&in);
        break;
    case 5:
        fz_iheap(&in);
        break;
    case 6:
        fz_xarray(&in);
        break;
    case 7:
        fz_lru(&in);
        break;
    case 8:
        fz_tw_deque(&in);
        break;
    case 9:
        fz_tw_ring(&in);
        break;
    case 10:
        fz_tw_list(&in);
        break;
    case 11:
        fz_tw_heap(&in);
        break;
    case 12:
        fz_tw_mmheap(&in);
        break;
    case 13:
        fz_tw_iheap(&in);
        break;
    case 14:
        fz_tw_xarray(&in);
        break;
    case 15:
        fz_tw_lru(&in);
        break;
    case 16:
        fz_uf(&in);
        break;
    case 17:
        fz_fenwick(&in);
        break;
    default:
        fz_segtree(&in);
        break;
    }
    return 0;
}
