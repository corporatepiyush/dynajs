#include "tensork-int.h"
#include "tensork-nn.h"

#include <math.h>

#if defined(__aarch64__)
#include <arm_neon.h>

#define TKO_PFX tk_on_
#define TKO_ATTR
#define TKO_NAME "neon"
#define TKO_V float32x4_t
#define TKO_VI int32x4_t
#define TKO_VL 4
#define TKO_SET1(x) vdupq_n_f32(x)
#define TKO_SETI(x) vdupq_n_s32(x)
#define TKO_LDU(p) vld1q_f32(p)
#define TKO_STU(p, v) vst1q_f32(p, v)
#define TKO_ADD(a, b) vaddq_f32(a, b)
#define TKO_SUB(a, b) vsubq_f32(a, b)
#define TKO_MUL(a, b) vmulq_f32(a, b)
#define TKO_DIV(a, b) vdivq_f32(a, b)
#define TKO_FMA(a, b, c) vfmaq_f32(c, a, b)
#define TKO_MAX(a, b) vmaxq_f32(a, b)
#define TKO_MIN(a, b) vminq_f32(a, b)
#define TKO_RINT(a) vrndnq_f32(a)
#define TKO_TOI(a) vcvtq_s32_f32(a)
#define TKO_ADDI(a, b) vaddq_s32(a, b)
#define TKO_SUBI(a, b) vsubq_s32(a, b)
#define TKO_SRAI1(a) vshrq_n_s32(a, 1)
#define TKO_SLLI23(a) vshlq_n_s32(a, 23)
#define TKO_ASF(a) vreinterpretq_f32_s32(a)
#define TKO_SELLT(a, b, x, y) vbslq_f32(vcltq_f32(a, b), x, y)
#define TKO_SELUNORD(a, x, y) vbslq_f32(vceqq_f32(a, a), y, x)
#define TKO_HSUM(v) vaddvq_f32(v)
#define TKO_HMAX(v) vmaxvq_f32(v)
#include "tensork-ops.inc"

const tk_ops_t* tk_ops_neon(void)
{
    return &tk_on_table;
}
#else
const tk_ops_t* tk_ops_neon(void)
{
    return NULL;
}
#endif
