#ifndef DYN_TENSORK_INT_H
#define DYN_TENSORK_INT_H

#include "tensork.h"
#include "../dyn-simdk.h"
#include "tensork-nn.h"

#include <float.h>
#include <string.h>

#if defined(__has_attribute)
#if __has_attribute(uninitialized)
#define TK_NOINIT __attribute__((uninitialized))
#endif
#endif
#ifndef TK_NOINIT
#define TK_NOINIT
#define TK_NOINIT_REAL 0
#else
#define TK_NOINIT_REAL 1
#endif

static inline uint16_t tk_ld16(const void* p)
{
    uint16_t v;
    memcpy(&v, p, sizeof v);
    return v;
}

static inline void tk_st16(void* p, uint16_t v)
{
    memcpy(p, &v, sizeof v);
}

static inline void tk_stf32(void* p, float v)
{
    memcpy(p, &v, sizeof v);
}

static inline float tk_ldf32(const void* p)
{
    float v;
    memcpy(&v, p, sizeof v);
    return v;
}

#define TK_TINY_KD 256u
#define TK_TINY_DOT_RATIO 80u
#define TK_TINY_MACS_NEON 2097152u
#define TK_TINY_MACS_AVX2 524288u

static inline int tk_stopped(const tk_opts_t* o)
{
    return o && ((o->cancel && *o->cancel) || (o->stop && o->stop(o->stop_ctx)));
}

void tk_f16_to_f32_scalar(float* dst, const uint16_t* src, size_t n);
void tk_f32_to_f16_scalar(uint16_t* dst, const float* src, size_t n);
float tk_dot_q8_0_scalar(size_t nb, const tk_q8_0_t* x, const tk_q8_0_t* y);
float tk_dot_q4_0_scalar(size_t nb, const tk_q4_0_t* x, const tk_q8_0_t* y);
void tk_micro_scalar(size_t kc, const float* ap, const float* bp, float* tile);
const tk_ops_t* tk_ops_neon(void);
const tk_ops_t* tk_ops_avx2(void);
void tk_layernorm_f64_row(float* yr, const float* xr, const float* rr, const float* bias, const float* gamma, const float* beta, size_t n, float eps);
void tk_rmsnorm_f64_row(float* yr, const float* xr, const float* gamma, size_t n, float eps);
void tk_l2norm_f64_row(float* xr, size_t n, float eps);
void tk_tiny_scalar(int ta, int tb, size_t m, size_t n, size_t kd, float alpha, const float* a, size_t lda, const float* b, size_t ldb, float beta, float* c, size_t ldc);
void tk_kern_neon_init(uint64_t caps, tk_kern_t* kerns, int* ok, simd_t* tbl);
void tk_kern_x86_init(uint64_t caps, tk_kern_t* kerns, int* ok, simd_t* tbl);

#endif
