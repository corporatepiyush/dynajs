#ifndef DYN_MATHXK_ASSIGN_H
#define DYN_MATHXK_ASSIGN_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DYN_MX_ASSIGN_MAX_ELEMS (1u << 26)

enum {
    DYN_MX_OK = 0,
    DYN_MX_EINVAL = -1,
    DYN_MX_ERANGE = -2,
    DYN_MX_ENOMEM = -3,
    DYN_MX_EINFEAS = -4,
    DYN_MX_EINTR = -5
};

typedef int (*dyn_mx_stop_fn)(void* arg);

/* Rectangular linear assignment (Jonker-Volgenant); ascending row_ind, exact total; handles Inf/max/ERANGE/EINTR. */
int dyn_mx_linear_sum_assignment(const double* cost, size_t rows, size_t cols, int maximize,
    uint32_t* row_ind, uint32_t* col_ind, size_t* out_n, double* out_total,
    dyn_mx_stop_fn stop, void* stop_arg);

#ifdef __cplusplus
}
#endif

#endif
