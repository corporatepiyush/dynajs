#include "sa_buf.h"
#include "ds-roaring-bitmap.h"

#define U (4u << 16)
static uint8_t m[U], m2[U];
static uint32_t vals[1 << 18];

static uint32_t mval(uint32_t i)
{
    return i;
}

static uint32_t mrandv(void)
{
    uint64_t r = sa_rand();
    uint32_t key = (uint32_t)(r % 4), lo;
    switch ((r >> 8) % 4) {
    case 0:
        lo = (uint32_t)(r >> 16) % 64;
        break;
    case 1:
        lo = 65472 + (uint32_t)(r >> 16) % 64;
        break;
    default:
        lo = (uint32_t)(r >> 16) & 0xFFFF;
    }
    return key << 16 | lo;
}

static void check_model(const dyn_roar_t* r, const uint8_t* mm, const char* what)
{
    uint64_t card = 0;
    uint32_t i, bad = 0;
    SA_OK(dyn_roar_validate(r), what);
    for (i = 0; i < U; i++) {
        card += mm[i];
        if (dyn_roar_has(r, mval(i)) != mm[i])
            bad++;
    }
    SA_OK(!bad && dyn_roar_card(r) == card, what);
    {
        uint32_t x = 0;
        int have = dyn_roar_next_ge(r, 0, &x);
        for (i = 0; i < U; i++)
            if (mm[i]) {
                bad += !have || x != i;
                have = dyn_roar_next_ge(r, i + 1, &x);
            }
        bad += have;
        have = dyn_roar_prev_le(r, UINT32_MAX, &x);
        for (i = U; i-- > 0;)
            if (mm[i]) {
                bad += !have || x != i;
                have = i ? dyn_roar_prev_le(r, i - 1, &x) : 0;
            }
        bad += have;
        SA_OK(!bad, "next_ge/prev_le walk the model");
        {
            dyn_roar_hint h = { UINT32_MAX, UINT32_MAX };
            have = dyn_roar_next_ge_hint(r, 0, &x, &h);
            for (i = 0; i < U; i++)
                if (mm[i]) {
                    bad += !have || x != i;
                    have = dyn_roar_next_ge_hint(r, i + 1, &x, &h);
                }
            bad += have;
            have = dyn_roar_prev_le_hint(r, UINT32_MAX, &x, &h);
            for (i = U; i-- > 0;)
                if (mm[i]) {
                    bad += !have || x != i;
                    have = i ? dyn_roar_prev_le_hint(r, i - 1, &x, &h) : 0;
                }
            bad += have;
            SA_OK(!bad, "hinted next_ge/prev_le walk the model");
        }
    }
}

static void build_model(dyn_roar_t* r, uint8_t* mm, uint32_t rounds)
{
    uint32_t i;
    for (i = 0; i < rounds; i++) {
        uint32_t v = mrandv(), k = v >> 16, lo = v & 0xFFFF, len = (uint32_t)(sa_rand() % 9000);
        if (sa_rand() % 3 == 0) {
            uint32_t j, e = lo + len > 65536 ? 65536 : lo + len;
            SA_OK(dyn_roar_range(r, (uint64_t)k << 16 | lo, ((uint64_t)k << 16) + e, 1) == 0, "range add");
            for (j = lo; j < e; j++)
                mm[k << 16 | j] = 1;
        } else {
            SA_OK(dyn_roar_add(r, k << 16 | lo) >= 0, "add");
            mm[v] = 1;
        }
    }
}

static void model(void)
{
    dyn_roar_t r = { 0 }, o = { 0 }, c = { 0 }, d = { 0 };
    uint32_t round, i;
    sa_buf buf = { 0 };
    memset(m, 0, sizeof(m));
    for (round = 0; round < 160; round++) {
        uint32_t op = (uint32_t)(sa_rand() % 9), k = (uint32_t)(sa_rand() % 3000) + 1;
        if (op == 0) {
            for (i = 0; i < k; i++) {
                uint32_t v = mrandv();
                int want = !m[v], got = dyn_roar_add(&r, v);
                SA_OK(got == want, "add returns newness");
                m[v] = 1;
            }
        } else if (op == 1 || op == 2) {
            int64_t want = 0, got;
            uint32_t run = sa_rand() % 2 ? (uint32_t)(sa_rand() % 70000) : 0, key = (uint32_t)(sa_rand() % 4), base = (uint32_t)(sa_rand() % 65536);
            for (i = 0; i < k; i++)
                vals[i] = mrandv();
            for (i = 0; i < run; i++)
                vals[k + i] = key << 16 | ((base + i) & 0xFFFF);
            k += run;
            for (i = 0; i < k; i++) {
                uint32_t v = vals[i];
                if (op == 1 && !m[v])
                    want++, m[v] = 1;
                if (op == 2 && m[v])
                    want++, m[v] = 0;
                vals[i] = mval(v);
            }
            got = op == 1 ? dyn_roar_add_many(&r, vals, k) : dyn_roar_remove_many(&r, vals, k);
            SA_OK(got == want, op == 1 ? "add_many count" : "remove_many count");
        } else if (op == 3) {
            uint32_t v = mrandv(), len = (uint32_t)(sa_rand() % 140000), add = (uint32_t)(sa_rand() & 1);
            uint64_t lo = mval(v), hi = lo + len > U ? U : lo + len;
            SA_OK(dyn_roar_range(&r, lo, hi, (int)add) == 0, "range");
            for (i = 0; i < U; i++)
                if (mval(i) >= lo && mval(i) < hi)
                    m[i] = (uint8_t)add;
        } else if (op == 4) {
            uint8_t out[3000];
            for (i = 0; i < k; i++)
                vals[i] = mval(mrandv());
            dyn_roar_has_many(&r, vals, k, out);
            for (i = 0; i < k; i++)
                SA_OK(out[i] == m[vals[i]], "has_many");
            vals[0] = 0xFFFFFFFFu;
            dyn_roar_has_many(&r, vals, 1, out);
            SA_OK(out[0] == 0, "has_many outside the model");
        } else if (op == 5) {
            int bop = (int)(sa_rand() % 4);
            uint64_t want = 0, card;
            memset(m2, 0, sizeof(m2));
            dyn_roar_clear(&o);
            build_model(&o, m2, (uint32_t)(sa_rand() % 40));
            for (i = 0; i < U; i++) {
                uint8_t x = bop == DYN_ROAR_AND ? m[i] & m2[i] : bop == DYN_ROAR_OR ? m[i] | m2[i] : bop == DYN_ROAR_XOR ? m[i] ^ m2[i] : m[i] & !m2[i];
                want += x;
                m2[i] = x;
            }
            card = dyn_roar_op_card(&r, &o, bop);
            SA_OK(card == want, "op_card");
            SA_OK(dyn_roar_op(&r, &o, bop) == 0, "op");
            memcpy(m, m2, sizeof(m));
        } else if (op == 6) {
            uint64_t n = dyn_roar_card(&r), start = n ? sa_rand() % (n + 2) : 0, rank;
            uint32_t got, j = 0, x;
            got = dyn_roar_fill_from(&r, start, vals, 5000);
            for (i = 0; i < U && j < got; i++) {
                if (!m[i])
                    continue;
                if (start) {
                    start--;
                    continue;
                }
                SA_OK(vals[j++] == mval(i), "fill_from value");
            }
            SA_OK(j == got, "fill_from count");
            if (n) {
                SA_OK(dyn_roar_select(&r, n - 1, &x) && dyn_roar_rank(&r, x) == n, "select/rank last");
                rank = dyn_roar_rank(&r, mval(U / 2));
                for (j = 0, i = 0; i <= U / 2; i++)
                    j += m[i];
                SA_OK(rank == j, "rank");
            }
        } else if (op == 7) {
            double dv[300];
            uint16_t hv[301];
            uint64_t n = dyn_roar_card(&r), start = n ? sa_rand() % (n + 1) : 0;
            uint32_t want = n - start < 300 ? (uint32_t)(n - start) : 300, got;
            dyn_tview_t t = { (uint8_t*)dv, 300, DYN_ELEM_F64 }, th = { (uint8_t*)hv, 300, DYN_ELEM_U16 };
            hv[300] = 0xA5A5;
            got = dyn_roar_copy_into(&r, start, &t);
            SA_OK(got == want && dyn_roar_copy_into(&r, start, &th) == want && hv[300] == 0xA5A5, "copy_into count/guard");
            dyn_roar_fill_from(&r, start, vals, want);
            for (i = 0; i < got; i++)
                SA_OK(dv[i] == (double)vals[i] && hv[i] == (uint16_t)vals[i], "copy_into value");
        } else {
            dyn_ds_sink s = sa_sink_mk(&buf);
            dyn_ds_source src;
            buf.n = 0;
            SA_OK(dyn_roar_clone(&c, &r) == 0 && dyn_roar_equal(&c, &r), "clone equal");
            dyn_roar_shrink(&c);
            SA_OK(dyn_roar_equal(&c, &r) && dyn_roar_bytes(&c) <= dyn_roar_bytes(&r), "shrink keeps values, not more bytes");
            SA_OK(dyn_roar_encode(&r, &s) == 0, "encode");
            src = sa_src_mk(&buf);
            SA_OK(dyn_roar_decode(&d, &src) == 0 && buf.r == buf.n && dyn_roar_equal(&d, &r), "decode round trip");
            if (buf.n > 4) {
                size_t at = 4 + sa_rand() % (buf.n - 4);
                dyn_roar_clear(&d);
                buf.p[at] ^= (uint8_t)(1 + sa_rand() % 255);
                src = sa_src_mk(&buf);
                if (dyn_roar_decode(&d, &src) == 0)
                    SA_OK(dyn_roar_validate(&d), "a mutated record decodes canonical or fails");
                buf.n = at;
                src = sa_src_mk(&buf);
                dyn_roar_clear(&d);
                SA_OK(dyn_roar_decode(&d, &src) < 0 && d.n == 0, "a truncated record fails and leaves r empty");
            }
            dyn_roar_clear(&c);
            dyn_roar_clear(&d);
            if (sa_rand() % 8 == 0) {
                dyn_roar_clear(&r);
                memset(m, 0, sizeof(m));
            }
        }
        check_model(&r, m, "model after op");
    }
    dyn_roar_clear(&r);
    dyn_roar_clear(&o);
    free(buf.p);
}

static int g_op;

static int oom_op(void)
{
    dyn_roar_t a = { 0 }, b = { 0 }, s = { 0 };
    const dyn_roar_t* many[2];
    long k = sa_fail_at;
    int64_t rc = 0;
    uint32_t i, v[5000];
    sa_buf buf = { 0 };
    dyn_ds_sink sk = sa_sink_mk(&buf);
    dyn_ds_source src;
    sa_fail_at = 0;
    for (i = 0; i < 300; i++)
        dyn_roar_add(&a, i * 7);
    for (i = 0; i < 5000; i++)
        dyn_roar_add(&a, (1u << 16) | (i * 13));
    dyn_roar_range(&a, 3u << 16, 4u << 16, 1);
    dyn_roar_range(&a, 5u << 16, (5u << 16) + 4097, 1);
    for (i = 0; i < 200; i++)
        dyn_roar_add(&b, (i * 11) | ((i % 3) << 17));
    dyn_roar_range(&b, (1u << 16) + 100, (1u << 16) + 9000, 1);
    dyn_roar_clone(&s, &a);
    dyn_roar_encode(&a, &sk);
    sa_alloc_calls = 0;
    sa_fail_at = k;
    switch (g_op) {
    case 0:
        rc = dyn_roar_op(&a, &b, DYN_ROAR_AND);
        break;
    case 1:
        rc = dyn_roar_op(&a, &b, DYN_ROAR_OR);
        break;
    case 2:
        rc = dyn_roar_op(&a, &b, DYN_ROAR_XOR);
        break;
    case 3:
        rc = dyn_roar_op(&a, &b, DYN_ROAR_ANDNOT);
        break;
    case 4:
        rc = dyn_roar_remove(&a, (5u << 16) + 7);
        break;
    case 5:
        rc = dyn_roar_remove(&a, (3u << 16) + 9);
        break;
    case 6:
        rc = dyn_roar_range(&a, 77, (5u << 16) + 3000, 1);
        break;
    case 7:
        rc = dyn_roar_range(&a, 50, (5u << 16) + 10, 0);
        break;
    case 8:
        for (i = 0; i < 5000; i++)
            v[i] = (uint32_t)(sa_rand() % (7u << 16));
        rc = dyn_roar_add_many(&a, v, 5000);
        break;
    case 9:
        for (i = 0; i < 5000; i++)
            v[i] = (uint32_t)(sa_rand() % (7u << 16));
        rc = dyn_roar_remove_many(&a, v, 5000);
        break;
    case 10:
        many[0] = &b;
        many[1] = &s;
        rc = dyn_roar_or_many(&a, many, 2);
        break;
    case 11:
        rc = dyn_roar_add(&a, (9u << 16) | 1);
        if (rc >= 0)
            rc = dyn_roar_add(&a, (1u << 16) | 1);
        break;
    case 12:
        dyn_roar_clear(&b);
        rc = dyn_roar_clone(&b, &a);
        break;
    default:
        dyn_roar_clear(&b);
        src = sa_src_mk(&buf);
        rc = dyn_roar_decode(&b, &src);
        if (rc == -2)
            rc = -1;
        if (rc == 0)
            SA_OK(dyn_roar_equal(&a, &b), "decode under oom pressure");
        else
            SA_OK(b.n == 0 && b.c == NULL, "failed decode leaves b empty");
        break;
    }
    sa_fail_at = 0;
    SA_OK(dyn_roar_validate(&a) && dyn_roar_validate(&b), "valid after the op");
    if (rc < 0)
        SA_OK(dyn_roar_equal(&a, &s), "a failed op leaves the bitmap unchanged");
    dyn_roar_clear(&a);
    dyn_roar_clear(&b);
    dyn_roar_clear(&s);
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
    static const char* names[] = { "and", "or", "xor", "andnot", "remove->arr", "remove full", "range add", "range remove", "add_many", "remove_many", "or_many", "add", "clone", "decode" };
    sa_hook();
    model();
    {
        dyn_roar_t x = { 0 }, y = { 0 };
        SA_OK(dyn_roar_range(&x, 0, 4000, 1) == 0 && dyn_roar_range(&y, 3999, 8000, 1) == 0, "arr and arr setup");
        SA_OK(dyn_roar_op(&x, &y, DYN_ROAR_AND) == 0 && x.n == 1 && x.c[0].card == 1, "arr and arr keeps one value");
        SA_OK(x.c[0].cap == x.c[0].card, "arr and arr result is shrunk to its card");
        dyn_roar_clear(&x);
        dyn_roar_clear(&y);
    }
    for (g_op = 0; g_op < 14; g_op++)
        oom_all(names[g_op], oom_op);
    if (argc > 1 && !strcmp(argv[1], "load")) {
        size_t s;
        for (s = 0; s < sizeof(sa_sizes) / sizeof(sa_sizes[0]); s++) {
            uint32_t n = sa_sizes[s], i, rep, reps = (1u << 22) / n + 1;
            uint32_t* x = (uint32_t*)malloc(sizeof(uint32_t) * n);
            uint32_t* y = (uint32_t*)malloc(sizeof(uint32_t) * n);
            uint8_t* h = (uint8_t*)malloc(n);
            double ta = 0, tad = 0, th = 0, tr = 0, tf = 0, tc = 0, tor = 0, t;
            size_t bytes = 0, dbytes = 0;
            for (i = 0; i < n; i++)
                x[i] = (uint32_t)sa_rand();
            sa_peak_bytes = sa_live_bytes;
            for (rep = 0; rep < reps; rep++) {
                dyn_roar_t r = { 0 }, d = { 0 }, o = { 0 };
                sa_buf buf = { 0 };
                dyn_ds_sink sk = sa_sink_mk(&buf);
                dyn_ds_source src;
                memcpy(y, x, sizeof(uint32_t) * n);
                t = sa_now_ns(); dyn_roar_add_many(&r, y, n); ta += sa_now_ns() - t;
                for (i = 0; i < n; i++)
                    y[i] = i;
                t = sa_now_ns(); dyn_roar_add_many(&d, y, n); tad += sa_now_ns() - t;
                t = sa_now_ns(); dyn_roar_has_many(&r, x, n, h); th += sa_now_ns() - t;
                t = sa_now_ns(); dyn_roar_fill_from(&r, 0, y, n); tf += sa_now_ns() - t;
                t = sa_now_ns(); dyn_roar_encode(&r, &sk); src = sa_src_mk(&buf); dyn_roar_decode(&o, &src); tc += sa_now_ns() - t;
                t = sa_now_ns(); dyn_roar_op(&o, &d, DYN_ROAR_OR); tor += sa_now_ns() - t;
                bytes = dyn_roar_bytes(&r);
                dbytes = dyn_roar_bytes(&d);
                memcpy(y, x, sizeof(uint32_t) * n);
                t = sa_now_ns(); dyn_roar_remove_many(&r, y, n); tr += sa_now_ns() - t;
                SA_OK(r.n == 0, "load: remove_many empties");
                dyn_roar_clear(&r);
                dyn_roar_clear(&d);
                dyn_roar_clear(&o);
                free(buf.p);
            }
            sa_load_row("roar.addMany", n, ta, (uint64_t)reps * n, bytes);
            sa_load_row("roar.addDense", n, tad, (uint64_t)reps * n, dbytes);
            sa_load_row("roar.hasMany", n, th, (uint64_t)reps * n, bytes);
            sa_load_row("roar.fill", n, tf, (uint64_t)reps * n, bytes);
            sa_load_row("roar.ser+de", n, tc, (uint64_t)reps * n, bytes);
            sa_load_row("roar.or", n, tor, (uint64_t)reps * n, bytes);
            sa_load_row("roar.rmMany", n, tr, (uint64_t)reps * n, bytes);
            SA_OK(sa_live_allocs == 0, "load: no growth");
            free(x);
            free(y);
            free(h);
        }
    }
    return sa_finish("ds-standalone roaring");
}
