
#ifndef DYNA_FIBER_INC_C
#define DYNA_FIBER_INC_C

#include <pthread.h>
#include <time.h>
#include "core/dyn-thread-name.h"
#include "core/dyn-pool.h"
#include <stdatomic.h>
#include <sys/mman.h>

#include "cutils.h"
#include "dyna-libc.h"
#include "list.h"

#if (defined(__aarch64__) || defined(__x86_64__)) && !defined(_WIN32)
#define DYN_FIBER_NATIVE 1
#else
#define DYN_FIBER_NATIVE 0
#endif

#if defined(__SANITIZE_ADDRESS__)
#define DYN_FIBER_ASAN 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define DYN_FIBER_ASAN 1
#endif
#endif
#ifndef DYN_FIBER_ASAN
#define DYN_FIBER_ASAN 0
#endif

#if defined(__SANITIZE_THREAD__)
#define DYN_FIBER_TSAN 1
#elif defined(__has_feature)
#if __has_feature(thread_sanitizer)
#define DYN_FIBER_TSAN 1
#endif
#endif
#ifndef DYN_FIBER_TSAN
#define DYN_FIBER_TSAN 0
#endif

#if DYN_FIBER_ASAN
void __sanitizer_start_switch_fiber(void** fake_stack_save, const void* bottom,
    size_t size);
void __sanitizer_finish_switch_fiber(void* fake_stack_save,
    const void** bottom_old, size_t* size_old);
#endif
#if DYN_FIBER_TSAN
void* __tsan_get_current_fiber(void);
void* __tsan_create_fiber(unsigned flags);
void __tsan_destroy_fiber(void* fiber);
void __tsan_switch_to_fiber(void* fiber, unsigned flags);
#endif

#define DYN_FIBER_STACK_SIZE ((size_t)8 << 20)
#define DYN_FIBER_GUARD_SIZE ((size_t)64 << 10)
#define DYN_FIBER_JS_MARGIN ((size_t)256 << 10)
#define DYN_FIBER_THREAD_STACK ((size_t)512 << 10)
#define DYN_FIBER_STACK_CACHE 32
#define DYN_FIBER_TLS_CACHE 16
#define DYN_FIBER_MAX_THREADS 128

enum {
    DYN_FIBER_RUNNING = 0,
    DYN_FIBER_WANT_THREAD,
    DYN_FIBER_WANT_JS,
    DYN_FIBER_AWAIT,
    DYN_FIBER_DONE,
};

struct DynFiber {
    void* sp;
    void* host_sp;
    char* stack;
    JSContext* ctx;
    DynFiberEntry* entry;
    void* arg;
    int state;
    int offloaded;
    int cancelled;
    _Atomic int cancel_req;
    JSValue result;
    JSValue promise;
    int pool_cls;
    uintptr_t hint_key;
    int64_t work_ns;
    JSValue await_val;
    JSValue await_res;
    JSValue await_box;
    int await_rejected;
    JSValueStack vs;
    void* loop;
    JSLoopPost post;
    struct list_head link;
    struct list_head wait_link;
    int waiting;
    void* js_frame;
#if DYN_FIBER_ASAN
    void* asan_fake;
    const void* asan_host_bottom;
    size_t asan_host_size;
#endif
#if DYN_FIBER_TSAN
    void* tsan_fiber;
    void* tsan_host;
#endif
};

static _Thread_local DynFiber* dyn_fiber_cur_tls;
static _Thread_local struct list_head dyn_fiber_live;
static _Thread_local int dyn_fiber_live_ready;
static _Thread_local int dyn_fiber_shutting_down;
static _Thread_local struct list_head dyn_fiber_waiting;

_Atomic int dyn_fiber_offloaded_n;
_Atomic int dyn_fiber_live_n;
_Atomic int dyn_fiber_draining_cpu;
static _Thread_local int dyn_fiber_thread_offloaded;
static _Atomic uint64_t dyn_fiber_threads_spawned;
static _Atomic uint64_t dyn_fiber_threads_inline;
static _Atomic int dyn_fiber_threads_live;
static _Atomic uint64_t dyn_fiber_pool_jobs;
#if DYN_FIBER_NATIVE
#define DYN_FIBER_HEAVY_NS 4000000LL
#define DYN_FIBER_HINT_N 64u

typedef struct {
    uintptr_t key;
    uint8_t heavy;
} DynFiberHint;

static _Thread_local dyn_pool_t* dyn_fiber_pool;
static _Thread_local dyn_pool_chan_t* dyn_fiber_chan;
static _Thread_local dyn_pool_chan_t* dyn_fiber_chan_heavy;
static _Thread_local DynFiberHint dyn_fiber_hints[DYN_FIBER_HINT_N];

static int64_t dyn_fiber_now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000000LL + (int64_t)ts.tv_nsec;
}

static size_t dyn_fiber_hint_idx(uintptr_t key)
{
    return (size_t)(((key >> 4) ^ (key >> 11)) & (DYN_FIBER_HINT_N - 1u));
}

static int dyn_fiber_hint_is_heavy(uintptr_t key)
{
    const DynFiberHint* h = &dyn_fiber_hints[dyn_fiber_hint_idx(key)];
    return h->key == key && h->heavy > 0;
}

static void dyn_fiber_hint_record(uintptr_t key, int64_t ns)
{
    DynFiberHint* h = &dyn_fiber_hints[dyn_fiber_hint_idx(key)];
    if (ns >= DYN_FIBER_HEAVY_NS) {
        h->key = key;
        h->heavy = 4;
    } else if (h->key == key && h->heavy > 0) {
        h->heavy--;
    }
}
#endif

typedef struct {
    JSLoopPost post;
    JSRuntime* rt;
    void* loop;
    _Atomic int armed, queued;
} DynFiberWake;

static _Thread_local DynFiberWake* dyn_fiber_wake;
static _Thread_local DynFiber* dyn_fiber_spare[DYN_FIBER_TLS_CACHE];
static _Thread_local int dyn_fiber_n_spare;
static _Thread_local char* dyn_fiber_stack_spare[DYN_FIBER_TLS_CACHE];
static _Thread_local int dyn_fiber_n_stack_spare;

static pthread_mutex_t dyn_fiber_stack_mu = PTHREAD_MUTEX_INITIALIZER;
static char* dyn_fiber_stack_cache[DYN_FIBER_STACK_CACHE];
static int dyn_fiber_stack_cached;

static __attribute__((noinline)) DynFiber* dyn_fiber_cur_get(void)
{
    return dyn_fiber_cur_tls;
}

static __attribute__((noinline)) void dyn_fiber_cur_set(DynFiber* f)
{
    dyn_fiber_cur_tls = f;
}

#if DYN_FIBER_NATIVE

void dyn_ctx_switch(void** from_sp, void* to_sp);
void dyn_ctx_boot(void);

#if defined(__APPLE__)
#define DYN_ASM_SYM(x) "_" #x
#define DYN_ASM_TYPE(x)
#else
#define DYN_ASM_SYM(x) #x
#define DYN_ASM_TYPE(x) ".type " #x ", %function\n"
#endif

#if defined(__aarch64__)
__asm__(
    ".text\n"
    ".p2align 2\n"
    ".globl " DYN_ASM_SYM(dyn_ctx_switch) "\n" DYN_ASM_TYPE(dyn_ctx_switch)
        DYN_ASM_SYM(dyn_ctx_switch) ":\n"
                                    "    sub sp, sp, #160\n"
                                    "    stp x19, x20, [sp, #0]\n"
                                    "    stp x21, x22, [sp, #16]\n"
                                    "    stp x23, x24, [sp, #32]\n"
                                    "    stp x25, x26, [sp, #48]\n"
                                    "    stp x27, x28, [sp, #64]\n"
                                    "    stp x29, x30, [sp, #80]\n"
                                    "    stp d8, d9, [sp, #96]\n"
                                    "    stp d10, d11, [sp, #112]\n"
                                    "    stp d12, d13, [sp, #128]\n"
                                    "    stp d14, d15, [sp, #144]\n"
                                    "    mov x9, sp\n"
                                    "    str x9, [x0]\n"
                                    "    mov sp, x1\n"
                                    "    ldp x19, x20, [sp, #0]\n"
                                    "    ldp x21, x22, [sp, #16]\n"
                                    "    ldp x23, x24, [sp, #32]\n"
                                    "    ldp x25, x26, [sp, #48]\n"
                                    "    ldp x27, x28, [sp, #64]\n"
                                    "    ldp x29, x30, [sp, #80]\n"
                                    "    ldp d8, d9, [sp, #96]\n"
                                    "    ldp d10, d11, [sp, #112]\n"
                                    "    ldp d12, d13, [sp, #128]\n"
                                    "    ldp d14, d15, [sp, #144]\n"
                                    "    add sp, sp, #160\n"
                                    "    ret\n"
                                    ".p2align 2\n"
                                    ".globl " DYN_ASM_SYM(dyn_ctx_boot) "\n" DYN_ASM_TYPE(dyn_ctx_boot)
                                        DYN_ASM_SYM(dyn_ctx_boot) ":\n"
                                                                  "    mov x0, x19\n"
                                                                  "    mov x29, #0\n"
                                                                  "    mov x30, #0\n"
                                                                  "    bl " DYN_ASM_SYM(dyn_fiber_main) "\n"
                                                                                                        "    brk #1\n");
#else
__asm__(
    ".text\n"
    ".p2align 4\n"
    ".globl " DYN_ASM_SYM(dyn_ctx_switch) "\n" DYN_ASM_TYPE(dyn_ctx_switch)
        DYN_ASM_SYM(dyn_ctx_switch) ":\n"
                                    "    pushq %rbp\n"
                                    "    pushq %rbx\n"
                                    "    pushq %r12\n"
                                    "    pushq %r13\n"
                                    "    pushq %r14\n"
                                    "    pushq %r15\n"
                                    "    movq %rsp, (%rdi)\n"
                                    "    movq %rsi, %rsp\n"
                                    "    popq %r15\n"
                                    "    popq %r14\n"
                                    "    popq %r13\n"
                                    "    popq %r12\n"
                                    "    popq %rbx\n"
                                    "    popq %rbp\n"
                                    "    ret\n"
                                    ".p2align 4\n"
                                    ".globl " DYN_ASM_SYM(dyn_ctx_boot) "\n" DYN_ASM_TYPE(dyn_ctx_boot)
                                        DYN_ASM_SYM(dyn_ctx_boot) ":\n"
                                                                  "    movq %r12, %rdi\n"
                                                                  "    xorl %ebp, %ebp\n"
                                                                  "    call " DYN_ASM_SYM(dyn_fiber_main) "\n"
                                                                                                          "    ud2\n");
#endif

static void dyn_fiber_stack_put_global(char* st)
{
    if (!st)
        return;
    pthread_mutex_lock(&dyn_fiber_stack_mu);
    if (dyn_fiber_stack_cached < DYN_FIBER_STACK_CACHE) {
        dyn_fiber_stack_cache[dyn_fiber_stack_cached++] = st;
        st = NULL;
    }
    pthread_mutex_unlock(&dyn_fiber_stack_mu);
    if (st)
        munmap(st, DYN_FIBER_STACK_SIZE);
}

static char* dyn_fiber_stack_get(void)
{
    char* st = NULL;
    if (dyn_fiber_n_stack_spare > 0)
        return dyn_fiber_stack_spare[--dyn_fiber_n_stack_spare];
    pthread_mutex_lock(&dyn_fiber_stack_mu);
    if (dyn_fiber_stack_cached > 0)
        st = dyn_fiber_stack_cache[--dyn_fiber_stack_cached];
    pthread_mutex_unlock(&dyn_fiber_stack_mu);
    if (st)
        return st;
    st = mmap(NULL, DYN_FIBER_STACK_SIZE, PROT_READ | PROT_WRITE,
        MAP_PRIVATE | MAP_ANON, -1, 0);
    if (st == MAP_FAILED)
        return NULL;
    if (mprotect(st, DYN_FIBER_GUARD_SIZE, PROT_NONE) < 0) {
        munmap(st, DYN_FIBER_STACK_SIZE);
        return NULL;
    }
    return st;
}

static void dyn_fiber_stack_put(char* st)
{
    if (!st)
        return;
    if (dyn_fiber_n_stack_spare < DYN_FIBER_TLS_CACHE && !dyn_fiber_shutting_down) {
        dyn_fiber_stack_spare[dyn_fiber_n_stack_spare++] = st;
        return;
    }
    dyn_fiber_stack_put_global(st);
}

static void dyn_fiber_enter(DynFiber* f)
{
#if DYN_FIBER_TSAN
    f->tsan_host = __tsan_get_current_fiber();
    __tsan_switch_to_fiber(f->tsan_fiber, 0);
#endif
#if DYN_FIBER_ASAN
    {
        void* host_fake = NULL;
        __sanitizer_start_switch_fiber(&host_fake,
            f->stack + DYN_FIBER_GUARD_SIZE,
            DYN_FIBER_STACK_SIZE - DYN_FIBER_GUARD_SIZE);
        dyn_ctx_switch(&f->host_sp, f->sp);
        __sanitizer_finish_switch_fiber(host_fake, NULL, NULL);
    }
#else
    dyn_ctx_switch(&f->host_sp, f->sp);
#endif
}

static void dyn_fiber_leave(DynFiber* f, int final)
{
#if DYN_FIBER_TSAN
    __tsan_switch_to_fiber(f->tsan_host, 0);
#endif
#if DYN_FIBER_ASAN
    __sanitizer_start_switch_fiber(final ? NULL : &f->asan_fake,
        f->asan_host_bottom, f->asan_host_size);
    dyn_ctx_switch(&f->sp, f->host_sp);
    __sanitizer_finish_switch_fiber(f->asan_fake, &f->asan_host_bottom,
        &f->asan_host_size);
#else
    (void) final;
    dyn_ctx_switch(&f->sp, f->host_sp);
#endif
}

void dyn_fiber_main(DynFiber* f);

void dyn_fiber_main(DynFiber* f)
{
#if DYN_FIBER_ASAN
    __sanitizer_finish_switch_fiber(NULL, &f->asan_host_bottom,
        &f->asan_host_size);
#endif
    f->result = f->entry(f->ctx, f->arg);
    f->state = DYN_FIBER_DONE;
    dyn_fiber_leave(f, 1);
    abort();
}

static void dyn_fiber_free(DynFiber* f)
{
    JSContext* ctx = f->ctx;
    list_del(&f->link);
    atomic_fetch_sub_explicit(&dyn_fiber_live_n, 1, memory_order_relaxed);
    JS_FreeValue(ctx, f->promise);
#if DYN_FIBER_TSAN
    if (f->tsan_fiber)
        __tsan_destroy_fiber(f->tsan_fiber);
#endif
    dyn_fiber_stack_put(f->stack);
    if (dyn_fiber_n_spare < DYN_FIBER_TLS_CACHE && !dyn_fiber_shutting_down)
        dyn_fiber_spare[dyn_fiber_n_spare++] = f;
    else
        free(f);
}

static void dyn_fiber_settle(DynFiber* f)
{
    JSContext* ctx = f->ctx;
    if (JS_IsException(f->result)) {
        if (!JS_HasUncatchableException(ctx)) {
            JSValue err = JS_GetException(ctx);
            (void)dyn_settle(ctx, f->promise, err, 1);
            JS_FreeValue(ctx, err);
        }
    } else {
        (void)dyn_settle(ctx, f->promise, f->result, 0);
        JS_FreeValue(ctx, f->result);
    }
    dyn_fiber_free(f);
}

static void dyn_fiber_resume_on_js(DynFiber* f)
{
    JSRuntime* rt = JS_GetRuntime(f->ctx);
    DynFiber* prev = dyn_fiber_cur_get();
    uintptr_t top, limit;
    size_t below;
    void *host = JS_SwapStackFrame(rt, NULL), *saved = f->js_frame, *own;
    JS_SwapStackFrame(rt, saved ? saved : host);
    JS_GetStackBounds(rt, &top, &limit);
    below = JS_EnterValueStack(rt, &f->vs);
    JS_SetStackBounds(rt, (uintptr_t)(f->stack + DYN_FIBER_STACK_SIZE),
        (uintptr_t)(f->stack + DYN_FIBER_GUARD_SIZE + DYN_FIBER_JS_MARGIN) + below);
    dyn_fiber_cur_set(f);
    f->state = DYN_FIBER_RUNNING;
    dyn_fiber_enter(f);
    dyn_fiber_cur_set(prev);
    JS_SetStackBounds(rt, top, limit);
    JS_LeaveValueStack(rt, &f->vs);
    own = JS_SwapStackFrame(rt, host);
    f->js_frame = f->state != DYN_FIBER_DONE && own != host ? own : NULL;
    if (f->js_frame && !saved)
        JS_DetachStackFrames(own, host);
}

static void dyn_fiber_drive(DynFiber* f);

static void* dyn_fiber_thread(void* p)
{
    DynFiber* f = p;
    dyn_thread_name("dyn-fiber");
    dyn_fiber_cur_set(f);
    dyn_fiber_enter(f);
    dyn_fiber_cur_set(NULL);
    atomic_fetch_sub_explicit(&dyn_fiber_threads_live, 1, memory_order_relaxed);
    js_std_loop_post(f->loop, &f->post);
    return NULL;
}

static int dyn_fiber_spawn(DynFiber* f);

static void dyn_fiber_drop_interrupt(JSContext* ctx)
{
    if (JS_HasUncatchableException(ctx))
        JS_FreeValue(ctx, JS_GetException(ctx));
}

static int dyn_fiber_must_wait(const DynFiber* f, int err)
{
    if (dyn_fiber_shutting_down || dyn_fiber_thread_offloaded <= 0)
        return 0;
    if (f->pool_cls)
        return err == EAGAIN || err == EBUSY;
    return atomic_load_explicit(&dyn_fiber_threads_live, memory_order_relaxed) >= DYN_FIBER_MAX_THREADS;
}

static void dyn_fiber_start_waiting(void)
{
    while (!list_empty(&dyn_fiber_waiting)) {
        DynFiber* w = list_entry(dyn_fiber_waiting.next, DynFiber, wait_link);
        if (!w->pool_cls && !dyn_fiber_shutting_down
            && atomic_load_explicit(&dyn_fiber_threads_live, memory_order_relaxed) >= DYN_FIBER_MAX_THREADS)
            return;
        list_del(&w->wait_link);
        w->waiting = 0;
        if (dyn_fiber_shutting_down || dyn_fiber_spawn(w) < 0) {
            if (w->pool_cls && dyn_fiber_must_wait(w, errno)) {
                w->waiting = 1;
                list_add(&w->wait_link, &dyn_fiber_waiting);
                return;
            }
            atomic_fetch_add_explicit(&dyn_fiber_threads_inline, 1, memory_order_relaxed);
            {
                JSContext* wc = w->ctx;
                dyn_fiber_drive(w);
                if (dyn_fiber_shutting_down)
                    dyn_fiber_drop_interrupt(wc);
            }
        }
    }
}

static void dyn_fiber_pool_work(void* p)
{
    DynFiber* f = p;
    int64_t t0 = f->pool_cls == 1 ? dyn_fiber_now_ns() : 0;
    dyn_fiber_cur_set(f);
    dyn_fiber_enter(f);
    dyn_fiber_cur_set(NULL);
    if (f->pool_cls == 1)
        f->work_ns = dyn_fiber_now_ns() - t0;
    js_std_loop_post(f->loop, &f->post);
}

static int dyn_fiber_pool_any_backlog(void)
{
    return (dyn_fiber_chan && dyn_pool_backlog(dyn_fiber_chan) != 0)
        || (dyn_fiber_chan_heavy && dyn_pool_backlog(dyn_fiber_chan_heavy) != 0);
}

static void dyn_fiber_pool_pump(void)
{
    int held = dyn_fiber_pool_any_backlog();
    if (held) {
        atomic_store_explicit(&dyn_fiber_wake->armed, 1, memory_order_seq_cst);
        atomic_thread_fence(memory_order_seq_cst);
    }
    if (dyn_fiber_chan)
        dyn_pool_drain(dyn_fiber_chan);
    if (dyn_fiber_chan_heavy)
        dyn_pool_drain(dyn_fiber_chan_heavy);
    if (held && !dyn_fiber_pool_any_backlog())
        atomic_store_explicit(&dyn_fiber_wake->armed, 0, memory_order_relaxed);
}

static void dyn_fiber_pool_notify(void* p)
{
    DynFiberWake* w = p;
    atomic_thread_fence(memory_order_seq_cst);
    if (atomic_load_explicit(&w->armed, memory_order_relaxed)
        && !atomic_exchange_explicit(&w->queued, 1, memory_order_acq_rel))
        js_std_loop_post(w->loop, &w->post);
}

static void dyn_fiber_pool_woken(JSContext* ctx, void* udata)
{
    DynFiberWake* w = udata;
    (void)ctx;
    atomic_exchange_explicit(&w->queued, 0, memory_order_acq_rel);
    dyn_fiber_pool_pump();
}

static void dyn_fiber_pool_close(void)
{
    if (!dyn_fiber_chan || dyn_fiber_thread_offloaded > 0)
        return;
    if (dyn_fiber_chan_heavy) {
        dyn_pool_drain(dyn_fiber_chan_heavy);
        dyn_pool_chan_free(dyn_fiber_chan_heavy);
        dyn_fiber_chan_heavy = NULL;
    }
    dyn_pool_drain(dyn_fiber_chan);
    dyn_pool_chan_free(dyn_fiber_chan);
    if (atomic_load_explicit(&dyn_fiber_wake->queued, memory_order_acquire))
        js_std_loop_unpost(dyn_fiber_wake->loop, &dyn_fiber_wake->post);
    free(dyn_fiber_wake);
    dyn_pool_shared_release(dyn_fiber_pool);
    dyn_fiber_wake = NULL;
    dyn_fiber_chan = NULL;
    dyn_fiber_pool = NULL;
}

static int dyn_fiber_pool_foreign(const DynFiber* f)
{
    return dyn_fiber_chan && dyn_fiber_wake->rt != JS_GetRuntime(f->ctx);
}

static int dyn_fiber_pool_pinned(void)
{
    return dyn_fiber_thread_offloaded > 0 || atomic_load_explicit(&dyn_fiber_wake->queued, memory_order_acquire);
}

static dyn_pool_chan_t* dyn_fiber_pool_chan(const DynFiber* f, int heavy)
{
    if (dyn_fiber_pool_foreign(f)) {
        if (dyn_fiber_pool_pinned())
            return NULL;
        dyn_fiber_pool_close();
    }
    if (!dyn_fiber_chan) {
        dyn_fiber_wake = calloc(1, sizeof(*dyn_fiber_wake));
        if (!dyn_fiber_wake)
            return NULL;
        dyn_fiber_wake->rt = JS_GetRuntime(f->ctx);
        dyn_fiber_wake->loop = f->loop;
        dyn_fiber_wake->post.fn = dyn_fiber_pool_woken;
        dyn_fiber_wake->post.udata = dyn_fiber_wake;
        dyn_fiber_pool = dyn_pool_shared_acquire();
        if (dyn_fiber_pool) {
            dyn_fiber_chan = dyn_pool_chan_new_notify(dyn_fiber_pool, dyn_fiber_pool_notify, dyn_fiber_wake);
            if (dyn_fiber_chan)
                dyn_fiber_chan_heavy = dyn_pool_chan_new_notify(dyn_fiber_pool, dyn_fiber_pool_notify, dyn_fiber_wake);
        }
        if (!dyn_fiber_chan || !dyn_fiber_chan_heavy) {
            if (dyn_fiber_chan_heavy)
                dyn_pool_chan_free(dyn_fiber_chan_heavy);
            if (dyn_fiber_chan)
                dyn_pool_chan_free(dyn_fiber_chan);
            dyn_pool_shared_release(dyn_fiber_pool);
            free(dyn_fiber_wake);
            dyn_fiber_wake = NULL;
            dyn_fiber_chan = NULL;
            dyn_fiber_chan_heavy = NULL;
            dyn_fiber_pool = NULL;
        }
    }
    return heavy ? dyn_fiber_chan_heavy : dyn_fiber_chan;
}

static void dyn_fiber_back_on_js(JSContext* ctx, void* udata)
{
    DynFiber* f = udata;
    js_std_loop_release(ctx);
    if (f->pool_cls == 1 && f->hint_key)
        dyn_fiber_hint_record(f->hint_key, f->work_ns);
    if (f->pool_cls && dyn_fiber_chan)
        dyn_fiber_pool_pump();
    f->pool_cls = 0;
    f->offloaded = 0;
    dyn_fiber_thread_offloaded--;
    atomic_fetch_sub_explicit(&dyn_fiber_offloaded_n, 1, memory_order_acq_rel);
    dyn_fiber_drive(f);
    dyn_fiber_start_waiting();
}

static int dyn_fiber_spawn(DynFiber* f)
{
    pthread_attr_t attr;
    pthread_t th;
    int rc;
    f->loop = js_std_loop_hold(f->ctx);
    if (!f->loop)
        return -1;
    f->post.fn = dyn_fiber_back_on_js;
    f->post.udata = f;
    if (f->pool_cls) {
        int heavy = (f->pool_cls == 1) && f->hint_key && dyn_fiber_hint_is_heavy(f->hint_key);
        dyn_pool_chan_t* ch = dyn_fiber_pool_chan(f, heavy);
        int e = ENOSYS;
        rc = -1;
        if (ch) {
            f->offloaded = 1;
            atomic_fetch_add_explicit(&dyn_fiber_offloaded_n, 1, memory_order_acq_rel);
            rc = f->pool_cls == 1 ? dyn_pool_submit_cpu(ch, dyn_fiber_pool_work, NULL, f)
                                  : dyn_pool_submit(ch, dyn_fiber_pool_work, NULL, f);
            e = errno;
            if (rc != 0) {
                f->offloaded = 0;
                atomic_fetch_sub_explicit(&dyn_fiber_offloaded_n, 1, memory_order_acq_rel);
            }
        }
        if (rc != 0) {
            js_std_loop_release(f->ctx);
            errno = e;
            return -1;
        }
        dyn_fiber_thread_offloaded++;
        atomic_fetch_add_explicit(&dyn_fiber_pool_jobs, 1, memory_order_relaxed);
        if (dyn_pool_backlog(ch))
            dyn_fiber_pool_pump();
        return 0;
    }
    if (pthread_attr_init(&attr)) {
        js_std_loop_release(f->ctx);
        return -1;
    }
    pthread_attr_setstacksize(&attr, DYN_FIBER_THREAD_STACK);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    f->offloaded = 1;
    atomic_fetch_add_explicit(&dyn_fiber_offloaded_n, 1, memory_order_acq_rel);
    atomic_fetch_add_explicit(&dyn_fiber_threads_live, 1, memory_order_relaxed);
    rc = pthread_create(&th, &attr, dyn_fiber_thread, f);
    pthread_attr_destroy(&attr);
    if (rc) {
        f->offloaded = 0;
        atomic_fetch_sub_explicit(&dyn_fiber_offloaded_n, 1, memory_order_acq_rel);
        atomic_fetch_sub_explicit(&dyn_fiber_threads_live, 1, memory_order_relaxed);
        js_std_loop_release(f->ctx);
        return -1;
    }
    dyn_fiber_thread_offloaded++;
    atomic_fetch_add_explicit(&dyn_fiber_threads_spawned, 1, memory_order_relaxed);
    return 0;
}

static JSClassID dyn_fiber_box_cid;
static const JSClassDef dyn_fiber_box_def = { .class_name = "FiberAwait" };

static JSValue dyn_fiber_box_new(JSContext* ctx, DynFiber* f)
{
    JSRuntime* rt = JS_GetRuntime(ctx);
    JSValue box;
    JS_NewClassID(&dyn_fiber_box_cid);
    if (!JS_IsRegisteredClass(rt, dyn_fiber_box_cid) && JS_NewClass(rt, dyn_fiber_box_cid, &dyn_fiber_box_def) < 0)
        return JS_ThrowOutOfMemory(ctx);
    box = JS_NewObjectProtoClass(ctx, JS_NULL, dyn_fiber_box_cid);
    if (!JS_IsException(box))
        JS_SetOpaque(box, f);
    return box;
}

static JSValue dyn_fiber_on_settled(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic, JSValue* data)
{
    DynFiber* f = JS_GetOpaque(data[0], dyn_fiber_box_cid);
    (void)this_val;
    if (!f || f->state != DYN_FIBER_AWAIT)
        return JS_UNDEFINED;
    f->await_res = argc > 0 ? JS_DupValue(ctx, argv[0]) : JS_UNDEFINED;
    f->await_rejected = magic;
    dyn_fiber_drive(f);
    return JS_UNDEFINED;
}

static int dyn_fiber_subscribe(DynFiber* f)
{
    JSContext* ctx = f->ctx;
    JSValue box = dyn_fiber_box_new(ctx, f);
    JSValue cbs[2], r, v;
    JSAtom then_atom;
    int delivered;
    if (JS_IsException(box))
        return -1;
    cbs[0] = JS_NewCFunctionData(ctx, dyn_fiber_on_settled, 1, 0, 1, &box);
    cbs[1] = JS_NewCFunctionData(ctx, dyn_fiber_on_settled, 1, 1, 1, &box);
    then_atom = JS_IsException(cbs[0]) || JS_IsException(cbs[1]) ? JS_ATOM_NULL : JS_NewAtom(ctx, "then");
    if (then_atom == JS_ATOM_NULL) {
        JS_FreeValue(ctx, cbs[0]);
        JS_FreeValue(ctx, cbs[1]);
        JS_FreeValue(ctx, box);
        return -1;
    }
    f->await_box = JS_DupValue(ctx, box);
    v = JS_DupValue(ctx, f->await_val);
    r = JS_Invoke(ctx, v, then_atom, 2, (JSValueConst*)cbs);
    JS_FreeValue(ctx, v);
    JS_FreeAtom(ctx, then_atom);
    JS_FreeValue(ctx, cbs[0]);
    JS_FreeValue(ctx, cbs[1]);
    delivered = !JS_GetOpaque(box, dyn_fiber_box_cid);
    JS_FreeValue(ctx, box);
    if (JS_IsException(r)) {
        if (!delivered)
            return -1;
        if (!JS_HasUncatchableException(ctx))
            JS_FreeValue(ctx, JS_GetException(ctx));
        return 0;
    }
    JS_FreeValue(ctx, r);
    return 0;
}

static void dyn_fiber_await_close(DynFiber* f)
{
    JSContext* ctx = f->ctx;
    if (JS_IsUndefined(f->await_box))
        return;
    JS_SetOpaque(f->await_box, NULL);
    JS_FreeValue(ctx, f->await_box);
    f->await_box = JS_UNDEFINED;
}

static void dyn_fiber_drive(DynFiber* f)
{
    for (;;) {
        dyn_fiber_resume_on_js(f);
        switch (f->state) {
        case DYN_FIBER_DONE:
            dyn_fiber_settle(f);
            return;
        case DYN_FIBER_WANT_THREAD:
            if (f->pool_cls && dyn_fiber_pool_foreign(f) && dyn_fiber_pool_pinned())
                f->pool_cls = 0;
            if (!f->pool_cls && dyn_fiber_must_wait(f, 0)) {
                f->waiting = 1;
                list_add_tail(&f->wait_link, &dyn_fiber_waiting);
                return;
            }
            if (dyn_fiber_shutting_down || dyn_fiber_spawn(f) < 0) {
                if (f->pool_cls && dyn_fiber_must_wait(f, errno)) {
                    f->waiting = 1;
                    list_add_tail(&f->wait_link, &dyn_fiber_waiting);
                    return;
                }
                f->pool_cls = 0;
                atomic_fetch_add_explicit(&dyn_fiber_threads_inline, 1,
                    memory_order_relaxed);
                continue;
            }
            return;
        case DYN_FIBER_AWAIT:
            if (dyn_fiber_subscribe(f) < 0) {
                if (JS_HasUncatchableException(f->ctx)) {
                    f->cancelled = 1;
                    f->await_res = JS_UNDEFINED;
                    f->await_rejected = 2;
                } else {
                    f->await_res = JS_GetException(f->ctx);
                    f->await_rejected = 1;
                }
                continue;
            }
            return;
        default:
            abort();
        }
    }
}

static void dyn_fiber_shutdown(JSRuntime* rt)
{
    struct list_head *el, *el1;
    JSContext* sctx;
    int progress = 1;
    (void)rt;
    if (!dyn_fiber_live_ready)
        return;
    dyn_fiber_shutting_down = 1;
    sctx = list_empty(&dyn_fiber_live) ? NULL : list_entry(dyn_fiber_live.next, DynFiber, link)->ctx;
    while (!list_empty(&dyn_fiber_live) && progress) {
        progress = 0;
        dyn_fiber_drop_interrupt(sctx);
        if (!list_empty(&dyn_fiber_waiting)) {
            dyn_fiber_start_waiting();
            progress = 1;
            continue;
        }
        if (dyn_fiber_thread_offloaded > 0) {
            list_for_each(el, &dyn_fiber_live)
                atomic_store_explicit(&list_entry(el, DynFiber, link)->cancel_req, 1,
                    memory_order_release);
            atomic_store_explicit(&dyn_fiber_draining_cpu, 1, memory_order_release);
            while (dyn_fiber_thread_offloaded > 0) {
                js_std_loop_wait_posts(sctx);
                dyn_fiber_drop_interrupt(sctx);
            }
            atomic_store_explicit(&dyn_fiber_draining_cpu, 0, memory_order_release);
            progress = 1;
            continue;
        }
        list_for_each_safe(el, el1, &dyn_fiber_live)
        {
            DynFiber* f = list_entry(el, DynFiber, link);
            if (f->state == DYN_FIBER_AWAIT) {
                f->cancelled = 1;
                f->await_res = JS_UNDEFINED;
                f->await_rejected = 2;
                {
                    JSContext* fc = f->ctx;
                    dyn_fiber_drive(f);
                    dyn_fiber_drop_interrupt(fc);
                }
                progress = 1;
                break;
            }
        }
    }
    dyn_fiber_shutting_down = 0;
    dyn_fiber_pool_close();
    while (dyn_fiber_n_spare > 0)
        free(dyn_fiber_spare[--dyn_fiber_n_spare]);
    while (dyn_fiber_n_stack_spare > 0)
        dyn_fiber_stack_put_global(dyn_fiber_stack_spare[--dyn_fiber_n_stack_spare]);
}

JSValue dyn_fiber_start(JSContext* ctx, DynFiberEntry* entry, void* arg)
{
    DynFiber* f;
    JSValue promise;
    uintptr_t* sp;

    if (dyn_fiber_n_spare > 0) {
        f = dyn_fiber_spare[--dyn_fiber_n_spare];
        memset(f, 0, sizeof(*f));
    } else {
        f = calloc(1, sizeof(*f));
    }
    if (!f)
        return JS_ThrowOutOfMemory(ctx);
    f->stack = dyn_fiber_stack_get();
    if (!f->stack) {
        free(f);
        return JS_ThrowOutOfMemory(ctx);
    }
    promise = JS_NewPromisePending(ctx);
    if (JS_IsException(promise)) {
        dyn_fiber_stack_put(f->stack);
        free(f);
        return promise;
    }
    f->promise = JS_DupValue(ctx, promise);
    if (!dyn_fiber_live_ready) {
        init_list_head(&dyn_fiber_live);
        init_list_head(&dyn_fiber_waiting);
        dyn_fiber_live_ready = 1;
    }
    js_std_set_shutdown_hook(ctx, dyn_fiber_shutdown);
    list_add_tail(&f->link, &dyn_fiber_live);
    atomic_fetch_add_explicit(&dyn_fiber_live_n, 1, memory_order_relaxed);
    f->ctx = ctx;
    f->entry = entry;
    f->arg = arg;
    f->hint_key = (uintptr_t)entry;
    f->result = JS_UNDEFINED;
    f->await_val = JS_UNDEFINED;
    f->await_res = JS_UNDEFINED;
    f->await_box = JS_UNDEFINED;
#if DYN_FIBER_TSAN
    f->tsan_fiber = __tsan_create_fiber(0);
#endif
    sp = (uintptr_t*)(f->stack + DYN_FIBER_STACK_SIZE);
#if defined(__aarch64__)
    sp -= 20;
    memset(sp, 0, 20 * sizeof(*sp));
    sp[0] = (uintptr_t)f;
    sp[11] = (uintptr_t)dyn_ctx_boot;
#else
    sp -= 9;
    memset(sp, 0, 9 * sizeof(*sp));
    sp[3] = (uintptr_t)f;
    sp[6] = (uintptr_t)dyn_ctx_boot;
#endif
    f->sp = sp;
    dyn_fiber_drive(f);
    return promise;
}

void* dyn_fiber_arg(DynFiberEntry* entry)
{
    DynFiber* f = dyn_fiber_cur_get();
    return f && f->entry == entry ? f->arg : NULL;
}

int dyn_fiber_cancel_state(void)
{
    DynFiber* f;
    if (atomic_load_explicit(&dyn_fiber_offloaded_n, memory_order_relaxed) == 0 && !dyn_fiber_shutting_down)
        return -1;
    f = dyn_fiber_cur_get();
    if (!f)
        return -1;
    if (!f->offloaded)
        return dyn_fiber_shutting_down ? 1 : -1;
    return atomic_load_explicit(&f->cancel_req, memory_order_acquire) ? 1 : 0;
}

void dyn_fiber_offload(void)
{
    DynFiber* f = dyn_fiber_cur_get();
    if (!f || f->offloaded || f->cancelled)
        return;
    f->state = DYN_FIBER_WANT_THREAD;
    dyn_fiber_leave(f, 0);
}

void dyn_fiber_offload_pool_slow(int cls)
{
    DynFiber* f = dyn_fiber_cur_get();
    if (!f || f->offloaded || f->cancelled)
        return;
    f->pool_cls = cls;
    f->state = DYN_FIBER_WANT_THREAD;
    dyn_fiber_leave(f, 0);
}

int dyn_fiber_can_offload_slow(void)
{
    DynFiber* f = dyn_fiber_cur_get();
    return f && !f->offloaded && !f->cancelled;
}

void dyn_fiber_onjs_slow(void)
{
    DynFiber* f = dyn_fiber_cur_get();
    if (!f || !f->offloaded)
        return;
    f->state = DYN_FIBER_WANT_JS;
    dyn_fiber_leave(f, 0);
}

static JSValue dyn_fiber_cancelled(JSContext* ctx)
{
    if (JS_HasUncatchableException(ctx))
        return JS_EXCEPTION;
    return JS_ThrowInternalError(ctx, "interrupted: the runtime is shutting down");
}

JSValue dyn_fiber_await(JSContext* ctx, JSValue v)
{
    DynFiber* f;
    int st;
    dyn_fiber_onjs();
    if (JS_IsException(v))
        return v;
    st = JS_PromiseState(ctx, v);
    if (st != JS_PROMISE_PENDING && st != JS_PROMISE_FULFILLED
        && st != JS_PROMISE_REJECTED)
        return v;
    if (st == JS_PROMISE_FULFILLED) {
        JSValue res = JS_PromiseResult(ctx, v);
        JS_FreeValue(ctx, v);
        return res;
    }
    f = dyn_fiber_cur_get();
    if (!f)
        return js_std_await(ctx, v);
    if (f->cancelled) {
        JS_FreeValue(ctx, v);
        return dyn_fiber_cancelled(ctx);
    }
    f->await_val = v;
    f->state = DYN_FIBER_AWAIT;
    dyn_fiber_leave(f, 0);
    dyn_fiber_await_close(f);
    JS_FreeValue(ctx, f->await_val);
    f->await_val = JS_UNDEFINED;
    {
        JSValue res = f->await_res;
        int rej = f->await_rejected;
        f->await_res = JS_UNDEFINED;
        f->await_rejected = 0;
        if (rej == 2) {
            JS_FreeValue(ctx, res);
            return dyn_fiber_cancelled(ctx);
        }
        return rej ? JS_Throw(ctx, res) : res;
    }
}

#else

JSValue dyn_fiber_start(JSContext* ctx, DynFiberEntry* entry, void* arg)
{
    JSValue promise, res;
    promise = JS_NewPromisePending(ctx);
    if (JS_IsException(promise))
        return promise;
    res = entry(ctx, arg);
    if (JS_IsException(res) && JS_HasUncatchableException(ctx)) {
        atomic_fetch_add_explicit(&dyn_fiber_threads_inline, 1, memory_order_relaxed);
        return promise;
    }
    if (JS_IsException(res)) {
        if (!JS_HasUncatchableException(ctx)) {
            JSValue err = JS_GetException(ctx);
            (void)dyn_settle(ctx, promise, err, 1);
            JS_FreeValue(ctx, err);
        }
    } else {
        (void)dyn_settle(ctx, promise, res, 0);
        JS_FreeValue(ctx, res);
    }
    atomic_fetch_add_explicit(&dyn_fiber_threads_inline, 1, memory_order_relaxed);
    return promise;
}

void* dyn_fiber_arg(DynFiberEntry* entry)
{
    (void)entry;
    return NULL;
}

int dyn_fiber_cancel_state(void)
{
    return -1;
}

void dyn_fiber_offload(void)
{
}

int dyn_fiber_can_offload_slow(void)
{
    return 0;
}

void dyn_fiber_offload_pool_slow(int cls)
{
    (void)cls;
}

void dyn_fiber_onjs_slow(void)
{
}

JSValue dyn_fiber_await(JSContext* ctx, JSValue v)
{
    if (JS_IsException(v))
        return v;
    return js_std_await(ctx, v);
}

#endif

void dyn_fiber_stats(uint64_t* spawned, uint64_t* ran_inline, int* live)
{
    *spawned = atomic_load_explicit(&dyn_fiber_threads_spawned, memory_order_relaxed);
    *ran_inline = atomic_load_explicit(&dyn_fiber_threads_inline, memory_order_relaxed);
    *live = atomic_load_explicit(&dyn_fiber_threads_live, memory_order_relaxed);
}

typedef struct {
    JSCFunction* fn;
    JSCFunctionMagic* mfn;
    int magic;
    JSValue func_obj;
    JSValue this_val;
    int argc;
    JSValue argv[];
} DynFiberCallJob;

static JSValue dyn_fiber_call_entry(JSContext* ctx, void* arg)
{
    DynFiberCallJob* j = (DynFiberCallJob*)arg;
    JSValue r;
    int i;
#if DYN_FIBER_NATIVE
    DynFiber* cur = dyn_fiber_cur_get();
    if (cur)
        cur->hint_key = (uintptr_t)j->fn ^ ((uintptr_t)j->mfn * 31u) ^ ((uintptr_t)(unsigned)j->magic << 3);
    JS_SwapStackFrame(JS_GetRuntime(ctx), NULL);
#endif
    r = JS_CallNativeFrame(ctx, j->func_obj, j->fn, j->mfn, j->magic,
        j->this_val, j->argc, (JSValueConst*)j->argv);
    for (i = 0; i < j->argc; i++)
        JS_FreeValue(ctx, j->argv[i]);
    JS_FreeValue(ctx, j->this_val);
    JS_FreeValue(ctx, j->func_obj);
    free(j);
    return r;
}

static JSValue dyn_fiber_call_impl(JSContext* ctx, JSCFunction* fn, JSCFunctionMagic* mfn,
    int magic, JSValueConst this_val, int argc, JSValueConst* argv)
{
    int n = argc > 0 ? argc : 0;
    int i;
    DynFiberCallJob* j = (DynFiberCallJob*)malloc(sizeof(*j) + (size_t)n * sizeof(JSValue));
    JSValue p;
    if (!j)
        return JS_ThrowOutOfMemory(ctx);
    j->fn = fn;
    j->mfn = mfn;
    j->magic = magic;
    j->func_obj = JS_DupValue(ctx, JS_GetActiveFunction(ctx));
    j->this_val = JS_DupValue(ctx, this_val);
    j->argc = n;
    for (i = 0; i < n; i++)
        j->argv[i] = JS_DupValue(ctx, argv[i]);
    p = dyn_fiber_start(ctx, dyn_fiber_call_entry, j);
    if (JS_IsException(p)) {
        for (i = 0; i < n; i++)
            JS_FreeValue(ctx, j->argv[i]);
        JS_FreeValue(ctx, j->this_val);
        JS_FreeValue(ctx, j->func_obj);
        free(j);
    }
    return p;
}

JSValue dyn_fiber_call(JSContext* ctx, JSCFunction* fn, JSValueConst this_val, int argc, JSValueConst* argv)
{
    return dyn_fiber_call_impl(ctx, fn, NULL, 0, this_val, argc, argv);
}

JSValue dyn_fiber_call_magic(JSContext* ctx, JSCFunctionMagic* fn, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    return dyn_fiber_call_impl(ctx, NULL, fn, magic, this_val, argc, argv);
}

#endif
