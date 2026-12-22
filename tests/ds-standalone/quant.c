#include "sa_buf.h"
#include "ds-tdigest.h"
#include "ds-topk.h"
#include <math.h>

#define NX 50000u
static double xs[NX], ws[NX];
static double cw[NX];
static uint32_t ix[NX];

static double urand(void)
{
    return (double)(sa_rand() >> 11) / 9007199254740992.0;
}


static int cmp_ix(const void* a, const void* b)
{
    double x = xs[*(const uint32_t*)a], y = xs[*(const uint32_t*)b];
    return (x > y) - (x < y);
}

static double gen(int dist, uint32_t i)
{
    double u = urand();
    switch (dist) {
    case 0:
        return u;
    case 1:
        return exp(2 * sqrt(-2 * log(u > 1e-300 ? u : 1e-300)) * cos(6.283185307179586 * urand()));
    case 2:
        return floor(u * 10);
    default:
        return (double)i;
    }
}

static double rank_err(const double* wsum, uint32_t n, double total, double x, double q)
{
    uint32_t lo = 0, hi = n, a, b;
    double rlo, rhi;
    while (lo < hi) {
        uint32_t m = (lo + hi) / 2;
        if (xs[ix[m]] < x)
            lo = m + 1;
        else
            hi = m;
    }
    a = lo;
    hi = n;
    while (lo < hi) {
        uint32_t m = (lo + hi) / 2;
        if (xs[ix[m]] <= x)
            lo = m + 1;
        else
            hi = m;
    }
    b = lo;
    rlo = a ? wsum[a - 1] / total : 0;
    rhi = b ? wsum[b - 1] / total : 0;
    if (q < rlo)
        return rlo - q;
    if (q > rhi)
        return q - rhi;
    return 0;
}

static double td_accuracy(const char* name, dyn_tdigest_t* t, uint32_t n, int weighted, double scale)
{
    static const double qs[] = { 0.0001, 0.001, 0.01, 0.05, 0.1, 0.25, 0.5, 0.75, 0.9, 0.95, 0.99, 0.999, 0.9999 };
    uint32_t i;
    double total = 0, worst = 0;
    for (i = 0; i < n; i++)
        ix[i] = i;
    qsort(ix, n, sizeof(uint32_t), cmp_ix);
    for (i = 0; i < n; i++) {
        total += weighted ? ws[ix[i]] : scale;
        cw[i] = total;
    }
    for (i = 0; i < sizeof(qs) / sizeof(qs[0]); i++) {
        double q = qs[i], x = dyn_tdigest_quantile(t, q), e = rank_err(cw, n, total, x, q);
        double bound = 1.25 * 3.141592653589793 / t->delta * sqrt(q * (1 - q)) + 2.0 / n;
        if (e / bound > worst)
            worst = e / bound;
        if (e > bound)
            fprintf(stderr, "  %s q=%g err=%g bound=%g\n", name, q, e, bound);
        SA_OK(e <= bound, "tdigest rank error within 1.25*pi/delta*sqrt(q(1-q)) + 2/N");
    }
    printf("  td accuracy %-22s N=%u delta=%g centroids=%u worst err/bound=%.3f\n", name, n, t->delta, t->n, worst);
    return worst;
}

static int td_rec(dyn_tdigest_t* t, double mn, double mx, uint32_t n, const double* pairs)
{
    sa_buf b = { 0 };
    double head[4] = { 10, mn, mx, 0 };
    dyn_ds_source s;
    int rc;
    sa_buf_put(&b, (const uint8_t*)head, 32);
    sa_buf_put(&b, (const uint8_t*)&n, 4);
    sa_buf_put(&b, (const uint8_t*)pairs, 16 * (size_t)n);
    s = sa_src_mk(&b);
    rc = dyn_tdigest_decode(t, &s);
    free(b.p);
    return rc;
}

static void td_model(void)
{
    static const char* dn[] = { "uniform", "lognormal", "duplicates", "sorted" };
    dyn_tdigest_t t, u, v, z;
    uint32_t i, bad, d, nc;
    double total;
    sa_buf buf = { 0 };
    dyn_ds_sink sk;
    dyn_ds_source src;
    SA_OK(dyn_tdigest_init(&t, 9.99) == DYN_TDIGEST_EINVAL && dyn_tdigest_init(&t, 10000.01) == DYN_TDIGEST_EINVAL
            && dyn_tdigest_init(&t, NAN) == DYN_TDIGEST_EINVAL,
        "td init refuses delta outside 10..10000");
    dyn_tdigest_free(&t);
    for (d = 0; d < 4; d++) {
        char nm[48];
        for (i = 0; i < NX; i++)
            xs[i] = gen((int)d, i);
        SA_OK(dyn_tdigest_init(&t, 100) == 0 && dyn_tdigest_init(&u, 100) == 0, "td init");
        for (i = 0; i < NX; i++)
            SA_OK(dyn_tdigest_add(&t, xs[i], 1) == 0, "td add");
        SA_OK(dyn_tdigest_add_many(&u, xs, NULL, NX, &bad) == 0 && dyn_tdigest_equals(&t, &u), "td add_many == add");
        snprintf(nm, sizeof nm, "%s", dn[d]);
        td_accuracy(nm, &t, NX, 0, 1);
        SA_OK(dyn_tdigest_quantile(&t, 0) == t.min && dyn_tdigest_quantile(&t, 1) == t.max, "td q0 = min, q1 = max");
        dyn_tdigest_free(&t);
        dyn_tdigest_free(&u);
    }
    for (i = 0; i < NX; i++) {
        xs[i] = gen(1, i);
        ws[i] = 1 + (double)(sa_rand() % 5);
    }
    dyn_tdigest_init(&t, 100);
    SA_OK(dyn_tdigest_add_many(&t, xs, ws, NX, &bad) == 0, "td weighted add_many");
    td_accuracy("weights 1..5", &t, NX, 1, 1);
    dyn_tdigest_free(&t);
    for (i = 0; i < NX; i++)
        ws[i] = 0.001;
    dyn_tdigest_init(&t, 100);
    SA_OK(dyn_tdigest_add_many(&t, xs, ws, NX, &bad) == 0, "td fractional add_many");
    td_accuracy("weights 0.001 (B1)", &t, NX, 0, 0.001);
    dyn_tdigest_free(&t);
    for (i = 0; i < 1000; i++)
        xs[i] = i;
    dyn_tdigest_init(&t, 10);
    for (i = 0; i < 1000; i++)
        dyn_tdigest_add(&t, xs[i], 0.001);
    SA_OK(fabs(dyn_tdigest_quantile(&t, 0.5) - 499.5) < 25 && fabs(dyn_tdigest_quantile(&t, 0.9) - 899.5) < 25, "B1: weights 0.001 do not collapse to min");
    dyn_tdigest_free(&t);

    dyn_tdigest_init(&t, 50);
    for (i = 0; i < 300; i++)
        dyn_tdigest_add(&t, sin(i), 2);
    SA_OK(dyn_tdigest_clone(&u, &t) == 0 && dyn_tdigest_equals(&t, &u), "td clone equals");
    SA_OK(dyn_tdigest_add(&t, 1, 8e307) == 0 && dyn_tdigest_add(&u, 1, 8e307) == 0, "td huge weight once");
    SA_OK(dyn_tdigest_add(&t, 1e-300, 8e307) == DYN_TDIGEST_EOVERFLOW && dyn_tdigest_equals(&t, &u), "B2: total overflow refused, unchanged");
    SA_OK(dyn_tdigest_add(&t, 1e300, 1e10) == DYN_TDIGEST_EOVERFLOW && dyn_tdigest_equals(&t, &u), "B3: weighted sum overflow refused, unchanged");
    SA_OK(dyn_tdigest_add(&t, NAN, 1) == DYN_TDIGEST_EINVAL && dyn_tdigest_add(&t, INFINITY, 1) == DYN_TDIGEST_EINVAL
            && dyn_tdigest_add(&t, 1, 0) == DYN_TDIGEST_EINVAL && dyn_tdigest_add(&t, 1, -0.0) == DYN_TDIGEST_EINVAL
            && dyn_tdigest_add(&t, 1, NAN) == DYN_TDIGEST_EINVAL && dyn_tdigest_add(&t, 1, INFINITY) == DYN_TDIGEST_EINVAL
            && dyn_tdigest_equals(&t, &u),
        "td add refuses NaN/Infinity values and 0/-0/NaN/Infinity weights");
    xs[0] = 1;
    xs[1] = 2;
    xs[2] = NAN;
    SA_OK(dyn_tdigest_add_many(&t, xs, NULL, 3, &bad) == DYN_TDIGEST_EINVAL && bad == 2 && dyn_tdigest_equals(&t, &u), "td add_many all or nothing");
    ws[0] = 1;
    ws[1] = 1e308;
    xs[2] = 3;
    SA_OK(dyn_tdigest_add_many(&t, xs, ws, 2, &bad) == DYN_TDIGEST_EOVERFLOW && bad == 1 && dyn_tdigest_equals(&t, &u), "td add_many overflow all or nothing");
    dyn_tdigest_free(&t);
    dyn_tdigest_free(&u);

    dyn_tdigest_init(&t, 50);
    dyn_tdigest_init(&u, 50);
    for (i = 0; i < 3000; i++) {
        dyn_tdigest_add(&t, sin(i * 0.7), 0.1 * (1 + i % 7));
        dyn_tdigest_add(&u, cos(i * 0.3), 0.3 * (1 + i % 5));
    }
    for (int pass = 0; pass < 2; pass++) {
        double fold = 0;
        dyn_tdigest_t r;
        for (i = 0; i < t.n + t.nbuf; i++)
            fold += t.c[i].w;
        SA_OK(t.total == fold, "td total is the fold of the stored weights");
        sk = sa_sink_mk(&buf);
        src = (dyn_tdigest_encode(&t, &sk), sa_src_mk(&buf));
        SA_OK(dyn_tdigest_decode(&r, &src) == 0 && dyn_tdigest_equals(&t, &r), pass ? "td fractional weights after merge round-trip equal" : "td fractional weights round-trip equal");
        dyn_tdigest_free(&r);
        free(buf.p);
        memset(&buf, 0, sizeof buf);
        dyn_tdigest_merge(&t, &u);
    }
    SA_OK(dyn_tdigest_add(&t, 0, 0x1.8p1023) == DYN_TDIGEST_EOVERFLOW && dyn_tdigest_add(&u, 0, 0x1p1023) == 0
            && dyn_tdigest_add(&u, 0, 0x1p1000) == DYN_TDIGEST_EOVERFLOW && isfinite(u.total), "td total limit is 2^1023");
    dyn_tdigest_free(&t);
    dyn_tdigest_free(&u);

    {
        static const double xs3[] = { -507.984375, 0.1, -0.3, 1e-300, 123456.789, -1e300 };
        uint32_t bad_mean = 0, bad_rt = 0;
        for (uint32_t xi = 0; xi < 6; xi++) {
            for (uint32_t wi = 0; wi < 4; wi++) {
                static const double wv[] = { 0.1, 0.3, 0.001, 0.7 };
                dyn_tdigest_t r;
                dyn_tdigest_init(&t, 10);
                for (i = 0; i < 2000; i++)
                    dyn_tdigest_add(&t, xs3[xi], wv[(wi + i) % 4]);
                dyn_tdigest_compress(&t);
                for (i = 0; i < t.n; i++)
                    bad_mean += t.c[i].m != xs3[xi];
                sk = sa_sink_mk(&buf);
                src = (dyn_tdigest_encode(&t, &sk), sa_src_mk(&buf));
                bad_rt += dyn_tdigest_decode(&r, &src) != 0 || !dyn_tdigest_equals(&t, &r);
                dyn_tdigest_free(&r);
                free(buf.p);
                memset(&buf, 0, sizeof buf);
                dyn_tdigest_free(&t);
            }
        }
        SA_OK(bad_mean == 0, "td a centroid of equal values keeps that value exactly");
        SA_OK(bad_rt == 0, "td digests of repeated fractional-weight values round-trip");
    }
    {
        uint32_t out_of = 0;
        dyn_tdigest_init(&t, 18);
        dyn_tdigest_add(&t, -512, 1);
        dyn_tdigest_add(&t, 471.828125, 1);
        dyn_tdigest_add(&t, -0x1.dc69b26c9b26dp+8, 8.25);
        dyn_tdigest_add(&t, -0x1.fcp+1, 0x1p1022);
        dyn_tdigest_add(&t, 0x1.15760f9bb2ba1p+6, 0x1.0020c49ba5e35p+1);
        for (i = 0; i <= 64; i++) {
            double q = dyn_tdigest_quantile(&t, i / 64.0);
            out_of += !(q >= t.min && q <= t.max);
        }
        SA_OK(out_of == 0, "td quantile stays in [min, max] when one weight dwarfs the rest");
        dyn_tdigest_free(&t);
    }
    {
        static const double sets[5][5][2] = {
            { { -512, 0.5 }, { -2.25, 1 }, { -2.25, 0x1p1022 }, { 470.0546875, 0.003 }, { 471.828125, 0.001 } },
            { { -512, 0.05 }, { -497, 0.05 }, { -2.25, 0x1p1022 }, { 9.76, 0.25 }, { 471.8125, 0.25 } },
            { { -1e300, 1 }, { 1e300, 1 }, { 0, 1 }, { -1e300, 0.5 }, { 1e300, 0.25 } },
            { { -1.7e308, 1 }, { 1.7e308, 1 }, { -1.7e308, 1 }, { 1.7e308, 1e-300 }, { 0, 0x1p1000 } },
            { { -501, 16800000 }, { 0x1.56e1fc2f8f359p-997, 0x1p1022 }, { 0x1.56e1fc2f8f359p-997, 0x1p1022 }, { -512, 1e-300 }, { 311.203125, 1e-300 } },
        };
        uint32_t bad_ends = 0, bad_q = 0, bad_cdf = 0;
        for (uint32_t s = 0; s < 5; s++) {
            double pq = -HUGE_VAL, pc = 0;
            dyn_tdigest_init(&t, 18);
            for (i = 0; i < 5; i++)
                dyn_tdigest_add(&t, sets[s][i][0], sets[s][i][1]);
            bad_ends += dyn_tdigest_quantile(&t, 0) != t.min || dyn_tdigest_quantile(&t, 1) != t.max;
            for (i = 0; i <= 256; i++) {
                double q = dyn_tdigest_quantile(&t, i / 256.0);
                double x = t.min / 2 + (t.max / 2 - t.min / 2) * (i / 128.0), c = dyn_tdigest_cdf(&t, x);
                bad_q += !(q >= t.min && q <= t.max && q >= pq);
                bad_cdf += !(c >= 0 && c <= 1 && c >= pc);
                pq = q;
                pc = c;
            }
            dyn_tdigest_free(&t);
        }
        SA_OK(bad_ends == 0, "td quantile 0 and 1 are min and max with extreme weights and values");
        SA_OK(bad_q == 0, "td quantiles stay finite, in [min, max] and monotone with extreme weights and values");
        SA_OK(bad_cdf == 0, "td cdf stays in 0..1 and monotone with extreme weights and values");
        dyn_tdigest_init(&t, 100);
        dyn_tdigest_add(&t, 1e-300, 100);
        dyn_tdigest_add(&t, 1.7e308, 1);
        {
            double q = dyn_tdigest_quantile(&t, 75.0 / 101);
            SA_OK(q > 8e307 && q < 9e307, "td interpolation whose weighted products overflow still lands between the centroids");
        }
        dyn_tdigest_free(&t);
    }
    {
        static const double rec[] = { 10, -512, 311.203125, 0, -0x1.f5e80e2b352c6p+8, 0x1.005454p+25, 0x1.56e1fc2f8f359p-997, 0x1p1022,
            0x1.56e1fc2f8f359p-997, 0x1p1022 };
        uint32_t three = 3, bad = 0;
        double pq = -HUGE_VAL;
        sa_buf rb = { 0 };
        sa_buf_put(&rb, (const uint8_t*)rec, 32);
        sa_buf_put(&rb, (const uint8_t*)&three, 4);
        sa_buf_put(&rb, (const uint8_t*)(rec + 4), 48);
        src = sa_src_mk(&rb);
        SA_OK(dyn_tdigest_decode(&t, &src) == 0, "td record with two 2^1022 centroids decodes");
        for (i = 0; i <= 64; i++) {
            double q = dyn_tdigest_quantile(&t, i / 64.0);
            bad += !(q >= pq && q >= t.min && q <= t.max);
            pq = q;
        }
        SA_OK(bad == 0, "td the upper tail interpolation stays between the last centroid and max");
        dyn_tdigest_free(&t);
        free(rb.p);
    }
    {
        uint32_t diff = 0;
        for (uint32_t pat = 0; pat < 64; pat++) {
            for (uint32_t len = 2; len <= 12; len++) {
                dyn_tdigest_init(&t, 10);
                dyn_tdigest_init(&u, 10);
                for (i = 0; i < len; i++) {
                    double x = (pat >> (i % 6)) & 1 ? -0.0 : 0.0;
                    dyn_tdigest_add(&t, x, 1);
                    dyn_tdigest_add(&u, x, 1);
                    if ((pat + i) % 3 == 0)
                        dyn_tdigest_quantile(&t, 0.5);
                }
                for (uint32_t j = 0; j <= 16; j++) {
                    double a = dyn_tdigest_quantile(&t, j / 16.0), b = dyn_tdigest_quantile(&u, j / 16.0);
                    diff += memcmp(&a, &b, 8) != 0;
                }
                dyn_tdigest_free(&t);
                dyn_tdigest_free(&u);
            }
        }
        dyn_tdigest_init(&t, 10);
        dyn_tdigest_init(&u, 10);
        SA_OK(diff == 0, "td a queried digest estimates bit-identically (signed zeros included) to an unqueried copy");
        dyn_tdigest_free(&t);
        dyn_tdigest_free(&u);
    }
    dyn_tdigest_init(&t, 20);
    dyn_tdigest_add(&t, -0.0, 1);
    dyn_tdigest_add(&t, 0.0, 1);
    SA_OK(signbit(t.min) && !signbit(t.max) && dyn_tdigest_quantile(&t, 0) == 0, "B9: td min of {-0, 0} is -0, max is +0");
    dyn_tdigest_free(&t);

    {
        static const double p1[] = { 1e308, 4, 1.5e308, 4 }, p2[] = { 0, 1 }, p3[] = { 1, 1.5e308 };
        double q;
        SA_OK(td_rec(&t, -1.7e308, 1.5e308, 2, p1) == 0, "td record spanning more than DBL_MAX decodes");
        q = dyn_tdigest_quantile(&t, 1.5 / 8);
        SA_OK(q > -4e307 && q < -3e307, "td lower tail interpolation across more than DBL_MAX stays exact-ish");
        dyn_tdigest_free(&t);
        SA_OK(td_rec(&t, -1.7e308, 1.7e308, 1, p2) == 0, "td one-centroid record spanning more than DBL_MAX decodes");
        q = dyn_tdigest_cdf(&t, 1e308);
        SA_OK(q > 0.7 && q < 0.9, "td cdf of one centroid across more than DBL_MAX is not NaN");
        dyn_tdigest_free(&t);
        SA_OK(td_rec(&t, 1, 1, 1, p3) == -1, "td record whose total passes the 2^1023 cap is rejected");
    }
    {
        uint32_t changed = 0, src_changed = 0;
        for (long k = 1; k <= 6; k++) {
            dyn_tdigest_t a2, ka, ko;
            dyn_tdigest_init(&a2, 10);
            dyn_tdigest_init(&u, 10);
            for (i = 0; i < 40; i++) {
                dyn_tdigest_add(&a2, i, 1);
                dyn_tdigest_add(&u, i * 0.5, 1);
            }
            dyn_tdigest_clone(&ka, &a2);
            dyn_tdigest_clone(&ko, &u);
            sa_alloc_calls = 0;
            sa_fail_at = k;
            if (dyn_tdigest_merge(&a2, &u) == DYN_TDIGEST_ENOMEM)
                changed += !dyn_tdigest_equals(&a2, &ka);
            sa_fail_at = 0;
            src_changed += !dyn_tdigest_equals(&u, &ko);
            dyn_tdigest_free(&a2);
            dyn_tdigest_free(&ka);
            dyn_tdigest_free(&ko);
            dyn_tdigest_free(&u);
        }
        SA_OK(changed == 0 && src_changed == 0, "td merge out of memory never flushes its source nor changes the target");
    }
    {
        uint32_t changed = 0, fails = 0;
        for (long k = 1; k <= 4; k++) {
            dyn_tdigest_t keep;
            dyn_tdigest_init(&t, 10);
            for (i = 0; i < 90; i++)
                dyn_tdigest_add(&t, i * 0.37, 1);
            dyn_tdigest_clone(&keep, &t);
            sa_alloc_calls = 0;
            sa_fail_from = k;
            if (dyn_tdigest_merge(&t, &t) == DYN_TDIGEST_ENOMEM) {
                fails++;
                changed += !dyn_tdigest_equals(&t, &keep);
            }
            sa_fail_from = 0;
            dyn_tdigest_free(&keep);
            dyn_tdigest_free(&t);
        }
        SA_OK(fails > 0 && changed == 0, "td a self merge that runs out of memory leaves the digest unchanged");
    }
    for (i = 0; i < NX; i++)
        xs[i] = gen(1, i);
    dyn_tdigest_init(&t, 100);
    dyn_tdigest_init(&u, 100);
    dyn_tdigest_add_many(&t, xs, NULL, NX / 2, &bad);
    dyn_tdigest_add_many(&u, xs + NX / 2, NULL, NX - NX / 2, &bad);
    SA_OK(dyn_tdigest_merge(&t, &u) == 0 && t.total == NX, "td merge sums weight");
    td_accuracy("merged halves", &t, NX, 0, 1);
    SA_OK(dyn_tdigest_clone(&v, &t) == 0, "clone");
    SA_OK(dyn_tdigest_merge(&v, &v) == 0 && v.total == 2.0 * NX && v.min == t.min && v.max == t.max, "td merge self doubles");
    dyn_tdigest_free(&v);
    dyn_tdigest_init(&z, 10);
    SA_OK(dyn_tdigest_clone(&v, &t) == 0 && dyn_tdigest_merge(&v, &z) == 0 && dyn_tdigest_equals(&v, &t), "td merge empty no-op");
    dyn_tdigest_add(&z, 1, 5e307);
    dyn_tdigest_add(&v, 1, 5e307);
    dyn_tdigest_free(&u);
    dyn_tdigest_clone(&u, &v);
    SA_OK(dyn_tdigest_merge(&v, &z) == DYN_TDIGEST_EOVERFLOW && dyn_tdigest_equals(&u, &v), "td merge overflow refused, unchanged");
    dyn_tdigest_free(&u);
    dyn_tdigest_free(&v);
    dyn_tdigest_free(&z);

    {
        dyn_tview_t tv;
        double cells[8];
        const dyn_tdigest_cent* c = dyn_tdigest_view(&t, &nc, &total);
        tv.p = (uint8_t*)cells;
        tv.n = 8;
        tv.kind = DYN_ELEM_F64;
        SA_OK(dyn_tdigest_copy_into(&t, 3, &tv) == 8 && cells[0] == c[1].w && cells[1] == c[2].m && cells[7] == c[5].m, "td copy_into cells");
        SA_OK(dyn_tdigest_copy_into(&t, (uint64_t)nc * 2 - 1, &tv) == 1 && cells[0] == c[nc - 1].w, "td copy_into tail");
        SA_OK(dyn_tdigest_copy_into(&t, (uint64_t)nc * 2, &tv) == 0, "td copy_into past the end");
    }
    for (i = 0; i < 37; i++)
        dyn_tdigest_add(&t, i * 0.5, 1);
    sk = sa_sink_mk(&buf);
    SA_OK(dyn_tdigest_encode(&t, &sk) == 0, "td encode");
    src = sa_src_mk(&buf);
    SA_OK(dyn_tdigest_decode(&u, &src) == 0 && dyn_tdigest_equals(&t, &u) && src.left(src.ud) == 0, "td decode equals");
    for (i = 0; i < 100; i++) {
        dyn_tdigest_add(&t, i, 1);
        dyn_tdigest_add(&u, i, 1);
    }
    SA_OK(dyn_tdigest_equals(&t, &u) && dyn_tdigest_quantile(&t, 0.37) == dyn_tdigest_quantile(&u, 0.37), "td decoded digest continues identically");
    dyn_tdigest_free(&u);
    for (i = 0; i + 1 < buf.n; i += 1 + i / 16) {
        size_t keep = buf.n;
        buf.n = i;
        src = sa_src_mk(&buf);
        SA_OK(dyn_tdigest_decode(&u, &src) == -1, "td truncated body rejected");
        buf.n = keep;
    }
    src = sa_src_mk(&buf);
    buf.budget = 100;
    SA_OK(dyn_tdigest_decode(&u, &src) == -1, "td decode charges the buffer before allocating");
    {
        dyn_tdigest_t d100, e;
        sa_buf b2 = { 0 };
        uint64_t need = 3 * ((uint64_t)(100 * 6) + 64) * sizeof(dyn_tdigest_cent);
        dyn_tdigest_init(&d100, 100);
        for (i = 0; i < 50; i++)
            dyn_tdigest_add(&d100, i, 1);
        sk = sa_sink_mk(&b2);
        SA_OK(dyn_tdigest_encode(&d100, &sk) == 0, "td delta 100 encode");
        src = sa_src_mk(&b2);
        b2.budget = need - 1;
        SA_OK(dyn_tdigest_decode(&e, &src) == -1, "td decode charges the centroid array and both lazy view arrays (one byte short refused)");
        src = sa_src_mk(&b2);
        b2.budget = need;
        SA_OK(dyn_tdigest_decode(&e, &src) == 0 && dyn_tdigest_quantile(&e, 0.5) == dyn_tdigest_quantile(&d100, 0.5), "td decode within the three-array charge");
        dyn_tdigest_free(&e);
        dyn_tdigest_free(&d100);
        free(b2.p);
    }
    {
        static const double xs[] = { 0x1.999999999999ap-4, -0x1.378e1739bbb92p-42, 0x1.8p+1, 0x1.8f9e53e6812cfp-55 };
        static const double ws[] = { 0x1.6666666666666p-1, 0x1.6666666666666p-1, 0x1.b7cdfd9d7bdbbp-34, 0x1.2a05f2p+33 };
        dyn_tdigest_t cl;
        double c;
        dyn_tdigest_init(&cl, 10);
        for (i = 0; i < 4; i++)
            dyn_tdigest_add(&cl, xs[i], ws[i]);
        c = dyn_tdigest_cdf(&cl, 0x1.7ffffffffffffp+1);
        SA_OK(c >= 0.99 && c <= 1, "td cdf clamps an interpolation that rounds one ulp past 1");
        dyn_tdigest_free(&cl);
    }
    dyn_tdigest_free(&t);
    free(buf.p);
    memset(&buf, 0, sizeof buf);
    {
        uint64_t u64;
        double v8;
        uint32_t cap = 124;
        sk = sa_sink_mk(&buf);
        v8 = 10;
        memcpy(&u64, &v8, 8);
        sa_buf_put(&buf, (const uint8_t*)&u64, 8);
        v8 = 0;
        memcpy(&u64, &v8, 8);
        sa_buf_put(&buf, (const uint8_t*)&u64, 8);
        v8 = cap - 1;
        memcpy(&u64, &v8, 8);
        sa_buf_put(&buf, (const uint8_t*)&u64, 8);
        v8 = (double)cap * (cap - 1) / 2;
        memcpy(&u64, &v8, 8);
        sa_buf_put(&buf, (const uint8_t*)&u64, 8);
        sa_buf_put(&buf, (const uint8_t*)&cap, 4);
        for (i = 0; i < cap; i++) {
            double pair[2] = { (double)i, 1 };
            sa_buf_put(&buf, (const uint8_t*)pair, 16);
        }
        src = sa_src_mk(&buf);
        SA_OK(dyn_tdigest_decode(&t, &src) == 0 && t.n == cap, "td legacy record with a full centroid list decodes");
        SA_OK(dyn_tdigest_add(&t, 5000, 1) == 0 && t.total == cap + 1 && t.max == 5000, "B8: a full decoded digest still takes values");
        SA_OK(t.n + t.nbuf <= t.cap, "B8: the add stays inside the centroid array");
        dyn_tdigest_free(&t);
        for (i = 0; i < cap; i++)
            memcpy(buf.p + 44 + 16 * i, &(double){ 0.1 }, 8);
        src = sa_src_mk(&buf);
        SA_OK(dyn_tdigest_decode(&t, &src) == 0 && dyn_tdigest_add(&t, 5000, 0.1) == 0, "td full fractional record takes a value");
        {
            double fold = 0;
            for (i = 0; i < t.n + t.nbuf; i++)
                fold += t.c[i].w;
            SA_OK(t.n < cap && t.total == fold, "td forced pass on a full digest refolds the total");
        }
        dyn_tdigest_free(&t);
        for (i = 0; i < cap; i++)
            memcpy(buf.p + 44 + 16 * i, &(double){ 1 }, 8);
        memcpy(buf.p + 36, &(double){ -1e-9 }, 8);
        memcpy(buf.p + 36 + 16 * (cap - 1), &(double){ cap - 1 + 1e-9 }, 8);
        src = sa_src_mk(&buf);
        SA_OK(dyn_tdigest_decode(&t, &src) == -1, "td a record with a centroid mean outside [min, max] is rejected, as before");
        memcpy(buf.p + 36, &(double){ 0 }, 8);
        memcpy(buf.p + 36 + 16 * (cap - 1), &(double){ cap - 1 }, 8);
        memcpy(buf.p + 36 + 16 * 5, &(double){ 99 }, 8);
        src = sa_src_mk(&buf);
        SA_OK(dyn_tdigest_decode(&t, &src) == -1, "td unsorted centroids rejected");
        memcpy(buf.p + 36 + 16 * 5, &(double){ 5 }, 8);
        memcpy(buf.p + 44 + 16 * 7, &(double){ NAN }, 8);
        src = sa_src_mk(&buf);
        SA_OK(dyn_tdigest_decode(&t, &src) == -1, "td NaN weight rejected");
        memcpy(buf.p + 44 + 16 * 7, &(double){ 1e308 }, 8);
        memcpy(buf.p + 44 + 16 * 8, &(double){ 1e308 }, 8);
        src = sa_src_mk(&buf);
        SA_OK(dyn_tdigest_decode(&t, &src) == -1, "td infinite total weight rejected");
        free(buf.p);
        memset(&buf, 0, sizeof buf);
    }
    printf("tdigest model ok\n");
}

#define TK_KEYS 5000u
#define TK_N 200000u
static double exact[TK_KEYS], ex2[TK_KEYS];
static char tkk[TK_KEYS][12];
static uint32_t tkl[TK_KEYS];
static uint32_t stream[TK_N];

static uint32_t zipf(void)
{
    double u = urand();
    uint32_t k = (uint32_t)(pow(u, 6.0) * TK_KEYS);
    return k < TK_KEYS ? k : TK_KEYS - 1;
}

static void tk_bounds(const char* name, const dyn_topk_t* t, const double* ex)
{
    uint32_t i, missed = 0, bad = 0, hits = 0;
    double total = 0, floor_ = dyn_topk_floor(t);
    uint32_t* ord = (uint32_t*)malloc(sizeof(uint32_t) * (t->n + 1));
    for (i = 0; i < TK_KEYS; i++)
        total += ex[i];
    SA_OK(t->total == total, "topk total is the sum of counts");
    for (i = 0; i < TK_KEYS; i++) {
        const dyn_topk_slot* s = dyn_topk_find(t, tkk[i], tkl[i]);
        if (s) {
            if (!(s->count - s->err <= ex[i] && ex[i] <= s->count))
                bad++;
        } else {
            if (ex[i] > floor_)
                bad++;
            if (ex[i] > total / t->k)
                missed++;
        }
    }
    SA_OK(bad == 0, "topk: count - err <= true <= count; untracked <= floor");
    SA_OK(missed == 0, "topk: every key above total/k is listed");
    SA_OK(dyn_topk_sorted(t, ord) == 0, "sorted");
    for (i = 0; i + 1 < t->n; i++)
        SA_OK(t->s[ord[i]].count >= t->s[ord[i + 1]].count, "topk sorted descending");
    {
        uint32_t top = t->k / 5, j;
        for (i = 0; i < top && i < t->n; i++) {
            const char* key = t->s[ord[i]].key;
            uint32_t rank = 0;
            uint32_t id = (uint32_t)atoi(key + 1);
            for (j = 0; j < TK_KEYS; j++)
                rank += ex[j] > ex[id];
            hits += rank < top;
        }
        printf("  topk %-14s k=%u total=%.0f floor=%.0f top-%u precision=%.3f\n", name, t->k, total, floor_, top, (double)hits / top);

    }
    free(ord);
}

static void tk_model(void)
{
    dyn_topk_t a, b, c, d;
    uint32_t i, done;
    dyn_ds_keybuf kb = { 0 };
    double* counts = (double*)malloc(sizeof(double) * TK_N);
    char* ev;
    size_t evn;
    sa_buf buf = { 0 };
    dyn_ds_sink sk;
    dyn_ds_source src;
    SA_OK(dyn_topk_init(&a, 0, 1) == DYN_TOPK_EINVAL && dyn_topk_init(&a, DYN_TOPK_MAX_K + 1, 1) == DYN_TOPK_EINVAL, "topk init refuses 0 and 2^20+1");
    SA_OK(dyn_topk_init(&a, DYN_TOPK_MAX_K, 1) == 0, "topk init 2^20");
    dyn_topk_free(&a);
    for (i = 0; i < TK_KEYS; i++)
        tkl[i] = (uint32_t)snprintf(tkk[i], sizeof tkk[i], "k%u", i);
    for (i = 0; i < TK_N; i++) {
        stream[i] = zipf();
        counts[i] = 1 + (double)(i % 3);
        dyn_ds_keybuf_push(&kb, tkk[stream[i]], tkl[stream[i]]);
    }
    memset(exact, 0, sizeof exact);
    dyn_topk_init(&a, 100, 11);
    dyn_topk_init(&b, 100, 99);
    for (i = 0; i < TK_N; i++) {
        const dyn_topk_slot* vs = dyn_topk_victim(&a, tkk[stream[i]], tkl[stream[i]], dyn_topk_key_hash(&a, tkk[stream[i]], tkl[stream[i]]));
        char vk[64];
        uint32_t vl = vs ? vs->klen : 0;
        if (vs)
            memcpy(vk, vs->key, vl < sizeof vk ? vl : sizeof vk);
        exact[stream[i]] += counts[i];
        SA_OK(dyn_topk_add(&a, tkk[stream[i]], tkl[stream[i]], counts[i], &ev, &evn) == 0, "topk add");
        SA_OK((ev != NULL) == (vs != NULL) && (!ev || (evn == vl && vl <= sizeof vk && !memcmp(ev, vk, vl))), "topk victim() names the key add() evicts");
        if (ev) {
            SA_OK(!dyn_topk_find(&a, ev, evn), "topk evicted key is gone");
            dyn_ds_free(ev);
        }
    }
    SA_OK(dyn_topk_add_many(&b, kb.buf, kb.off, counts, kb.n, &done) == 0 && done == kb.n, "topk add_many");
    SA_OK(dyn_topk_equals(&a, &b), "topk add_many == add (different seeds)");
    tk_bounds("zipf", &a, exact);
    SA_OK(dyn_topk_add(&a, "x", 1, 0, &ev, &evn) == DYN_TOPK_EINVAL && dyn_topk_add(&a, "x", 1, NAN, &ev, &evn) == DYN_TOPK_EINVAL
            && dyn_topk_add(&a, "x", 1, -1, &ev, &evn) == DYN_TOPK_EINVAL && dyn_topk_add(&a, "x", 1, INFINITY, &ev, &evn) == DYN_TOPK_EINVAL
            && dyn_topk_equals(&a, &b),
        "topk add refuses 0/NaN/-1/Infinity counts");
    SA_OK(dyn_topk_add(&a, "k0", 2, 1.7e308, &ev, &evn) == 0 && dyn_topk_add(&b, "k0", 2, 1.7e308, &ev, &evn) == 0, "huge count once");
    SA_OK(dyn_topk_add(&a, "k0", 2, 1.7e308, &ev, &evn) == DYN_TOPK_EOVERFLOW && dyn_topk_equals(&a, &b), "B4: topk total overflow refused, unchanged");
    counts[0] = 1;
    counts[1] = 1.7e308;
    SA_OK(dyn_topk_add_many(&a, kb.buf, kb.off, counts, 2, &done) == DYN_TOPK_EOVERFLOW && done == 1 && dyn_topk_equals(&a, &b), "topk add_many overflow all or nothing");
    counts[1] = -1;
    SA_OK(dyn_topk_add_many(&a, kb.buf, kb.off, counts, 2, &done) == DYN_TOPK_EINVAL && done == 1 && dyn_topk_equals(&a, &b), "topk add_many bad count all or nothing");
    SA_OK(dyn_topk_merge(&a, &a) == DYN_TOPK_ESELF, "topk merge self refused");
    {
        static const char* seq = "abccab";
        dyn_topk_t p, q2;
        sa_buf rb = { 0 };
        dyn_ds_sink rs = sa_sink_mk(&rb);
        dyn_ds_source rsrc;
        char *e1, *e2, *e3;
        size_t l1, l2, l3;
        dyn_topk_init(&p, 3, 11);
        for (i = 0; i < 6; i++) {
            dyn_topk_add(&p, seq + i, 1, 1, &ev, &evn);
            dyn_ds_free(ev);
        }
        dyn_topk_clone(&q2, &p, 99);
        dyn_topk_encode(&p, &rs);
        rsrc = sa_src_mk(&rb);
        dyn_topk_decode(&c, &rsrc, 5);
        dyn_topk_add(&p, "x", 1, 1, &e1, &l1);
        dyn_topk_add(&q2, "x", 1, 1, &e2, &l2);
        dyn_topk_add(&c, "x", 1, 1, &e3, &l3);
        SA_OK(e1 && e2 && e3 && l1 == 1 && l2 == 1 && l3 == 1 && *e1 == *e2 && *e1 == *e3 && *e1 == 0x61,
            "topk ties evict the smallest key, so a clone and a decoded copy evict like the source");
        dyn_ds_free(e1);
        dyn_ds_free(e2);
        dyn_ds_free(e3);
        dyn_topk_free(&p);
        dyn_topk_free(&q2);
        dyn_topk_free(&c);
        free(rb.p);
    }
    dyn_topk_init(&c, 99, 3);
    SA_OK(dyn_topk_merge(&a, &c) == DYN_TOPK_EK, "topk merge needs equal k");
    dyn_topk_free(&c);
    SA_OK(dyn_topk_merge(&a, &b) == DYN_TOPK_EOVERFLOW && dyn_topk_equals(&a, &b), "topk merge overflow refused, unchanged");
    dyn_topk_free(&a);
    dyn_topk_free(&b);

    {
        static const char* oth[8] = { "o0", "o1", "o2", "o3", "o4", "o5", "o6", "o7" };
        const dyn_topk_slot* s;
        dyn_topk_init(&a, 8, 1);
        dyn_topk_init(&b, 8, 2);
        dyn_topk_add(&b, "K", 1, 5, &ev, &evn);
        dyn_ds_free(ev);
        for (i = 0; i < 8; i++) {
            dyn_topk_add(&b, oth[i], 2, 100, &ev, &evn);
            dyn_ds_free(ev);
        }
        dyn_topk_add(&a, "K", 1, 1000, &ev, &evn);
        dyn_ds_free(ev);
        SA_OK(!dyn_topk_find(&b, "K", 1) && dyn_topk_merge(&a, &b) == 0, "topk merge with a key evicted on one side");
        s = dyn_topk_find(&a, "K", 1);
        SA_OK(s && s->count >= 1005 && s->count - s->err <= 1005, "topk merge charges the other side floor to a key it evicted");
        dyn_topk_free(&a);
        dyn_topk_free(&b);
    }
    for (int full = 0; full < 3; full++) {
        uint32_t cut = full == 0 ? TK_N / 2 : full == 1 ? 40 : TK_N - 30;
        memset(exact, 0, sizeof exact);
        memset(ex2, 0, sizeof ex2);
        dyn_topk_init(&a, 64, 5);
        dyn_topk_init(&b, 64, 6);
        for (i = 0; i < TK_N; i++) {
            if (i < cut)
                dyn_topk_add(&a, tkk[stream[i]], tkl[stream[i]], 1, &ev, &evn);
            else
                dyn_topk_add(&b, tkk[stream[i]], tkl[stream[i]], 1, &ev, &evn);
            dyn_ds_free(ev);
            exact[stream[i]] += 1;
        }
        SA_OK(dyn_topk_merge(&a, &b) == 0 && a.n <= a.k, "topk merge");
        tk_bounds(full == 0 ? "merge halves" : full == 1 ? "merge small+full" : "merge full+small", &a, exact);
        dyn_topk_free(&a);
        dyn_topk_free(&b);
    }

    dyn_topk_init(&a, 8, 1);
    for (i = 0; i < 200; i++) {
        dyn_topk_add(&a, tkk[stream[i]], tkl[stream[i]], 1, &ev, &evn);
        dyn_ds_free(ev);
    }
    dyn_topk_add(&a, "nul\0key", 7, 50, &ev, &evn);
    dyn_ds_free(ev);
    dyn_topk_add(&a, "", 0, 40, &ev, &evn);
    dyn_ds_free(ev);
    SA_OK(dyn_topk_find(&a, "nul\0key", 7) && !dyn_topk_find(&a, "nul", 3) && dyn_topk_find(&a, "", 0), "topk NUL and empty keys");
    SA_OK(dyn_topk_clone(&b, &a, 77) == 0 && dyn_topk_equals(&a, &b) && b.seed == 77, "topk clone");
    {
        dyn_tview_t tv;
        double cells[8];
        uint32_t w, ord[8];
        tv.p = (uint8_t*)cells;
        tv.n = 8;
        tv.kind = DYN_ELEM_F64;
        dyn_topk_sorted(&a, ord);
        SA_OK(dyn_topk_copy_into(&a, 2, &tv, &w) == 0 && w == 6 && cells[0] == a.s[ord[2]].count && cells[5] == a.s[ord[7]].count, "topk copy_into");
    }
    sk = sa_sink_mk(&buf);
    SA_OK(dyn_topk_encode(&a, &sk) == 0, "topk encode");
    src = sa_src_mk(&buf);
    SA_OK(dyn_topk_decode(&c, &src, 1234) == 0 && dyn_topk_equals(&a, &c) && src.left(src.ud) == 0, "topk decode equals");
    dyn_topk_free(&c);
    for (i = 0; i + 1 < buf.n; i++) {
        size_t keep = buf.n;
        buf.n = i;
        src = sa_src_mk(&buf);
        SA_OK(dyn_topk_decode(&c, &src, 1) == -1, "topk truncated body rejected");
        buf.n = keep;
    }
    {
        uint8_t* p = buf.p;
        uint32_t l0, off2;
        double e;
        memcpy(&l0, p + 16, 4);
        off2 = 16 + 4 + l0 + 16;
        memcpy(&e, p + 16 + 4 + l0, 8);
        e += 1;
        memcpy(p + 16 + 4 + l0 + 8, &e, 8);
        src = sa_src_mk(&buf);
        SA_OK(dyn_topk_decode(&c, &src, 1) == -1, "topk error above count rejected");
        e -= 1;
        memcpy(p + 16 + 4 + l0 + 8, &(double){ 0 }, 8);
        {
            uint32_t l1;
            memcpy(&l1, p + off2, 4);
            if (l1 == l0) {
                memcpy(p + off2 + 4, p + 20, l0);
                src = sa_src_mk(&buf);
                SA_OK(dyn_topk_decode(&c, &src, 1) == -1, "topk duplicate key rejected");
            }
        }
        {
            double c0, tot;
            memcpy(&c0, p + 16 + 4 + l0, 8);
            memcpy(&tot, p + 8, 8);
            memcpy(p + 16 + 4 + l0, &(double){ tot * 2 + 1 }, 8);
            src = sa_src_mk(&buf);
            SA_OK(dyn_topk_decode(&c, &src, 1) == -1, "topk count above the total rejected");
            memcpy(p + 16 + 4 + l0, &c0, 8);
        }
        memcpy(p + 4, &(uint32_t){ 9 }, 4);
        src = sa_src_mk(&buf);
        SA_OK(dyn_topk_decode(&c, &src, 1) == -1, "topk n > k rejected");
    }
    free(buf.p);
    memset(&buf, 0, sizeof buf);
    {
        uint8_t rec[16] = { 0 };
        uint32_t big = DYN_TOPK_MAX_K;
        long live = sa_live_allocs;
        memcpy(rec, &big, 4);
        sa_buf_put(&buf, rec, 16);
        src = sa_src_mk(&buf);
        buf.budget = 1u << 20;
        SA_OK(dyn_topk_decode(&c, &src, 1) == -1 && sa_live_allocs == live, "topk k=2^20 n=0 refused by the budget before allocation");
        src = sa_src_mk(&buf);
        SA_OK(dyn_topk_decode(&c, &src, 1) == 0 && c.k == DYN_TOPK_MAX_K && c.n == 0, "topk k=2^20 n=0 within budget");
        dyn_topk_free(&c);
        free(buf.p);
        memset(&buf, 0, sizeof buf);
    }
    dyn_topk_clear(&a);
    SA_OK(a.n == 0 && a.total == 0 && !dyn_topk_find(&a, "", 0), "topk clear");
    dyn_topk_init(&d, 8, 9);
    SA_OK(dyn_topk_equals(&a, &d), "cleared equals fresh");
    dyn_topk_free(&a);
    dyn_topk_free(&b);
    dyn_topk_free(&d);
    dyn_ds_keybuf_free(&kb);
    free(counts);
    printf("topk model ok\n");
}

static int oom_td(void)
{
    dyn_tdigest_t a, b, c;
    sa_buf buf = { 0 };
    dyn_ds_sink sk = sa_sink_mk(&buf);
    dyn_ds_source src;
    uint32_t i;
    int rc = 0;
    if (dyn_tdigest_init(&a, 10) < 0)
        return -1;
    for (i = 0; i < 300; i++)
        dyn_tdigest_add(&a, i, 1);
    dyn_tdigest_quantile(&a, 0.5);
    if (dyn_tdigest_clone(&b, &a) < 0) {
        dyn_tdigest_free(&a);
        return -1;
    }
    if (dyn_tdigest_merge(&a, &b) < 0)
        rc = -1;
    if (dyn_tdigest_encode(&b, &sk) < 0)
        rc = -1;
    src = sa_src_mk(&buf);
    if (!rc && dyn_tdigest_decode(&c, &src) != 0)
        rc = -1;
    else if (!rc)
        dyn_tdigest_free(&c);
    dyn_tdigest_free(&a);
    dyn_tdigest_free(&b);
    free(buf.p);
    return rc;
}

static int oom_tk(void)
{
    dyn_topk_t a, b, c;
    sa_buf buf = { 0 };
    dyn_ds_sink sk = sa_sink_mk(&buf);
    dyn_ds_source src;
    dyn_ds_keybuf kb = { 0 };
    uint32_t i, done, ord[4], w;
    char* ev;
    size_t evn;
    int rc = 0;
    double cell[4];
    dyn_tview_t tv;
    tv.p = (uint8_t*)cell;
    tv.n = 4;
    tv.kind = DYN_ELEM_F64;
    for (i = 0; i < 40; i++)
        if (dyn_ds_keybuf_push(&kb, tkk[i % 13], tkl[i % 13]) < 0) {
            dyn_ds_keybuf_free(&kb);
            return -1;
        }
    if (dyn_topk_init(&a, 4, 1) < 0) {
        dyn_ds_keybuf_free(&kb);
        return -1;
    }
    for (i = 0; i < 20 && !rc; i++) {
        rc = dyn_topk_add(&a, tkk[i % 7], tkl[i % 7], 1, &ev, &evn);
        dyn_ds_free(ev);
    }
    if (!rc)
        rc = dyn_topk_add_many(&a, kb.buf, kb.off, NULL, kb.n, &done);
    if (!rc && dyn_topk_clone(&b, &a, 2) == 0) {
        rc = dyn_topk_merge(&a, &b);
        dyn_topk_free(&b);
    } else if (!rc) {
        rc = -1;
    }
    if (!rc)
        rc = dyn_topk_sorted(&a, ord);
    if (!rc)
        rc = dyn_topk_copy_into(&a, 0, &tv, &w);
    if (!rc && dyn_topk_encode(&a, &sk) == 0) {
        src = sa_src_mk(&buf);
        if (dyn_topk_decode(&c, &src, 3) != 0)
            rc = -1;
        else
            dyn_topk_free(&c);
    }
    dyn_topk_free(&a);
    dyn_ds_keybuf_free(&kb);
    free(buf.p);
    return rc;
}

static void oom_all(const char* name, int (*fn)(void))
{
    long total, k, failed = 0;
    sa_fail_at = 0;
    sa_alloc_calls = 0;
    SA_OK(fn() == 0, "oom: the scenario passes without faults");
    total = sa_alloc_calls;
    for (k = 1; k <= total; k++) {
        sa_alloc_calls = 0;
        sa_fail_at = k;
        failed += fn() < 0;
        sa_fail_at = 0;
        SA_OK(sa_live_allocs == 0, "oom: allocations leaked");
        if (sa_live_allocs) {
            fprintf(stderr, "  %s fail_at=%ld leaked %ld\n", name, k, sa_live_allocs);
            sa_live_allocs = 0;
        }
    }
    printf("  oom %s: %ld allocation points, %ld reported failure, none leaked\n", name, total, failed);
}

static void load(void)
{
    size_t si;
    for (si = 0; si < sizeof(sa_sizes) / sizeof(sa_sizes[0]); si++) {
        uint32_t n = sa_sizes[si], i, rep, reps = (1u << 21) / n + 1;
        double* v = (double*)malloc(sizeof(double) * n);
        if (!v)
            abort();
        dyn_ds_keybuf kb = { 0 };
        double t0, ta = 0, tq = 0, tk = 0, ts = 0;
        size_t tb = 0, kbytes = 0;
        long live0;
        char tmp[24];
        for (i = 0; i < n; i++) {
            uint32_t z = (uint32_t)(pow(urand(), 3.0) * n);
            v[i] = gen(1, i);
            dyn_ds_keybuf_push(&kb, tmp, (size_t)snprintf(tmp, sizeof tmp, "user:%u", z * 2654435761u));
        }
        live0 = sa_live_allocs;
        sa_peak_bytes = sa_live_bytes;
        for (rep = 0; rep < reps; rep++) {
            dyn_tdigest_t t, t2;
            dyn_topk_t k;
            uint32_t bad, done;
            sa_buf buf = { 0 };
            dyn_ds_sink sk = sa_sink_mk(&buf);
            dyn_ds_source src;
            double q = 0;
            dyn_tdigest_init(&t, 100);
            dyn_topk_init(&k, 1024, rep);
            t0 = sa_now_ns();
            dyn_tdigest_add_many(&t, v, NULL, n, &bad);
            ta += sa_now_ns() - t0;
            t0 = sa_now_ns();
            for (i = 0; i < 64; i++)
                q += dyn_tdigest_quantile(&t, i / 64.0);
            tq += sa_now_ns() - t0;
            SA_OK(q == q, "load q");
            t0 = sa_now_ns();
            dyn_topk_add_many(&k, kb.buf, kb.off, NULL, kb.n, &done);
            tk += sa_now_ns() - t0;
            t0 = sa_now_ns();
            dyn_topk_encode(&k, &sk);
            src = sa_src_mk(&buf);
            {
                dyn_topk_t k2;
                dyn_topk_decode(&k2, &src, 1);
                SA_OK(dyn_topk_equals(&k, &k2), "load: topk round trip");
                dyn_topk_free(&k2);
            }
            ts += sa_now_ns() - t0;
            dyn_tdigest_clone(&t2, &t);
            SA_OK(dyn_tdigest_equals(&t, &t2), "load: td clone");
            dyn_tdigest_free(&t2);
            tb = (size_t)dyn_tdigest_bytes(&t);
            kbytes = (size_t)dyn_topk_bytes(&k);
            dyn_tdigest_free(&t);
            dyn_topk_free(&k);
            free(buf.p);
        }
        sa_load_row("td.add", n, ta, (uint64_t)reps * n, tb);
        sa_load_row("td.quantile", n, tq, (uint64_t)reps * 64, tb);
        sa_load_row("topk.add", n, tk, (uint64_t)reps * n, kbytes);
        sa_load_row("topk.serde", n, ts, (uint64_t)reps * n, kbytes);
        SA_OK(sa_live_allocs == live0, "load: no growth across reps");
        dyn_ds_keybuf_free(&kb);
        free(v);
    }
}

int main(int argc, char** argv)
{
    uint32_t i;
    sa_hook();
    td_model();
    tk_model();
    for (i = 0; i < TK_KEYS; i++)
        tkl[i] = (uint32_t)snprintf(tkk[i], sizeof tkk[i], "k%u", i);
    oom_all("tdigest", oom_td);
    oom_all("topk", oom_tk);
    if (argc > 1 && !strcmp(argv[1], "load"))
        load();
    return sa_finish("ds-standalone quant");
}
