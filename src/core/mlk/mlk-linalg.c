#include "mlk.h"

#include <float.h>

// Gaussian elimination with partial pivoting (SIMD + multi-threaded for p>=128)

typedef struct {
    double* A;
    double* b;
    size_t p;
    double min_pivot;
    int status;
    size_t col;
    double pivot_val;
    double b_col;
} mlk_solve_par_t;

static void mlk_solve_worker(void* arg, unsigned worker, unsigned nworkers,
    mlk_par_ctx_t* bar)
{
    mlk_solve_par_t* s = (mlk_solve_par_t*)arg;
    double* A = s->A;
    double* b = s->b;
    size_t p = s->p;
    size_t col;

    for (col = 0; col < p; col++) {
        if (worker == 0u) {
            size_t r, c, pivot = col;
            double maxv = fabs(A[col * p + col]);
            for (r = col + 1u; r < p; r++) {
                double v = fabs(A[r * p + col]);
                if (v > maxv) {
                    maxv = v;
                    pivot = r;
                }
            }
            if (!(maxv > 0.0) || !isfinite(maxv) || maxv < s->min_pivot) {
                s->status = -1;
            } else {
                if (pivot != col) {
                    double* r_col = A + col * p;
                    double* r_piv = A + pivot * p;
                    for (c = col; c < p; c++) {
                        double t = r_col[c];
                        r_col[c] = r_piv[c];
                        r_piv[c] = t;
                    }
                    {
                        double tb = b[col];
                        b[col] = b[pivot];
                        b[pivot] = tb;
                    }
                }
                s->pivot_val = A[col * p + col];
                s->b_col = b[col];
            }
            s->col = col;
        }
        mlk_par_barrier(bar);
        if (s->status != 0)
            return;
        {
            size_t rem = p - col - 1u;
            size_t start = col + 1u + (rem * (size_t)worker) / (size_t)nworkers;
            size_t end = col + 1u + (rem * (size_t)(worker + 1u)) / (size_t)nworkers;
            const double* piv_row = A + col * p + col + 1u;
            double inv_piv = 1.0 / s->pivot_val;
            double bcol = s->b_col;
            size_t r;
            for (r = start; r < end; r++) {
                double* row = A + r * p;
                double f = row[col] * inv_piv;
                row[col] = 0.0;
                if (f != 0.0) {
                    dyn_ml_axpy(row + col + 1u, -f, piv_row, rem);
                    b[r] -= f * bcol;
                }
            }
        }
        mlk_par_barrier(bar);
    }
}

int dyn_solve(double* A, double* b, size_t p, double min_pivot)
{
    size_t r;

    if (p == 0u)
        return 0;

    if (p >= 128u) {
        unsigned nw = mlk_par_plan(p, 64u, 0u);
        if (nw > 1u) {
            mlk_solve_par_t s;
            s.A = A;
            s.b = b;
            s.p = p;
            s.min_pivot = min_pivot;
            s.status = 0;
            s.col = 0;
            s.pivot_val = 1.0;
            s.b_col = 0.0;
            mlk_par_run(nw, mlk_solve_worker, &s);
            if (s.status != 0)
                return -1;
            goto back_sub;
        }
    }

    {
        size_t col, c, pivot;
        for (col = 0; col < p; col++) {
            double maxv = fabs(A[col * p + col]);
            double bcol;
            const double* piv_row;
            size_t rem;
            pivot = col;
            for (r = col + 1u; r < p; r++) {
                double v = fabs(A[r * p + col]);
                if (v > maxv) {
                    maxv = v;
                    pivot = r;
                }
            }
            if (!(maxv > 0.0) || !isfinite(maxv) || maxv < min_pivot)
                return -1;
            if (pivot != col) {
                double* r_col = A + col * p;
                double* r_piv = A + pivot * p;
                for (c = col; c < p; c++) {
                    double t = r_col[c];
                    r_col[c] = r_piv[c];
                    r_piv[c] = t;
                }
                {
                    double tb = b[col];
                    b[col] = b[pivot];
                    b[pivot] = tb;
                }
            }
            double piv = A[col * p + col];
            bcol = b[col];
            piv_row = A + col * p + col + 1u;
            rem = p - col - 1u;
            for (r = col + 1u; r < p; r++) {
                double* row = A + r * p;
                double f = row[col] / piv;
                row[col] = 0.0;
                if (f != 0.0) {
                    dyn_ml_axpy(row + col + 1u, -f, piv_row, rem);
                    b[r] -= f * bcol;
                }
            }
        }
    }

back_sub:
    for (r = p; r-- > 0;) {
        const double* row = A + r * p;
        double sum = (r + 1u < p) ? dyn_ml_dot(row + r + 1u, b + r + 1u, p - r - 1u) : 0.0;
        b[r] = (b[r] - sum) / row[r];
    }
    return 0;
}

// Blocked right-looking LDL^T solve (square-root-free Cholesky: L * D * L^T * x = b).
// Reads ONLY upper triangle + diagonal of A; writes ONLY strict lower triangle
// of A (leaving upper triangle + diagonal untouched so callers can retry with
// ridge without keeping an O(p^2) Asave backup!). Does NOT touch b on failure.
// Uses pure rational arithmetic (zero sqrt()) so small exact integer systems
// stay bit-exact while large SPD systems run at blocked AVX2+FMA GEMM speed.

#define MLK_CHOL_NB 64u

typedef struct {
    double* A;
    // (p - r0) x kb panel holding W21 = L21 * D1
    double* W;
    const double* diag;
    size_t p;
    size_t k0;
    size_t kb;
} mlk_ldlt_trsm_t;

static void mlk_ldlt_trsm_worker(void* arg, unsigned worker, unsigned nworkers,
    mlk_par_ctx_t* bar)
{
    const mlk_ldlt_trsm_t* s = (const mlk_ldlt_trsm_t*)arg;
    double* A = s->A;
    double* W = s->W;
    const double* diag = s->diag;
    size_t p = s->p;
    size_t k0 = s->k0;
    size_t kb = s->kb;
    size_t r0 = k0 + kb;
    size_t rem = p - r0;
    size_t i_start = r0 + (rem * (size_t)worker) / (size_t)nworkers;
    size_t i_end = r0 + (rem * (size_t)(worker + 1u)) / (size_t)nworkers;
    size_t i, j;

    (void)bar;
    for (i = i_start; i + 4u <= i_end; i += 4u) {
        double* l0 = A + i * p + k0;
        double* l1 = A + (i + 1u) * p + k0;
        double* l2 = A + (i + 2u) * p + k0;
        double* l3 = A + (i + 3u) * p + k0;
        double* w0 = W + (i - r0) * kb;
        double* w1 = w0 + kb;
        double* w2 = w1 + kb;
        double* w3 = w2 + kb;
        for (j = 0; j < kb; j++) {
            double inv = 1.0 / diag[k0 + j];
            if (j > 0u) {
                double d4[4];
                mlk_dot4(w0, w1, w2, w3, A + (k0 + j) * p + k0, j, d4);
                w0[j] = l0[j] - d4[0];
                w1[j] = l1[j] - d4[1];
                w2[j] = l2[j] - d4[2];
                w3[j] = l3[j] - d4[3];
            } else {
                w0[0] = l0[0];
                w1[0] = l1[0];
                w2[0] = l2[0];
                w3[0] = l3[0];
            }
            l0[j] = w0[j] * inv;
            l1[j] = w1[j] * inv;
            l2[j] = w2[j] * inv;
            l3[j] = w3[j] * inv;
        }
    }
    for (; i < i_end; i++) {
        double* li = A + i * p + k0;
        double* wi = W + (i - r0) * kb;
        for (j = 0; j < kb; j++) {
            double v = li[j];
            if (j > 0u)
                v -= dyn_ml_dot(wi, A + (k0 + j) * p + k0, j);
            wi[j] = v;
            li[j] = v / diag[k0 + j];
        }
    }
}

static void mlk_ldlt_syrk_lower(double* A, double* diag, const double* W,
    size_t p, size_t k0, size_t r0, size_t kb, size_t start, size_t len)
{
    if (len <= 64u) {
        size_t i, j;
        for (i = start; i < start + len; i++) {
            const double* li = A + i * p + k0;
            const double* wi = W + (i - r0) * kb;
            double* row_i = A + i * p;
            diag[i] -= dyn_ml_dot(li, wi, kb);
            for (j = start; j + 4u <= i; j += 4u) {
                double d4[4];
                mlk_dot4(W + (j - r0) * kb, W + (j + 1u - r0) * kb,
                    W + (j + 2u - r0) * kb, W + (j + 3u - r0) * kb,
                    li, kb, d4);
                row_i[j] -= d4[0];
                row_i[j + 1u] -= d4[1];
                row_i[j + 2u] -= d4[2];
                row_i[j + 3u] -= d4[3];
            }
            for (; j < i; j++)
                row_i[j] -= dyn_ml_dot(li, W + (j - r0) * kb, kb);
        }
        return;
    }
    {
        size_t half = len / 2u;
        mlk_gemm_nt(A + (start + half) * p + k0, p,
            W + (start - r0) * kb, kb,
            A + (start + half) * p + start, p,
            len - half, half, kb, -1.0, 1.0);
        mlk_ldlt_syrk_lower(A, diag, W, p, k0, r0, kb, start, half);
        mlk_ldlt_syrk_lower(A, diag, W, p, k0, r0, kb, start + half, len - half);
    }
}

int mlk_cholesky_solve(double* A, double* b, size_t p, double min_pivot)
{
    double diag_stk[256];
    double* diag = diag_stk;
    double* W = NULL;
    double col_v[MLK_CHOL_NB];
    size_t i, j, k0;

    if (p == 0u)
        return 0;
    if (p > 256u) {
        diag = (double*)malloc(p * sizeof(double));
        if (!diag)
            return -1;
    }
    if (p > MLK_CHOL_NB) {
        W = (double*)malloc((p - MLK_CHOL_NB) * MLK_CHOL_NB * sizeof(double));
        if (!W) {
            if (diag != diag_stk)
                free(diag);
            return -1;
        }
    }

    // Copy diagonal into diag[] and upper triangle into strict lower triangle.
    // Upper triangle and diagonal of A are never written again.
    for (i = 0; i < p; i++) {
        diag[i] = A[i * p + i];
        for (j = i + 1u; j < p; j++)
            A[j * p + i] = A[i * p + j];
    }

    for (k0 = 0; k0 < p; k0 += MLK_CHOL_NB) {
        size_t kb = (p - k0 < MLK_CHOL_NB) ? (p - k0) : MLK_CHOL_NB;
        size_t k;

        /* 1. Unblocked LDL^T on diagonal panel [k0 .. k0+kb) */
        for (k = k0; k < k0 + kb; k++) {
            double d = diag[k];
            if (!(d > 0.0) || !isfinite(d) || d < min_pivot) {
                free(W);
                if (diag != diag_stk)
                    free(diag);
                return -1;
            }
            for (i = k + 1u; i < k0 + kb; i++) {
                double v = A[i * p + k];
                col_v[i - k0] = v;
                A[i * p + k] = v / d;
            }
            for (i = k + 1u; i < k0 + kb; i++) {
                double lik = A[i * p + k];
                diag[i] -= lik * col_v[i - k0];
                if (i > k + 1u)
                    dyn_ml_axpy(A + i * p + k + 1u, -lik, col_v + (k + 1u - k0),
                        i - (k + 1u));
            }
        }

        if (k0 + kb < p) {
            size_t r0 = k0 + kb;
            size_t rem = p - r0;
            mlk_ldlt_trsm_t ts;
            unsigned nw;
            ts.A = A;
            ts.W = W;
            ts.diag = diag;
            ts.p = p;
            ts.k0 = k0;
            ts.kb = kb;

            /* 2. Panel solve: W21 * L11^T = A21, L21 = W21 * D1^{-1} */
            nw = (rem >= 96u) ? mlk_par_plan(rem, 48u, 0u) : 1u;
            mlk_par_run(nw, mlk_ldlt_trsm_worker, &ts);

            /* 3. Trailing symmetric rank-k update: A22 -= L21 * W21^T */
            mlk_ldlt_syrk_lower(A, diag, W, p, k0, r0, kb, r0, rem);
        }
    }

    free(W);

    /* Forward solve: L * y = b (unit lower triangular, unit-stride SIMD dot) */
    for (i = 1u; i < p; i++)
        b[i] -= dyn_ml_dot(A + i * p, b, i);

    /* Diagonal solve: D * z = y */
    for (i = 0; i < p; i++)
        b[i] /= diag[i];

    /* Backward solve: L^T * x = z (unit upper triangular, unit-stride SIMD axpy) */
    for (i = p; i-- > 1u;) {
        double xi = b[i];
        if (xi != 0.0)
            dyn_ml_axpy(b, -xi, A + i * p, i);
    }

    if (diag != diag_stk)
        free(diag);

    for (i = 0; i < p; i++)
        if (!isfinite(b[i]))
            return -1;
    return 0;
}

// Symmetric eigensolver: Householder tridiagonalization + implicit shifted QL
// Stores eigenvectors as ROWS of V (matching dyn_jacobi / ml-pca.c convention)
// so every Householder matvec, rank-2 update, Q accumulation, and QL Givens
// rotation operates on unit-stride contiguous rows with SIMD + parallelism.

typedef struct {
    double* V;
    double* evals;
    double* e;
    double* pvec;
    double* qvec;
    double* dot_part;
    size_t p;
} mlk_tred_par_t;

static void mlk_tred_worker(void* arg, unsigned worker, unsigned nworkers,
    mlk_par_ctx_t* bar)
{
    mlk_tred_par_t* s = (mlk_tred_par_t*)arg;
    double* V = s->V;
    double* evals = s->evals;
    double* e = s->e;
    double* pvec = s->pvec;
    double* qvec = s->qvec;
    size_t p = s->p;
    size_t i;

    for (i = p; i-- > 1u;) {
        size_t l = i - 1u;
        // length of active vector 0..l
        size_t n = i;
        double* u = V + i * p;
        double h;

        if (worker == 0u) {
            double scale = 0.0;
            size_t k;
            if (l > 0u) {
                for (k = 0; k < n; k++)
                    scale += fabs(u[k]);
            }
            if (l == 0u || scale == 0.0) {
                e[i] = u[l];
                evals[i] = 0.0;
            } else {
                double inv_sc = 1.0 / scale;
                double h0 = 0.0, f, g;
                for (k = 0; k < n; k++) {
                    double uk = u[k] * inv_sc;
                    u[k] = uk;
                    h0 += uk * uk;
                }
                f = u[l];
                g = (f >= 0.0) ? -sqrt(h0) : sqrt(h0);
                e[i] = scale * g;
                h0 -= f * g;
                u[l] = f - g;
                evals[i] = h0;
            }
        }
        mlk_par_barrier(bar);
        h = evals[i];
        if (h != 0.0) {
            /* 1. pvec = (1 / h) * V[0..l, 0..l] * u, plus partial dot(u, pvec) */
            {
                size_t j0 = (n * (size_t)worker) / (size_t)nworkers;
                size_t j1 = (n * (size_t)(worker + 1u)) / (size_t)nworkers;
                double inv_h = 1.0 / h;
                double ldot = 0.0;
                size_t j = j0;
                for (; j + 4u <= j1; j += 4u) {
                    double d4[4];
                    mlk_dot4(V + j * p, V + (j + 1u) * p,
                        V + (j + 2u) * p, V + (j + 3u) * p,
                        u, n, d4);
                    pvec[j] = d4[0] * inv_h;
                    pvec[j + 1u] = d4[1] * inv_h;
                    pvec[j + 2u] = d4[2] * inv_h;
                    pvec[j + 3u] = d4[3] * inv_h;
                    ldot += u[j] * pvec[j] + u[j + 1u] * pvec[j + 1u]
                        + u[j + 2u] * pvec[j + 2u] + u[j + 3u] * pvec[j + 3u];
                }
                for (; j < j1; j++) {
                    double pj = dyn_ml_dot(V + j * p, u, n) * inv_h;
                    pvec[j] = pj;
                    ldot += u[j] * pj;
                }
                s->dot_part[worker] = ldot;
            }
            mlk_par_barrier(bar);

            if (worker == 0u) {
                double hh = 0.0;
                unsigned w;
                size_t k;
                for (w = 0; w < nworkers; w++)
                    hh += s->dot_part[w];
                hh /= (2.0 * h);
                for (k = 0; k < n; k++)
                    qvec[k] = pvec[k] - hh * u[k];
            }
            mlk_par_barrier(bar);

            /* 2. Symmetric rank-2 update: V[0..l, 0..l] -= u * q^T + q * u^T */
            {
                size_t j0 = (n * (size_t)worker) / (size_t)nworkers;
                size_t j1 = (n * (size_t)(worker + 1u)) / (size_t)nworkers;
                size_t j;
                for (j = j0; j < j1; j++)
                    mlk_rank2_row(V + j * p, u[j], qvec, qvec[j], u, n);
            }
            mlk_par_barrier(bar);
        }
    }

    if (worker == 0u) {
        e[0] = 0.0;
        evals[0] = V[0];
        V[0] = 1.0;
    }
    mlk_par_barrier(bar);

    /* 3. Accumulate Q^T = P_1 * P_2 * ... * P_{p-1} into rows of V */
    for (i = 1u; i < p; i++) {
        double h = evals[i];
        if (h != 0.0) {
            const double* u = V + i * p;
            double inv_h = 1.0 / h;
            size_t j0 = (i * (size_t)worker) / (size_t)nworkers;
            size_t j1 = (i * (size_t)(worker + 1u)) / (size_t)nworkers;
            size_t j = j0;
            for (; j + 4u <= j1; j += 4u) {
                double d4[4];
                mlk_dot4(V + j * p, V + (j + 1u) * p,
                    V + (j + 2u) * p, V + (j + 3u) * p,
                    u, i, d4);
                dyn_ml_axpy(V + j * p, -d4[0] * inv_h, u, i);
                dyn_ml_axpy(V + (j + 1u) * p, -d4[1] * inv_h, u, i);
                dyn_ml_axpy(V + (j + 2u) * p, -d4[2] * inv_h, u, i);
                dyn_ml_axpy(V + (j + 3u) * p, -d4[3] * inv_h, u, i);
            }
            for (; j < j1; j++) {
                double g = dyn_ml_dot(V + j * p, u, i) * inv_h;
                dyn_ml_axpy(V + j * p, -g, u, i);
            }
            mlk_par_barrier(bar);
        }
        if (worker == 0u) {
            size_t k;
            evals[i] = V[i * p + i];
            V[i * p + i] = 1.0;
            for (k = 0; k < i; k++) {
                V[i * p + k] = 0.0;
                V[k * p + i] = 0.0;
            }
        }
        mlk_par_barrier(bar);
    }
}

int mlk_sym_eig(double* A, double* evals, double* V, size_t p)
{
    double* buf;
    double *e, *pvec, *qvec;
    double dot_part[64];
    size_t i, l;
    unsigned nw;

    if (p == 0u)
        return 0;
    if (p == 1u) {
        evals[0] = A[0];
        V[0] = 1.0;
        return 0;
    }

    buf = (double*)malloc(3u * p * sizeof(double));
    if (!buf)
        return -1;
    e = buf;
    pvec = buf + p;
    qvec = buf + 2u * p;

    memcpy(V, A, p * p * sizeof(double));

    nw = (p >= 384u) ? mlk_par_plan(p, 128u, 64u) : 1u;
    if (nw > 64u)
        nw = 64u;
    {
        mlk_tred_par_t s;
        s.V = V;
        s.evals = evals;
        s.e = e;
        s.pvec = pvec;
        s.qvec = qvec;
        s.dot_part = dot_part;
        s.p = p;
        mlk_par_run(nw, mlk_tred_worker, &s);
    }

    /* Shift subdiagonal e[1..p-1] -> e[0..p-2], e[p-1] = 0 */
    for (i = 1u; i < p; i++)
        e[i - 1u] = e[i];
    e[p - 1u] = 0.0;

    /* Implicit shifted QL (tql2) updating row-contiguous V */
    for (l = 0; l < p; l++) {
        int iter = 0;
        size_t m;
        do {
            for (m = l; m + 1u < p; m++) {
                double dd = fabs(evals[m]) + fabs(evals[m + 1u]);
                if (fabs(e[m]) <= DBL_EPSILON * dd || fabs(e[m]) == 0.0)
                    break;
            }
            if (m != l) {
                double g, r, s, c, p_val;
                size_t ii;
                int deflated = 0;
                if (++iter > 60) {
                    free(buf);
                    return -1;
                }
                g = (evals[l + 1u] - evals[l]) / (2.0 * e[l]);
                r = hypot(g, 1.0);
                g = evals[m] - evals[l] + e[l] / (g + ((g >= 0.0) ? r : -r));
                s = 1.0;
                c = 1.0;
                p_val = 0.0;
                for (ii = m; ii-- > l;) {
                    double f = s * e[ii];
                    double b = c * e[ii];
                    r = hypot(f, g);
                    e[ii + 1u] = r;
                    if (r == 0.0) {
                        evals[ii + 1u] -= p_val;
                        e[m] = 0.0;
                        deflated = 1;
                        break;
                    }
                    s = f / r;
                    c = g / r;
                    g = evals[ii + 1u] - p_val;
                    r = (evals[ii] - g) * s + 2.0 * c * b;
                    p_val = s * r;
                    evals[ii + 1u] = g + p_val;
                    g = c * r - b;
                    mlk_givens_rows(V + ii * p, V + (ii + 1u) * p, c, s, p);
                }
                if (!deflated) {
                    evals[l] -= p_val;
                    e[l] = g;
                    e[m] = 0.0;
                }
            }
        } while (m != l);
    }

    free(buf);
    for (i = 0; i < p; i++)
        if (!isfinite(evals[i]))
            return -1;
    return 0;
}

// Cyclic Jacobi eigensolver (retained for test_mlk_core + fallback; SIMD rows)

void dyn_jacobi(double* A, double* V, size_t p)
{
    size_t i, j, k, sweep;
    double prev_off = HUGE_VAL;

    memset(V, 0, p * p * sizeof(double));
    for (i = 0; i < p; i++)
        V[i * p + i] = 1.0;

    for (sweep = 0; sweep < DYN_JACOBI_SWEEPS; sweep++) {
        double off = 0.0;
        for (i = 0; i < p; i++)
            for (j = i + 1u; j < p; j++)
                off += A[i * p + j] * A[i * p + j];
        if (off <= 1e-300 || (sweep >= 2u && off >= prev_off))
            break;
        prev_off = off;
        for (i = 0; i < p; i++) {
            for (j = i + 1u; j < p; j++) {
                double aij = A[i * p + j];
                double theta, t, c, s;
                if (fabs(aij) <= 1e-300)
                    continue;
                theta = (A[j * p + j] - A[i * p + i]) / (2.0 * aij);
                t = (theta >= 0.0 ? 1.0 : -1.0) / (fabs(theta) + sqrt(theta * theta + 1.0));
                c = 1.0 / sqrt(t * t + 1.0);
                s = t * c;
                {
                    double aii = A[i * p + i], aij0 = A[i * p + j], aji = A[j * p + i], ajj = A[j * p + j];
                    double bii = c * aii - s * aij0, bij = s * aii + c * aij0;
                    double bji = c * aji - s * ajj, bjj = s * aji + c * ajj;
                    mlk_givens_rows(A + i * p, A + j * p, c, s, p);
                    A[i * p + i] = c * bii - s * bji;
                    A[j * p + i] = s * bii + c * bji;
                    A[i * p + j] = c * bij - s * bjj;
                    A[j * p + j] = s * bij + c * bjj;
                    for (k = 0; k < i; k++) {
                        A[k * p + i] = A[i * p + k];
                        A[k * p + j] = A[j * p + k];
                    }
                    for (k = i + 1u; k < j; k++) {
                        A[k * p + i] = A[i * p + k];
                        A[k * p + j] = A[j * p + k];
                    }
                    for (k = j + 1u; k < p; k++) {
                        A[k * p + i] = A[i * p + k];
                        A[k * p + j] = A[j * p + k];
                    }
                }
                mlk_givens_rows(V + i * p, V + j * p, c, s, p);
            }
        }
    }
}
