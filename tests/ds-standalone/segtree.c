#include <math.h>
#include "sa.h"
#include "ds-segment-tree.h"

static int oom_st(void)
{
    double v[100] = { 0 };
    dyn_segtree_t s, c;
    int rc = 0;
    if (dyn_segtree_from(&s, v, 100, DYN_SEG_MIN))
        return -1;
    if (dyn_segtree_clone(&c, &s))
        rc = -1;
    else
        dyn_segtree_free(&c);
    dyn_segtree_free(&s);
    return rc;
}

static double fold(int op, double a, double b)
{
    if (op == DYN_SEG_SUM)
        return a + b;
    if (a != a || b != b)
        return a + b;
    if (a == b)
        return (op == DYN_SEG_MIN) == (signbit(a) != 0) ? a : b;
    return (a < b) == (op == DYN_SEG_MIN) ? a : b;
}

static int same(double a, double b)
{
    return (a != a && b != b) || (a == b && !signbit(a) == !signbit(b));
}

static double pick(int op)
{
    unsigned r = (unsigned)(sa_rand() % 40);
    if (op != DYN_SEG_SUM && r == 0)
        return NAN;
    if (op != DYN_SEG_SUM && r == 1)
        return -0.0;
    return (double)((int)(sa_rand() % 21) - 10);
}

static void model(int op, uint32_t n)
{
    double v[200], d[256], out[32];
    uint32_t idx[256], hi[32], i, j, round;
    dyn_segtree_t s, c;
    for (i = 0; i < n; i++)
        v[i] = pick(op);
    SA_OK(dyn_segtree_from(&s, v, n, op) == 0, "from");
    for (round = 0; round < 40; round++) {
        uint32_t k = (uint32_t)(sa_rand() % (round & 1 ? 256 : 4));
        for (i = 0; i < k; i++) {
            idx[i] = (uint32_t)(sa_rand() % n);
            d[i] = pick(op);
        }
        dyn_segtree_set_many(&s, idx, d, k);
        for (i = 0; i < k; i++)
            v[idx[i]] = d[i];
        for (i = 0; i < 32; i++) {
            idx[i] = (uint32_t)(sa_rand() % n);
            hi[i] = idx[i] + (uint32_t)(sa_rand() % (n - idx[i]));
        }
        dyn_segtree_query_many(&s, idx, hi, 32, out);
        for (i = 0; i < 32; i++) {
            double a = dyn_segtree_identity(op);
            for (j = idx[i]; j <= hi[i]; j++)
                a = fold(op, a, v[j]);
            SA_OK(same(out[i], a), "query_many");
        }
        for (i = 0; i < n; i++)
            SA_OK(same(dyn_segtree_get(&s, i), v[i]), "get");
    }
    SA_OK(dyn_segtree_clone(&c, &s) == 0 && dyn_segtree_equal(&s, &c), "clone");
    dyn_segtree_set(&c, 0, v[0] == 99 ? 98 : 99);
    SA_OK(!dyn_segtree_equal(&s, &c), "differs");
    dyn_segtree_clear(&c);
    SA_OK(same(dyn_segtree_query(&c, 0, n - 1), dyn_segtree_identity(op)), "clear");
    SA_OK(dyn_segtree_bytes(&s) == (size_t)n * 16, "bytes");
    dyn_segtree_free(&c);
    dyn_segtree_free(&s);
}

static void copy_and_clear(void)
{
    static const uint32_t ns[] = { 1, 255, 256, 257, 600 };
    size_t a;
    for (a = 0; a < sizeof(ns) / sizeof(ns[0]); a++) {
        uint32_t n = ns[a], i, start, got;
        double v[600], out[601];
        float fo[601];
        dyn_segtree_t s;
        for (i = 0; i < n; i++)
            v[i] = (double)(i * 7 % 1009) + 1;
        SA_OK(dyn_segtree_from(&s, v, n, DYN_SEG_SUM) == 0, "from");
        for (start = 0; start < n; start += 97) {
            dyn_tview_t t = { (uint8_t*)out, n - start, DYN_ELEM_F64 };
            dyn_tview_t f = { (uint8_t*)fo, n - start, DYN_ELEM_F32 };
            out[n - start] = -7;
            fo[n - start] = -7;
            got = dyn_segtree_copy_into(&s, start, &t);
            SA_OK(got == n - start && dyn_segtree_copy_into(&s, start, &f) == got, "copy_into count");
            for (i = 0; i < got; i++)
                SA_OK(out[i] == v[start + i] && fo[i] == (float)v[start + i], "copy_into value");
            SA_OK(out[got] == -7 && fo[got] == -7, "copy_into guard");
        }
        dyn_segtree_clear(&s);
        {
            dyn_tview_t t = { (uint8_t*)out, n, DYN_ELEM_F64 };
            dyn_segtree_copy_into(&s, 0, &t);
            for (i = 0; i < n; i++)
                SA_OK(out[i] == 0, "clear empties every element");
        }
        SA_OK(dyn_segtree_query(&s, 0, n - 1) == 0, "cleared root");
        dyn_segtree_free(&s);
    }
}

int main(int argc, char** argv)
{
    static const uint32_t ns[] = { 1, 2, 5, 63, 200 };
    size_t a;
    int op;
    sa_hook();
    copy_and_clear();
    for (op = DYN_SEG_SUM; op <= DYN_SEG_MAX; op++)
        for (a = 0; a < sizeof(ns) / sizeof(ns[0]); a++)
            model(op, ns[a]);
    sa_oom_sweep("segtree", oom_st);
    if (argc > 1 && !strcmp(argv[1], "load")) {
        size_t s;
        for (s = 0; s < sizeof(sa_sizes) / sizeof(sa_sizes[0]); s++) {
            for (op = DYN_SEG_SUM; op <= DYN_SEG_MIN; op++) {
                uint32_t n = sa_sizes[s], i, rep, reps = (1u << 22) / n + 1;
                uint32_t* x = (uint32_t*)malloc(sizeof(uint32_t) * n);
                uint32_t* y = (uint32_t*)malloc(sizeof(uint32_t) * n);
                double* v = (double*)malloc(sizeof(double) * n);
                double* o = (double*)malloc(sizeof(double) * n);
                double t, tfrom = 0, tset = 0, tbulk = 0, tq = 0;
                size_t bytes = 0;
                dyn_segtree_t st;
                for (i = 0; i < n; i++) {
                    x[i] = (uint32_t)(sa_rand() % n);
                    y[i] = x[i] + (uint32_t)(sa_rand() % (n - x[i]));
                    v[i] = (double)(sa_rand() % 100);
                }
                sa_peak_bytes = sa_live_bytes;
                for (rep = 0; rep < reps; rep++) {
                    t = sa_now_ns(); dyn_segtree_from(&st, v, n, op); tfrom += sa_now_ns() - t;
                    t = sa_now_ns(); for (i = 0; i < n; i += 64) dyn_segtree_set_many(&st, x + i, v + i, 1); tset += sa_now_ns() - t;
                    t = sa_now_ns(); dyn_segtree_set_many(&st, x, v, n); tbulk += sa_now_ns() - t;
                    t = sa_now_ns(); dyn_segtree_query_many(&st, x, y, n, o); tq += sa_now_ns() - t;
                    bytes = dyn_segtree_bytes(&st);
                    dyn_segtree_free(&st);
                }
                printf("  op=%s\n", op ? "min" : "sum");
                sa_load_row(op ? "min.from" : "sum.from", n, tfrom, (uint64_t)reps * n, bytes);
                sa_load_row(op ? "min.set1" : "sum.set1", n, tset, (uint64_t)reps * ((n + 63) / 64), bytes);
                sa_load_row(op ? "min.setmany" : "sum.setmany", n, tbulk, (uint64_t)reps * n, bytes);
                sa_load_row(op ? "min.query" : "sum.query", n, tq, (uint64_t)reps * n, bytes);
                free(x);
                free(y);
                free(v);
                free(o);
                SA_OK(sa_live_allocs == 0, "load: no growth");
            }
        }
    }
    return sa_finish("ds-standalone segtree");
}
