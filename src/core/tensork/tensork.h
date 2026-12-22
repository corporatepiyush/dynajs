#ifndef DYN_TENSORK_KIT_H
#define DYN_TENSORK_KIT_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define TK_MAXDIM 8
#define TK_QBLOCK 32
#define TK_MAX_DOT_I8 131071u

enum {
    TK_OK = 0,
    TK_EINVAL = -1,
    TK_EOVERFLOW = -2,
    TK_ENOMEM = -3,
    TK_EBOUNDS = -4,
    TK_ERANGE = -5,
    TK_ECANCEL = -6,
    TK_EBUSY = -7
};

/* Codes are disjoint from dyn_nd_dtype_t (DYN_ND_* are 0..8) and never renumbered. */
typedef enum {
    TK_F32 = 16,
    TK_F16 = 17,
    TK_BF16 = 18,
    TK_I8 = 19,
    TK_Q8_0 = 20,
    TK_Q4_0 = 21
} tk_dtype_t;

/* Field-for-field the layout of dyn_nd_t: offset, size, base_len and strides count elements, not bytes. */
typedef struct {
    void* base;
    int64_t base_len;
    int64_t offset;
    int64_t size;
    int32_t dtype;
    int32_t ndim;
    int64_t shape[TK_MAXDIM];
    int64_t strides[TK_MAXDIM];
} tk_tensor_t;

/* ggml block_q8_0: f16 scale d and 32 int8 quants (34 bytes). */
typedef struct {
    uint16_t d;
    int8_t qs[TK_QBLOCK];
} tk_q8_0_t;

/* ggml block_q4_0: f16 scale d and 32 4-bit quants, element j in the low and j+16 in the high nibble of qs[j] (18 bytes). */
typedef struct {
    uint16_t d;
    uint8_t qs[TK_QBLOCK / 2];
} tk_q4_0_t;

/* Element size in bytes for f32/f16/bf16/i8; 0 for block types and unknown dtypes. */
size_t tk_dtype_esize(int dtype);
/* Bytes holding n elements of dtype (block types round n up to whole blocks); 0 with *rc TK_EOVERFLOW (overflow)
   or TK_EINVAL (unknown dtype). */
size_t tk_nbytes(int dtype, size_t n, int* rc);
/* Overflow-checked a*b into *out; returns 0 on success, TK_EOVERFLOW otherwise. */
int tk_mul_size(size_t a, size_t b, size_t* out);
/* Fills a contiguous row-major descriptor over data of base_len elements; TK_EINVAL/TK_EOVERFLOW/TK_EBOUNDS on a bad shape. */
int tk_tensor_init(tk_tensor_t* t, void* data, int64_t base_len, int dtype, int ndim, const int64_t* shape);
/* Validates dtype, ndim, shape product, strides extent inside base_len and block-type contiguity;
   TK_OK or a negative code. */
int tk_tensor_check(const tk_tensor_t* t);

typedef struct {
    uint8_t* base;
    size_t cap;
    size_t used;
    size_t high;
    int owns;
} tk_arena_t;

/* Allocator for arenas and teams (default aligned_alloc and free); swap only while no call runs. */
extern void* (*tk_alloc_hook)(size_t align, size_t n);
extern void (*tk_free_hook)(void* p);

/* Bump arena over caller memory (any alignment, rounded up to 64 bytes); never allocates. */
int tk_arena_init(tk_arena_t* a, void* buf, size_t cap);
/* Bump arena over one malloc'd 64-byte aligned block of cap bytes (TK_ENOMEM when it cannot be had). */
int tk_arena_create(tk_arena_t* a, size_t cap);
/* Frees the block of an arena made by tk_arena_create and zeroes the struct. */
void tk_arena_destroy(tk_arena_t* a);
/* n bytes at a 64-byte boundary, or NULL when n does not fit or overflows; the high-water mark follows used. */
void* tk_arena_alloc(tk_arena_t* a, size_t n);
/* Rewinds to empty; high-water mark and block stay. */
void tk_arena_reset(tk_arena_t* a);
/* Used bytes now; tk_arena_release(a, mark) rewinds to a mark taken earlier. */
size_t tk_arena_mark(const tk_arena_t* a);
void tk_arena_release(tk_arena_t* a, size_t mark);

/* Exact IEEE binary16 and bfloat16 conversions: round to nearest even, NaN stays NaN (quiet), +-Inf and subnormals exact. */
float tk_f16_to_f32(uint16_t h);
uint16_t tk_f32_to_f16(float f);
float tk_bf16_to_f32(uint16_t h);
uint16_t tk_f32_to_bf16(float f);

typedef void (*tk_task_fn)(void* arg, unsigned worker, unsigned nworkers);

/* run(ctx, n, fn, arg) calls fn(arg, i, n') once for each i < n' (n' <= n is returned) and returns when all finished; fn tolerates serial or late workers. */
typedef struct {
    unsigned (*run)(void* ctx, unsigned nworkers, tk_task_fn fn, void* arg);
    void* ctx;
    unsigned max_workers;
} tk_runner_t;

/* One implementation of the runner: 
   n-1 persistent parked threads plus the caller; concurrent run calls serialize; NULL on failure. */
typedef struct tk_team tk_team_t;
tk_team_t* tk_team_new(unsigned nthreads);
/* Joins the threads; no run may be in flight. */
void tk_team_free(tk_team_t* t);
/* The runner entry for a tk_team_t passed as ctx. */
unsigned tk_team_run(void* team, unsigned nworkers, tk_task_fn fn, void* arg);
/* The tk_runner_t that drives a team. */
tk_runner_t tk_team_runner(tk_team_t* t);

enum { TK_T_SCALAR = 0, TK_T_NEON, TK_T_NEON_DOTPROD, TK_T_AVX2, TK_T_AVX2_VNNI, TK_T_AVX512, TK_T_COUNT };

typedef struct tk_kern {
    const char* name;
    int tier;
    unsigned mr, nr;
    void (*micro)(size_t kc, const float* ap, const float* bp, float* tile);
    float (*dot_q8_0)(size_t nblk, const tk_q8_0_t* x, const tk_q8_0_t* y);
    float (*dot_q4_0)(size_t nblk, const tk_q4_0_t* x, const tk_q8_0_t* y);
    int32_t (*dot_i8)(const int8_t* a, const int8_t* b, size_t n);
    float (*dot_f32)(const float* a, const float* b, size_t n);
    void (*axpy_f32)(float* y, float alpha, const float* x, size_t n);
    void (*f16_to_f32)(float* dst, const uint16_t* src, size_t n);
    void (*f32_to_f16)(uint16_t* dst, const float* src, size_t n);
    void (*tiny)(int ta, int tb, size_t m, size_t n, size_t kd, float alpha, const float* a, size_t lda, const float* b, size_t ldb, float beta, float* c, size_t ldc);
    size_t tiny_macs;
} tk_kern_t;

/* The kernel set of a tier when this CPU can run it, else NULL; the scalar tier always exists. */
const tk_kern_t* tk_kern_tier(int tier);
/* The fastest tier this CPU supports. */
const tk_kern_t* tk_kern_best(void);

/* Contiguous vector conversions through the best tier; dst and src may be any alignment, ranges must not overlap. */
void tk_f16_to_f32_n(float* dst, const uint16_t* src, size_t n);
void tk_f32_to_f16_n(uint16_t* dst, const float* src, size_t n);
void tk_bf16_to_f32_n(float* dst, const uint16_t* src, size_t n);
void tk_f32_to_bf16_n(uint16_t* dst, const float* src, size_t n);

/* n a multiple of 32; ties to even. TK_ERANGE on NaN/Inf or a scale beyond f16 (|x| >= 8.32e6), TK_EINVAL on n % 32;
   a scale that underflows f16 flushes the block to zeros. */
int tk_quantize_q8_0(const float* x, size_t n, tk_q8_0_t* out);
/* As tk_quantize_q8_0 for the 4-bit format (scale = signed max / -8, so |x| < 524160); rounds half up. */
int tk_quantize_q4_0(const float* x, size_t n, tk_q4_0_t* out);
/* n a multiple of 32; out[i] = q * f16_to_f32(d). */
int tk_dequantize_q8_0(const tk_q8_0_t* in, size_t n, float* out);
int tk_dequantize_q4_0(const tk_q4_0_t* in, size_t n, float* out);

/* stop, when set, is polled only on the thread that made the call; nonzero ends it with TK_ECANCEL (outputs partial).
   cancel may be set by any thread and has the same effect. */
typedef struct {
    const tk_kern_t* kern;
    const tk_runner_t* runner;
    unsigned nthreads;
    tk_arena_t* scratch;
    const volatile int* cancel;
    int (*stop)(void* ctx);
    void* stop_ctx;
} tk_opts_t;

/* 1 when tk_gemm sends f32 operands of this shape to the unpacked path (no scratch, no threads): 0 < kd <= 256, m*n*kd <= tiny_macs; A*B^T also m >= 2 and m*n <= 80*kd. */
int tk_tiny_fits(const tk_kern_t* k, int ta, int tb, size_t m, size_t n, size_t kd);
/* Bytes of arena scratch tk_gemm needs for these dimensions and kernel (0 on overflow). */
size_t tk_gemm_scratch(const tk_kern_t* k, unsigned nthreads, size_t m, size_t n, size_t kdim);
/* C = alpha*op(A)*op(B) + beta*C, row-major, ld in elements; A and B f32, f16 or bf16 of any alignment.
   beta 0 never reads C, alpha 0 never reads A or B; TK_ECANCEL leaves C partial. */
int tk_gemm(const tk_opts_t* o, int ta, int tb, size_t m, size_t n, size_t k, float alpha,
    const void* a, int adt, size_t lda, const void* b, int bdt, size_t ldb, float beta, float* c, size_t ldc);
/* Reference triple loop in double with the same alpha/beta/stride contract (f32 operands only), for tests. */
int tk_gemm_ref(int ta, int tb, size_t m, size_t n, size_t k, float alpha, const float* a, size_t lda,
    const float* b, size_t ldb, float beta, float* c, size_t ldc);

/* y[i] = dot(a[i,:], x) + beta*y[i] for a row-major [m,n]; beta 0 never reads y.
   Pointers passed to non-empty dims must be 4-byte aligned (TK_EINVAL otherwise). Rows split over the runner in blocks of 256 above 0.5 MFLOP. */
int tk_gemv(const tk_opts_t* o, size_t m, size_t n, const float* a, const float* x, float beta, float* y);
/* y[j] = beta*y[j] + sum_i x[i]*a[i,j] for a row-major [m,n]; beta 0 never reads y.
   Pointers passed to non-empty dims must be 4-byte aligned (TK_EINVAL otherwise). Columns split over the runner in blocks of 4096 above 0.5 MFLOP. */
int tk_gemv_t(const tk_opts_t* o, size_t m, size_t n, const float* a, const float* x, float beta, float* y);

/* Bytes of arena scratch tk_gemm_q needs (0 on overflow). */
size_t tk_gemm_q_scratch(size_t m, size_t kdim);
/* C[m,n] = alpha*A[m,k]*W[n,k]^T + beta*C, W q8_0 or q4_0 rows of k/32 blocks (2-byte aligned);
   A rows are quantized to q8_0 first; k % 32 == 0. */
int tk_gemm_q(const tk_opts_t* o, size_t m, size_t n, size_t k, float alpha, const float* a, size_t lda,
    const void* w, int wdt, float beta, float* c, size_t ldc);

/* Exact int32 sum of a[i]*b[i] (wraps past 131071 elements). */
int32_t tk_dot_i8(const int8_t* a, const int8_t* b, size_t n);
/* sum over blocks of d_x*d_y*int_dot, float accumulation; y int8 may hold -128. */
float tk_dot_q8_0(size_t nblk, const tk_q8_0_t* x, const tk_q8_0_t* y);
float tk_dot_q4_0(size_t nblk, const tk_q4_0_t* x, const tk_q8_0_t* y);

#ifdef __cplusplus
}
#endif

#endif
