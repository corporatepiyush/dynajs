#include "sa.h"
#include "ds-list.h"

static int oom_list(void)
{
    dyn_list_t l, e;
    dyn_cell_t v[50];
    uint32_t i;
    int rc = 0, r;
    long vals0 = sa_vals;
    dyn_list_init(&l, sa_release, NULL);
    dyn_list_init(&e, sa_release, NULL);
    for (i = 0; i < 50; i++)
        v[i] = sa_cell(i);
    r = dyn_list_push_many(&l, v, 50, 0);
    if (r < 0) {
        SA_OK(l.length == 0, "push_many rolls back on OOM");
        dyn_cells_release(v, 50, sa_release, NULL);
        rc = -1;
    } else if (dyn_list_clone(&e, &l, sa_dup, NULL) < 0) {
        SA_OK(e.length == 0 && sa_vals == vals0 + 50, "clone rolls back on OOM");
        rc = -1;
    }
    dyn_list_free(&l);
    dyn_list_free(&e);
    return rc;
}

int main(int argc, char** argv)
{
    dyn_list_t l, e;
    dyn_cell_t v[64], out[64];
    uint32_t i, got, bad = 0;
    uint8_t buf[8];
    dyn_tview_t t = { buf, 8, DYN_ELEM_U8C };
    sa_hook();
    dyn_list_init(&l, sa_release, NULL);
    for (i = 0; i < 5; i++)
        v[i] = sa_cell(i * 100);
    SA_OK(dyn_list_push_many(&l, v, 5, 0) == 0 && l.length == 5, "push_many back");
    for (i = 0; i < 2; i++)
        v[i] = sa_cell(7 + i);
    SA_OK(dyn_list_push_many(&l, v, 2, 1) == 0 && l.head->value.w[0] == 8, "push_many front reverses");
    got = dyn_list_copy(&l, 1, out, sa_dup, NULL);
    SA_OK(got == 7 && out[0].w[0] == 400 && out[6].w[0] == 8, "reverse copy");
    dyn_cells_release(out, got, sa_release, NULL);
    dyn_list_init(&e, sa_release, NULL);
    SA_OK(dyn_list_clone(&e, &l, sa_dup, NULL) == 0 && dyn_list_equal(&l, &e, sa_eq, NULL) == 1, "clone equal");
    SA_OK(dyn_list_equal(&l, &e, sa_eq_abort, NULL) == -5, "equal returns the eq callback abort");
    SA_OK(dyn_list_push_many(&e, v, DYN_DS_MAX_ITEMS + 1u, 0) < 0 && e.length == l.length, "push_many past DYN_DS_MAX_ITEMS refuses untouched");
    dyn_list_reverse(&e);
    SA_OK(dyn_list_equal(&l, &e, sa_eq, NULL) == 0, "reversed differs");
    got = dyn_list_take(&e, 3, 1, out);
    SA_OK(got == 3 && out[0].w[0] == 400 && e.length == 4, "take front");
    dyn_cells_release(out, got, sa_release, NULL);
    sa_release(NULL, &e.head->value);
    e.head->value = sa_cell(2000000000ull);
    SA_OK(dyn_list_drain_typed(&e, &t, sa_num, NULL, &bad) == -1 && bad == 0 && e.length == 4, "drain stops before moving on a bad element");
    dyn_list_free(&e);
    SA_OK(dyn_list_drain_typed(&l, &t, sa_num, NULL, &bad) == 7 && buf[0] == 8 && buf[2] == 0 && buf[3] == 100 && buf[4] == 200 && buf[5] == 255 && l.length == 0, "drain_typed clamps for U8C");
    SA_OK(dyn_list_take(&l, 4, 0, out) == 0, "take on empty");
    dyn_list_free(&l);
    sa_oom_sweep("list push_many/clone", oom_list);
    if (argc > 1 && !strcmp(argv[1], "load")) {
        size_t s;
        for (s = 0; s < sizeof(sa_sizes) / sizeof(sa_sizes[0]); s++) {
            uint32_t n = sa_sizes[s], k;
            double t0, t1;
            dyn_cell_t* big = (dyn_cell_t*)malloc(sizeof(dyn_cell_t) * n);
            if (!big)
                abort();
            for (k = 0; k < n; k++)
                big[k] = sa_cell(k);
            dyn_list_init(&l, sa_release, NULL);
            sa_peak_bytes = sa_live_bytes;
            t0 = sa_now_ns();
            dyn_list_push_many(&l, big, n, 0);
            t1 = sa_now_ns();
            sa_load_row("list.pushmany", n, t1 - t0, n, dyn_list_bytes(&l));
            t0 = sa_now_ns();
            got = dyn_list_take(&l, n, 1, big);
            t1 = sa_now_ns();
            sa_load_row("list.take", n, t1 - t0, n, dyn_list_bytes(&l));
            dyn_cells_release(big, got, sa_release, NULL);
            dyn_list_free(&l);
            free(big);
            SA_OK(sa_live_allocs == 0 && sa_vals == 0, "load: no growth");
        }
    }
    return sa_finish("ds-standalone list");
}
