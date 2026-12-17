#include "sa.h"
#include "ds-union-find.h"

static int oom_uf(void)
{
    dyn_uf_t u, c;
    uint32_t order[200], off[201], i;
    int rc = 0;
    if (dyn_uf_init(&u, 200))
        return -1;
    for (i = 0; i < 199; i += 3)
        dyn_uf_union(&u, i, i + 1);
    if (!dyn_uf_set_size(&u, 0))
        rc = -1;
    if (dyn_uf_components(&u, order, off))
        rc = -1;
    if (dyn_uf_clone(&c, &u))
        rc = -1;
    else
        dyn_uf_free(&c);
    dyn_uf_free(&u);
    return rc;
}

static void model(void)
{
    uint32_t label[300], xs[64], ys[64], out[64], i, j, round, n = 300, sets = 300;
    uint8_t con[64];
    dyn_uf_t u, c;
    SA_OK(dyn_uf_init(&u, n) == 0, "init");
    for (i = 0; i < n; i++)
        label[i] = i;
    for (round = 0; round < 40; round++) {
        uint32_t k = (uint32_t)(sa_rand() % 64), before = sets;
        for (i = 0; i < k; i++) {
            xs[i] = (uint32_t)(sa_rand() % n);
            ys[i] = (uint32_t)(sa_rand() % n);
        }
        if (round % 2 == 0) {
            uint32_t got = dyn_uf_union_many(&u, xs, ys, k);
            for (i = 0; i < k; i++) {
                uint32_t a = label[xs[i]], b = label[ys[i]];
                if (a == b)
                    continue;
                for (j = 0; j < n; j++)
                    if (label[j] == b)
                        label[j] = a;
                sets--;
            }
            SA_OK(got == before - sets && u.sets == sets, "union_many count");
        }
        dyn_uf_connected_many(&u, xs, ys, k, con);
        dyn_uf_find_many(&u, xs, k, out);
        for (i = 0; i < k; i++) {
            uint32_t members = 0;
            SA_OK(con[i] == (label[xs[i]] == label[ys[i]]), "connected_many");
            SA_OK(label[out[i]] == label[xs[i]], "find_many");
            for (j = 0; j < n; j++)
                members += label[j] == label[xs[i]];
            SA_OK(dyn_uf_set_size(&u, xs[i]) == members, "set_size");
        }
    }
    SA_OK(dyn_uf_clone(&c, &u) == 0 && dyn_uf_equal(&u, &c) && dyn_uf_equal(&c, &u), "clone equal");
    dyn_uf_labels(&u, 0, 64, out);
    for (i = 0; i < 64; i++)
        SA_OK(out[i] == dyn_uf_find(&u, i), "labels");
    SA_OK(dyn_uf_bytes(&u) == (size_t)n * 9, "bytes with size cache");
    dyn_uf_shrink(&u);
    SA_OK(dyn_uf_bytes(&u) == (size_t)n * 5, "bytes after shrink");
    j = 0;
    (void)dyn_uf_validate(&u, &j);
    SA_OK(j == sets, "validate counts the roots");
    dyn_uf_clear(&u);
    SA_OK(u.sets == n && dyn_uf_find(&u, 7) == 7 && !dyn_uf_equal(&u, &c), "clear");
    dyn_uf_free(&c);
    dyn_uf_free(&u);
}

typedef struct {
    uint64_t v[1400];
    size_t n, r;
} ser_t;

static int ser_put8(void* ud, uint8_t b)
{
    ser_t* s = (ser_t*)ud;
    s->v[s->n++] = b;
    return 0;
}

static int ser_putvar(void* ud, uint64_t x)
{
    ser_t* s = (ser_t*)ud;
    s->v[s->n++] = x;
    return 0;
}

static int ser_get8(void* ud, uint8_t* out)
{
    ser_t* s = (ser_t*)ud;
    if (s->r >= s->n)
        return -1;
    *out = (uint8_t)s->v[s->r++];
    return 0;
}

static int ser_get32(void* ud, uint32_t* out)
{
    ser_t* s = (ser_t*)ud;
    if (s->r >= s->n)
        return -1;
    *out = (uint32_t)s->v[s->r++];
    return 0;
}

static int ser_getvar(void* ud, uint64_t* out)
{
    ser_t* s = (ser_t*)ud;
    if (s->r >= s->n)
        return -1;
    *out = s->v[s->r++];
    return 0;
}

static void serial_and_copy(void)
{
    static const uint32_t ns[] = { 1, 255, 256, 257, 600 };
    static ser_t s;
    dyn_uf_sink sink = { &s, ser_put8, ser_putvar };
    dyn_uf_source src = { &s, ser_get8, ser_get32, ser_getvar };
    size_t a;
    for (a = 0; a < sizeof(ns) / sizeof(ns[0]); a++) {
        uint32_t n = ns[a], i, start, got;
        uint32_t ub[601];
        double db[601];
        dyn_uf_t u, d;
        SA_OK(dyn_uf_init(&u, n) == 0 && dyn_uf_init(&d, n) == 0, "init");
        for (i = 0; i + 1 < n; i += 3)
            dyn_uf_union(&u, i, i + 1);
        s.n = s.r = 0;
        SA_OK(dyn_uf_encode(&u, DYN_UF_REC_DELTA, &sink) == 0, "encode");
        SA_OK(dyn_uf_decode(&d, DYN_UF_REC_DELTA, u.sets, &src) == 0 && s.r == s.n, "decode");
        SA_OK(!memcmp(u.parent, d.parent, n * 4) && !memcmp(u.rank, d.rank, n) && u.sets == d.sets, "round trip");
        s.v[s.n - 2]++;
        s.r = 0;
        SA_OK(dyn_uf_decode(&d, DYN_UF_REC_DELTA, u.sets, &src) < 0, "run past n is rejected");
        for (start = 0; start < n; start += 97) {
            dyn_tview_t t = { (uint8_t*)ub, n - start, DYN_ELEM_U32 };
            dyn_tview_t f = { (uint8_t*)db, n - start, DYN_ELEM_F64 };
            ub[n - start] = 0xA5A5A5A5u;
            db[n - start] = -7;
            got = dyn_uf_copy_into(&u, start, &t);
            SA_OK(got == n - start && dyn_uf_copy_into(&u, start, &f) == got, "copy_into count");
            for (i = 0; i < got; i++) {
                uint32_t want = dyn_uf_find(&u, start + i);
                SA_OK(ub[i] == want && db[i] == want, "copy_into value");
            }
            SA_OK(ub[got] == 0xA5A5A5A5u && db[got] == -7, "copy_into guard");
        }
        dyn_uf_free(&u);
        dyn_uf_free(&d);
    }
}

int main(int argc, char** argv)
{
    sa_hook();
    serial_and_copy();
    model();
    sa_oom_sweep("uf", oom_uf);
    if (argc > 1 && !strcmp(argv[1], "load")) {
        size_t s;
        for (s = 0; s < sizeof(sa_sizes) / sizeof(sa_sizes[0]); s++) {
            uint32_t n = sa_sizes[s], i, rep, reps = (1u << 22) / n + 1;
            uint32_t* x = (uint32_t*)malloc(sizeof(uint32_t) * n);
            uint32_t* y = (uint32_t*)malloc(sizeof(uint32_t) * n);
            uint32_t* o = (uint32_t*)malloc(sizeof(uint32_t) * (n + 1));
            uint32_t* g = (uint32_t*)malloc(sizeof(uint32_t) * (n + 1));
            uint8_t* b = (uint8_t*)malloc(n);
            double t, tu = 0, tc = 0, tf = 0, tsz = 0, tcomp = 0, tcl = 0, tlab = 0;
            dyn_uf_t u, c;
            size_t bytes = 0;
            for (i = 0; i < n; i++) {
                x[i] = (uint32_t)(sa_rand() % n);
                y[i] = (uint32_t)(sa_rand() % n);
            }
            dyn_uf_init(&u, n);
            sa_peak_bytes = sa_live_bytes;
            for (rep = 0; rep < reps; rep++) {
                dyn_uf_clear(&u);
                t = sa_now_ns(); dyn_uf_union_many(&u, x, y, n / 2); tu += sa_now_ns() - t;
                t = sa_now_ns(); dyn_uf_connected_many(&u, x, y, n, b); tc += sa_now_ns() - t;
                t = sa_now_ns(); dyn_uf_find_many(&u, x, n, o); tf += sa_now_ns() - t;
                t = sa_now_ns(); dyn_uf_labels(&u, 0, n, o); tlab += sa_now_ns() - t;
                t = sa_now_ns(); dyn_uf_set_size(&u, 0); tsz += sa_now_ns() - t;
                bytes = dyn_uf_bytes(&u);
                t = sa_now_ns(); dyn_uf_components(&u, o, g); tcomp += sa_now_ns() - t;
                t = sa_now_ns(); dyn_uf_clone(&c, &u); dyn_uf_equal(&u, &c); tcl += sa_now_ns() - t;
                dyn_uf_free(&c);
            }
            sa_load_row("uf.union", n, tu, (uint64_t)reps * (n / 2), bytes);
            sa_load_row("uf.connected", n, tc, (uint64_t)reps * n, bytes);
            sa_load_row("uf.find", n, tf, (uint64_t)reps * n, bytes);
            sa_load_row("uf.labels", n, tlab, (uint64_t)reps * n, bytes);
            sa_load_row("uf.sizeinit", n, tsz, (uint64_t)reps * n, bytes);
            sa_load_row("uf.compon", n, tcomp, (uint64_t)reps * n, bytes);
            sa_load_row("uf.clone+eq", n, tcl, (uint64_t)reps * n, bytes);
            dyn_uf_free(&u);
            free(x);
            free(y);
            free(o);
            free(g);
            free(b);
            SA_OK(sa_live_allocs == 0, "load: no growth");
        }
    }
    return sa_finish("ds-standalone uf");
}
