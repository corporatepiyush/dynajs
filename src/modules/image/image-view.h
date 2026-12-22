#ifndef IMAGE_VIEW_H
#define IMAGE_VIEW_H

#include "dyna-arg.h"
#include "dyna-nat.h"
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define IV_U8 DYN_TA_U8
#define IV_F32 DYN_TA_F32
#define IV_F64 DYN_TA_F64
#define IV_U32 DYN_TA_U32
#define IV_MAX_DIM ((double)0x7fffffff)

typedef struct {
    uint8_t* base;
    void* ptr;
    size_t n;
    size_t bytes;
    unsigned kind;
    JSValueConst val;
} IvView;

// By value so no caller address escapes and loops keep the fields in registers; kind 0 means an exception is pending.
static inline IvView iv_view_flags(JSContext* ctx, JSValueConst v, const char* fn, const char* what, unsigned allowed)
{
    DynTaView dv;
    IvView out = { NULL, NULL, 0, 0, 0, JS_UNDEFINED };
    if (dyn_ta_view(ctx, v, allowed | DYN_TA_ALLOW_U8C | DYN_TA_NO_SAB, fn, what, &dv) == 0) {
        out.base = dv.base;
        out.ptr = dv.ptr;
        out.n = dv.n;
        out.bytes = dv.bytes;
        out.kind = dv.kind;
        out.val = v;
    }
    return out;
}

static inline IvView iv_view(JSContext* ctx, JSValueConst v, const char* fn, const char* what, unsigned allowed)
{
    return iv_view_flags(ctx, v, fn, what, allowed);
}

static inline IvView iv_view_w(JSContext* ctx, JSValueConst v, const char* fn, const char* what, unsigned allowed)
{
    return iv_view_flags(ctx, v, fn, what, allowed | DYN_TA_WRITE);
}

static inline int iv_overlap(const IvView* a, const IvView* b)
{
    return a->bytes && b->bytes && a->base < b->base + b->bytes && b->base < a->base + a->bytes;
}

int iv_int(JSContext* ctx, JSValueConst v, const char* fn, const char* what, double lo, double hi, size_t* out);

int iv_num(JSContext* ctx, JSValueConst v, const char* fn, const char* what, double lo, double hi, double* out);

static inline size_t iv_cl(int64_t i, size_t n)
{
    return i < 0 ? 0 : (size_t)i >= n ? n - 1 : (size_t)i;
}

static inline int iv_dims_overflow(size_t a, size_t b)
{
    return a != 0 && b > (size_t)-1 / a;
}

static inline int iv_should_offload(void)
{
    return dyn_fiber_any() && dyn_fiber_can_offload_slow();
}

typedef struct {
    JSBufferLock locks[4];
    int n;
} IvLocks;

static inline void iv_locks_init(IvLocks* lk)
{
    lk->n = 0;
}

static inline void iv_locks_unlock(JSContext* ctx, IvLocks* lk)
{
    while (lk->n > 0)
        JS_UnlockArrayBuffer(ctx, &lk->locks[--lk->n]);
}

static inline int iv_lock_out(JSContext* ctx, int live, const IvView* o, IvLocks* lk)
{
    if (!live || o->bytes == 0)
        return 0;
    if (JS_LockArrayBuffer(ctx, o->val, 1, &lk->locks[lk->n]) < 0)
        return -1;
    lk->n++;
    return 0;
}

static inline int iv_lock_in(JSContext* ctx, int live, const IvView* s, IvLocks* lk)
{
    if (!live || s->bytes == 0)
        return 0;
    for (int i = 0; i < lk->n; i++) {
        if (lk->locks[i].write && JS_SameArrayBuffer(lk->locks[i].buf, s->val))
            return 0;
    }
    if (JS_LockArrayBuffer(ctx, s->val, 0, &lk->locks[lk->n]) < 0)
        return -1;
    lk->n++;
    return 0;
}

static inline int iv_stop_poll(JSContext* ctx, int live)
{
    if (__builtin_expect(live, 0)) {
        int st = dyn_fiber_cancel_state();
        return st > 0 || (st < 0 && JS_CheckInterrupt(ctx) != 0);
    }
    return JS_CheckInterrupt(ctx) != 0;
}

static inline JSValue iv_throw_cancelled(JSContext* ctx)
{
    if (!JS_HasException(ctx) && !JS_CheckInterrupt(ctx))
        return JS_ThrowInternalError(ctx, "interrupted");
    return JS_EXCEPTION;
}

#endif
