#include "ds-internal.h"
#include "ds-deque.h"

void dyn_deque_init(dyn_deque_t* d, dyn_cell_free_fn release, void* ud)
{
    d->buf = NULL;
    d->cap = d->head = d->count = 0;
    d->release = release;
    d->ud = ud;
}

void dyn_deque_free(dyn_deque_t* d)
{
    uint32_t i;
    if (d->release)
        for (i = 0; i < d->count; i++)
            d->release(d->ud, dyn_deque_at(d, i));
    DYN_DS_FREE(d->buf);
    d->buf = NULL;
    d->cap = d->head = d->count = 0;
}

static int ds_deque_resize(dyn_deque_t* d, uint32_t ncap)
{
    dyn_cell_t* nb = (dyn_cell_t*)DYN_DS_MALLOC((size_t)ncap * sizeof(dyn_cell_t));
    if (!nb)
        return -1;
    if (d->count) {
        uint32_t first = d->cap - d->head;
        if (first > d->count)
            first = d->count;
        memcpy(nb, d->buf + d->head, (size_t)first * sizeof(dyn_cell_t));
        if (first < d->count)
            memcpy(nb + first, d->buf, (size_t)(d->count - first) * sizeof(dyn_cell_t));
    }
    DYN_DS_FREE(d->buf);
    d->buf = nb;
    d->cap = ncap;
    d->head = 0;
    return 0;
}

int dyn_deque_grow(dyn_deque_t* d)
{
    if (d->count < d->cap)
        return 0;
    if (d->cap > UINT32_MAX / 2 || d->cap > UINT32_MAX / (uint32_t)sizeof(dyn_cell_t) / 2)
        return -1;
    return ds_deque_resize(d, d->cap ? d->cap * 2 : 8);
}

void dyn_deque_shrink(dyn_deque_t* d)
{
    if (d->cap < 64 || d->count > d->cap / 4)
        return;
    (void)ds_deque_resize(d, d->cap / 2);
}

int dyn_deque_reserve(dyn_deque_t* d, uint32_t need)
{
    uint32_t nc = d->cap ? d->cap : 8;
    if (need <= d->cap)
        return 0;
    if (need > DYN_DS_MAX_ITEMS)
        return -1;
    while (nc < need)
        nc *= 2;
    return ds_deque_resize(d, nc);
}

void dyn_deque_shrink_to_fit(dyn_deque_t* d)
{
    uint32_t nc = 8;
    if (d->count == 0) {
        DYN_DS_FREE(d->buf);
        d->buf = NULL;
        d->cap = d->head = 0;
        return;
    }
    while (nc < d->count)
        nc *= 2;
    if (nc < d->cap)
        (void)ds_deque_resize(d, nc);
}

void dyn_deque_trim(dyn_deque_t* d)
{
    while (d->cap >= 64 && d->count <= d->cap / 4) {
        uint32_t before = d->cap;
        dyn_deque_shrink(d);
        if (d->cap == before)
            break;
    }
}

void dyn_deque_rotate(dyn_deque_t* d, int64_t k)
{
    int64_t n = d->count, r;
    uint32_t mask = d->cap - 1;
    if (n <= 1)
        return;
    r = k % n;
    if (r < 0)
        r += n;
    if (r == 0)
        return;
    if (d->count == d->cap) {
        d->head = (uint32_t)((d->head + d->cap - (uint32_t)r) & mask);
        return;
    }
    if (r <= n / 2) {
        while (r--) {
            uint32_t last = (d->head + d->count - 1) & mask;
            d->head = (d->head - 1) & mask;
            d->buf[d->head] = d->buf[last];
        }
    } else {
        r = n - r;
        while (r--) {
            uint32_t end = (d->head + d->count) & mask;
            d->buf[end] = d->buf[d->head];
            d->head = (d->head + 1) & mask;
        }
    }
}

void dyn_deque_clear(dyn_deque_t* d)
{
    uint32_t i;
    if (d->release)
        for (i = 0; i < d->count; i++)
            d->release(d->ud, dyn_deque_at(d, i));
    d->count = 0;
    d->head = 0;
}

size_t dyn_deque_bytes(const dyn_deque_t* d)
{
    return (size_t)d->cap * sizeof(dyn_cell_t);
}

int dyn_deque_push_many(dyn_deque_t* d, const dyn_cell_t* v, uint32_t n, int front)
{
    uint32_t i;
    if ((uint64_t)d->count + n > DYN_DS_MAX_ITEMS || dyn_deque_reserve(d, d->count + n) < 0)
        return -1;
    for (i = 0; i < n; i++) {
        if (front) {
            d->head = (d->head - 1) & (d->cap - 1);
            d->buf[d->head] = v[i];
        } else {
            d->buf[(d->head + d->count) & (d->cap - 1)] = v[i];
        }
        d->count++;
    }
    return 0;
}

uint32_t dyn_deque_take(dyn_deque_t* d, uint32_t want, int front, dyn_cell_t* out)
{
    uint32_t n = want < d->count ? want : d->count, i;
    for (i = 0; i < n; i++)
    {
        const dyn_cell_t* c = dyn_deque_at(d, front ? i : d->count - 1 - i);
        if (!c) {
            n = i;
            break;
        }
        out[i] = *c;
    }
    if (front && n)
        d->head = (d->head + n) & (d->cap - 1);
    d->count -= n;
    if (d->count == 0)
        d->head = 0;
    dyn_deque_trim(d);
    return n;
}

uint32_t dyn_deque_copy(const dyn_deque_t* d, uint32_t start, uint32_t want, int reverse,
    dyn_cell_t* out, dyn_cell_dup_fn dup, void* ud)
{
    uint32_t n = start >= d->count ? 0 : (want < d->count - start ? want : d->count - start), i;
    for (i = 0; i < n; i++) {
        const dyn_cell_t* c = dyn_deque_at(d, reverse ? d->count - 1 - start - i : start + i);
        if (!c)
            return i;
        if (dup)
            dup(ud, c, &out[i]);
        else
            out[i] = *c;
    }
    return n;
}

void dyn_deque_each(const dyn_deque_t* d, dyn_cell_visit_fn fn, void* ud)
{
    uint32_t i;
    for (i = 0; i < d->count; i++)
        fn(ud, dyn_deque_at(d, i));
}

int dyn_deque_equal(const dyn_deque_t* a, const dyn_deque_t* b, dyn_cell_eq_fn eq, void* ud)
{
    uint32_t i;
    int r;
    if (a->count != b->count)
        return 0;
    for (i = 0; i < a->count; i++)
        if ((r = eq(ud, dyn_deque_at(a, i), dyn_deque_at(b, i))) != 1)
            return r;
    return 1;
}

int dyn_deque_clone(dyn_deque_t* dst, const dyn_deque_t* src, dyn_cell_dup_fn dup, void* ud)
{
    if (dst->count || dyn_deque_reserve(dst, src->count) < 0)
        return -1;
    dyn_deque_copy(src, 0, src->count, 0, dst->buf, dup, ud);
    dst->head = 0;
    dst->count = src->count;
    return 0;
}

int64_t dyn_deque_drain_typed(dyn_deque_t* d, const dyn_tview_t* t, dyn_cell_num_fn num, void* ud, uint32_t* bad)
{
    uint32_t n = t->n < d->count ? (uint32_t)t->n : d->count, i;
    double x;
    for (i = 0; i < n; i++)
        if (!num(ud, dyn_deque_at(d, i), &x)) {
            *bad = i;
            return -1;
        }
    for (i = 0; i < n; i++) {
        dyn_cell_t c;
        dyn_deque_pop_front(d, &c);
        num(ud, &c, &x);
        dyn_tview_put(t, i, x);
        if (d->release)
            d->release(d->ud, &c);
    }
    return n;
}
