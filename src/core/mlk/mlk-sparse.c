#include "mlk.h"

double dyn_csr_dot(const double* val, const uint32_t* col, size_t nz,
    const double* dense)
{
    double s0 = 0.0, s1 = 0.0, s2 = 0.0, s3 = 0.0;
    size_t k = 0;
    for (; k + 4u <= nz; k += 4u) {
        s0 += val[k] * dense[col[k]];
        s1 += val[k + 1u] * dense[col[k + 1u]];
        s2 += val[k + 2u] * dense[col[k + 2u]];
        s3 += val[k + 3u] * dense[col[k + 3u]];
    }
    for (; k < nz; k++)
        s0 += val[k] * dense[col[k]];
    return (s0 + s1) + (s2 + s3);
}

void dyn_csr_axpy(double* dense, double a, const double* val,
    const uint32_t* col, size_t nz)
{
    size_t k = 0;
    for (; k + 4u <= nz; k += 4u) {
        dense[col[k]] += a * val[k];
        dense[col[k + 1u]] += a * val[k + 1u];
        dense[col[k + 2u]] += a * val[k + 2u];
        dense[col[k + 3u]] += a * val[k + 3u];
    }
    for (; k < nz; k++)
        dense[col[k]] += a * val[k];
}

static int dyn_csr_ent_cmp(const void* a, const void* b)
{
    const dyn_csr_ent_t* x = (const dyn_csr_ent_t*)a;
    const dyn_csr_ent_t* y = (const dyn_csr_ent_t*)b;
    if (x->col != y->col)
        return x->col < y->col ? -1 : 1;
    return x->pos < y->pos ? -1 : x->pos > y->pos;
}

size_t dyn_csr_max_row(const dyn_csr_t* S)
{
    size_t i, m = 0;
    for (i = 0; i < S->rows; i++)
        if (S->ptr[i + 1] - S->ptr[i] > m)
            m = S->ptr[i + 1] - S->ptr[i];
    return m;
}

long dyn_csr_row_reading(const dyn_csr_t* S, size_t i, dyn_csr_ent_t* ent,
    int* bad_nan)
{
    size_t k0 = S->ptr[i], k1 = S->ptr[i + 1], k, m, w, r;
    const uint32_t* cols = S->col;
    const double* vals = S->val;
    int strictly_inc = 1;
    int descending = 0;

    if (k0 >= k1)
        return 0;

    /* Fast single-pass path when columns are strictly increasing and finite */
    {
        uint32_t prev = cols[k0];
        double v0 = vals[k0];
        w = 0;
        if (isfinite(v0)) {
            if (v0 != 0.0) {
                ent[0].col = prev;
                ent[0].val = v0;
                ent[0].pos = 0;
                w = 1u;
            }
            for (k = k0 + 1u; k < k1; k++) {
                uint32_t c = cols[k];
                double v = vals[k];
                if (c <= prev || !isfinite(v)) {
                    strictly_inc = 0;
                    break;
                }
                if (v != 0.0) {
                    ent[w].col = c;
                    ent[w].val = v;
                    ent[w].pos = k - k0;
                    w++;
                }
                prev = c;
            }
            if (strictly_inc)
                return (long)w;
        }
    }

    m = k1 - k0;
    for (k = k0; k + 1u < k1; k++) {
        if (cols[k] > cols[k + 1u]) {
            descending = 1;
            break;
        }
    }
    for (k = k0; k < k1; k++) {
        ent[k - k0].col = cols[k];
        ent[k - k0].val = vals[k];
        ent[k - k0].pos = k - k0;
    }
    if (descending)
        qsort(ent, m, sizeof(*ent), dyn_csr_ent_cmp);
    w = 0;
    r = 0;
    while (r < m) {
        uint32_t c = ent[r].col;
        double s = 0.0;
        while (r < m && ent[r].col == c) {
            s += ent[r].val;
            r++;
        }
        if (!isfinite(s)) {
            *bad_nan = isnan(s) != 0;
            return -1;
        }
        if (s != 0.0) {
            ent[w].col = c;
            ent[w].val = s;
            w++;
        }
    }
    return (long)w;
}
