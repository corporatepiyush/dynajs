#include "sa.h"
#include "ds-circular-buffer.h"

static int oom_ring(void)
{
    dyn_circbuf_t c, e;
    dyn_cell_t v[40];
    uint32_t i;
    int rc = 0;
    if (dyn_circbuf_init(&c, 16, sa_release, NULL) < 0)
        return -1;
    if (dyn_circbuf_init(&e, 16, sa_release, NULL) < 0) {
        dyn_circbuf_free(&c);
        return -1;
    }
    for (i = 0; i < 40; i++)
        v[i] = sa_cell(i);
    dyn_circbuf_push_many(&c, v, 40);
    if (dyn_circbuf_clone(&e, &c, sa_dup, NULL) < 0)
        rc = -1;
    dyn_circbuf_free(&e);
    dyn_circbuf_free(&c);
    return rc;
}

static uint32_t seen_count;
static void visit(void* ud, const dyn_cell_t* c)
{
    dyn_circbuf_t* r = (dyn_circbuf_t*)ud;
    (void)c;
    seen_count += r->count == 4 ? 1 : 1000;
}

int main(int argc, char** argv)
{
    dyn_circbuf_t c, e;
    dyn_cell_t v[64], out[64], ev;
    uint32_t i, got, bad = 0;
    int32_t buf[8];
    dyn_tview_t t = { (uint8_t*)buf, 8, DYN_ELEM_I32 };
    sa_hook();
    SA_OK(dyn_circbuf_init(&c, 4, sa_release, NULL) == 0, "init cap 4");
    for (i = 0; i < 10; i++)
        v[i] = sa_cell(i);
    dyn_circbuf_push_many(&c, v, 10);
    SA_OK(c.count == 4 && dyn_circbuf_at(&c, 0)->w[0] == 6 && dyn_circbuf_at(&c, 3)->w[0] == 9, "push_many over cap keeps the newest, releases the rest");
    SA_OK(dyn_circbuf_at(&c, 4) == NULL, "at(size) is NULL");
    v[0] = sa_cell(50);
    SA_OK(dyn_circbuf_push(&c, &v[0], &ev) == 1 && ev.w[0] == 6, "push returns the evicted cell to the caller");
    sa_release(NULL, &ev);
    got = dyn_circbuf_copy(&c, 0, 64, 1, out, sa_dup, NULL);
    SA_OK(got == 4 && out[0].w[0] == 50 && out[3].w[0] == 7, "reverse copy");
    dyn_cells_release(out, got, sa_release, NULL);
    seen_count = 0;
    dyn_circbuf_each(&c, visit, &c);
    SA_OK(seen_count == 4, "each visits every cell and the buffer reads stable from the callback");
    SA_OK(dyn_circbuf_init(&e, 4, sa_release, NULL) == 0, "init clone target");
    SA_OK(dyn_circbuf_clone(&e, &c, sa_dup, NULL) == 0 && dyn_circbuf_equal(&c, &e, sa_eq, NULL) == 1, "clone equal");
    SA_OK(dyn_circbuf_equal(&c, &e, sa_eq_abort, NULL) == -5, "equal returns the eq callback abort");
    dyn_circbuf_rotate(&e, 2);
    SA_OK(dyn_circbuf_equal(&c, &e, sa_eq, NULL) == 0, "rotated differs");
    dyn_circbuf_rotate(&e, -2);
    SA_OK(dyn_circbuf_equal(&c, &e, sa_eq, NULL) == 1, "rotate back");
    dyn_circbuf_free(&e);
    SA_OK(dyn_circbuf_init(&e, 5, sa_release, NULL) == 0, "init cap 5");
    for (i = 0; i < 4; i++) {
        dyn_cell_t x = sa_cell(dyn_circbuf_at(&c, i)->w[0]);
        dyn_circbuf_push(&e, &x, NULL);
    }
    SA_OK(dyn_circbuf_equal(&c, &e, sa_eq, NULL) == 0, "equal compares capacity too");
    dyn_circbuf_free(&e);
    got = dyn_circbuf_take(&c, 1, 0, out);
    SA_OK(got == 1 && out[0].w[0] == 50, "take back");
    dyn_cells_release(out, got, sa_release, NULL);
    SA_OK(dyn_circbuf_drain_typed(&c, &t, sa_num, NULL, &bad) == 3 && buf[0] == 7 && buf[2] == 9 && c.count == 0, "drain_typed");
    SA_OK(dyn_circbuf_take(&c, 3, 1, out) == 0, "take on empty");
    dyn_circbuf_free(&c);
    SA_OK(dyn_circbuf_init(&c, 0, sa_release, NULL) == 0, "init cap 0");
    v[0] = sa_cell(1);
    SA_OK(dyn_circbuf_push(&c, &v[0], &ev) == 1 && ev.w[0] == 1 && c.count == 0, "cap 0: push hands the pushed cell back");
    sa_release(NULL, &ev);
    v[0] = sa_cell(2);
    v[1] = sa_cell(3);
    dyn_circbuf_push_many(&c, v, 2);
    SA_OK(c.count == 0 && c.head == 0 && dyn_circbuf_take(&c, 4, 1, out) == 0, "cap 0: push_many releases every cell, head stays 0");
    dyn_circbuf_free(&c);
    sa_oom_sweep("ring init/push_many/clone", oom_ring);
    if (argc > 1 && !strcmp(argv[1], "load")) {
        size_t s;
        for (s = 0; s < sizeof(sa_sizes) / sizeof(sa_sizes[0]); s++) {
            uint32_t n = sa_sizes[s], k;
            double t0, t1;
            dyn_cell_t* big = (dyn_cell_t*)malloc(sizeof(dyn_cell_t) * n);
            dyn_circbuf_init(&c, n, sa_release, NULL);
            sa_peak_bytes = sa_live_bytes;
            t0 = sa_now_ns();
            for (k = 0; k < 2 * n; k++) {
                dyn_cell_t x = sa_cell(k);
                dyn_circbuf_push(&c, &x, NULL);
            }
            t1 = sa_now_ns();
            sa_load_row("ring.push", n, t1 - t0, 2ull * n, dyn_circbuf_bytes(&c));
            t0 = sa_now_ns();
            got = dyn_circbuf_take(&c, n, 1, big);
            t1 = sa_now_ns();
            sa_load_row("ring.take", n, t1 - t0, n, dyn_circbuf_bytes(&c));
            dyn_cells_release(big, got, sa_release, NULL);
            dyn_circbuf_free(&c);
            free(big);
            SA_OK(sa_live_allocs == 0 && sa_vals == 0, "load: no growth");
        }
    }
    return sa_finish("ds-standalone ring");
}
