#include "tensork.h"
#include "tensork-int.h"
#include "../dyn-simdk.h"

#include <float.h>
#include <math.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

size_t tk_dtype_esize(int dtype)
{
    switch (dtype) {
    case TK_F32:
        return 4;
    case TK_F16:
    case TK_BF16:
        return 2;
    case TK_I8:
        return 1;
    case TK_Q8_0:
    case TK_Q4_0:
    default:
        return 0;
    }
}

int tk_mul_size(size_t a, size_t b, size_t* out)
{
    return __builtin_mul_overflow(a, b, out) ? TK_EOVERFLOW : TK_OK;
}

size_t tk_nbytes(int dtype, size_t n, int* rc)
{
    size_t blocks, r;
    int e = TK_OK;
    switch (dtype) {
    case TK_F32:
    case TK_F16:
    case TK_BF16:
    case TK_I8:
        e = tk_mul_size(n, tk_dtype_esize(dtype), &r);
        break;
    case TK_Q8_0:
    case TK_Q4_0:
        blocks = n / TK_QBLOCK + (n % TK_QBLOCK != 0);
        e = tk_mul_size(blocks, dtype == TK_Q8_0 ? sizeof(tk_q8_0_t) : sizeof(tk_q4_0_t), &r);
        break;
    default:
        e = TK_EINVAL;
        break;
    }
    if (rc)
        *rc = e;
    return e ? 0 : r;
}

static int tk_is_block(int dtype)
{
    return dtype == TK_Q8_0 || dtype == TK_Q4_0;
}

static int tk_dtype_known(int dtype)
{
    return dtype == TK_F32 || dtype == TK_F16 || dtype == TK_BF16 || dtype == TK_I8 || tk_is_block(dtype);
}

int tk_tensor_init(tk_tensor_t* t, void* data, int64_t base_len, int dtype, int ndim, const int64_t* shape)
{
    int64_t size = 1, s = 1;
    int i;
    memset(t, 0, sizeof *t);
    if (!tk_dtype_known(dtype) || ndim < 0 || ndim > TK_MAXDIM || (ndim > 0 && !shape) || base_len < 0)
        return TK_EINVAL;
    for (i = 0; i < ndim; i++) {
        if (shape[i] < 0)
            return TK_EINVAL;
        if (__builtin_mul_overflow(size, shape[i], &size))
            return TK_EOVERFLOW;
    }
    if (tk_is_block(dtype) && (ndim == 0 || shape[ndim - 1] % TK_QBLOCK != 0))
        return TK_EINVAL;
    if (size > base_len || (size > 0 && !data))
        return TK_EBOUNDS;
    for (i = ndim - 1; i >= 0; i--) {
        t->shape[i] = shape[i];
        t->strides[i] = s;
        s *= shape[i] > 0 ? shape[i] : 1;
    }
    t->base = data;
    t->base_len = base_len;
    t->size = size;
    t->dtype = dtype;
    t->ndim = ndim;
    return TK_OK;
}

int tk_tensor_check(const tk_tensor_t* t)
{
    int64_t size = 1, lo, hi, expect = 1;
    int i;
    if (!tk_dtype_known(t->dtype) || t->ndim < 0 || t->ndim > TK_MAXDIM || t->base_len < 0 || t->offset < 0)
        return TK_EINVAL;
    for (i = 0; i < t->ndim; i++) {
        if (t->shape[i] < 0)
            return TK_EINVAL;
        if (__builtin_mul_overflow(size, t->shape[i], &size))
            return TK_EOVERFLOW;
    }
    if (size != t->size)
        return TK_EINVAL;
    if (size == 0)
        return TK_OK;
    lo = t->offset;
    hi = t->offset;
    for (i = 0; i < t->ndim; i++) {
        int64_t d;
        if (__builtin_mul_overflow(t->shape[i] - 1, t->strides[i], &d))
            return TK_EOVERFLOW;
        if (d < 0) {
            if (__builtin_add_overflow(lo, d, &lo))
                return TK_EOVERFLOW;
        } else if (__builtin_add_overflow(hi, d, &hi)) {
            return TK_EOVERFLOW;
        }
    }
    if (!t->base || lo < 0 || hi >= t->base_len)
        return TK_EBOUNDS;
    if (tk_is_block(t->dtype)) {
        if (t->ndim == 0 || t->shape[t->ndim - 1] % TK_QBLOCK != 0 || t->offset % TK_QBLOCK != 0)
            return TK_EINVAL;
        for (i = t->ndim - 1; i >= 0; i--) {
            if (t->shape[i] != 1 && t->strides[i] != expect)
                return TK_EINVAL;
            expect *= t->shape[i];
        }
    }
    return TK_OK;
}

#define TK_ALIGN 64u

static void* tk_default_alloc(size_t align, size_t n)
{
    return aligned_alloc(align, n);
}

static void tk_default_free(void* p)
{
    free(p);
}

void* (*tk_alloc_hook)(size_t align, size_t n) = tk_default_alloc;
void (*tk_free_hook)(void* p) = tk_default_free;

static void* tk_zalloc(size_t n)
{
    size_t sz = (n + 15u) & ~(size_t)15u;
    void* p = n > SIZE_MAX - 16 ? NULL : tk_alloc_hook(16, sz ? sz : 16);
    if (p)
        memset(p, 0, sz);
    return p;
}

int tk_arena_init(tk_arena_t* a, void* buf, size_t cap)
{
    uintptr_t p = (uintptr_t)buf, q;
    memset(a, 0, sizeof *a);
    if (!buf && cap)
        return TK_EINVAL;
    q = (p + (TK_ALIGN - 1)) & ~(uintptr_t)(TK_ALIGN - 1);
    if (q - p > cap) {
        return TK_OK;
    }
    a->base = (uint8_t*)buf + (q - p);
    a->cap = cap - (size_t)(q - p);
    return TK_OK;
}

int tk_arena_create(tk_arena_t* a, size_t cap)
{
    size_t sz;
    void* p;
    memset(a, 0, sizeof *a);
    if (tk_mul_size(1, cap, &sz) || sz > SIZE_MAX - TK_ALIGN)
        return TK_ENOMEM;
    sz = (sz + (TK_ALIGN - 1)) & ~(size_t)(TK_ALIGN - 1);
    if (sz == 0)
        sz = TK_ALIGN;
    p = tk_alloc_hook(TK_ALIGN, sz);
    if (!p)
        return TK_ENOMEM;
    a->base = (uint8_t*)p;
    a->cap = sz;
    a->owns = 1;
    return TK_OK;
}

void tk_arena_destroy(tk_arena_t* a)
{
    if (a->owns)
        tk_free_hook(a->base);
    memset(a, 0, sizeof *a);
}

void* tk_arena_alloc(tk_arena_t* a, size_t n)
{
    size_t take, end;
    if (n > SIZE_MAX - (TK_ALIGN - 1))
        return NULL;
    take = (n + (TK_ALIGN - 1)) & ~(size_t)(TK_ALIGN - 1);
    if (take == 0)
        take = TK_ALIGN;
    if (!a->base || take > a->cap - a->used)
        return NULL;
    end = a->used + take;
    a->used = end;
    if (end > a->high)
        a->high = end;
    return a->base + (end - take);
}

void tk_arena_reset(tk_arena_t* a)
{
    a->used = 0;
}

size_t tk_arena_mark(const tk_arena_t* a)
{
    return a->used;
}

void tk_arena_release(tk_arena_t* a, size_t mark)
{
    if (mark <= a->used)
        a->used = mark;
}

static uint32_t tk_bits(float f)
{
    uint32_t u;
    memcpy(&u, &f, sizeof u);
    return u;
}

static float tk_from_bits(uint32_t u)
{
    float f;
    memcpy(&f, &u, sizeof f);
    return f;
}

float tk_f16_to_f32(uint16_t h)
{
    uint32_t s = (uint32_t)(h >> 15) << 31, e = (uint32_t)(h >> 10) & 31u, m = (uint32_t)h & 0x3FFu;
    if (e == 31)
        return tk_from_bits(s | 0x7F800000u | (m ? 0x400000u : 0) | (m << 13));
    if (e == 0) {
        int32_t ee = 1;
        if (m == 0)
            return tk_from_bits(s);
        while (!(m & 0x400u)) {
            m <<= 1;
            ee--;
        }
        m &= 0x3FFu;
        return tk_from_bits(s | (uint32_t)(ee + 112) << 23 | (m << 13));
    }
    return tk_from_bits(s | (e + 112) << 23 | (m << 13));
}

uint16_t tk_f32_to_f16(float f)
{
    uint32_t u = tk_bits(f), m = u & 0x7FFFFFu;
    uint32_t s = (u >> 16) & 0x8000u;
    int32_t e = (int32_t)((u >> 23) & 0xFFu);
    uint32_t half;
    if (e == 255)
        return (uint16_t)(m ? (s | 0x7E00u | (m >> 13)) : (s | 0x7C00u));
    if (e >= 113) {
        uint32_t rem;
        if (e >= 143)
            return (uint16_t)(s | 0x7C00u);
        half = s | ((uint32_t)(e - 112) << 10) | (m >> 13);
        rem = m & 0x1FFFu;
        if (rem > 0x1000u || (rem == 0x1000u && (half & 1u)))
            half++;
        return (uint16_t)half;
    } else {
        uint32_t full = m | 0x800000u, q, rem, mid;
        int32_t shift = 126 - e;
        if (shift > 25 || e == 0)
            return (uint16_t)s;
        q = full >> shift;
        rem = full & ((1u << shift) - 1u);
        mid = 1u << (shift - 1);
        if (rem > mid || (rem == mid && (q & 1u)))
            q++;
        return (uint16_t)(s | q);
    }
}

float tk_bf16_to_f32(uint16_t h)
{
    return tk_from_bits((uint32_t)h << 16);
}

uint16_t tk_f32_to_bf16(float f)
{
    uint32_t u = tk_bits(f);
    if ((u & 0x7FFFFFFFu) > 0x7F800000u)
        return (uint16_t)((u >> 16) | 0x40u);
    u += 0x7FFFu + ((u >> 16) & 1u);
    return (uint16_t)(u >> 16);
}

void tk_f16_to_f32_scalar(float* dst, const uint16_t* src, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++)
        tk_stf32(dst + i, tk_f16_to_f32(tk_ld16(src + i)));
}

void tk_f32_to_f16_scalar(uint16_t* dst, const float* src, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++)
        tk_st16(dst + i, tk_f32_to_f16(src[i]));
}

void tk_bf16_to_f32_n(float* dst, const uint16_t* src, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++)
        tk_stf32(dst + i, tk_bf16_to_f32(tk_ld16(src + i)));
}

void tk_f32_to_bf16_n(uint16_t* dst, const float* src, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++)
        tk_st16(dst + i, tk_f32_to_bf16(src[i]));
}

void tk_f16_to_f32_n(float* dst, const uint16_t* src, size_t n)
{
    tk_kern_best()->f16_to_f32(dst, src, n);
}

void tk_f32_to_f16_n(uint16_t* dst, const float* src, size_t n)
{
    tk_kern_best()->f32_to_f16(dst, src, n);
}

struct tk_team {
    pthread_mutex_t run_mu, mu;
    pthread_cond_t wake, done;
    pthread_t* th;
    unsigned nhelpers, started;
    unsigned gen, nw, pending;
    int stop;
    tk_task_fn fn;
    void* arg;
};

typedef struct {
    tk_team_t* t;
    unsigned idx;
} tk_team_slot_t;

static void* tk_team_main(void* p)
{
    tk_team_slot_t* sl = (tk_team_slot_t*)p;
    tk_team_t* t = sl->t;
    unsigned idx = sl->idx, seen = 0;
    tk_free_hook(sl);
    pthread_mutex_lock(&t->mu);
    for (;;) {
        tk_task_fn fn;
        void* arg;
        unsigned nw;
        while (t->gen == seen && !t->stop)
            pthread_cond_wait(&t->wake, &t->mu);
        if (t->stop)
            break;
        seen = t->gen;
        fn = t->fn;
        arg = t->arg;
        nw = t->nw;
        if (idx >= nw)
            continue;
        pthread_mutex_unlock(&t->mu);
        fn(arg, idx, nw);
        pthread_mutex_lock(&t->mu);
        if (--t->pending == 0)
            pthread_cond_signal(&t->done);
    }
    pthread_mutex_unlock(&t->mu);
    return NULL;
}

void tk_team_free(tk_team_t* t)
{
    unsigned i;
    if (!t)
        return;
    pthread_mutex_lock(&t->mu);
    t->stop = 1;
    pthread_cond_broadcast(&t->wake);
    pthread_mutex_unlock(&t->mu);
    for (i = 0; i < t->started; i++)
        pthread_join(t->th[i], NULL);
    pthread_cond_destroy(&t->wake);
    pthread_cond_destroy(&t->done);
    pthread_mutex_destroy(&t->mu);
    pthread_mutex_destroy(&t->run_mu);
    tk_free_hook(t->th);
    tk_free_hook(t);
}

tk_team_t* tk_team_new(unsigned nthreads)
{
    tk_team_t* t;
    sigset_t all, old;
    unsigned i;
    if (nthreads == 0 || nthreads > 256)
        return NULL;
    t = (tk_team_t*)tk_zalloc(sizeof *t);
    if (!t)
        return NULL;
    t->nhelpers = nthreads - 1;
    t->th = (pthread_t*)tk_zalloc((t->nhelpers ? t->nhelpers : 1) * sizeof(pthread_t));
    if (!t->th) {
        tk_free_hook(t);
        return NULL;
    }
    pthread_mutex_init(&t->run_mu, NULL);
    pthread_mutex_init(&t->mu, NULL);
    pthread_cond_init(&t->wake, NULL);
    pthread_cond_init(&t->done, NULL);
    sigfillset(&all);
    pthread_sigmask(SIG_BLOCK, &all, &old);
    for (i = 0; i < t->nhelpers; i++) {
        tk_team_slot_t* sl = (tk_team_slot_t*)tk_zalloc(sizeof *sl);
        if (!sl)
            break;
        sl->t = t;
        sl->idx = i + 1;
        if (pthread_create(&t->th[i], NULL, tk_team_main, sl) != 0) {
            tk_free_hook(sl);
            break;
        }
        t->started++;
    }
    pthread_sigmask(SIG_SETMASK, &old, NULL);
    if (t->started != t->nhelpers) {
        tk_team_free(t);
        return NULL;
    }
    return t;
}

unsigned tk_team_run(void* team, unsigned nworkers, tk_task_fn fn, void* arg)
{
    tk_team_t* t = (tk_team_t*)team;
    unsigned nw = nworkers;
    if (nw > t->nhelpers + 1)
        nw = t->nhelpers + 1;
    if (nw <= 1) {
        fn(arg, 0, 1);
        return 1;
    }
    pthread_mutex_lock(&t->run_mu);
    pthread_mutex_lock(&t->mu);
    t->fn = fn;
    t->arg = arg;
    t->nw = nw;
    t->pending = nw - 1;
    t->gen++;
    pthread_cond_broadcast(&t->wake);
    pthread_mutex_unlock(&t->mu);
    fn(arg, 0, nw);
    pthread_mutex_lock(&t->mu);
    while (t->pending != 0)
        pthread_cond_wait(&t->done, &t->mu);
    pthread_mutex_unlock(&t->mu);
    pthread_mutex_unlock(&t->run_mu);
    return nw;
}

tk_runner_t tk_team_runner(tk_team_t* t)
{
    tk_runner_t r;
    r.run = tk_team_run;
    r.ctx = t;
    r.max_workers = t->nhelpers + 1;
    return r;
}

static int tk_q_scale(float amax_signed, float div, uint16_t* dh, float* id)
{
    float d = amax_signed / div;
    uint16_t h;
    if (d == 0.0f) {
        *dh = 0;
        *id = 0.0f;
        return TK_OK;
    }
    h = tk_f32_to_f16(d);
    if ((h & 0x7FFFu) >= 0x7C00u)
        return TK_ERANGE;
    if ((h & 0x7FFFu) == 0) {
        *dh = 0;
        *id = 0.0f;
        return TK_OK;
    }
    *dh = h;
    *id = d != 0.0f ? 1.0f / d : 0.0f;
    return TK_OK;
}

int tk_quantize_q8_0(const float* x, size_t n, tk_q8_0_t* out)
{
    size_t b, j, nb = n / TK_QBLOCK;
    if (n % TK_QBLOCK != 0)
        return TK_EINVAL;
    for (b = 0; b < nb; b++) {
        const float* p = x + b * TK_QBLOCK;
        float amax = 0.0f, id;
        uint16_t dh;
        int rc;
        for (j = 0; j < TK_QBLOCK; j++) {
            float a = fabsf(p[j]);
            if (!(a <= FLT_MAX))
                return TK_ERANGE;
            if (a > amax)
                amax = a;
        }
        rc = tk_q_scale(amax, 127.0f, &dh, &id);
        if (rc)
            return rc;
        out[b].d = dh;
        for (j = 0; j < TK_QBLOCK; j++) {
            float q = nearbyintf(p[j] * id);
            if (q > 127.0f)
                q = 127.0f;
            if (q < -127.0f)
                q = -127.0f;
            out[b].qs[j] = (int8_t)q;
        }
    }
    return TK_OK;
}

int tk_quantize_q4_0(const float* x, size_t n, tk_q4_0_t* out)
{
    size_t b, j, nb = n / TK_QBLOCK;
    if (n % TK_QBLOCK != 0)
        return TK_EINVAL;
    for (b = 0; b < nb; b++) {
        const float* p = x + b * TK_QBLOCK;
        float amax = 0.0f, mx = 0.0f, id;
        uint16_t dh;
        int rc;
        for (j = 0; j < TK_QBLOCK; j++) {
            float a = fabsf(p[j]);
            if (!(a <= FLT_MAX))
                return TK_ERANGE;
            if (a > amax) {
                amax = a;
                mx = p[j];
            }
        }
        rc = tk_q_scale(mx, -8.0f, &dh, &id);
        if (rc)
            return rc;
        out[b].d = dh;
        for (j = 0; j < TK_QBLOCK / 2; j++) {
            int q0 = (int)(p[j] * id + 8.5f), q1 = (int)(p[j + TK_QBLOCK / 2] * id + 8.5f);
            if (q0 > 15)
                q0 = 15;
            if (q1 > 15)
                q1 = 15;
            if (q0 < 0)
                q0 = 0;
            if (q1 < 0)
                q1 = 0;
            out[b].qs[j] = (uint8_t)(q0 | (q1 << 4));
        }
    }
    return TK_OK;
}

int tk_dequantize_q8_0(const tk_q8_0_t* in, size_t n, float* out)
{
    size_t b, j, nb = n / TK_QBLOCK;
    if (n % TK_QBLOCK != 0)
        return TK_EINVAL;
    for (b = 0; b < nb; b++) {
        float d = tk_f16_to_f32(in[b].d);
        for (j = 0; j < TK_QBLOCK; j++)
            out[b * TK_QBLOCK + j] = (float)in[b].qs[j] * d;
    }
    return TK_OK;
}

int tk_dequantize_q4_0(const tk_q4_0_t* in, size_t n, float* out)
{
    size_t b, j, nb = n / TK_QBLOCK;
    if (n % TK_QBLOCK != 0)
        return TK_EINVAL;
    for (b = 0; b < nb; b++) {
        float d = tk_f16_to_f32(in[b].d);
        for (j = 0; j < TK_QBLOCK / 2; j++) {
            out[b * TK_QBLOCK + j] = (float)((int)(in[b].qs[j] & 0x0Fu) - 8) * d;
            out[b * TK_QBLOCK + j + TK_QBLOCK / 2] = (float)((int)(in[b].qs[j] >> 4) - 8) * d;
        }
    }
    return TK_OK;
}

float tk_dot_q8_0_scalar(size_t nb, const tk_q8_0_t* x, const tk_q8_0_t* y)
{
    float acc = 0.0f;
    size_t b, j;
    for (b = 0; b < nb; b++) {
        int32_t s = 0;
        for (j = 0; j < TK_QBLOCK; j++)
            s += (int32_t)x[b].qs[j] * (int32_t)y[b].qs[j];
        acc += (float)s * (tk_f16_to_f32(x[b].d) * tk_f16_to_f32(y[b].d));
    }
    return acc;
}

float tk_dot_q4_0_scalar(size_t nb, const tk_q4_0_t* x, const tk_q8_0_t* y)
{
    float acc = 0.0f;
    size_t b, j;
    for (b = 0; b < nb; b++) {
        int32_t s = 0;
        for (j = 0; j < TK_QBLOCK / 2; j++) {
            s += ((int32_t)(x[b].qs[j] & 0x0Fu) - 8) * (int32_t)y[b].qs[j];
            s += ((int32_t)(x[b].qs[j] >> 4) - 8) * (int32_t)y[b].qs[j + TK_QBLOCK / 2];
        }
        acc += (float)s * (tk_f16_to_f32(x[b].d) * tk_f16_to_f32(y[b].d));
    }
    return acc;
}

void tk_micro_scalar(size_t kc, const float* ap, const float* bp, float* tile)
{
    float acc[4][4];
    size_t k;
    unsigned r, c;
    memset(acc, 0, sizeof acc);
    for (k = 0; k < kc; k++) {
        for (r = 0; r < 4; r++)
            for (c = 0; c < 4; c++)
                acc[r][c] += ap[k * 4 + r] * bp[k * 4 + c];
    }
    for (r = 0; r < 4; r++)
        for (c = 0; c < 4; c++)
            tile[r * 4 + c] = acc[r][c];
}

static tk_kern_t tk_kerns[TK_T_COUNT];
static int tk_kern_ok[TK_T_COUNT];
static pthread_once_t tk_kern_once = PTHREAD_ONCE_INIT;
static _Atomic(const tk_kern_t*) tk_best;
static simd_t tk_simd_tbl[TK_T_COUNT];

static void tk_kern_init(void)
{
    uint64_t caps;
    tk_kern_t* k;
    simd_init();
    caps = cpu_features();
    k = &tk_kerns[TK_T_SCALAR];
    k->name = "scalar";
    k->tier = TK_T_SCALAR;
    k->mr = 4;
    k->nr = 4;
    k->micro = tk_micro_scalar;
    k->dot_q8_0 = tk_dot_q8_0_scalar;
    k->dot_q4_0 = tk_dot_q4_0_scalar;
    simd_override_scalar(&tk_simd_tbl[TK_T_SCALAR]);
    k->dot_i8 = tk_simd_tbl[TK_T_SCALAR].dot_i8;
    k->dot_f32 = simd_scalar_dot;
    k->axpy_f32 = simd_scalar_axpy;
    k->f16_to_f32 = tk_f16_to_f32_scalar;
    k->f32_to_f16 = tk_f32_to_f16_scalar;
    k->tiny = tk_tiny_scalar;
    k->tiny_macs = 4096;
    tk_kern_ok[TK_T_SCALAR] = 1;
    tk_kern_neon_init(caps, tk_kerns, tk_kern_ok, tk_simd_tbl);
    tk_kern_x86_init(caps, tk_kerns, tk_kern_ok, tk_simd_tbl);
}

const tk_kern_t* tk_kern_tier(int tier)
{
    pthread_once(&tk_kern_once, tk_kern_init);
    if (tier < 0 || tier >= TK_T_COUNT || !tk_kern_ok[tier])
        return NULL;
    return &tk_kerns[tier];
}

const tk_kern_t* tk_kern_best(void)
{
    int t;
    const tk_kern_t* b = atomic_load_explicit(&tk_best, memory_order_acquire);
    if (b)
        return b;
    pthread_once(&tk_kern_once, tk_kern_init);
    b = &tk_kerns[TK_T_SCALAR];
    for (t = TK_T_COUNT - 1; t > 0; t--)
        if (tk_kern_ok[t]) {
            b = &tk_kerns[t];
            break;
        }
    atomic_store_explicit(&tk_best, b, memory_order_release);
    return b;
}

int32_t tk_dot_i8(const int8_t* a, const int8_t* b, size_t n)
{
    return tk_kern_best()->dot_i8(a, b, n);
}

float tk_dot_q8_0(size_t nblk, const tk_q8_0_t* x, const tk_q8_0_t* y)
{
    return tk_kern_best()->dot_q8_0(nblk, x, y);
}

float tk_dot_q4_0(size_t nblk, const tk_q4_0_t* x, const tk_q8_0_t* y)
{
    return tk_kern_best()->dot_q4_0(nblk, x, y);
}
