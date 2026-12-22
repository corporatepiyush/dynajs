#ifndef DYN_TSK_H
#define DYN_TSK_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    double* mean;
    double* var;
    double* std;
    size_t n;
} tsk_ewm_opt_t;

typedef struct {
    double* seasonal;
    double* trend;
    double* resid;
    double* weights;
    size_t n;
} tsk_stl_res_t;

typedef struct {
    double statistic;
    double pvalue;
    size_t usedlag;
    size_t nobs;
    double crit_1;
    double crit_5;
    double crit_10;
    double icbest;
} tsk_adf_res_t;

typedef enum {
    TSK_ADF_N = 0,
    TSK_ADF_C = 1,
    TSK_ADF_CT = 2,
    TSK_ADF_CTT = 3
} tsk_adf_reg_t;

typedef enum {
    TSK_AUTOLAG_AIC = 0,
    TSK_AUTOLAG_BIC = 1,
    TSK_AUTOLAG_TSTAT = 2,
    TSK_AUTOLAG_NONE = 3
} tsk_autolag_t;

typedef enum {
    TSK_DTW_EUCLIDEAN = 0,
    TSK_DTW_SQEUCLIDEAN = 1,
    TSK_DTW_ABS = 2,
    TSK_DTW_COSINE = 3
} tsk_dtw_dist_t;

int tsk_rolling_stats(size_t n_rows, size_t n_cols, const double* x_rm, size_t window, size_t min_periods,
    int ddof, double* mean_out, double* var_out, double* std_out);

int tsk_rolling_quantile(size_t n, const double* x, size_t window, size_t min_periods,
    double q, double* out);

int tsk_ewm(size_t n, const double* x, double alpha, int adjust, int ignore_na,
    size_t min_periods, int ddof, int want_mean, int want_var, int want_std,
    double* mean_out, double* var_out, double* std_out);

int tsk_acf(size_t n, const double* x, size_t nlags, int adjusted, double alpha,
    double* acf_out, double* ci_lo_out, double* ci_hi_out);

int tsk_pacf(size_t n, const double* x, size_t nlags, double* pacf_out);

int tsk_stl(size_t n, const double* x, size_t period,
    size_t ns, size_t nt, size_t nl,
    int ns_deg, int nt_deg, int nl_deg,
    size_t ns_jump, size_t nt_jump, size_t nl_jump,
    size_t inner_iter, size_t outer_iter,
    tsk_stl_res_t* out);

void tsk_stl_free(tsk_stl_res_t* res);

int tsk_adfuller(size_t n, const double* x, size_t maxlag, int reg, int autolag, tsk_adf_res_t* out);

int tsk_dtw(size_t na, size_t nb, size_t dim, const double* a, const double* b,
    int metric, size_t band, int want_path,
    double* dist_out, size_t* path_len_out, uint32_t** path_ia_out, uint32_t** path_ib_out);

int tsk_kf_predict(size_t dx, const double* F, const double* Q, const double* B, size_t du, const double* u,
    double* x, double* P, double* ws);

int tsk_kf_update(size_t dx, size_t dz, const double* H, const double* R, const double* z,
    double* x, double* P, double* ll_inc_out, double* ws);

int tsk_kf_rts_smooth(size_t T, size_t dx, const double* F,
    const double* x_filt, const double* P_filt, const double* x_pred, const double* P_pred,
    double* x_smooth_out, double* P_smooth_out);

#ifdef __cplusplus
}
#endif

#endif
