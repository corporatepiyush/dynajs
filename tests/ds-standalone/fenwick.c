#include "sa.h"
#include "ds-fenwick.h"

static int oom_fw(void)
{
    double v[100] = { 0 };
    dyn_fenwick_t f, c;
    int rc = 0;
    if (dyn_fenwick_from(&f, v, 100))
        return -1;
    if (dyn_fenwick_clone(&c, &f))
        rc = -1;
    else
        dyn_fenwick_free(&c);
    dyn_fenwick_free(&f);
    return rc;
}

static void model(void)
{
    double v[257], d[32], out[32];
    uint32_t idx[32], hi[32], i, j, round, n = 257;
    dyn_fenwick_t f, g, c;
    for (i = 0; i < n; i++)
        v[i] = (double)(sa_rand() % 10);
    SA_OK(dyn_fenwick_from(&f, v, n) == 0, "from");
    SA_OK(dyn_fenwick_init(&g, n) == 0, "init");
    for (i = 0; i < n; i++)
        dyn_fenwick_add(&g, i, v[i]);
    SA_OK(memcmp(f.tree + 1, g.tree + 1, sizeof(double) * n) == 0, "from equals add loop");
    for (round = 0; round < 60; round++) {
        uint32_t k = (uint32_t)(sa_rand() % 32);
        double target, s = 0;
        uint32_t lb = 0, ub = 0;
        for (i = 0; i < k; i++) {
            idx[i] = (uint32_t)(sa_rand() % n);
            hi[i] = (uint32_t)(sa_rand() % n);
            d[i] = (double)(sa_rand() % 5);
        }
        dyn_fenwick_add_many(&f, idx, d, k);
        for (i = 0; i < k; i++)
            v[idx[i]] += d[i];
        dyn_fenwick_prefix_many(&f, idx, k, out);
        for (i = 0; i < k; i++) {
            double want = 0;
            for (j = 0; j <= idx[i]; j++)
                want += v[j];
            SA_OK(out[i] == want, "prefix_many");
        }
        dyn_fenwick_range_many(&f, idx, hi, k, out);
        for (i = 0; i < k; i++) {
            double want = 0;
            for (j = idx[i]; j <= hi[i]; j++)
                want += v[j];
            SA_OK(out[i] == want, "range_many");
        }
        target = (double)(sa_rand() % 3000);
        for (i = 0; i < n; i++) {
            s += v[i];
            if (s < target)
                lb = i + 1;
            if (s <= target)
                ub = i + 1;
        }
        SA_OK(dyn_fenwick_bound(&f, target, 0) == lb && dyn_fenwick_bound(&f, target, 1) == ub, "bound");
        i = (uint32_t)(sa_rand() % n);
        SA_OK(dyn_fenwick_get(&f, i) == v[i], "get");
    }
    SA_OK(dyn_fenwick_clone(&c, &f) == 0 && dyn_fenwick_equal(&f, &c), "clone");
    dyn_fenwick_add(&c, 0, 1);
    SA_OK(!dyn_fenwick_equal(&f, &c), "differs");
    dyn_fenwick_clear(&c);
    SA_OK(dyn_fenwick_prefix(&c, n - 1) == 0, "clear");
    SA_OK(dyn_fenwick_bytes(&f) >= sizeof(double) * n, "bytes");
    dyn_fenwick_free(&c);
    dyn_fenwick_free(&g);
    dyn_fenwick_free(&f);
}

static void copy_and_clear(void)
{
    static const uint32_t ns[] = { 1, 255, 256, 257, 600 };
    size_t a;
    for (a = 0; a < sizeof(ns) / sizeof(ns[0]); a++) {
        uint32_t n = ns[a], i, start, got;
        double v[600], out[601];
        float fo[601];
        dyn_fenwick_t s;
        for (i = 0; i < n; i++)
            v[i] = (double)(i * 7 % 1009) + 1;
        SA_OK(dyn_fenwick_from(&s, v, n) == 0, "from");
        for (start = 0; start < n; start += 97) {
            dyn_tview_t t = { (uint8_t*)out, n - start, DYN_ELEM_F64 };
            dyn_tview_t f = { (uint8_t*)fo, n - start, DYN_ELEM_F32 };
            out[n - start] = -7;
            fo[n - start] = -7;
            got = dyn_fenwick_copy_into(&s, start, &t);
            SA_OK(got == n - start && dyn_fenwick_copy_into(&s, start, &f) == got, "copy_into count");
            for (i = 0; i < got; i++)
                SA_OK(out[i] == v[start + i] && fo[i] == (float)v[start + i], "copy_into value");
            SA_OK(out[got] == -7 && fo[got] == -7, "copy_into guard");
        }
        dyn_fenwick_clear(&s);
        {
            dyn_tview_t t = { (uint8_t*)out, n, DYN_ELEM_F64 };
            dyn_fenwick_copy_into(&s, 0, &t);
            for (i = 0; i < n; i++)
                SA_OK(out[i] == 0, "clear empties every element");
        }
        for (i = 0; i <= n; i++) SA_OK(i == 0 || s.tree[i] == 0, "clear zeroes every node");
        dyn_fenwick_free(&s);
    }
}

int main(int argc, char** argv)
{
    sa_hook();
    copy_and_clear();
    model();
    sa_oom_sweep("fenwick", oom_fw);
    if (argc > 1 && !strcmp(argv[1], "load")) {
        size_t s;
        for (s = 0; s < sizeof(sa_sizes) / sizeof(sa_sizes[0]); s++) {
            uint32_t n = sa_sizes[s], i, rep, reps = (1u << 22) / n + 1;
            uint32_t* x = (uint32_t*)malloc(sizeof(uint32_t) * n);
            uint32_t* y = (uint32_t*)malloc(sizeof(uint32_t) * n);
            double* v = (double*)malloc(sizeof(double) * n);
            double* o = (double*)malloc(sizeof(double) * n);
            double t, tfrom = 0, tadd = 0, tpre = 0, trng = 0, tbnd = 0, tget = 0, sink = 0;
            size_t bytes = 0;
            dyn_fenwick_t f;
            for (i = 0; i < n; i++) {
                x[i] = (uint32_t)(sa_rand() % n);
                y[i] = x[i] + (uint32_t)(sa_rand() % (n - x[i]));
                v[i] = (double)(sa_rand() % 100);
            }
            sa_peak_bytes = sa_live_bytes;
            for (rep = 0; rep < reps; rep++) {
                t = sa_now_ns(); dyn_fenwick_from(&f, v, n); tfrom += sa_now_ns() - t;
                t = sa_now_ns(); dyn_fenwick_add_many(&f, x, v, n); tadd += sa_now_ns() - t;
                t = sa_now_ns(); dyn_fenwick_prefix_many(&f, x, n, o); tpre += sa_now_ns() - t;
                t = sa_now_ns(); dyn_fenwick_range_many(&f, x, y, n, o); trng += sa_now_ns() - t;
                t = sa_now_ns(); for (i = 0; i < n; i++) sink += dyn_fenwick_bound(&f, o[i], 0); tbnd += sa_now_ns() - t;
                t = sa_now_ns(); for (i = 0; i < n; i++) sink += dyn_fenwick_get(&f, i); tget += sa_now_ns() - t;
                bytes = dyn_fenwick_bytes(&f);
                dyn_fenwick_free(&f);
            }
            sa_load_row("fen.from", n, tfrom, (uint64_t)reps * n, bytes);
            sa_load_row("fen.add", n, tadd, (uint64_t)reps * n, bytes);
            sa_load_row("fen.prefix", n, tpre, (uint64_t)reps * n, bytes);
            sa_load_row("fen.range", n, trng, (uint64_t)reps * n, bytes);
            sa_load_row("fen.bound", n, tbnd, (uint64_t)reps * n, bytes);
            sa_load_row("fen.get", n, tget, (uint64_t)reps * n, bytes);
            SA_OK(sink == sink, "sink");
            free(x);
            free(y);
            free(v);
            free(o);
            SA_OK(sa_live_allocs == 0, "load: no growth");
        }
    }
    return sa_finish("ds-standalone fenwick");
}
