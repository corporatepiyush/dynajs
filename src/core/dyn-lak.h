#ifndef DYN_LAK_H
#define DYN_LAK_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DYN_ND_MAXDIM 8

typedef enum {
    DYN_ND_F64 = 0,
    DYN_ND_F32 = 1,
    DYN_ND_F16 = 2,
    DYN_ND_BF16 = 3,
    DYN_ND_I32 = 4,
    DYN_ND_I16 = 5,
    DYN_ND_I8 = 6,
    DYN_ND_U8 = 7,
    DYN_ND_BOOL = 8,
    DYN_ND_NTYPES = 9
} dyn_nd_dtype_t;

extern const uint8_t dyn_nd_esize_tab[DYN_ND_NTYPES];

static inline size_t dyn_nd_esize(int dtype)
{
    return (unsigned)dtype < DYN_ND_NTYPES ? dyn_nd_esize_tab[dtype] : 0;
}

static inline int dyn_nd_is_float(int dtype)
{
    return dtype == DYN_ND_F64 || dtype == DYN_ND_F32;
}

typedef struct {
    void* base;
    int64_t base_len;
    int64_t offset;
    int64_t size;
    int32_t dtype;
    int32_t ndim;
    int64_t shape[DYN_ND_MAXDIM];
    int64_t strides[DYN_ND_MAXDIM];
} dyn_nd_t;

float dyn_nd_f16_to_f32(uint16_t h);
uint16_t dyn_nd_f32_to_f16(float f);
float dyn_nd_bf16_to_f32(uint16_t h);
uint16_t dyn_nd_f32_to_bf16(float f);
uint16_t dyn_nd_f64_to_f16(double v);
uint16_t dyn_nd_f64_to_bf16(double v);

int dyn_nd_is_contig(const dyn_nd_t* a);
int dyn_nd_bounds_ok(const dyn_nd_t* a);
int64_t dyn_nd_shape_size(int ndim, const int64_t* shape);
void dyn_nd_contig_strides(int ndim, const int64_t* shape, int64_t* strides);
double dyn_nd_load(int dtype, const void* p);
void dyn_nd_store(int dtype, void* p, double v);
double dyn_nd_get(const dyn_nd_t* a, int64_t lin);
void dyn_nd_set(const dyn_nd_t* a, int64_t lin, double v);
int dyn_nd_copy(const dyn_nd_t* dst, const dyn_nd_t* src);
void dyn_nd_to_f64(const dyn_nd_t* src, double* dst);
void dyn_nd_from_f64(const dyn_nd_t* dst, const double* src);
int dyn_nd_overlap(const dyn_nd_t* a, const dyn_nd_t* b);

enum {
    LAK_OK = 0,
    LAK_EINVAL = -1,
    LAK_ENOMEM = -2,
    LAK_ESINGULAR = -3,
    LAK_ENOTSPD = -4,
    LAK_ENOTCONV = -5,
    LAK_EDIM = -6,
    LAK_ECALLBACK = -7
};

enum {
    LAK_PRE_NONE = 0,
    LAK_PRE_JACOBI = 1,
    LAK_PRE_IC0 = 2,
    LAK_PRE_ILU0 = 3
};

enum {
    LAK_NORM_FRO = 0,
    LAK_NORM_NUC = 1,
    LAK_NORM_1 = 2,
    LAK_NORM_NEG1 = 3,
    LAK_NORM_2 = 4,
    LAK_NORM_NEG2 = 5,
    LAK_NORM_INF = 6,
    LAK_NORM_NEGINF = 7,
    LAK_NORM_P = 8
};

typedef struct {
    size_t rows;
    size_t cols;
    size_t nnz;
    const double* val;
    const uint32_t* col;
    const size_t* ptr;
} lak_csr_view_t;

void lak_gemm_f64(size_t m, size_t n, size_t k, double alpha, const double* a, int64_t rsa, int64_t csa,
    const double* b, int64_t rsb, int64_t csb, double beta, double* c, int64_t rsc, int64_t csc, int parallel);
void lak_gemm_f32(size_t m, size_t n, size_t k, float alpha, const float* a, int64_t rsa, int64_t csa,
    const float* b, int64_t rsb, int64_t csb, float beta, float* c, int64_t rsc, int64_t csc, int parallel);

int lak_lu_f64(size_t m, size_t n, const double* a, double* L_out, double* U_out, int32_t* piv_out, int* sign_out);
int lak_det_f64(size_t n, const double* a, int* sign_out, double* logabsdet_out, double* det_out);
int lak_qr_f64(size_t m, size_t n, const double* a, int complete, double* Q_out, double* R_out);
int lak_cholesky_f64(size_t n, const double* a, int upper, double* out);
int lak_solve_lu_f64(size_t n, size_t nrhs, const double* a, const double* b, double* x_out);
int lak_solve_tri_f64(size_t n, size_t nrhs, const double* a, int lower, int unit_diag, int trans,
    const double* b, double* x_out);
int lak_inv_f64(size_t n, const double* a, double* out);

int lak_svd_f64(size_t m, size_t n, const double* a, int full_matrices, int want_uv,
    double* U_out, double* S_out, double* Vt_out);
int lak_eigh_f64(size_t n, const double* a, int upper, int want_vec, double* evals_out, double* evecs_out);
int lak_eig_f64(size_t n, const double* a, int want_vec, double* wr_out, double* wi_out, double* vr_out, double* vi_out);
int lak_lstsq_f64(size_t m, size_t n, size_t nrhs, const double* a, const double* b, double rcond,
    double* x_out, double* res_out, size_t* rank_out, double* s_out);
int lak_pinv_f64(size_t m, size_t n, const double* a, double rcond, double* out);
int lak_norm_f64(size_t m, size_t n, const double* a, int is_vec, int kind, double p_ord, double* out);

int lak_csr_spmv(const lak_csr_view_t* a, const double* x, double* y);
int lak_csr_spmm(const lak_csr_view_t* a, size_t nrhs, const double* b, double* c);
int lak_csr_cg(const lak_csr_view_t* a, const double* b, double* x, int precond, double tol, size_t max_iter,
    int* converged_out, size_t* iters_out, double* res_out);
int lak_csr_bicgstab(const lak_csr_view_t* a, const double* b, double* x, int precond, double tol, size_t max_iter,
    int* converged_out, size_t* iters_out, double* res_out);
int lak_csr_gmres(const lak_csr_view_t* a, const double* b, double* x, int precond, size_t restart, double tol,
    size_t max_iter, int* converged_out, size_t* iters_out, double* res_out);

typedef enum {
    LAK_MIN_LBFGSB = 0,
    LAK_MIN_NELDER_MEAD = 1,
    LAK_MIN_POWELL = 2
} lak_min_method_t;

typedef enum {
    LAK_LS_TRF = 0,
    LAK_LS_LM = 1
} lak_ls_method_t;

typedef enum {
    LAK_ODE_RK45 = 0,
    LAK_ODE_RADAU = 1
} lak_ode_method_t;

typedef int (*lak_scalar_fn)(double x, double* out, void* udata);
typedef int (*lak_obj_fn)(size_t n, const double* x, double* f_out, void* udata);
typedef int (*lak_grad_fn)(size_t n, const double* x, double* g_out, void* udata);
typedef int (*lak_res_fn)(size_t n, const double* x, size_t m, double* r_out, void* udata);
typedef int (*lak_jac_fn)(size_t n, const double* x, size_t m, double* j_out, void* udata);
typedef int (*lak_ode_fn)(double t, size_t n, const double* y, double* dydt_out, void* udata);
typedef int (*lak_ode_jac_fn)(double t, size_t n, const double* y, double* j_out, void* udata);
typedef int (*lak_ode_ev_fn)(size_t ev_idx, double t, size_t n, const double* y, double* val_out, void* udata);

typedef struct {
    double root;
    double fun;
    size_t iterations;
    size_t function_calls;
    int converged;
    int status;
    const char* message;
} lak_root_res_t;

typedef struct {
    double fun;
    size_t nit;
    size_t nfev;
    size_t njev;
    int success;
    int status;
    const char* message;
} lak_min_res_t;

typedef struct {
    double cost;
    double optimality;
    size_t nit;
    size_t nfev;
    size_t njev;
    int success;
    int status;
    const char* message;
} lak_ls_res_t;

typedef struct {
    double fun;
    size_t nit;
    size_t nfev;
    int success;
    int status;
    const char* message;
} lak_lp_res_t;

typedef struct {
    double t0;
    double t1;
    uint32_t order;
    uint32_t pad_;
} lak_ode_seg_meta_t;

typedef struct {
    size_t n;
    size_t n_steps;
    size_t cap_steps;
    double* t;
    double* y;
    size_t n_segs;
    size_t cap_segs;
    lak_ode_seg_meta_t* seg_meta;
    double* seg_coeffs;
    size_t coeff_len;
    size_t coeff_cap;
    size_t n_events;
    size_t* ev_counts;
    size_t* ev_caps;
    double** ev_t;
    double** ev_y;
    size_t nfev;
    size_t njev;
    size_t nlu;
    int success;
    int status;
    const char* message;
} lak_ode_res_t;

int lak_opt_brentq(lak_scalar_fn fn, void* udata, double a, double b,
    double xtol, double rtol, size_t max_iter, lak_root_res_t* out);

int lak_opt_nelder_mead(size_t n, const double* x0, const double* lb, const double* ub,
    lak_obj_fn fn, void* udata, double xatol, double fatol, size_t max_iter, size_t max_fun,
    double* x_out, lak_min_res_t* out);

int lak_opt_powell(size_t n, const double* x0, const double* lb, const double* ub,
    lak_obj_fn fn, void* udata, double xtol, double ftol, size_t max_iter, size_t max_fun,
    double* x_out, lak_min_res_t* out);

int lak_opt_lbfgsb(size_t n, const double* x0, const double* lb, const double* ub,
    lak_obj_fn fn, lak_grad_fn grad, void* udata,
    double ftol, double gtol, size_t m_corr, size_t max_iter, size_t max_fun,
    double* x_out, double* grad_out, lak_min_res_t* out);

int lak_opt_least_squares(size_t n, size_t m, int method,
    const double* x0, const double* lb, const double* ub,
    lak_res_fn rfn, lak_jac_fn jfn, void* udata,
    double ftol, double xtol, double gtol, size_t max_nfev,
    double* x_out, double* r_out, double* j_out, double* g_out, lak_ls_res_t* out);

int lak_opt_linprog(size_t n, size_t m_ub, size_t m_eq,
    const double* c, const double* a_ub, const double* b_ub,
    const double* a_eq, const double* b_eq,
    const double* lb, const double* ub,
    double tol, size_t max_iter,
    double* x_out, double* slack_out, double* con_out, lak_lp_res_t* out);

int lak_ode_solve_ivp(size_t n, double t0, double tf, const double* y0, int method,
    lak_ode_fn fn, lak_ode_jac_fn jac,
    size_t n_events, lak_ode_ev_fn ev_fn, const int* ev_terminal, const int* ev_dir,
    void* udata,
    const double* t_eval, size_t n_eval,
    double rtol, const double* atol, size_t n_atol,
    double first_step, double max_step, size_t max_steps, int keep_dense,
    lak_ode_res_t* out);

int lak_ode_eval_dense(const lak_ode_res_t* sol, double t, double* y_out);
void lak_ode_res_free(lak_ode_res_t* res);

#ifdef __cplusplus
}
#endif

#endif
