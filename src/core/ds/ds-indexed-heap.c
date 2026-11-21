#include "ds-internal.h"
#include "ds-heap.h"
#include "ds-indexed-heap.h"

static int dyn_iheap_before(const dyn_iheap_t* q, uint32_t a, uint32_t b)
{
    const dyn_iheap_ent *x = &q->h[a], *y = &q->h[b];
    if (x->p != y->p)
        return q->max ? x->p > y->p : x->p < y->p;
    return x->id < y->id;
}

static void dyn_iheap_swap(dyn_iheap_t* q, uint32_t a, uint32_t b)
{
    dyn_iheap_ent t = q->h[a];
    dyn_ds_ient* s;
    q->h[a] = q->h[b];
    q->h[b] = t;
    s = dyn_ds_imap_find(&q->pos, q->h[a].id);
    if (s)
        s->v = a;
    s = dyn_ds_imap_find(&q->pos, q->h[b].id);
    if (s)
        s->v = b;
}

static uint32_t dyn_iheap_up(dyn_iheap_t* q, uint32_t i)
{
    while (i) {
        uint32_t p = (i - 1) / 2;
        if (!dyn_iheap_before(q, i, p))
            break;
        dyn_iheap_swap(q, i, p);
        i = p;
    }
    return i;
}

static void dyn_iheap_down(dyn_iheap_t* q, uint32_t i)
{
    for (;;) {
        uint32_t l = 2 * i + 1, r = l + 1, m = i;
        if (l < q->n && dyn_iheap_before(q, l, m))
            m = l;
        if (r < q->n && dyn_iheap_before(q, r, m))
            m = r;
        if (m == i)
            return;
        dyn_iheap_swap(q, i, m);
        i = m;
    }
}

int dyn_iheap_push(dyn_iheap_t* q, uint32_t id, double p)
{
    dyn_ds_ient* s = dyn_ds_imap_find(&q->pos, id);
    if (s) {
        uint32_t i = s->v;
        if (q->h[i].p == p)
            return 0;
        q->h[i].p = p;
        dyn_iheap_down(q, dyn_iheap_up(q, i));
        return 0;
    }
    if (q->n == q->cap) {
        uint32_t nc = q->cap ? q->cap * 2 : 16;
        dyn_iheap_ent* nh;
        if (nc > DYN_DS_MAX_ITEMS)
            return -1;
        nh = (dyn_iheap_ent*)DYN_DS_REALLOC(q->h, sizeof(dyn_iheap_ent) * nc);
        if (!nh)
            return -1;
        q->h = nh;
        q->cap = nc;
    }
    if (!dyn_ds_imap_put(&q->pos, id, q->n))
        return -1;
    q->h[q->n].p = p;
    q->h[q->n].id = id;
    q->n++;
    dyn_iheap_up(q, q->n - 1);
    return 0;
}

void dyn_iheap_remove_at(dyn_iheap_t* q, uint32_t i)
{
    dyn_ds_ient* s = dyn_ds_imap_find(&q->pos, q->h[i].id);
    uint32_t last = q->n - 1;
    if (s)
        dyn_ds_imap_remove(&q->pos, s);
    q->n--;
    if (i == last)
        return;
    q->h[i] = q->h[last];
    s = dyn_ds_imap_find(&q->pos, q->h[i].id);
    if (s)
        s->v = i;
    dyn_iheap_down(q, dyn_iheap_up(q, i));
}

void dyn_iheap_init(dyn_iheap_t* q, int max)
{
    memset(q, 0, sizeof(*q));
    q->max = max;
    dyn_ds_imap_init(&q->pos);
}

void dyn_iheap_free(dyn_iheap_t* q)
{
    DYN_DS_FREE(q->h);
    q->h = NULL;
    dyn_ds_imap_free(&q->pos);
}

int dyn_iheap_reserve(dyn_iheap_t* q, uint32_t need)
{
    dyn_iheap_ent* nh;
    uint32_t nc;
    if (need <= q->cap)
        return 0;
    if (need > DYN_DS_MAX_ITEMS)
        return -1;
    nc = q->cap ? q->cap : 16;
    while (nc < need)
        nc *= 2;
    nh = (dyn_iheap_ent*)DYN_DS_REALLOC(q->h, sizeof(dyn_iheap_ent) * nc);
    if (!nh)
        return -1;
    q->h = nh;
    q->cap = nc;
    return 0;
}

int dyn_iheap_build(dyn_iheap_t* q, const uint32_t* ids, const double* ps, uint32_t n)
{
    uint32_t i, start = q->n, lg = 0;
    int rc = 0;
    if ((uint64_t)q->n + n > DYN_DS_MAX_ITEMS || dyn_iheap_reserve(q, q->n + n) < 0)
        return -1;
    for (i = 0; i < n; i++) {
        dyn_ds_ient* s = dyn_ds_imap_find(&q->pos, ids[i]);
        if (s) {
            q->h[s->v].p = ps[i];
            if (s->v < start) {
                uint32_t saved = q->n;
                q->n = start;
                dyn_iheap_down(q, dyn_iheap_up(q, s->v));
                q->n = saved;
            }
            continue;
        }
        if (!dyn_ds_imap_put(&q->pos, ids[i], q->n)) {
            rc = -1;
            break;
        }
        q->h[q->n].p = ps[i];
        q->h[q->n].id = ids[i];
        q->n++;
    }
    while (((uint64_t)1 << lg) < (uint64_t)q->n + 1)
        lg++;
    if (start && (uint64_t)(q->n - start) * lg < (uint64_t)q->n) {
        for (i = start; i < q->n; i++)
            dyn_iheap_up(q, i);
        return rc;
    }
    for (i = q->n / 2; i-- > 0;)
        dyn_iheap_down(q, i);
    return rc;
}

int dyn_iheap_update(dyn_iheap_t* q, uint32_t id, double p, int mode)
{
    dyn_ds_ient* s = dyn_ds_imap_find(&q->pos, id);
    if (!s) {
        if (mode != DYN_IHEAP_DECREASE)
            return 0;
        return dyn_iheap_push(q, id, p) < 0 ? -1 : 1;
    }
    if (mode == DYN_IHEAP_DECREASE && !(q->max ? p > q->h[s->v].p : p < q->h[s->v].p))
        return 0;
    if (q->h[s->v].p == p)
        return 0;
    return dyn_iheap_push(q, id, p) < 0 ? -1 : 1;
}

void dyn_iheap_clear(dyn_iheap_t* q)
{
    q->n = 0;
    dyn_ds_imap_free(&q->pos);
}

void dyn_iheap_shrink(dyn_iheap_t* q)
{
    dyn_iheap_ent* nh;
    if (q->cap == q->n)
        return;
    if (q->n == 0) {
        DYN_DS_FREE(q->h);
        q->h = NULL;
        q->cap = 0;
        return;
    }
    nh = (dyn_iheap_ent*)DYN_DS_REALLOC(q->h, sizeof(dyn_iheap_ent) * q->n);
    if (!nh)
        return;
    q->h = nh;
    q->cap = q->n;
}

size_t dyn_iheap_bytes(const dyn_iheap_t* q)
{
    return (size_t)q->cap * sizeof(dyn_iheap_ent) + (size_t)q->pos.cap * sizeof(dyn_ds_ient);
}

uint32_t dyn_iheap_top_n(const dyn_iheap_t* q, uint32_t k, uint32_t* ids, double* ps, uint32_t* scratch)
{
    uint32_t got = 0, n = 0;
    if (k > q->n)
        k = q->n;
    if (!k)
        return 0;
    scratch[n++] = 0;
    while (got < k && n) {
        uint32_t top = scratch[0], i = 0, c;
        ids[got] = q->h[top].id;
        if (ps)
            ps[got] = q->h[top].p;
        got++;
        scratch[0] = scratch[--n];
        for (;;) {
            uint32_t l = 2 * i + 1, r = l + 1, m = i;
            if (l < n && dyn_iheap_before(q, scratch[l], scratch[m]))
                m = l;
            if (r < n && dyn_iheap_before(q, scratch[r], scratch[m]))
                m = r;
            if (m == i)
                break;
            c = scratch[i];
            scratch[i] = scratch[m];
            scratch[m] = c;
            i = m;
        }
        for (c = 2 * top + 1; c <= 2 * top + 2 && c < q->n; c++) {
            uint32_t j = n++;
            scratch[j] = c;
            while (j) {
                uint32_t p = (j - 1) / 2, t;
                if (!dyn_iheap_before(q, scratch[j], scratch[p]))
                    break;
                t = scratch[j];
                scratch[j] = scratch[p];
                scratch[p] = t;
                j = p;
            }
        }
    }
    return got;
}

int dyn_iheap_priority(const dyn_iheap_t* q, uint32_t id, double* p)
{
    dyn_ds_ient* s = dyn_ds_imap_find(&q->pos, id);
    if (!s)
        return 0;
    if (p)
        *p = q->h[s->v].p;
    return 1;
}

int dyn_iheap_delete(dyn_iheap_t* q, uint32_t id)
{
    dyn_ds_ient* s = dyn_ds_imap_find(&q->pos, id);
    if (!s)
        return 0;
    dyn_iheap_remove_at(q, s->v);
    return 1;
}

int dyn_iheap_peek(const dyn_iheap_t* q, uint32_t* id, double* p)
{
    if (!q->n)
        return 0;
    *id = q->h[0].id;
    *p = q->h[0].p;
    return 1;
}

int dyn_iheap_pop(dyn_iheap_t* q, uint32_t* id, double* p)
{
    if (!dyn_iheap_peek(q, id, p))
        return 0;
    dyn_iheap_remove_at(q, 0);
    return 1;
}

uint32_t dyn_iheap_pop_many(dyn_iheap_t* q, uint32_t want, uint32_t* ids, double* ps)
{
    uint32_t n = 0, id;
    double p;
    while (n < want && dyn_iheap_pop(q, &id, &p)) {
        if (ids)
            ids[n] = id;
        if (ps)
            ps[n] = p;
        n++;
    }
    return n;
}

static int ds_ih_within(const dyn_iheap_t* q, uint32_t i, double lim)
{
    return q->max ? q->h[i].p >= lim : q->h[i].p <= lim;
}

static uint32_t ds_ih_count_within(const dyn_iheap_t* q, double lim, uint32_t cap)
{
    uint32_t i = 0, k = 0, c;
    if (!q->n || !cap || !ds_ih_within(q, 0, lim))
        return 0;
    for (;;) {
        if (++k == cap)
            return k;
        c = 2 * i + 1;
        if (c < q->n && ds_ih_within(q, c, lim)) {
            i = c;
            continue;
        }
        if (c + 1 < q->n && ds_ih_within(q, c + 1, lim)) {
            i = c + 1;
            continue;
        }
        for (;;) {
            if (i == 0)
                return k;
            if ((i & 1) && i + 1 < q->n && ds_ih_within(q, i + 1, lim)) {
                i++;
                break;
            }
            i = (i - 1) / 2;
        }
    }
}

int64_t dyn_iheap_pop_until(dyn_iheap_t* q, double lim, uint32_t max, uint32_t** out)
{
    uint32_t n = 0, cap = ds_ih_count_within(q, lim, max), *buf;
    *out = NULL;
    if (!cap)
        return 0;
    buf = (uint32_t*)DYN_DS_MALLOC(sizeof(uint32_t) * cap);
    if (!buf)
        return -1;
    while (n < cap) {
        buf[n++] = q->h[0].id;
        dyn_iheap_remove_at(q, 0);
    }
    *out = buf;
    return n;
}

size_t dyn_iheap_drain_typed(dyn_iheap_t* q, const dyn_tview_t* ids, const dyn_tview_t* ps)
{
    size_t n = ids->n < q->n ? ids->n : q->n, i;
    if (ps && ps->n < n)
        n = ps->n;
    for (i = 0; i < n; i++) {
        dyn_tview_put(ids, i, (double)q->h[0].id);
        if (ps)
            dyn_tview_put(ps, i, q->h[0].p);
        dyn_iheap_remove_at(q, 0);
    }
    return n;
}

int64_t dyn_iheap_update_many(dyn_iheap_t* q, const uint32_t* ids, const double* ps, uint32_t n, int mode)
{
    uint32_t i;
    int64_t changed = 0;
    for (i = 0; i < n; i++) {
        int r = dyn_iheap_update(q, ids[i], ps[i], mode);
        if (r < 0)
            return -1;
        changed += r;
    }
    return changed;
}

void dyn_iheap_has_many(const dyn_iheap_t* q, const uint32_t* ids, uint32_t n, uint8_t* out)
{
    uint32_t i;
    for (i = 0; i < n; i++)
        out[i] = dyn_ds_imap_find(&q->pos, ids[i]) != NULL;
}

void dyn_iheap_priority_many(const dyn_iheap_t* q, const uint32_t* ids, uint32_t n, double* out)
{
    uint32_t i;
    for (i = 0; i < n; i++)
        if (!dyn_iheap_priority(q, ids[i], &out[i]))
            out[i] = (double)NAN;
}

uint32_t dyn_iheap_delete_many(dyn_iheap_t* q, const uint32_t* ids, uint32_t n)
{
    uint32_t i, cnt = 0;
    for (i = 0; i < n; i++)
        cnt += (uint32_t)dyn_iheap_delete(q, ids[i]);
    return cnt;
}

uint32_t dyn_iheap_copy(const dyn_iheap_t* q, uint32_t* ids, double* ps)
{
    uint32_t i;
    for (i = 0; i < q->n; i++) {
        if (ids)
            ids[i] = q->h[i].id;
        if (ps)
            ps[i] = q->h[i].p;
    }
    return q->n;
}

int dyn_iheap_clone(dyn_iheap_t* dst, const dyn_iheap_t* src)
{
    uint32_t i;
    if (dst->n || dyn_iheap_reserve(dst, src->n) < 0)
        return -1;
    for (i = 0; i < src->n; i++)
        if (dyn_iheap_push(dst, src->h[i].id, src->h[i].p) < 0)
            return -1;
    return 0;
}

int dyn_iheap_equal(const dyn_iheap_t* a, const dyn_iheap_t* b)
{
    uint32_t i;
    double p;
    if (a->n != b->n || a->max != b->max)
        return 0;
    for (i = 0; i < a->n; i++)
        if (!dyn_iheap_priority(b, a->h[i].id, &p) || p != a->h[i].p)
            return 0;
    return 1;
}

int dyn_iheap_load(dyn_iheap_t* q, const uint32_t* ids, const double* ps, uint32_t n)
{
    uint32_t i;
    for (i = 0; i < n; i++) {
        if (ps[i] != ps[i] || dyn_ds_imap_find(&q->pos, ids[i]))
            return -2;
        if (dyn_iheap_push(q, ids[i], ps[i]) < 0)
            return -1;
    }
    return 0;
}
