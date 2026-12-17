#include "sa.h"
#include "ds-min-max-heap.h"

static int oom_mm(void)
{
    dyn_mmheap_t *h, *e = NULL;
    dyn_cell_t v[100], out[100];
    double p[100];
    uint32_t i;
    int64_t n;
    int rc = 0;
    h = dyn_mmheap_new();
    if (!h)
        return -1;
    for (i = 0; i < 100; i++) {
        v[i] = sa_cell(i);
        p[i] = (double)(sa_rand() % 50);
    }
    if (dyn_mmheap_push_many(h, p, v, 100) < 0) {
        dyn_cells_release(v, 100, sa_release, NULL);
        rc = -1;
        goto done;
    }
    if (!(e = dyn_mmheap_new()) || dyn_mmheap_clone(e, h, sa_dup, NULL) < 0) {
        rc = -1;
        goto done;
    }
    n = dyn_mmheap_copy(h, 1, 0, out, p, sa_dup, NULL);
    if (n < 0) {
        rc = -1;
        goto done;
    }
    dyn_cells_release(out, (uint32_t)n, sa_release, NULL);
done:
    dyn_mmheap_free(h, sa_release, NULL);
    if (e)
        dyn_mmheap_free(e, sa_release, NULL);
    return rc;
}

int main(int argc, char** argv)
{
    dyn_mmheap_t *h, *e;
    dyn_cell_t v[600], out[600];
    double p[600], q[600];
    uint32_t i, got;
    int64_t n;
    int ok_all;
    float fb[600];
    dyn_tview_t t = { (uint8_t*)fb, 600, DYN_ELEM_F32 };
    sa_hook();
    h = dyn_mmheap_new();
    SA_OK(h != NULL, "new");
    SA_OK(dyn_mmheap_pop_many(h, 4, 0, out, p) == 0, "pop_many on empty");
    for (i = 0; i < 500; i++) {
        v[i] = sa_cell(i);
        p[i] = (double)(sa_rand() % 97) - 40.0;
    }
    p[0] = -0.0;
    p[1] = 1e300;
    p[2] = -1e300;
    SA_OK(dyn_mmheap_push_many(h, p, v, 500) == 0 && dyn_mmheap_size(h) == 500, "push_many");
    n = dyn_mmheap_copy(h, 1, 0, out, q, sa_dup, NULL);
    ok_all = n == 500;
    for (i = 1; i < 500 && ok_all; i++)
        if (q[i - 1] > q[i])
            ok_all = 0;
    SA_OK(ok_all, "sorted copy orders by priority");
    dyn_cells_release(out, (uint32_t)n, sa_release, NULL);
    e = dyn_mmheap_new();
    SA_OK(dyn_mmheap_clone(e, h, sa_dup, NULL) == 0 && dyn_mmheap_equal(h, e, sa_eq, NULL) == 1, "clone equal");
    SA_OK(dyn_mmheap_equal(h, e, sa_eq_abort, NULL) < 0, "equal returns the eq callback abort");
    SA_OK(dyn_mmheap_push_many(h, p, v, DYN_DS_MAX_ITEMS + 1u) == -1 && dyn_mmheap_size(h) == 500, "push_many past DYN_DS_MAX_ITEMS refuses untouched");
    got = dyn_mmheap_pop_many(h, 3, 1, out, q);
    SA_OK(got == 3 && q[0] == 1e300 && q[1] >= q[2], "pop_many max");
    dyn_cells_release(out, got, sa_release, NULL);
    SA_OK(dyn_mmheap_equal(h, e, sa_eq, NULL) == 0, "differs after pop");
    got = dyn_mmheap_pop_many(h, 1, 0, out, q);
    SA_OK(got == 1 && q[0] == -1e300, "pop_many min");
    dyn_cells_release(out, got, sa_release, NULL);
    got = dyn_mmheap_drain_typed(h, &t, 0, sa_release, NULL);
    ok_all = got == 496 && dyn_mmheap_size(h) == 0;
    for (i = 1; i < got && ok_all; i++)
        if (fb[i - 1] > fb[i])
            ok_all = 0;
    SA_OK(ok_all, "drain_typed ascending into Float32");
    dyn_mmheap_free(h, sa_release, NULL);
    dyn_mmheap_free(e, sa_release, NULL);
    sa_oom_sweep("mmheap push_many/clone/copy", oom_mm);
    if (argc > 1 && !strcmp(argv[1], "load")) {
        size_t s;
        for (s = 0; s < sizeof(sa_sizes) / sizeof(sa_sizes[0]); s++) {
            uint32_t n1 = sa_sizes[s], k;
            double t0, t1;
            dyn_cell_t* big = (dyn_cell_t*)malloc(sizeof(dyn_cell_t) * n1);
            if (!big)
                abort();
            double* bp = (double*)malloc(sizeof(double) * n1);
            if (!bp)
                abort();
            for (k = 0; k < n1; k++) {
                big[k] = sa_cell(k);
                bp[k] = (double)(sa_rand() % 1000000);
            }
            h = dyn_mmheap_new();
            sa_peak_bytes = sa_live_bytes;
            t0 = sa_now_ns();
            dyn_mmheap_push_many(h, bp, big, n1);
            t1 = sa_now_ns();
            sa_load_row("mmheap.pushmany", n1, t1 - t0, n1, dyn_mmheap_bytes(h));
            t0 = sa_now_ns();
            got = dyn_mmheap_pop_many(h, n1 / 2, 1, big, bp);
            got += dyn_mmheap_pop_many(h, n1, 0, big + got, bp + got);
            t1 = sa_now_ns();
            sa_load_row("mmheap.popmany", n1, t1 - t0, n1, dyn_mmheap_bytes(h));
            dyn_cells_release(big, got, sa_release, NULL);
            dyn_mmheap_free(h, sa_release, NULL);
            free(big);
            free(bp);
            SA_OK(sa_live_allocs == 0 && sa_vals == 0, "load: no growth");
        }
    }
    return sa_finish("ds-standalone mmheap");
}
