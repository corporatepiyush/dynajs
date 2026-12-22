#include "../dyn-lak.h"
#include "../dyn-par.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

static double dot_f64(const double* a, const double* b, size_t n)
{
    double s0 = 0.0, s1 = 0.0, s2 = 0.0, s3 = 0.0;
    size_t i = 0;
    for (; i + 4u <= n; i += 4u) {
        s0 += a[i] * b[i];
        s1 += a[i + 1u] * b[i + 1u];
        s2 += a[i + 2u] * b[i + 2u];
        s3 += a[i + 3u] * b[i + 3u];
    }
    for (; i < n; i++)
        s0 += a[i] * b[i];
    return (s0 + s1) + (s2 + s3);
}

static double norm2_f64(const double* a, size_t n)
{
    return sqrt(dot_f64(a, a, n));
}

typedef struct {
    const lak_csr_view_t* a;
    const double* x;
    double* y;
} spmv_par_t;

static void spmv_worker(void* arg, unsigned worker, unsigned nworkers, dyn_par_t* par)
{
    spmv_par_t* s = (spmv_par_t*)arg;
    size_t r0 = (s->a->rows * worker) / nworkers;
    size_t r1 = (s->a->rows * (worker + 1u)) / nworkers;
    size_t i;
    (void)par;
    for (i = r0; i < r1; i++) {
        size_t p = s->a->ptr[i], pe = s->a->ptr[i + 1u];
        double sum = 0.0;
        for (; p < pe; p++)
            sum += s->a->val[p] * s->x[s->a->col[p]];
        s->y[i] = sum;
    }
}

int lak_csr_spmv(const lak_csr_view_t* a, const double* x, double* y)
{
    size_t i;
    unsigned nw;
    if (!a || (a->rows && !y) || (a->cols && !x))
        return LAK_EINVAL;
    if (a->rows == 0)
        return LAK_OK;
    nw = a->nnz >= 16384u ? dyn_par_plan(a->rows, 256u, 0) : 1u;
    if (nw > 1u) {
        spmv_par_t ctx = { a, x, y };
        dyn_par_run(nw, spmv_worker, &ctx);
        return LAK_OK;
    }
    for (i = 0; i < a->rows; i++) {
        size_t p = a->ptr[i], pe = a->ptr[i + 1u];
        double sum = 0.0;
        for (; p < pe; p++)
            sum += a->val[p] * x[a->col[p]];
        y[i] = sum;
    }
    return LAK_OK;
}

int lak_csr_spmm(const lak_csr_view_t* a, size_t nrhs, const double* b, double* c)
{
    size_t i, k;
    if (!a || (a->rows && nrhs && !c) || (a->cols && nrhs && !b))
        return LAK_EINVAL;
    for (i = 0; i < a->rows; i++) {
        double* ci = c + i * nrhs;
        size_t p = a->ptr[i], pe = a->ptr[i + 1u];
        memset(ci, 0, nrhs * sizeof(double));
        for (; p < pe; p++) {
            double v = a->val[p];
            const double* bk = b + (size_t)a->col[p] * nrhs;
            for (k = 0; k < nrhs; k++)
                ci[k] += v * bk[k];
        }
    }
    return LAK_OK;
}

typedef struct {
    uint32_t col;
    double val;
} csr_pair_t;

static int cmp_csr_pair(const void* a, const void* b)
{
    const csr_pair_t* x = (const csr_pair_t*)a;
    const csr_pair_t* y = (const csr_pair_t*)b;
    return x->col < y->col ? -1 : x->col > y->col ? 1 : 0;
}

typedef struct {
    int kind;
    size_t n;
    double* inv_diag;
    size_t* ptr;
    uint32_t* col;
    double* val;
    size_t* diag_pos;
    /* Lower triangle & its transpose U = L^T for IC(0). */
    size_t* lt_ptr;
    uint32_t* lt_col;
    double* lt_val;
} lak_pre_t;

static void lak_pre_free(lak_pre_t* p)
{
    if (!p)
        return;
    free(p->inv_diag);
    free(p->ptr);
    free(p->col);
    free(p->val);
    free(p->diag_pos);
    free(p->lt_ptr);
    free(p->lt_col);
    free(p->lt_val);
    memset(p, 0, sizeof *p);
}

static int find_col_bsearch(const uint32_t* cols, size_t lo, size_t hi, uint32_t target, size_t* out_idx)
{
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2u;
        uint32_t c = cols[mid];
        if (c == target) {
            *out_idx = mid;
            return 1;
        }
        if (c < target)
            lo = mid + 1u;
        else
            hi = mid;
    }
    return 0;
}

static int lak_pre_build(const lak_csr_view_t* a, int kind, lak_pre_t* out)
{
    size_t n = a->rows, i;
    memset(out, 0, sizeof *out);
    out->kind = kind;
    out->n = n;
    if (kind == LAK_PRE_NONE || n == 0)
        return LAK_OK;

    if (kind == LAK_PRE_JACOBI) {
        out->inv_diag = (double*)malloc(n * sizeof(double));
        if (!out->inv_diag)
            return LAK_ENOMEM;
        for (i = 0; i < n; i++) {
            double d = 0.0;
            size_t p;
            for (p = a->ptr[i]; p < a->ptr[i + 1u]; p++)
                if (a->col[p] == i)
                    d += a->val[p];
            out->inv_diag[i] = fabs(d) > 1e-30 ? 1.0 / d : 1.0;
        }
        return LAK_OK;
    }

    /* Build sorted, duplicate-deduped CSR structure matching sparsity pattern of A. */
    out->ptr = (size_t*)calloc(n + 1u, sizeof(size_t));
    out->diag_pos = (size_t*)malloc(n * sizeof(size_t));
    size_t max_row = 0;
    for (i = 0; i < n; i++) {
        size_t len = a->ptr[i + 1u] - a->ptr[i];
        if (len > max_row)
            max_row = len;
    }
    csr_pair_t* scratch = (csr_pair_t*)malloc((max_row ? max_row : 1u) * sizeof(csr_pair_t));
    size_t cap_nnz = a->nnz + n;
    out->col = (uint32_t*)malloc((cap_nnz ? cap_nnz : 1u) * sizeof(uint32_t));
    out->val = (double*)malloc((cap_nnz ? cap_nnz : 1u) * sizeof(double));
    if (!out->ptr || !out->diag_pos || !scratch || !out->col || !out->val) {
        free(scratch);
        lak_pre_free(out);
        return LAK_ENOMEM;
    }

    size_t pos = 0;
    for (i = 0; i < n; i++) {
        size_t p0 = a->ptr[i], p1 = a->ptr[i + 1u], raw_m = p1 - p0, k, w = 0;
        int has_diag = 0;
        for (k = 0; k < raw_m; k++) {
            scratch[k].col = a->col[p0 + k];
            scratch[k].val = a->val[p0 + k];
        }
        if (raw_m > 1u)
            qsort(scratch, raw_m, sizeof(csr_pair_t), cmp_csr_pair);
        out->ptr[i] = pos;
        for (k = 0; k < raw_m; k++) {
            if (kind == LAK_PRE_IC0 && scratch[k].col > (uint32_t)i)
                continue;
            if (w > 0 && out->col[pos - 1u] == scratch[k].col) {
                out->val[pos - 1u] += scratch[k].val;
            } else {
                if (scratch[k].col == (uint32_t)i)
                    has_diag = 1;
                out->col[pos] = scratch[k].col;
                out->val[pos] = scratch[k].val;
                pos++;
                w++;
            }
        }
        if (!has_diag) {
            free(scratch);
            lak_pre_free(out);
            return kind == LAK_PRE_IC0 ? LAK_ENOTSPD : LAK_ESINGULAR;
        }
        /* Locate diagonal index in sorted row. */
        {
            size_t dp = 0;
            if (!find_col_bsearch(out->col, out->ptr[i], pos, (uint32_t)i, &dp)) {
                free(scratch);
                lak_pre_free(out);
                return LAK_ESINGULAR;
            }
            out->diag_pos[i] = dp;
        }
    }
    out->ptr[n] = pos;
    free(scratch);

    if (kind == LAK_PRE_ILU0) {
        for (i = 0; i < n; i++) {
            size_t dp_i = out->diag_pos[i];
            size_t p;
            for (p = out->ptr[i]; p < dp_i; p++) {
                size_t k = out->col[p];
                double ukk = out->val[out->diag_pos[k]];
                if (!(fabs(ukk) > 1e-30)) {
                    lak_pre_free(out);
                    return LAK_ESINGULAR;
                }
                out->val[p] /= ukk;
                double lik = out->val[p];
                size_t q, u_k_start = out->diag_pos[k] + 1u, u_k_end = out->ptr[k + 1u];
                for (q = p + 1u; q < out->ptr[i + 1u]; q++) {
                    size_t match = 0;
                    if (find_col_bsearch(out->col, u_k_start, u_k_end, out->col[q], &match))
                        out->val[q] -= lik * out->val[match];
                }
            }
            if (!(fabs(out->val[dp_i]) > 1e-30)) {
                lak_pre_free(out);
                return LAK_ESINGULAR;
            }
        }
        return LAK_OK;
    }

    if (kind == LAK_PRE_IC0) {
        for (i = 0; i < n; i++) {
            size_t dp_i = out->diag_pos[i];
            size_t p;
            for (p = out->ptr[i]; p < dp_i; p++) {
                size_t k = out->col[p];
                double lkk = out->val[out->diag_pos[k]];
                double s = out->val[p];
                size_t pi = out->ptr[i], pk = out->ptr[k];
                size_t pk_end = out->diag_pos[k];
                while (pi < p && pk < pk_end) {
                    if (out->col[pi] == out->col[pk]) {
                        s -= out->val[pi] * out->val[pk];
                        pi++;
                        pk++;
                    } else if (out->col[pi] < out->col[pk]) {
                        pi++;
                    } else {
                        pk++;
                    }
                }
                out->val[p] = s / lkk;
            }
            {
                double s = out->val[dp_i];
                for (p = out->ptr[i]; p < dp_i; p++)
                    s -= out->val[p] * out->val[p];
                if (!(s > 0.0) || !isfinite(s)) {
                    lak_pre_free(out);
                    return LAK_ENOTSPD;
                }
                out->val[dp_i] = sqrt(s);
            }
        }
        /* Build L^T CSR for fast backward solve. */
        size_t lnnz = out->ptr[n];
        out->lt_ptr = (size_t*)calloc(n + 1u, sizeof(size_t));
        out->lt_col = (uint32_t*)malloc((lnnz ? lnnz : 1u) * sizeof(uint32_t));
        out->lt_val = (double*)malloc((lnnz ? lnnz : 1u) * sizeof(double));
        size_t* cur = (size_t*)malloc((n + 1u) * sizeof(size_t));
        if (!out->lt_ptr || !out->lt_col || !out->lt_val || !cur) {
            free(cur);
            lak_pre_free(out);
            return LAK_ENOMEM;
        }
        for (i = 0; i < lnnz; i++)
            out->lt_ptr[out->col[i] + 1u]++;
        for (i = 1; i <= n; i++)
            out->lt_ptr[i] += out->lt_ptr[i - 1u];
        memcpy(cur, out->lt_ptr, (n + 1u) * sizeof(size_t));
        for (i = 0; i < n; i++) {
            size_t p;
            for (p = out->ptr[i]; p < out->ptr[i + 1u]; p++) {
                size_t c = out->col[p];
                size_t dst = cur[c]++;
                out->lt_col[dst] = (uint32_t)i;
                out->lt_val[dst] = out->val[p];
            }
        }
        free(cur);
        return LAK_OK;
    }

    return LAK_EINVAL;
}

static void lak_pre_apply(const lak_pre_t* p, const double* r, double* z)
{
    size_t n = p->n, i;
    if (p->kind == LAK_PRE_NONE) {
        memcpy(z, r, n * sizeof(double));
        return;
    }
    if (p->kind == LAK_PRE_JACOBI) {
        for (i = 0; i < n; i++)
            z[i] = p->inv_diag[i] * r[i];
        return;
    }
    if (p->kind == LAK_PRE_ILU0) {
        for (i = 0; i < n; i++) {
            double s0 = r[i], s1 = 0.0;
            size_t dp = p->diag_pos[i], q = p->ptr[i];
            for (; q + 2u <= dp; q += 2u) {
                s0 -= p->val[q] * z[p->col[q]];
                s1 -= p->val[q + 1u] * z[p->col[q + 1u]];
            }
            for (; q < dp; q++)
                s0 -= p->val[q] * z[p->col[q]];
            z[i] = s0 + s1;
        }
        for (i = n; i-- > 0;) {
            double s0 = z[i], s1 = 0.0;
            size_t dp = p->diag_pos[i], q = dp + 1u, qe = p->ptr[i + 1u];
            for (; q + 2u <= qe; q += 2u) {
                s0 -= p->val[q] * z[p->col[q]];
                s1 -= p->val[q + 1u] * z[p->col[q + 1u]];
            }
            for (; q < qe; q++)
                s0 -= p->val[q] * z[p->col[q]];
            z[i] = (s0 + s1) / p->val[dp];
        }
        return;
    }
    if (p->kind == LAK_PRE_IC0) {
        for (i = 0; i < n; i++) {
            double s0 = r[i], s1 = 0.0;
            size_t dp = p->diag_pos[i], q = p->ptr[i];
            for (; q + 2u <= dp; q += 2u) {
                s0 -= p->val[q] * z[p->col[q]];
                s1 -= p->val[q + 1u] * z[p->col[q + 1u]];
            }
            for (; q < dp; q++)
                s0 -= p->val[q] * z[p->col[q]];
            z[i] = (s0 + s1) / p->val[dp];
        }
        for (i = n; i-- > 0;) {
            double s0 = z[i], s1 = 0.0;
            size_t q = p->lt_ptr[i], qe = p->lt_ptr[i + 1u];
            double diag = p->lt_val[q];
            for (q = q + 1u; q + 2u <= qe; q += 2u) {
                s0 -= p->lt_val[q] * z[p->lt_col[q]];
                s1 -= p->lt_val[q + 1u] * z[p->lt_col[q + 1u]];
            }
            for (; q < qe; q++)
                s0 -= p->lt_val[q] * z[p->lt_col[q]];
            z[i] = (s0 + s1) / diag;
        }
    }
}

int lak_csr_cg(const lak_csr_view_t* a, const double* b, double* x, int precond, double tol, size_t max_iter,
    int* converged_out, size_t* iters_out, double* res_out)
{
    size_t n, k;
    double *r = NULL, *z = NULL, *p = NULL, *ap = NULL;
    lak_pre_t pre = { 0 };
    double bnorm, thresh, rz, r_norm = 0.0;
    int rc, conv = 0;

    if (!a || a->rows != a->cols || !b || !x || tol <= 0.0)
        return LAK_EINVAL;
    if (precond != LAK_PRE_NONE && precond != LAK_PRE_JACOBI && precond != LAK_PRE_IC0)
        return LAK_EINVAL;
    n = a->rows;
    if (n == 0) {
        if (converged_out) *converged_out = 1;
        if (iters_out) *iters_out = 0;
        if (res_out) *res_out = 0.0;
        return LAK_OK;
    }
    if (max_iter == 0) max_iter = n * 2u;
    r = (double*)malloc(n * sizeof(double));
    z = (double*)malloc(n * sizeof(double));
    p = (double*)malloc(n * sizeof(double));
    ap = (double*)malloc(n * sizeof(double));
    if (!r || !z || !p || !ap) {
        free(r); free(z); free(p); free(ap);
        return LAK_ENOMEM;
    }
    rc = lak_pre_build(a, precond, &pre);
    if (rc != LAK_OK) {
        lak_pre_free(&pre);
        free(r); free(z); free(p); free(ap);
        return rc;
    }

    bnorm = norm2_f64(b, n);
    thresh = bnorm > 0.0 ? tol * bnorm : tol;
    lak_csr_spmv(a, x, ap);
    for (k = 0; k < n; k++)
        r[k] = b[k] - ap[k];
    r_norm = norm2_f64(r, n);
    size_t iters = 0;
    if (r_norm <= thresh) {
        conv = 1;
    } else {
        lak_pre_apply(&pre, r, z);
        memcpy(p, z, n * sizeof(double));
        rz = dot_f64(r, z, n);
        for (iters = 1u; iters <= max_iter; iters++) {
            double pap, alpha, rz_new, beta;
            lak_csr_spmv(a, p, ap);
            pap = dot_f64(p, ap, n);
            if (!(pap > 0.0) || !isfinite(pap)) {
                lak_pre_free(&pre);
                free(r); free(z); free(p); free(ap);
                return LAK_ENOTSPD;
            }
            alpha = rz / pap;
            for (k = 0; k < n; k++) {
                x[k] += alpha * p[k];
                r[k] -= alpha * ap[k];
            }
            r_norm = norm2_f64(r, n);
            if (r_norm <= thresh) {
                conv = 1;
                break;
            }
            lak_pre_apply(&pre, r, z);
            rz_new = dot_f64(r, z, n);
            if (!(fabs(rz) > 1e-300))
                break;
            beta = rz_new / rz;
            for (k = 0; k < n; k++)
                p[k] = z[k] + beta * p[k];
            rz = rz_new;
        }
        if (iters > max_iter)
            iters = max_iter;
    }
    if (converged_out) *converged_out = conv;
    if (iters_out) *iters_out = iters;
    if (res_out) *res_out = bnorm > 0.0 ? r_norm / bnorm : r_norm;
    lak_pre_free(&pre);
    free(r); free(z); free(p); free(ap);
    return LAK_OK;
}

int lak_csr_bicgstab(const lak_csr_view_t* a, const double* b, double* x, int precond, double tol, size_t max_iter,
    int* converged_out, size_t* iters_out, double* res_out)
{
    size_t n, k;
    double *r = NULL, *rhat = NULL, *p = NULL, *v = NULL, *s = NULL, *t = NULL, *phat = NULL, *shat = NULL;
    lak_pre_t pre = { 0 };
    double bnorm, thresh, r_norm = 0.0;
    double rho = 1.0, alpha = 1.0, omega = 1.0;
    int rc, conv = 0;

    if (!a || a->rows != a->cols || !b || !x || tol <= 0.0)
        return LAK_EINVAL;
    if (precond != LAK_PRE_NONE && precond != LAK_PRE_JACOBI && precond != LAK_PRE_ILU0)
        return LAK_EINVAL;
    n = a->rows;
    if (n == 0) {
        if (converged_out) *converged_out = 1;
        if (iters_out) *iters_out = 0;
        if (res_out) *res_out = 0.0;
        return LAK_OK;
    }
    if (max_iter == 0) max_iter = n * 2u;

    r = (double*)malloc(n * sizeof(double));
    rhat = (double*)malloc(n * sizeof(double));
    p = (double*)calloc(n, sizeof(double));
    v = (double*)calloc(n, sizeof(double));
    s = (double*)malloc(n * sizeof(double));
    t = (double*)malloc(n * sizeof(double));
    phat = (double*)malloc(n * sizeof(double));
    shat = (double*)malloc(n * sizeof(double));
    if (!r || !rhat || !p || !v || !s || !t || !phat || !shat) {
        free(r); free(rhat); free(p); free(v); free(s); free(t); free(phat); free(shat);
        return LAK_ENOMEM;
    }
    rc = lak_pre_build(a, precond, &pre);
    if (rc != LAK_OK) {
        lak_pre_free(&pre);
        free(r); free(rhat); free(p); free(v); free(s); free(t); free(phat); free(shat);
        return rc;
    }

    bnorm = norm2_f64(b, n);
    thresh = bnorm > 0.0 ? tol * bnorm : tol;
    lak_csr_spmv(a, x, v);
    for (k = 0; k < n; k++) {
        r[k] = b[k] - v[k];
        rhat[k] = r[k];
    }
    memset(v, 0, n * sizeof(double));
    r_norm = norm2_f64(r, n);
    size_t iters = 0;
    if (r_norm <= thresh) {
        conv = 1;
    } else {
        for (iters = 1u; iters <= max_iter; iters++) {
            double rho_new = dot_f64(rhat, r, n);
            double beta, rv, tt;
            if (!(fabs(rho_new) > 1e-300) || !(fabs(omega) > 1e-300))
                break;
            if (iters == 1u) {
                memcpy(p, r, n * sizeof(double));
            } else {
                beta = (rho_new / rho) * (alpha / omega);
                for (k = 0; k < n; k++)
                    p[k] = r[k] + beta * (p[k] - omega * v[k]);
            }
            rho = rho_new;
            lak_pre_apply(&pre, p, phat);
            lak_csr_spmv(a, phat, v);
            rv = dot_f64(rhat, v, n);
            if (!(fabs(rv) > 1e-300))
                break;
            alpha = rho / rv;
            for (k = 0; k < n; k++)
                s[k] = r[k] - alpha * v[k];
            r_norm = norm2_f64(s, n);
            if (r_norm <= thresh) {
                for (k = 0; k < n; k++)
                    x[k] += alpha * phat[k];
                conv = 1;
                break;
            }
            lak_pre_apply(&pre, s, shat);
            lak_csr_spmv(a, shat, t);
            tt = dot_f64(t, t, n);
            if (!(tt > 1e-300))
                break;
            omega = dot_f64(t, s, n) / tt;
            for (k = 0; k < n; k++) {
                x[k] += alpha * phat[k] + omega * shat[k];
                r[k] = s[k] - omega * t[k];
            }
            r_norm = norm2_f64(r, n);
            if (r_norm <= thresh) {
                conv = 1;
                break;
            }
        }
        if (iters > max_iter)
            iters = max_iter;
    }
    if (converged_out) *converged_out = conv;
    if (iters_out) *iters_out = iters;
    if (res_out) *res_out = bnorm > 0.0 ? r_norm / bnorm : r_norm;
    lak_pre_free(&pre);
    free(r); free(rhat); free(p); free(v); free(s); free(t); free(phat); free(shat);
    return LAK_OK;
}

int lak_csr_gmres(const lak_csr_view_t* a, const double* b, double* x, int precond, size_t restart, double tol,
    size_t max_iter, int* converged_out, size_t* iters_out, double* res_out)
{
    size_t n, m, i, k, j;
    double *r0 = NULL, *w = NULL, *V = NULL, *H = NULL, *cs = NULL, *sn = NULL, *g = NULL, *y = NULL, *z = NULL;
    lak_pre_t pre = { 0 };
    double bnorm, thresh, r_norm = 0.0;
    int rc, conv = 0;
    size_t total_iters = 0;

    if (!a || a->rows != a->cols || !b || !x || tol <= 0.0)
        return LAK_EINVAL;
    if (precond != LAK_PRE_NONE && precond != LAK_PRE_JACOBI && precond != LAK_PRE_ILU0)
        return LAK_EINVAL;
    n = a->rows;
    if (n == 0) {
        if (converged_out) *converged_out = 1;
        if (iters_out) *iters_out = 0;
        if (res_out) *res_out = 0.0;
        return LAK_OK;
    }
    if (restart == 0) restart = n < 30u ? n : 30u;
    if (restart > n) restart = n;
    m = restart;
    if (max_iter == 0) max_iter = n * 2u;

    size_t vn, hm;
    if (n && (m + 1u) > SIZE_MAX / n) return LAK_ENOMEM;
    if (m && (m + 1u) > SIZE_MAX / m) return LAK_ENOMEM;
    vn = (m + 1u) * n;
    hm = (m + 1u) * m;

    r0 = (double*)calloc(n, sizeof(double));
    w = (double*)calloc(n, sizeof(double));
    z = (double*)calloc(n, sizeof(double));
    V = (double*)calloc(vn, sizeof(double));
    H = (double*)calloc(hm, sizeof(double));
    cs = (double*)calloc(m, sizeof(double));
    sn = (double*)calloc(m, sizeof(double));
    g = (double*)calloc(m + 1u, sizeof(double));
    y = (double*)calloc(m, sizeof(double));
    if (!r0 || !w || !z || !V || !H || !cs || !sn || !g || !y) {
        free(r0); free(w); free(z); free(V); free(H); free(cs); free(sn); free(g); free(y);
        return LAK_ENOMEM;
    }
    rc = lak_pre_build(a, precond, &pre);
    if (rc != LAK_OK) {
        lak_pre_free(&pre);
        free(r0); free(w); free(z); free(V); free(H); free(cs); free(sn); free(g); free(y);
        return rc;
    }

    bnorm = norm2_f64(b, n);
    thresh = bnorm > 0.0 ? tol * bnorm : tol;

    while (total_iters < max_iter && !conv) {
        double beta;
        size_t inner = 0;
        lak_csr_spmv(a, x, w);
        for (i = 0; i < n; i++)
            r0[i] = b[i] - w[i];
        r_norm = norm2_f64(r0, n);
        if (r_norm <= thresh) {
            conv = 1;
            break;
        }
        /* Right preconditioning: solve A M^-1 u = b - A x, x += M^-1 u. */
        beta = r_norm;
        memset(g, 0, (m + 1u) * sizeof(double));
        g[0] = beta;
        for (i = 0; i < n; i++)
            V[i] = r0[i] / beta;

        for (j = 0; j < m && total_iters < max_iter; j++) {
            double h_next;
            total_iters++;
            inner = j + 1u;
            lak_pre_apply(&pre, V + j * n, z);
            lak_csr_spmv(a, z, w);
            for (k = 0; k <= j; k++) {
                double hk = dot_f64(w, V + k * n, n);
                H[k * m + j] = hk;
                for (i = 0; i < n; i++)
                    w[i] -= hk * V[k * n + i];
            }
            h_next = norm2_f64(w, n);
            H[(j + 1u) * m + j] = h_next;
            if (h_next > 1e-300) {
                double invh = 1.0 / h_next;
                for (i = 0; i < n; i++)
                    V[(j + 1u) * n + i] = w[i] * invh;
            }
            for (k = 0; k < j; k++) {
                double tmp = cs[k] * H[k * m + j] + sn[k] * H[(k + 1u) * m + j];
                H[(k + 1u) * m + j] = -sn[k] * H[k * m + j] + cs[k] * H[(k + 1u) * m + j];
                H[k * m + j] = tmp;
            }
            {
                double h0 = H[j * m + j], h1 = H[(j + 1u) * m + j];
                double rr = hypot(h0, h1);
                if (rr > 0.0) {
                    cs[j] = h0 / rr;
                    sn[j] = h1 / rr;
                } else {
                    cs[j] = 1.0;
                    sn[j] = 0.0;
                }
                H[j * m + j] = cs[j] * h0 + sn[j] * h1;
                H[(j + 1u) * m + j] = 0.0;
                g[j + 1u] = -sn[j] * g[j];
                g[j] = cs[j] * g[j];
            }
            r_norm = fabs(g[j + 1u]);
            if (r_norm <= thresh || h_next <= 1e-300) {
                if (r_norm <= thresh)
                    conv = 1;
                break;
            }
        }
        /* Back-substitute H y = g and apply right preconditioner M^-1 (V y). */
        for (i = inner; i-- > 0;) {
            double s = g[i];
            for (k = i + 1u; k < inner; k++)
                s -= H[i * m + k] * y[k];
            y[i] = fabs(H[i * m + i]) > 1e-300 ? s / H[i * m + i] : 0.0;
        }
        memset(w, 0, n * sizeof(double));
        for (k = 0; k < inner; k++) {
            double yk = y[k];
            for (i = 0; i < n; i++)
                w[i] += yk * V[k * n + i];
        }
        lak_pre_apply(&pre, w, z);
        for (i = 0; i < n; i++)
            x[i] += z[i];
        /* Recompute exact true residual to prevent drift under finite precision. */
        lak_csr_spmv(a, x, w);
        for (i = 0; i < n; i++)
            r0[i] = b[i] - w[i];
        r_norm = norm2_f64(r0, n);
        if (r_norm <= thresh)
            conv = 1;
    }

    if (converged_out) *converged_out = conv;
    if (iters_out) *iters_out = total_iters;
    if (res_out) *res_out = bnorm > 0.0 ? r_norm / bnorm : r_norm;
    lak_pre_free(&pre);
    free(r0); free(w); free(z); free(V); free(H); free(cs); free(sn); free(g); free(y);
    return LAK_OK;
}
