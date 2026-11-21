#include "sa.h"
#include "ds-heap.h"

typedef struct {
    dyn_heap_t* h;
    long armed;
    long calls;
    uint32_t seen_count;
    uint64_t seen_top;
    int unstable;
} cmp_ctx;

static int cmp_fn(void* ud, const dyn_cell_t* a, const dyn_cell_t* b)
{
    cmp_ctx* c = (cmp_ctx*)ud;
    c->calls++;
    if (c->h) {
        if (c->seen_count == UINT32_MAX) {
            c->seen_count = c->h->count;
            c->seen_top = c->h->items[0].w[0];
        } else if (c->seen_count != c->h->count || c->seen_top != c->h->items[0].w[0])
            c->unstable = 1;
    }
    if (c->armed && --c->armed == 0)
        return DYN_HEAP_ABORT;
    return a->w[0] < b->w[0] ? -1 : a->w[0] > b->w[0];
}

static int snapshot_equal(const dyn_heap_t* h, const uint64_t* snap, uint32_t n)
{
    uint32_t i;
    if (h->count != n)
        return 0;
    for (i = 0; i < n; i++)
        if (h->items[i].w[0] != snap[i])
            return 0;
    return 1;
}

static int is_heap(const dyn_heap_t* h)
{
    uint32_t i;
    for (i = 1; i < h->count; i++)
        if (h->items[(i - 1) / 2].w[0] > h->items[i].w[0])
            return 0;
    return 1;
}

static int oom_heap(void)
{
    dyn_heap_t h, e;
    dyn_cell_t v[200], out[200];
    cmp_ctx c = { 0 };
    uint32_t i, bad;
    int64_t n;
    int rc = 0;
    dyn_heap_init(&h);
    dyn_heap_init(&e);
    for (i = 0; i < 200; i++)
        v[i] = sa_cell(sa_rand() % 1000);
    if (dyn_heap_push_many(&h, v, 200, NULL, NULL, &bad, 1, cmp_fn, &c) < 0) {
        dyn_cells_release(v, 200, sa_release, NULL);
        rc = -1;
        goto done;
    }
    if (dyn_heap_clone(&e, &h, sa_dup, NULL) < 0) {
        rc = -1;
        goto done;
    }
    n = dyn_heap_sorted(&h, 200, 1, out, sa_dup, sa_release, NULL, cmp_fn, &c);
    if (n < 0) {
        rc = -1;
        goto done;
    }
    dyn_cells_release(out, (uint32_t)n, sa_release, NULL);
done:
    dyn_heap_free(&h, sa_release, NULL);
    dyn_heap_free(&e, sa_release, NULL);
    return rc;
}

int main(int argc, char** argv)
{
    dyn_heap_t h, e;
    dyn_cell_t v[1000], out[1000], x, y;
    uint64_t snap[1000], log[1000];
    cmp_ctx c = { 0 };
    uint32_t i, bad = 7, round, n0;
    int64_t n;
    int ok_all;
    sa_hook();
    dyn_heap_init(&h);
    SA_OK(dyn_heap_take(&h, 5, out, log, NULL, NULL, cmp_fn, &c) == 0, "take on empty");
    SA_OK(dyn_heap_push_many(&h, v, DYN_DS_MAX_ITEMS + 1u, NULL, NULL, &bad, 1, cmp_fn, &c) == -1 && h.count == 0, "push_many past DYN_DS_MAX_ITEMS refuses untouched");
    x = sa_cell(5);
    SA_OK(dyn_heap_push_pop(&h, &x, &y, 0, cmp_fn, &c) == DYN_HEAP_REJECTED, "pushpop on empty rejects");
    SA_OK(dyn_heap_push_pop(&h, &x, &y, 1, cmp_fn, &c) == DYN_HEAP_INSERTED && h.count == 1, "replace on empty inserts");
    for (i = 0; i < 999; i++)
        v[i] = sa_cell(sa_rand() % 500);
    v[500] = sa_cell(2000000000ull);
    sa_vals--;
    SA_OK(dyn_heap_push_many(&h, v, 999, sa_num, NULL, &bad, 1, cmp_fn, &c) == -3 && bad == 500 && h.count == 1, "push_many rejects a bad element before storing any");
    v[500].w[0] = 1;
    SA_OK(dyn_heap_push_many(&h, v, 999, sa_num, NULL, &bad, 1, cmp_fn, &c) == 0 && h.count == 1000 && is_heap(&h), "push_many heapifies");
    for (round = 0; round < 200; round++) {
        n0 = h.count;
        for (i = 0; i < n0; i++)
            snap[i] = h.items[i].w[0];
        c.armed = 1 + (long)(sa_rand() % 40);
        n = dyn_heap_take(&h, 1 + (uint32_t)(sa_rand() % 30), out, log, NULL, NULL, cmp_fn, &c);
        if (n == -2) {
            SA_OK(snapshot_equal(&h, snap, n0), "take abort restores the exact array");
        } else {
            c.armed = 0;
            dyn_heap_untake(&h, out, log, (uint32_t)n);
            SA_OK(snapshot_equal(&h, snap, n0), "untake of a full take restores the exact array");
        }
        c.armed = 0;
        x = sa_cell(sa_rand() % 500);
        c.armed = 1 + (long)(sa_rand() % 12);
        if (dyn_heap_push(&h, &x, cmp_fn, &c) == -2) {
            SA_OK(snapshot_equal(&h, snap, n0), "push abort restores");
            sa_release(NULL, &x);
        } else {
            c.armed = 0;
            SA_OK(is_heap(&h), "push keeps heap order");
            n = dyn_heap_take(&h, 1, out, log, NULL, NULL, cmp_fn, &c);
            dyn_cells_release(out, (uint32_t)n, sa_release, NULL);
        }
        c.armed = 0;
    }
    for (i = 0; i < 50; i++)
        v[i] = sa_cell(sa_rand() % 500);
    n0 = h.count;
    for (i = 0; i < n0; i++)
        snap[i] = h.items[i].w[0];
    c.armed = 7;
    SA_OK(dyn_heap_push_many(&h, v, 50, NULL, NULL, &bad, 1, cmp_fn, &c) == -2 && snapshot_equal(&h, snap, n0), "exact push_many abort restores");
    c.armed = 0;
    dyn_cells_release(v, 50, sa_release, NULL);
    c.h = &h;
    ok_all = 1;
    for (i = 0; i < 100; i++) {
        c.seen_count = UINT32_MAX;
        c.unstable = 0;
        n = dyn_heap_take(&h, 1, out, log, NULL, NULL, cmp_fn, &c);
        dyn_cells_release(out, (uint32_t)n, sa_release, NULL);
        if (c.unstable)
            ok_all = 0;
    }
    c.h = NULL;
    SA_OK(ok_all, "the heap reads the same from inside its comparator throughout a pop");
    dyn_heap_init(&e);
    SA_OK(dyn_heap_clone(&e, &h, sa_dup, NULL) == 0 && e.count == h.count, "clone");
    n = dyn_heap_sorted(&h, 10, 0, out, sa_dup, sa_release, NULL, cmp_fn, &c);
    SA_OK(n == 10 && h.count == e.count, "sorted leaves the heap untouched");
    ok_all = 1;
    for (i = 1; i < 10; i++)
        if (out[i - 1].w[0] > out[i].w[0])
            ok_all = 0;
    SA_OK(ok_all, "sorted ascending");
    {
        dyn_cell_t o2[1000];
        int64_t n2 = dyn_heap_sorted(&e, 10, 0, o2, sa_dup, sa_release, NULL, cmp_fn, &c);
        SA_OK(dyn_heap_sorted_equal(out, o2, 10, cmp_fn, &c, sa_eq, NULL) == 1, "sorted_equal on clones");
        o2[3].w[0] += 1000;
        SA_OK(dyn_heap_sorted_equal(out, o2, 10, NULL, NULL, sa_eq, NULL) == 0, "sorted_equal detects a change");
        dyn_cells_release(o2, (uint32_t)n2, sa_release, NULL);
    }
    dyn_cells_release(out, (uint32_t)n, sa_release, NULL);
    c.armed = 5;
    SA_OK(dyn_heap_sorted(&h, h.count, 1, out, sa_dup, sa_release, NULL, cmp_fn, &c) == -2, "sorted abort releases the copies");
    c.armed = 0;
    dyn_heap_free(&e, sa_release, NULL);
    dyn_heap_free(&h, sa_release, NULL);
    sa_oom_sweep("heap push_many/clone/sorted", oom_heap);
    if (argc > 1 && !strcmp(argv[1], "load")) {
        size_t s;
        for (s = 0; s < sizeof(sa_sizes) / sizeof(sa_sizes[0]); s++) {
            uint32_t n1 = sa_sizes[s], k;
            double t0, t1;
            dyn_cell_t* big = (dyn_cell_t*)malloc(sizeof(dyn_cell_t) * n1);
            uint64_t* lg = (uint64_t*)malloc(sizeof(uint64_t) * n1);
            dyn_heap_init(&h);
            sa_peak_bytes = sa_live_bytes;
            t0 = sa_now_ns();
            for (k = 0; k < n1; k++) {
                x = sa_cell(sa_rand());
                dyn_heap_push(&h, &x, cmp_fn, &c);
            }
            t1 = sa_now_ns();
            sa_load_row("heap.push", n1, t1 - t0, n1, dyn_heap_bytes(&h));
            t0 = sa_now_ns();
            n = dyn_heap_take(&h, n1, big, lg, NULL, NULL, cmp_fn, &c);
            t1 = sa_now_ns();
            sa_load_row("heap.take", n1, t1 - t0, n1, dyn_heap_bytes(&h));
            t0 = sa_now_ns();
            dyn_heap_push_many(&h, big, (uint32_t)n, NULL, NULL, &bad, 0, cmp_fn, &c);
            t1 = sa_now_ns();
            sa_load_row("heap.pushmany", n1, t1 - t0, n1, dyn_heap_bytes(&h));
            dyn_heap_free(&h, sa_release, NULL);
            free(big);
            free(lg);
            SA_OK(sa_live_allocs == 0 && sa_vals == 0, "load: no growth");
        }
    }
    return sa_finish("ds-standalone heap");
}
