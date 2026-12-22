#include "sa_buf.h"
#include "ds-bitset.h"

#define NB 200000u
static uint8_t m[NB];
static uint32_t idx[1 << 17];

static uint32_t rbit(void)
{
    uint64_t r = sa_rand();
    return (r >> 8) % 4 == 0 ? (uint32_t)(r >> 20) % 300 : (uint32_t)(r >> 20) % NB;
}

static void check_model(const dyn_bitset_t* b, const char* what)
{
    uint32_t i, bad = 0, cnt = 0;
    for (i = 0; i < NB; i++) {
        cnt += m[i];
        bad += dyn_bitset_get(b, i) != m[i];
    }
    SA_OK(!bad && dyn_bitset_count(b) == cnt && dyn_bitset_used_words(b) <= (NB + 63) / 64, what);
    {
        int64_t nx = dyn_bitset_next_set(b, 0), pv = dyn_bitset_prev_set(b, UINT32_MAX);
        for (i = 0; i < NB; i++)
            if (m[i]) {
                bad += nx != (int64_t)i;
                nx = dyn_bitset_next_set(b, i + 1);
            }
        bad += nx != -1;
        for (i = NB; i-- > 0;)
            if (m[i]) {
                bad += pv != (int64_t)i;
                pv = i ? dyn_bitset_prev_set(b, i - 1) : -1;
            }
        bad += pv != -1;
        SA_OK(!bad, "next_set/prev_set walk the model");
    }
}

static void model(void)
{
    dyn_bitset_t b, o, c, d;
    uint32_t round, i;
    sa_buf buf = { 0 };
    dyn_bitset_init(&b);
    memset(m, 0, sizeof(m));
    for (round = 0; round < 200; round++) {
        uint32_t op = (uint32_t)(sa_rand() % 8), k = (uint32_t)(sa_rand() % 5000) + 1;
        if (op == 0) {
            int64_t want = 0, got;
            uint32_t run = sa_rand() % 3 ? 0 : (uint32_t)(sa_rand() % 70000), base = rbit();
            for (i = 0; i < k; i++)
                idx[i] = rbit();
            for (i = 0; i < run; i++)
                idx[k + i] = (base + i) % NB;
            k += run;
            for (i = 0; i < k; i++)
                if (!m[idx[i]])
                    want++, m[idx[i]] = 1;
            got = dyn_bitset_set_many(&b, idx, k);
            SA_OK(got == want, "set_many count");
        } else if (op == 1) {
            uint32_t want = 0;
            for (i = 0; i < k; i++) {
                idx[i] = sa_rand() % 16 ? rbit() : 0xFFFFFFFFu - (uint32_t)(sa_rand() % 3);
                if (idx[i] < NB && m[idx[i]])
                    want++, m[idx[i]] = 0;
            }
            SA_OK(dyn_bitset_clear_many(&b, idx, k) == want, "clear_many count");
        } else if (op == 2) {
            uint8_t out[5000];
            for (i = 0; i < k; i++)
                idx[i] = sa_rand() % 16 ? rbit() : 0xFFFFFFFFu;
            dyn_bitset_get_many(&b, idx, k, out);
            for (i = 0; i < k; i++)
                SA_OK(out[i] == (idx[i] < NB && m[idx[i]]), "get_many");
        } else if (op == 3) {
            int bop = (int)(sa_rand() % 3);
            dyn_bitset_init(&o);
            for (i = 0; i < k; i++) {
                uint32_t x = rbit() / (1 + (uint32_t)(sa_rand() % 4));
                dyn_bitset_set(&o, x);
            }
            SA_OK(dyn_bitset_combine(&b, &o, bop) == 0, "combine");
            for (i = 0; i < NB; i++) {
                uint8_t y = (uint8_t)dyn_bitset_get(&o, i);
                m[i] = bop == DYN_BITSET_AND ? m[i] & y : bop == DYN_BITSET_OR ? m[i] | y : m[i] ^ y;
            }
            dyn_bitset_free(&o);
        } else if (op == 4) {
            uint64_t n = dyn_bitset_count(&b), start = sa_rand() % (n + 2);
            uint32_t got = dyn_bitset_fill(&b, start, idx, 7000), j = 0;
            uint64_t want = n > start ? (n - start < 7000 ? n - start : 7000) : 0;
            double dv[301];
            int8_t sv[301];
            dyn_tview_t t = { (uint8_t*)dv, 300, DYN_ELEM_F64 }, ts = { (uint8_t*)sv, 300, DYN_ELEM_I8 };
            uint32_t w;
            for (i = 0; i < NB && j < got; i++) {
                if (!m[i])
                    continue;
                if (start) {
                    start--;
                    continue;
                }
                SA_OK(idx[j++] == i, "fill value");
            }
            SA_OK(j == got && got == want, "fill count");
            start = n ? sa_rand() % (n + 1) : 0;
            w = (uint32_t)(n - start < 300 ? n - start : 300);
            dv[300] = -7;
            sv[300] = 9;
            SA_OK(dyn_bitset_copy_into(&b, start, &t) == w && dyn_bitset_copy_into(&b, start, &ts) == w && dv[300] == -7 && sv[300] == 9, "copy_into count/guard");
            dyn_bitset_fill(&b, start, idx, w);
            for (i = 0; i < w; i++)
                SA_OK(dv[i] == idx[i] && sv[i] == (int8_t)idx[i], "copy_into value");
        } else if (op == 5) {
            SA_OK(dyn_bitset_clone(&c, &b) == 0 && dyn_bitset_equal(&c, &b) && dyn_bitset_equal(&b, &c), "clone equal");
            SA_OK(dyn_bitset_reserve(&c, 9000) == 0 && dyn_bitset_equal(&c, &b), "capacity does not change equality");
            dyn_bitset_shrink(&c);
            SA_OK(c.nwords == dyn_bitset_used_words(&b) && dyn_bitset_equal(&c, &b), "shrink to the last word");
            if (dyn_bitset_count(&b)) {
                uint32_t x = idx[0] = (uint32_t)dyn_bitset_next_set(&b, rbit() % 300);
                dyn_bitset_clear(&c, x);
                SA_OK(!dyn_bitset_equal(&c, &b), "one bit differs");
            }
            dyn_bitset_free(&c);
        } else if (op == 6) {
            dyn_ds_sink s = sa_sink_mk(&buf);
            dyn_ds_source src;
            buf.n = 0;
            SA_OK(dyn_bitset_encode(&b, &s) == 0, "encode");
            src = sa_src_mk(&buf);
            dyn_bitset_init(&d);
            SA_OK(dyn_bitset_decode(&d, &src, DYN_BITSET_MAX_WORDS) == 0 && buf.r == buf.n && dyn_bitset_equal(&d, &b), "decode round trip");
            dyn_bitset_free(&d);
            if (buf.n > 12) {
                size_t at = 12 + sa_rand() % (buf.n - 12);
                buf.p[at] ^= (uint8_t)(1 + sa_rand() % 255);
                src = sa_src_mk(&buf);
                dyn_bitset_init(&d);
                if (dyn_bitset_decode(&d, &src, DYN_BITSET_MAX_WORDS) == 0)
                    SA_OK(dyn_bitset_used_words(&d) <= dyn_bitset_used_words(&b) + 1024, "a mutated record stays inside its declared size");
                dyn_bitset_free(&d);
                buf.n = at;
                src = sa_src_mk(&buf);
                dyn_bitset_init(&d);
                SA_OK(dyn_bitset_decode(&d, &src, DYN_BITSET_MAX_WORDS) < 0, "a truncated record fails");
                dyn_bitset_free(&d);
            }
        } else {
            if (sa_rand() % 4 == 0) {
                dyn_bitset_reset(&b);
                memset(m, 0, sizeof(m));
            }
        }
        check_model(&b, "model after op");
    }
    {
        uint32_t big[2] = { 5, DYN_BITSET_MAX_BITS };
        dyn_bitset_t e;
        dyn_ds_sink s;
        dyn_ds_source src;
        dyn_bitset_init(&e);
        SA_OK(dyn_bitset_set_many(&e, big, 2) == -2 && e.nwords == 0, "an index past the max changes nothing");
        SA_OK(dyn_bitset_reserve(&e, DYN_BITSET_MAX_WORDS) < 0, "reserve past the max fails");
        SA_OK(dyn_bitset_reserve(&e, 70000) == 0 && dyn_bitset_used_words(&e) == 0, "capacity only");
        buf.n = 0;
        s = sa_sink_mk(&buf);
        SA_OK(dyn_bitset_encode(&e, &s) == 0 && buf.n == 12, "an empty set with capacity writes the 12 byte header only");
        dyn_bitset_set(&e, 3000000);
        buf.n = 0;
        dyn_bitset_encode(&e, &s);
        src = sa_src_mk(&buf);
        dyn_bitset_init(&d);
        SA_OK(dyn_bitset_decode(&d, &src, 3000000 / 64) < 0, "a record past max_words fails");
        dyn_bitset_free(&d);
        src = sa_src_mk(&buf);
        dyn_bitset_init(&d);
        SA_OK(dyn_bitset_decode(&d, &src, 3000000 / 64 + 1) == 0 && dyn_bitset_equal(&d, &e), "a record at max_words decodes");
        dyn_bitset_free(&d);
        src = sa_src_mk(&buf);
        ((sa_buf*)src.ud)->budget = 100;
        dyn_bitset_init(&d);
        SA_OK(dyn_bitset_decode(&d, &src, DYN_BITSET_MAX_WORDS) < 0 && d.nwords == 0, "the budget is charged before any allocation");
        dyn_bitset_free(&d);
        dyn_bitset_free(&e);
    }
    dyn_bitset_free(&b);
    free(buf.p);
}

static int g_op;

static int oom_op(void)
{
    dyn_bitset_t a, o, c;
    long k = sa_fail_at;
    int64_t rc = 0;
    uint32_t i, v[64];
    sa_buf buf = { 0 };
    dyn_ds_sink sk = sa_sink_mk(&buf);
    dyn_ds_source src;
    sa_fail_at = 0;
    dyn_bitset_init(&a);
    dyn_bitset_init(&o);
    for (i = 0; i < 2000; i += 3)
        dyn_bitset_set(&a, i * 5);
    dyn_bitset_set(&o, 90000);
    dyn_bitset_clone(&c, &a);
    dyn_bitset_encode(&a, &sk);
    sa_alloc_calls = 0;
    sa_fail_at = k;
    switch (g_op) {
    case 0:
        for (i = 0; i < 64; i++)
            v[i] = i * 4099;
        rc = dyn_bitset_set_many(&a, v, 64);
        break;
    case 1:
        rc = dyn_bitset_combine(&a, &o, DYN_BITSET_OR);
        break;
    case 2:
        dyn_bitset_free(&o);
        rc = dyn_bitset_clone(&o, &a);
        break;
    case 3:
        dyn_bitset_shrink(&a);
        break;
    default:
        dyn_bitset_free(&o);
        src = sa_src_mk(&buf);
        rc = dyn_bitset_decode(&o, &src, DYN_BITSET_MAX_WORDS);
        if (rc == 0)
            SA_OK(dyn_bitset_equal(&o, &a), "decode under oom pressure");
        rc = rc == -2 ? -1 : rc;
        break;
    }
    sa_fail_at = 0;
    if (rc < 0)
        SA_OK(dyn_bitset_equal(&a, &c), "a failed op leaves the set unchanged");
    dyn_bitset_free(&a);
    dyn_bitset_free(&o);
    dyn_bitset_free(&c);
    free(buf.p);
    return rc < 0 ? -1 : 0;
}

static void oom_all(const char* name, int (*fn)(void))
{
    long total, k, failed = 0;
    sa_fail_at = 0;
    fn();
    total = sa_alloc_calls;
    for (k = 1; k <= total; k++) {
        long live = sa_live_allocs;
        sa_fail_at = k;
        failed += fn() < 0;
        sa_fail_at = 0;
        SA_OK(sa_live_allocs == live, "oom: allocations leaked");
    }
    printf("  oom %s: %ld allocation points, %ld failed cleanly\n", name, total, failed);
}

int main(int argc, char** argv)
{
    static const char* names[] = { "set_many", "combine", "clone", "shrink", "decode" };
    sa_hook();
    model();
    for (g_op = 0; g_op < 5; g_op++)
        oom_all(names[g_op], oom_op);
    if (argc > 1 && !strcmp(argv[1], "load")) {
        size_t s;
        for (s = 0; s < sizeof(sa_sizes) / sizeof(sa_sizes[0]); s++) {
            uint32_t n = sa_sizes[s], i, rep, reps = (1u << 22) / n + 1;
            uint32_t* x = (uint32_t*)malloc(sizeof(uint32_t) * n);
            if (!x)
                abort();
            uint32_t* y = (uint32_t*)malloc(sizeof(uint32_t) * n);
            uint8_t* h = (uint8_t*)malloc(n);
            double ts = 0, tg = 0, tf = 0, tc = 0, tcl = 0, t;
            size_t bytes = 0;
            for (i = 0; i < n; i++)
                x[i] = (uint32_t)(sa_rand() % (4ull * n));
            sa_peak_bytes = sa_live_bytes;
            for (rep = 0; rep < reps; rep++) {
                dyn_bitset_t b, d;
                sa_buf buf = { 0 };
                dyn_ds_sink sk = sa_sink_mk(&buf);
                dyn_ds_source src;
                dyn_bitset_init(&b);
                dyn_bitset_init(&d);
                t = sa_now_ns(); dyn_bitset_set_many(&b, x, n); ts += sa_now_ns() - t;
                t = sa_now_ns(); dyn_bitset_get_many(&b, x, n, h); tg += sa_now_ns() - t;
                t = sa_now_ns(); dyn_bitset_fill(&b, 0, y, n); tf += sa_now_ns() - t;
                t = sa_now_ns(); dyn_bitset_encode(&b, &sk); src = sa_src_mk(&buf); dyn_bitset_decode(&d, &src, DYN_BITSET_MAX_WORDS); tc += sa_now_ns() - t;
                dyn_bitset_free(&d);
                t = sa_now_ns(); dyn_bitset_clone(&d, &b); dyn_bitset_equal(&d, &b); tcl += sa_now_ns() - t;
                bytes = dyn_bitset_bytes(&b);
                dyn_bitset_free(&b);
                dyn_bitset_free(&d);
                free(buf.p);
            }
            sa_load_row("bs.setMany", n, ts, (uint64_t)reps * n, bytes);
            sa_load_row("bs.getMany", n, tg, (uint64_t)reps * n, bytes);
            sa_load_row("bs.fill", n, tf, (uint64_t)reps * n, bytes);
            sa_load_row("bs.ser+de", n, tc, (uint64_t)reps * n, bytes);
            sa_load_row("bs.clone+eq", n, tcl, (uint64_t)reps * n, bytes);
            SA_OK(sa_live_allocs == 0, "load: no growth");
            free(x);
            free(y);
            free(h);
        }
    }
    return sa_finish("ds-standalone bitset");
}
