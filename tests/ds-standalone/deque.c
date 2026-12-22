#include "sa.h"
#include "ds-deque.h"

static int oom_deque(void)
{
    dyn_deque_t d, e;
    dyn_cell_t v[300], out[300];
    uint32_t i, got;
    int rc = 0;
    dyn_deque_init(&d, sa_release, NULL);
    dyn_deque_init(&e, sa_release, NULL);
    for (i = 0; i < 300; i++)
        v[i] = sa_cell(i);
    if (dyn_deque_push_many(&d, v, 300, 0) < 0) {
        dyn_cells_release(v, 300, sa_release, NULL);
        rc = -1;
        goto done;
    }
    if (dyn_deque_clone(&e, &d, sa_dup, NULL) < 0) {
        rc = -1;
        goto done;
    }
    got = dyn_deque_take(&e, 300, 1, out);
    dyn_cells_release(out, got, sa_release, NULL);
    dyn_deque_shrink_to_fit(&e);
done:
    dyn_deque_free(&d);
    dyn_deque_free(&e);
    return rc;
}

int main(int argc, char** argv)
{
    dyn_deque_t d, e;
    dyn_cell_t v[100], out[100];
    uint32_t i, got, bad = 0;
    double buf[100];
    dyn_tview_t t = { (uint8_t*)buf, 100, DYN_ELEM_F64 };
    sa_hook();
    dyn_deque_init(&d, sa_release, NULL);
    SA_OK(dyn_deque_take(&d, 5, 1, out) == 0, "take on empty");
    SA_OK(dyn_deque_push_many(&d, v, 0, 0) == 0, "push_many n=0");
    for (i = 0; i < 10; i++)
        v[i] = sa_cell(i);
    SA_OK(dyn_deque_push_many(&d, v, 10, 0) == 0 && d.count == 10, "push_many back");
    for (i = 0; i < 3; i++)
        v[i] = sa_cell(100 + i);
    SA_OK(dyn_deque_push_many(&d, v, 3, 1) == 0 && d.count == 13, "push_many front");
    SA_OK(dyn_deque_at(&d, 0)->w[0] == 102 && dyn_deque_at(&d, 2)->w[0] == 100, "front order is reversed like repeated unshift");
    got = dyn_deque_copy(&d, 1, 100, 1, out, sa_dup, NULL);
    SA_OK(got == 12 && out[0].w[0] == 8 && out[11].w[0] == 102, "reverse copy skips start from the back and clamps");
    dyn_cells_release(out, got, sa_release, NULL);
    SA_OK(dyn_deque_copy(&d, 13, 5, 0, out, sa_dup, NULL) == 0, "copy start==size");
    dyn_deque_init(&e, sa_release, NULL);
    SA_OK(dyn_deque_clone(&e, &d, sa_dup, NULL) == 0, "clone");
    SA_OK(dyn_deque_equal(&d, &e, sa_eq, NULL) == 1, "clone equal");
    SA_OK(dyn_deque_equal(&d, &e, sa_eq_abort, NULL) == -5, "equal returns the eq callback abort");
    SA_OK(dyn_deque_push_many(&e, v, DYN_DS_MAX_ITEMS + 1u, 0) == -1 && e.count == d.count, "push_many past DYN_DS_MAX_ITEMS refuses untouched");
    dyn_deque_rotate(&e, 1);
    SA_OK(dyn_deque_equal(&d, &e, sa_eq, NULL) == 0, "rotated not equal");
    dyn_deque_rotate(&e, -1);
    SA_OK(dyn_deque_equal(&d, &e, sa_eq, NULL) == 1, "rotate back equal");
    got = dyn_deque_take(&e, 2, 0, out);
    SA_OK(got == 2 && out[0].w[0] == 9 && out[1].w[0] == 8, "take back pops in pop order");
    dyn_cells_release(out, got, sa_release, NULL);
    sa_release(NULL, dyn_deque_at(&e, 0));
    *dyn_deque_at(&e, 0) = sa_cell(2000000000ull);
    SA_OK(dyn_deque_drain_typed(&e, &t, sa_num, NULL, &bad) == -1 && bad == 0 && e.count == 11, "drain rejects a bad element and moves nothing");
    dyn_deque_free(&e);
    SA_OK(dyn_deque_drain_typed(&d, &t, sa_num, NULL, &bad) == 13 && d.count == 0 && buf[0] == 102 && buf[12] == 9, "drain_typed");
    SA_OK(dyn_deque_bytes(&d) > 0, "bytes");
    for (i = 0; i < 70; i++) {
        dyn_cell_t c = sa_cell(i);
        dyn_deque_push_back(&d, &c);
    }
    got = dyn_deque_take(&d, 70, 1, out);
    dyn_cells_release(out, got, sa_release, NULL);
    dyn_deque_shrink_to_fit(&d);
    SA_OK(d.count == 0 && d.cap <= 64, "shrink after drain");
    dyn_deque_free(&d);
    sa_oom_sweep("deque push_many/clone/take", oom_deque);
    if (argc > 1 && !strcmp(argv[1], "load")) {
        size_t s;
        for (s = 0; s < sizeof(sa_sizes) / sizeof(sa_sizes[0]); s++) {
            uint32_t n = sa_sizes[s], k;
            double t0, t1;
            dyn_cell_t* big = (dyn_cell_t*)malloc(sizeof(dyn_cell_t) * n);
            dyn_deque_init(&d, sa_release, NULL);
            sa_peak_bytes = sa_live_bytes;
            t0 = sa_now_ns();
            for (k = 0; k < n; k++) {
                dyn_cell_t c = sa_cell(k);
                dyn_deque_push_back(&d, &c);
            }
            t1 = sa_now_ns();
            sa_load_row("deque.push", n, t1 - t0, n, dyn_deque_bytes(&d));
            t0 = sa_now_ns();
            got = dyn_deque_take(&d, n, 1, big);
            t1 = sa_now_ns();
            sa_load_row("deque.take", n, t1 - t0, n, dyn_deque_bytes(&d));
            t0 = sa_now_ns();
            dyn_deque_push_many(&d, big, got, 0);
            t1 = sa_now_ns();
            sa_load_row("deque.pushmany", n, t1 - t0, n, dyn_deque_bytes(&d));
            dyn_deque_free(&d);
            free(big);
            SA_OK(sa_live_allocs == 0 && sa_vals == 0, "load: no growth across runs");
        }
    }
    return sa_finish("ds-standalone deque");
}
