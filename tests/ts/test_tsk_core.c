#include "core/dyn-tsk.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int checks = 0, fails = 0;
#define CHECK(cond, msg) do { checks++; if (!(cond)) { fails++; fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, msg); } } while (0)

static int cmp_f64(const void* a, const void* b)
{
    double va = *(const double*)a, vb = *(const double*)b;
    return (va > vb) - (va < vb);
}

static void test_rolling_and_quantile(void)
{
    double x[10] = { 1.0, 3.0, 2.0, 8.0, 4.0, 7.0, 5.0, 9.0, 6.0, 0.0 };
    double mn[10], vr[10], sd[10], qt[10];
    CHECK(tsk_rolling_stats(10, 1, x, 3, 3, 1, mn, vr, sd) == 0, "rolling_stats");
    CHECK(isnan(mn[0]) && isnan(mn[1]), "leading NaNs");
    CHECK(fabs(mn[2] - 2.0) < 1e-12 && fabs(vr[2] - 1.0) < 1e-12 && fabs(sd[2] - 1.0) < 1e-12, "window [1,3,2]");
    CHECK(fabs(mn[3] - (13.0 / 3.0)) < 1e-12, "window [3,2,8]");

    CHECK(tsk_rolling_quantile(10, x, 4, 2, 0.25, qt) == 0, "rolling_quantile");
    for (size_t i = 0; i < 10; i++) {
        size_t start = (i >= 4) ? (i - 3u) : 0u;
        size_t len = i - start + 1u;
        if (len < 2) {
            CHECK(isnan(qt[i]), "rq minPeriods");
        } else {
            double tmp[10];
            memcpy(tmp, x + start, len * sizeof(double));
            qsort(tmp, len, sizeof(double), cmp_f64);
            double pos = 0.25 * (double)(len - 1u);
            size_t lo = (size_t)floor(pos), hi = (size_t)ceil(pos);
            double ref = tmp[lo] + (pos - (double)lo) * (tmp[hi] - tmp[lo]);
            CHECK(fabs(qt[i] - ref) < 1e-12, "rq differential");
        }
    }
}

static void test_ewm_stl_adf_kf_dtw(void)
{
    double x[2] = { 1.0, 3.0 }, m[2], v[2], s[2];
    CHECK(tsk_ewm(2, x, 0.5, 1, 0, 1, 1, 1, 1, 1, m, v, s) == 0, "ewm adj");
    CHECK(fabs(m[1] - (7.0 / 3.0)) < 1e-12 && fabs(v[1] - 2.0) < 1e-12, "ewm adj matches pandas");

    double ser[48];
    for (size_t i = 0; i < 48; i++)
        ser[i] = 10.0 + 0.5 * (double)i + 3.0 * sin(2.0 * 3.14159265358979323846 * (double)i / 12.0);
    tsk_stl_res_t stl;
    CHECK(tsk_stl(48, ser, 12, 7, 0, 0, 1, 1, 1, 0, 0, 0, 2, 0, &stl) == 0, "stl");
    double max_err = 0.0;
    for (size_t i = 0; i < 48; i++) {
        double d = fabs(ser[i] - (stl.trend[i] + stl.seasonal[i] + stl.resid[i]));
        if (d > max_err) max_err = d;
    }
    CHECK(max_err < 1e-10, "stl exact identity");
    CHECK(fabs(stl.trend[24] - 22.0) < 0.2, "stl linear trend recovery");
    tsk_stl_free(&stl);

    double ar[200];
    ar[0] = 0.0;
    uint32_t rng = 1234567u;
    for (size_t i = 1; i < 200; i++) {
        rng = rng * 1664525u + 1013904223u;
        double u = ((double)rng / 4294967296.0) - 0.5;
        ar[i] = 0.4 * ar[i - 1u] + u;
    }
    tsk_adf_res_t adf;
    CHECK(tsk_adfuller(200, ar, 4, TSK_ADF_C, TSK_AUTOLAG_AIC, &adf) == 0, "adf");
    CHECK(adf.statistic < adf.crit_5 && adf.pvalue < 0.05, "stationary rejects unit root");

    double a[4] = { 1.0, 2.0, 3.0, 4.0 };
    double b[4] = { 1.0, 1.0, 2.0, 4.0 };
    double dist = -1.0;
    size_t plen = 0;
    uint32_t *pa = NULL, *pb = NULL;
    CHECK(tsk_dtw(4, 4, 1, a, b, TSK_DTW_ABS, 2, 1, &dist, &plen, &pa, &pb) == 0, "dtw");
    CHECK(fabs(dist - 1.0) < 1e-12 && plen >= 4, "dtw abs distance=1");
    free(pa); free(pb);
}

int main(void)
{
    test_rolling_and_quantile();
    test_ewm_stl_adf_kf_dtw();
    printf("test_tsk_core: %d checks, %d fails\n", checks, fails);
    return fails ? 1 : 0;
}
