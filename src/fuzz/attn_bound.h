#ifndef DYN_ATTN_BOUND_H
#define DYN_ATTN_BOUND_H

#include <stddef.h>

static inline double attn_bound(size_t dh, size_t nk, double s_max, double v_max)
{
    const double u = 5.9604644775390625e-8, eps_exp = 4e-7;
    double delta = ((double)dh + 2.0) * u * s_max;
    double arg = 2.0 * delta + 2.0 * u * s_max;
    double nb = (double)((nk + 63u) / 64u);
    double rho = (nb + 1.0) * (arg + eps_exp);
    return v_max * (2.0 * rho + ((double)nk + 16.0) * u) + 1e-30;
}

#endif
