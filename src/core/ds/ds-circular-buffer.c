#include "ds-internal.h"
#include "ds-circular-buffer.h"

int dyn_circbuf_init(dyn_circbuf_t* c, uint32_t cap, dyn_cell_free_fn release, void* ud)
{
    c->buf = (dyn_cell_t*)DYN_DS_MALLOC((size_t)(cap ? cap : 1) * sizeof(dyn_cell_t));
    c->cap = cap;
    c->head = c->count = 0;
    c->release = release;
    c->ud = ud;
    return c->buf ? 0 : -1;
}

void dyn_circbuf_free(dyn_circbuf_t* c)
{
    uint32_t i;
    if (c->release)
        for (i = 0; i < c->count; i++)
            c->release(c->ud, dyn_circbuf_at(c, i));
    DYN_DS_FREE(c->buf);
    c->buf = NULL;
    c->count = 0;
}

int dyn_circbuf_shift(dyn_circbuf_t* c, dyn_cell_t* out)
{
    if (c->count == 0)
        return 0;
    *out = c->buf[c->head];
    if (++c->head == c->cap)
        c->head = 0;
    c->count--;
    return 1;
}

int dyn_circbuf_pop(dyn_circbuf_t* c, dyn_cell_t* out)
{
    if (c->count == 0)
        return 0;
    c->count--;
    {
        uint32_t idx = c->head + c->count;
        *out = c->buf[idx >= c->cap ? idx - c->cap : idx];
    }
    return 1;
}

void dyn_circbuf_clear(dyn_circbuf_t* c)
{
    uint32_t i;
    if (c->release)
        for (i = 0; i < c->count; i++)
            c->release(c->ud, dyn_circbuf_at(c, i));
    c->count = 0;
    c->head = 0;
}

void dyn_circbuf_rotate(dyn_circbuf_t* c, int64_t k)
{
    int64_t n = c->count, r;
    if (n <= 1)
        return;
    r = k % n;
    if (r < 0)
        r += n;
    if (r == 0)
        return;
    if (c->count == c->cap) {
        c->head = (uint32_t)(((uint64_t)c->head + c->cap - (uint64_t)r) % c->cap);
        return;
    }
    if (r <= n / 2) {
        while (r--) {
            uint32_t last = c->head + c->count - 1;
            if (last >= c->cap)
                last -= c->cap;
            c->head = c->head ? c->head - 1 : c->cap - 1;
            c->buf[c->head] = c->buf[last];
        }
    } else {
        r = n - r;
        while (r--) {
            uint32_t end = c->head + c->count;
            if (end >= c->cap)
                end -= c->cap;
            c->buf[end] = c->buf[c->head];
            if (++c->head == c->cap)
                c->head = 0;
        }
    }
}

size_t dyn_circbuf_bytes(const dyn_circbuf_t* c)
{
    return (size_t)(c->cap ? c->cap : 1) * sizeof(dyn_cell_t);
}

void dyn_circbuf_push_many(dyn_circbuf_t* c, const dyn_cell_t* v, uint32_t n)
{
    uint32_t i;
    for (i = 0; i < n; i++)
        dyn_circbuf_push(c, &v[i], NULL);
}

uint32_t dyn_circbuf_take(dyn_circbuf_t* c, uint32_t want, int front, dyn_cell_t* out)
{
    uint32_t n = want < c->count ? want : c->count, i;
    for (i = 0; i < n; i++)
        (void)(front ? dyn_circbuf_shift(c, &out[i]) : dyn_circbuf_pop(c, &out[i]));
    return n;
}

uint32_t dyn_circbuf_copy(const dyn_circbuf_t* c, uint32_t start, uint32_t want, int reverse,
    dyn_cell_t* out, dyn_cell_dup_fn dup, void* ud)
{
    uint32_t n = start >= c->count ? 0 : (want < c->count - start ? want : c->count - start), i;
    for (i = 0; i < n; i++) {
        const dyn_cell_t* p = dyn_circbuf_at(c, reverse ? c->count - 1 - start - i : start + i);
        if (!p)
            return i;
        if (dup)
            dup(ud, p, &out[i]);
        else
            out[i] = *p;
    }
    return n;
}

void dyn_circbuf_each(const dyn_circbuf_t* c, dyn_cell_visit_fn fn, void* ud)
{
    uint32_t i;
    for (i = 0; i < c->count; i++)
        fn(ud, dyn_circbuf_at(c, i));
}

int dyn_circbuf_equal(const dyn_circbuf_t* a, const dyn_circbuf_t* b, dyn_cell_eq_fn eq, void* ud)
{
    uint32_t i;
    int r;
    if (a->count != b->count || a->cap != b->cap)
        return 0;
    for (i = 0; i < a->count; i++)
        if ((r = eq(ud, dyn_circbuf_at(a, i), dyn_circbuf_at(b, i))) != 1)
            return r;
    return 1;
}

int dyn_circbuf_clone(dyn_circbuf_t* dst, const dyn_circbuf_t* src, dyn_cell_dup_fn dup, void* ud)
{
    if (dst->count || dst->cap < src->count)
        return -1;
    dyn_circbuf_copy(src, 0, src->count, 0, dst->buf, dup, ud);
    dst->head = 0;
    dst->count = src->count;
    return 0;
}

int64_t dyn_circbuf_drain_typed(dyn_circbuf_t* c, const dyn_tview_t* t, dyn_cell_num_fn num, void* ud, uint32_t* bad)
{
    uint32_t n = t->n < c->count ? (uint32_t)t->n : c->count, i;
    double x;
    for (i = 0; i < n; i++)
        if (!num(ud, dyn_circbuf_at(c, i), &x)) {
            *bad = i;
            return -1;
        }
    for (i = 0; i < n; i++) {
        dyn_cell_t v;
        dyn_circbuf_shift(c, &v);
        num(ud, &v, &x);
        dyn_tview_put(t, i, x);
        if (c->release)
            c->release(c->ud, &v);
    }
    return n;
}
