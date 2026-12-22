// covers: c:src/core/lak
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dyn-lak.h"
#include "dyn-par.h"

static int fails, checks;

#define CHECK(c, ...)                                   \
    do {                                                \
        checks++;                                       \
        if (!(c)) {                                     \
            fails++;                                    \
            printf("FAIL %s:%d: ", __FILE__, __LINE__); \
            printf(__VA_ARGS__);                        \
            printf("\n");                               \
        }                                               \
    } while (0)

static double rand_u(uint64_t* st)
{
    uint64_t x = *st;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    *st = x;
    return ((double)(x >> 11) * (1.0 / 9007199254740992.0)) * 2.0 - 1.0;
}

static void test_gemm_parity(void)
{
    uint64_t rng = 0x9e3779b97f4a7c15ull;
    const size_t sizes[4][3] = { { 17, 19, 23 }, { 64, 64, 64 }, { 131, 129, 137 }, { 5, 13, 1 } };
    size_t s;
    for (s = 0; s < 4; s++) {
        size_t m = sizes[s][0], n = sizes[s][1], k = sizes[s][2], i, j, p;
        size_t mk, kn, mn;
        CHECK(m == 0 || k <= SIZE_MAX / m, "mk overflow");
        CHECK(k == 0 || n <= SIZE_MAX / k, "kn overflow");
        CHECK(m == 0 || n <= SIZE_MAX / m, "mn overflow");
        mk = m * k; kn = k * n; mn = m * n;
        double *a = (double*)malloc(mk * sizeof(double));
        double *b = (double*)malloc(kn * sizeof(double));
        double *c_ser = (double*)malloc(mn * sizeof(double));
        double *c_par = (double*)malloc(mn * sizeof(double));
        float *fa = (float*)malloc(mk * sizeof(float));
        float *fb = (float*)malloc(kn * sizeof(float));
        float *fc = (float*)malloc(mn * sizeof(float));
        CHECK(a && b && c_ser && c_par && fa && fb && fc, "alloc");
        if (!a || !b || !c_ser || !c_par || !fa || !fb || !fc) {
            free(a); free(b); free(c_ser); free(c_par); free(fa); free(fb); free(fc);
            return;
        }
        for (i = 0; i < mk; i++) { a[i] = rand_u(&rng); fa[i] = (float)a[i]; }
        for (i = 0; i < kn; i++) { b[i] = rand_u(&rng); fb[i] = (float)b[i]; }

        lak_gemm_f64(m, n, k, 1.0, a, (int64_t)k, 1, b, (int64_t)n, 1, 0.0, c_ser, (int64_t)n, 1, 0);
        lak_gemm_f64(m, n, k, 1.0, a, (int64_t)k, 1, b, (int64_t)n, 1, 0.0, c_par, (int64_t)n, 1, 1);
        lak_gemm_f32(m, n, k, 1.0f, fa, (int64_t)k, 1, fb, (int64_t)n, 1, 0.0f, fc, (int64_t)n, 1, 1);

        double mx64 = 0.0, mxpar = 0.0, mx32 = 0.0;
        for (i = 0; i < m; i++) {
            for (j = 0; j < n; j++) {
                double ref = 0.0;
                for (p = 0; p < k; p++) ref += a[i * k + p] * b[p * n + j];
                double d1 = fabs(c_ser[i * n + j] - ref);
                double d2 = fabs(c_par[i * n + j] - ref);
                double d3 = fabs((double)fc[i * n + j] - ref);
                if (d1 > mx64) mx64 = d1;
                if (d2 > mxpar) mxpar = d2;
                if (d3 > mx32) mx32 = d3;
            }
        }
        CHECK(mx64 < 1e-11, "gemm64 serial s=%zu mx=%g", s, mx64);
        CHECK(mxpar < 1e-11, "gemm64 par s=%zu mx=%g", s, mxpar);
        CHECK(mx32 < 1e-4, "gemm32 par s=%zu mx=%g", s, mx32);
        free(a); free(b); free(c_ser); free(c_par); free(fa); free(fb); free(fc);
    }
}

static void test_decomps_and_sparse(void)
{
    double a[9] = { 4.0, 2.0, -1.0, 2.0, 5.0, 1.0, -1.0, 1.0, 6.0 };
    double l[9], u[9], q[9], r[9], ch[9], sv_u[9], sv_s[3], sv_vt[9], ew[3], ev[9];
    double wr[3], wi[3], vr[9], vi[9];
    int32_t piv[3];
    int sign = 0;

    CHECK(lak_lu_f64(3, 3, a, l, u, piv, &sign) == LAK_OK, "lu");
    CHECK(lak_qr_f64(3, 3, a, 1, q, r) == LAK_OK, "qr");
    CHECK(lak_cholesky_f64(3, a, 0, ch) == LAK_OK, "cholesky");
    CHECK(lak_svd_f64(3, 3, a, 1, 1, sv_u, sv_s, sv_vt) == LAK_OK, "svd");
    CHECK(sv_s[0] >= sv_s[1] && sv_s[1] >= sv_s[2] && sv_s[2] > 0.0, "svd sorted pos");
    CHECK(lak_eigh_f64(3, a, 0, 1, ew, ev) == LAK_OK, "eigh");
    CHECK(ew[0] <= ew[1] && ew[1] <= ew[2] && ew[0] > 0.0, "eigh sorted spd");
    CHECK(lak_eig_f64(3, a, 1, wr, wi, vr, vi) == LAK_OK, "eig");

    double val[4] = { 4.0, -1.0, -1.0, 4.0 };
    uint32_t col[4] = { 0, 1, 0, 1 };
    size_t ptr[3] = { 0, 2, 4 };
    lak_csr_view_t sp = { 2, 2, 4, val, col, ptr };
    double b[2] = { 3.0, 3.0 }, x[2] = { 0.0, 0.0 }, res = 0.0;
    int conv = 0;
    size_t iters = 0;
    CHECK(lak_csr_cg(&sp, b, x, LAK_PRE_IC0, 1e-12, 50, &conv, &iters, &res) == LAK_OK && conv, "ic0 cg");
    CHECK(fabs(x[0] - 1.0) < 1e-10 && fabs(x[1] - 1.0) < 1e-10, "cg sol");
    memset(x, 0, sizeof x);
    CHECK(lak_csr_bicgstab(&sp, b, x, LAK_PRE_ILU0, 1e-12, 50, &conv, &iters, &res) == LAK_OK && conv, "ilu0 bicg");
    memset(x, 0, sizeof x);
    CHECK(lak_csr_gmres(&sp, b, x, LAK_PRE_ILU0, 2, 1e-12, 50, &conv, &iters, &res) == LAK_OK && conv, "ilu0 gmres");
}

static int c_cubic(double x, double* out, void* u) { (void)u; *out = x * x * x - x - 2.0; return 0; }
static int c_rosen(size_t n, const double* x, double* f, void* u)
{
    size_t i;
    double s = 0.0;
    (void)u;
    for (i = 0; i + 1 < n; i++) {
        double t1 = 1.0 - x[i], t2 = x[i + 1] - x[i] * x[i];
        s += t1 * t1 + 100.0 * t2 * t2;
    }
    *f = s;
    return 0;
}
static int c_robertson(double t, size_t n, const double* y, double* dy, void* u)
{
    (void)t; (void)n; (void)u;
    dy[0] = -0.04 * y[0] + 1e4 * y[1] * y[2];
    dy[1] = 0.04 * y[0] - 1e4 * y[1] * y[2] - 3e7 * y[1] * y[1];
    dy[2] = 3e7 * y[1] * y[1];
    return 0;
}

static void test_numopt_and_ode(void)
{
    lak_root_res_t rr;
    CHECK(lak_opt_brentq(c_cubic, NULL, 1.0, 2.0, 1e-12, 4e-16, 100, &rr) == LAK_OK && rr.converged, "brentq conv");
    CHECK(fabs(rr.root - 1.5213797068045676) < 1e-11, "brentq root");

    double x0[2] = { -1.2, 1.0 }, x_out[2] = { 0 }, g_out[2] = { 0 };
    lak_min_res_t mr;
    CHECK(lak_opt_lbfgsb(2, x0, NULL, NULL, c_rosen, NULL, NULL, 1e-12, 1e-7, 10, 500, 2000, x_out, g_out, &mr) == LAK_OK && mr.success, "lbfgsb rosen");
    CHECK(fabs(x_out[0] - 1.0) < 1e-4 && fabs(x_out[1] - 1.0) < 1e-4, "lbfgsb rosen sol");

    // Degenerate Beale anti-cycling LP: minimize -0.75 x0 + 20 x1 - 0.5 x2 + 6 x3
    double lp_c[4] = { -0.75, 20.0, -0.5, 6.0 };
    double lp_aub[12] = { 0.25, -8.0, -1.0, 9.0, 0.5, -12.0, -0.5, 3.0, 0.0, 0.0, 1.0, 0.0 };
    double lp_bub[3] = { 0.0, 0.0, 1.0 };
    double lp_x[4] = { 0 }, lp_sl[3] = { 0 };
    lak_lp_res_t lr;
    CHECK(lak_opt_linprog(4, 3, 0, lp_c, lp_aub, lp_bub, NULL, NULL, NULL, NULL, 1e-9, 500, lp_x, lp_sl, NULL, &lr) == LAK_OK && lr.success && lr.status == 0, "beale lp");
    CHECK(fabs(lr.fun - (-1.25)) < 1e-7, "beale obj");

    double y0[3] = { 1.0, 0.0, 0.0 };
    double atol[3] = { 1e-8, 1e-10, 1e-8 };
    lak_ode_res_t ode;
    CHECK(lak_ode_solve_ivp(3, 0.0, 40.0, y0, LAK_ODE_RADAU, c_robertson, NULL, 0, NULL, NULL, NULL, NULL,
        NULL, 0, 1e-5, atol, 3, 0.0, 0.0, 5000, 1, &ode) == LAK_OK && ode.success, "radau robertson");
    if (ode.n_steps > 0) {
        const double* yf = ode.y + (ode.n_steps - 1u) * 3u;
        CHECK(fabs((yf[0] + yf[1] + yf[2]) - 1.0) < 1e-6, "robertson mass conservation");
        CHECK(fabs(yf[0] - 0.7158) < 2e-3, "robertson y0 at t=40");
    }
    lak_ode_res_free(&ode);
}

int main(void)
{
    test_gemm_parity();
    test_decomps_and_sparse();
    test_numopt_and_ode();
    printf("test_lak_core: %d checks, %d fails\n", checks, fails);
    return fails ? 1 : 0;
}
