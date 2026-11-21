#ifndef DYN_BUILTINS_POLL_INC_C
#define DYN_BUILTINS_POLL_INC_C

#define DYN_POLL_INTERVAL 4096
#define DYN_POLL_MASK (DYN_POLL_INTERVAL - 1)
#define DYN_POLL_BYTES ((int64_t)1 << 20)
#define DYN_POLL_VALUES ((int)(DYN_POLL_BYTES / (int64_t)(2 * sizeof(JSValue))))

static inline int dyn_poll_interrupts(JSContext* ctx, int64_t i)
{
    if (likely((i & DYN_POLL_MASK) != 0))
        return 0;
    ctx->interrupt_counter = 1;
    return js_poll_interrupts(ctx);
}

static __attribute__((noinline, cold, unused)) int dyn_poll_now(JSContext* ctx)
{
    ctx->interrupt_counter = 1;
    return js_poll_interrupts(ctx);
}

static inline int dyn_poll_bytes(JSContext* ctx, int64_t* acc, int64_t nbytes)
{
    *acc += nbytes;
    if (likely(*acc < DYN_POLL_BYTES))
        return 0;
    *acc = 0;
    return dyn_poll_now(ctx);
}

static inline int dyn_poll_at(JSContext* ctx, int64_t pos, int64_t* next)
{
    if (likely(pos < *next))
        return 0;
    *next = pos + DYN_POLL_BYTES;
    return dyn_poll_now(ctx);
}

#endif
