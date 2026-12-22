#include "mathxk-assign.h"
#include "../dyn-harden.h"

#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

static inline double mx_cost_at(const double* cost, size_t cols, size_t r, size_t c,
    int transposed, int maximize, int scale_exp)
{
    double v = transposed ? cost[c * cols + r] : cost[r * cols + c];
    if (scale_exp != 0 && isfinite(v))
        v = ldexp(v, -scale_exp);
    return maximize ? -v : v;
}

static int mx_augment(const double* cost, size_t cols, size_t nr, size_t nc,
    int transposed, int maximize, int scale_exp, size_t cur_row,
    double* u, double* v, double* sp_cost, uint32_t* path,
    uint32_t* row4col, uint8_t* sr, uint8_t* sc, uint32_t* remaining,
    size_t* sink_out, double* min_out, dyn_mx_stop_fn stop, void* stop_arg)
{
    double min_val = 0.0;
    size_t num_rem = nc;
    for (size_t it = 0; it < nc; it++)
        remaining[it] = (uint32_t)(nc - it - 1u);

    memset(sr, 0, nr * sizeof(uint8_t));
    memset(sc, 0, nc * sizeof(uint8_t));
    for (size_t j = 0; j < nc; j++)
        sp_cost[j] = HUGE_VAL;

    size_t sink = SIZE_MAX;
    size_t i = cur_row;
    size_t iter = 0u;
    while (sink == SIZE_MAX) {
        if ((iter == 0u || (iter & 7u) == 0u) && nc >= 4096u && stop && stop(stop_arg))
            return DYN_MX_EINTR;
        iter++;
        size_t index = SIZE_MAX;
        double lowest = HUGE_VAL;
        sr[i] = 1u;
        for (size_t it = 0; it < num_rem; it++) {
            if (nc >= 16384u && (it & 16383u) == 0u && stop && stop(stop_arg))
                return DYN_MX_EINTR;
            size_t j = (size_t)remaining[it];
            double raw = mx_cost_at(cost, cols, i, j, transposed, maximize, scale_exp);
            if (isfinite(raw)) {
                double r = min_val + ((raw - u[i]) - v[j]);
                if (r < sp_cost[j]) {
                    path[j] = (uint32_t)i;
                    sp_cost[j] = r;
                }
            }
            if (sp_cost[j] < lowest || (sp_cost[j] == lowest && row4col[j] == UINT32_MAX)) {
                lowest = sp_cost[j];
                index = it;
            }
        }
        min_val = lowest;
        if (!isfinite(min_val) || index == SIZE_MAX)
            return DYN_MX_EINFEAS;
        size_t j = (size_t)remaining[index];
        if (row4col[j] == UINT32_MAX) {
            sink = j;
        } else {
            i = (size_t)row4col[j];
        }
        sc[j] = 1u;
        remaining[index] = remaining[--num_rem];
    }
    *sink_out = sink;
    *min_out = min_val;
    return DYN_MX_OK;
}

int dyn_mx_linear_sum_assignment(const double* cost, size_t rows, size_t cols, int maximize,
    uint32_t* row_ind, uint32_t* col_ind, size_t* out_n, double* out_total,
    dyn_mx_stop_fn stop, void* stop_arg)
{
    if (!out_n || !out_total)
        return DYN_MX_EINVAL;
    *out_n = 0u;
    *out_total = 0.0;
    if (rows == 0u || cols == 0u)
        return DYN_MX_OK;
    if (!cost || !row_ind || !col_ind)
        return DYN_MX_EINVAL;
    size_t total_elems = 0;
    if (DYN_CKD_MUL(&total_elems, rows, cols) || total_elems > DYN_MX_ASSIGN_MAX_ELEMS)
        return DYN_MX_ERANGE;
    if (rows >= (size_t)UINT32_MAX || cols >= (size_t)UINT32_MAX)
        return DYN_MX_ERANGE;

    double max_abs = 0.0;
    for (size_t idx = 0; idx < total_elems; idx++) {
        if ((idx & 4095u) == 0u && stop && stop(stop_arg))
            return DYN_MX_EINTR;
        double val = cost[idx];
        if (val != val)
            return DYN_MX_EINVAL;
        if (maximize ? (val == HUGE_VAL) : (val == -HUGE_VAL))
            return DYN_MX_EINVAL;
        if (isfinite(val)) {
            double av = fabs(val);
            if (av > max_abs)
                max_abs = av;
        }
    }

    int scale_exp = 0;
    if (max_abs > 1e100) {
        (void)frexp(max_abs, &scale_exp);
        scale_exp -= 1;
    }

    int transposed = rows > cols;
    size_t nr = transposed ? cols : rows;
    size_t nc = transposed ? rows : cols;

    double* u = NULL;
    double* v = NULL;
    double* sp_cost = NULL;
    uint32_t* path = NULL;
    uint32_t* col4row = NULL;
    uint32_t* row4col = NULL;
    uint32_t* remaining = NULL;
    uint8_t* sr = NULL;
    uint8_t* sc = NULL;
    int rc = DYN_MX_ENOMEM;

    size_t sz_d_nc = 0, sz_u_nc = 0, sz_u_nr = 0;
    if (DYN_CKD_MUL(&sz_d_nc, nc, sizeof(double))
        || DYN_CKD_MUL(&sz_u_nr, nr, sizeof(uint32_t))
        || DYN_CKD_MUL(&sz_u_nc, nc, sizeof(uint32_t)))
        return DYN_MX_ERANGE;

    u = (double*)calloc(nr, sizeof(double));
    v = (double*)calloc(nc, sizeof(double));
    sp_cost = (double*)malloc(sz_d_nc);
    path = (uint32_t*)calloc(nc, sizeof(uint32_t));
    col4row = (uint32_t*)malloc(sz_u_nr);
    row4col = (uint32_t*)malloc(sz_u_nc);
    remaining = (uint32_t*)malloc(sz_u_nc);
    sr = (uint8_t*)malloc(nr);
    sc = (uint8_t*)malloc(nc);
    if (!u || !v || !sp_cost || !path || !col4row || !row4col || !remaining || !sr || !sc)
        goto done;

    for (size_t r = 0; r < nr; r++)
        col4row[r] = UINT32_MAX;
    for (size_t c = 0; c < nc; c++)
        row4col[c] = UINT32_MAX;

    for (size_t cur_row = 0; cur_row < nr; cur_row++) {
        if (stop && stop(stop_arg)) {
            rc = DYN_MX_EINTR;
            goto done;
        }
        size_t sink = SIZE_MAX;
        double min_val = 0.0;
        rc = mx_augment(cost, cols, nr, nc, transposed, maximize, scale_exp, cur_row,
            u, v, sp_cost, path, row4col, sr, sc, remaining, &sink, &min_val, stop, stop_arg);
        if (rc != DYN_MX_OK)
            goto done;

        u[cur_row] += min_val;
        for (size_t r = 0; r < nr; r++) {
            if (sr[r] && r != cur_row)
                u[r] += min_val - sp_cost[col4row[r]];
        }
        for (size_t c = 0; c < nc; c++) {
            if (sc[c] && c != sink)
                v[c] -= min_val - sp_cost[c];
        }
        size_t j = sink;
        for (;;) {
            size_t prev_r = (size_t)path[j];
            size_t prev_c = (size_t)col4row[prev_r];
            row4col[j] = (uint32_t)prev_r;
            col4row[prev_r] = (uint32_t)j;
            if (prev_r == cur_row)
                break;
            j = prev_c;
        }
    }

    double total = 0.0;
    if (transposed) {
        size_t w = 0u;
        for (size_t r = 0; r < nc; r++) {
            uint32_t c = row4col[r];
            if (c != UINT32_MAX) {
                row_ind[w] = (uint32_t)r;
                col_ind[w] = c;
                double val = cost[r * cols + (size_t)c];
                total += scale_exp != 0 ? ldexp(val, -scale_exp) : val;
                w++;
            }
        }
    } else {
        for (size_t r = 0; r < nr; r++) {
            uint32_t c = col4row[r];
            row_ind[r] = (uint32_t)r;
            col_ind[r] = c;
            double val = cost[r * cols + (size_t)c];
            total += scale_exp != 0 ? ldexp(val, -scale_exp) : val;
        }
    }
    if (scale_exp != 0)
        total = ldexp(total, scale_exp);
    *out_n = nr;
    *out_total = total;
    rc = DYN_MX_OK;

done:
    free(u);
    free(v);
    free(sp_cost);
    free(path);
    free(col4row);
    free(row4col);
    free(remaining);
    free(sr);
    free(sc);
    return rc;
}
