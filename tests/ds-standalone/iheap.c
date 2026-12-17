#include "sa.h"
#include "ds-indexed-heap.h"

static int oom_ih(void)
{
    dyn_iheap_t q, e;
    uint32_t ids[300], *buf = NULL;
    double ps[300];
    uint32_t i;
    int64_t n;
    int rc = 0, r;
    dyn_iheap_init(&q, 0);
    dyn_iheap_init(&e, 0);
    for (i = 0; i < 300; i++) {
        ids[i] = i * 7;
        ps[i] = (double)(sa_rand() % 100);
    }
    r = dyn_iheap_load(&q, ids, ps, 300);
    if (r < 0) {
        rc = -1;
        goto done;
    }
    if (dyn_iheap_clone(&e, &q) < 0) {
        rc = -1;
        goto done;
    }
    n = dyn_iheap_pop_until(&q, 50.0, UINT32_MAX, &buf);
    if (n < 0) {
        SA_OK(q.n == 300, "pop_until OOM leaves the queue untouched");
        rc = -1;
        goto done;
    }
    SA_OK(dyn_iheap_update_many(&e, ids, ps, 300, DYN_IHEAP_UPDATE) >= 0, "update_many");
done:
    sa_free(buf);
    dyn_iheap_free(&q);
    dyn_iheap_free(&e);
    return rc;
}

int main(int argc, char** argv)
{
    dyn_iheap_t q, e;
    uint32_t ids[1000], oid[1000], *buf, i, got;
    double ps[1000], ops[1000], pr;
    uint8_t has[8];
    int64_t n;
    int ok_all;
    uint32_t tids[1000];
    double tps[1000];
    dyn_tview_t ti = { (uint8_t*)tids, 1000, DYN_ELEM_U32 }, tp = { (uint8_t*)tps, 1000, DYN_ELEM_F64 };
    sa_hook();
    dyn_iheap_init(&q, 0);
    SA_OK(dyn_iheap_pop(&q, &i, &pr) == 0, "pop on empty");
    SA_OK(dyn_iheap_pop_until(&q, 1e9, 10, &buf) == 0 && buf == NULL, "pop_until on empty");
    ids[0] = 1;
    ids[1] = 2;
    ids[2] = 1;
    ps[0] = 1;
    ps[1] = 2;
    ps[2] = 3;
    SA_OK(dyn_iheap_load(&q, ids, ps, 3) == -2, "load rejects a duplicate id");
    dyn_iheap_clear(&q);
    ps[1] = __builtin_nan("");
    SA_OK(dyn_iheap_load(&q, ids, ps, 2) == -2, "load rejects NaN");
    dyn_iheap_clear(&q);
    for (i = 0; i < 1000; i++) {
        ids[i] = UINT32_MAX - i * 3;
        ps[i] = (double)(sa_rand() % 300);
    }
    SA_OK(dyn_iheap_load(&q, ids, ps, 1000) == 0 && q.n == 1000, "load at id limit edge");
    SA_OK(dyn_iheap_priority(&q, UINT32_MAX, &pr) == 1 && pr == ps[0], "priority");
    oid[0] = UINT32_MAX;
    oid[1] = 5;
    dyn_iheap_has_many(&q, oid, 2, has);
    SA_OK(has[0] == 1 && has[1] == 0, "has_many");
    dyn_iheap_priority_many(&q, oid, 2, ops);
    SA_OK(ops[0] == ps[0] && ops[1] != ops[1], "priority_many gives NaN for absent");
    dyn_iheap_init(&e, 0);
    SA_OK(dyn_iheap_clone(&e, &q) == 0 && dyn_iheap_equal(&q, &e) == 1, "clone equal");
    ops[0] = -5;
    SA_OK(dyn_iheap_update_many(&e, oid, ops, 1, DYN_IHEAP_DECREASE) == 1, "decrease");
    SA_OK(dyn_iheap_equal(&q, &e) == 0, "differs after decrease");
    SA_OK(dyn_iheap_peek(&e, &i, &pr) == 1 && i == UINT32_MAX && pr == -5, "peek after decrease");
    SA_OK(dyn_iheap_delete_many(&e, oid, 2) == 1 && e.n == 999, "delete_many counts present ids");
    n = dyn_iheap_pop_until(&q, 100.0, UINT32_MAX, &buf);
    ok_all = n > 0;
    for (i = 0; i < (uint32_t)n && ok_all; i++) {
        uint32_t k = (UINT32_MAX - buf[i]) / 3;
        if (ps[k] > 100.0)
            ok_all = 0;
    }
    SA_OK(ok_all && q.n == 1000 - (uint32_t)n, "pop_until returns only ids within the limit");
    if (q.n)
        SA_OK(dyn_iheap_peek(&q, &i, &pr) == 1 && pr > 100.0, "pop_until stops at the limit");
    sa_free(buf);
    got = dyn_iheap_pop_many(&q, 5, oid, ops);
    SA_OK(got == 5 && ops[0] <= ops[4], "pop_many ascending");
    SA_OK(dyn_iheap_drain_typed(&q, &ti, &tp) > 0, "drain_typed");
    SA_OK(q.n == 0, "drained");
    dyn_iheap_free(&q);
    dyn_iheap_free(&e);
    {
        uint32_t r, j, brute, okc = 1;
        long before;
        for (r = 0; r < 300 && okc; r++) {
            double lim = (double)(sa_rand() % 320) - 10.0;
            int mx = (int)(r & 1);
            dyn_iheap_init(&q, mx);
            for (i = 0; i < 1000; i++) {
                ids[i] = i;
                ps[i] = (double)(sa_rand() % 300);
            }
            dyn_iheap_load(&q, ids, ps, 1000);
            for (j = 0, brute = 0; j < q.n; j++)
                brute += mx ? q.h[j].p >= lim : q.h[j].p <= lim;
            before = sa_live_bytes;
            sa_peak_bytes = sa_live_bytes;
            n = dyn_iheap_pop_until(&q, lim, UINT32_MAX, &buf);
            if (n != (int64_t)brute || sa_peak_bytes - before > (long)(4 * brute) + 64)
                okc = 0;
            sa_free(buf);
            dyn_iheap_free(&q);
        }
        SA_OK(okc, "pop_until pops exactly the in-limit subtree and allocates only its size");
        dyn_iheap_init(&q, 0);
        dyn_iheap_load(&q, ids, ps, 1000);
        SA_OK(dyn_iheap_pop_until(&q, 1e9, 0, &buf) == 0 && q.n == 1000, "pop_until max 0 pops nothing");
        dyn_iheap_free(&q);
    }
    sa_oom_sweep("iheap load/clone/pop_until", oom_ih);
    if (argc > 1 && !strcmp(argv[1], "load")) {
        size_t s;
        for (s = 0; s < sizeof(sa_sizes) / sizeof(sa_sizes[0]); s++) {
            uint32_t n1 = sa_sizes[s], k;
            double t0, t1;
            uint32_t* bi = (uint32_t*)malloc(sizeof(uint32_t) * n1);
            if (!bi)
                abort();
            double* bp = (double*)malloc(sizeof(double) * n1);
            if (!bp)
                abort();
            for (k = 0; k < n1; k++) {
                bi[k] = k * 2654435761u;
                bp[k] = (double)(sa_rand() % 1000000);
            }
            dyn_iheap_init(&q, 0);
            sa_peak_bytes = sa_live_bytes;
            t0 = sa_now_ns();
            dyn_iheap_load(&q, bi, bp, n1);
            t1 = sa_now_ns();
            sa_load_row("iheap.load", n1, t1 - t0, n1, dyn_iheap_bytes(&q));
            for (k = 0; k < n1; k++)
                bp[k] = (double)(sa_rand() % 1000000);
            t0 = sa_now_ns();
            dyn_iheap_update_many(&q, bi, bp, n1, DYN_IHEAP_UPDATE);
            t1 = sa_now_ns();
            sa_load_row("iheap.update", n1, t1 - t0, n1, dyn_iheap_bytes(&q));
            t0 = sa_now_ns();
            got = dyn_iheap_pop_many(&q, n1, bi, bp);
            t1 = sa_now_ns();
            sa_load_row("iheap.popmany", n1, t1 - t0, got, dyn_iheap_bytes(&q));
            dyn_iheap_free(&q);
            free(bi);
            free(bp);
            SA_OK(sa_live_allocs == 0, "load: no growth");
        }
    }
    return sa_finish("ds-standalone iheap");
}
