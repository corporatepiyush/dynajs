#include "dyna-nat.h"

#include <stdlib.h>

#if defined(CONFIG_NATIVE_MODULES)

#include "dyna-aio.h"
#include "dyna-libc.h"
#include "core/dyn-timer.h"

void js_std_set_io_reactor(JSContext* ctx, int fd,
    void (*drain)(void* udata), void* udata);
void js_std_set_io_reactor_weak_rt(JSRuntime* rt, int weak);
void js_std_set_io_reactor_rt(JSRuntime* rt, int fd,
    void (*drain)(void* udata), void* udata);
void js_std_set_io_reactor_wait(JSContext* ctx,
    int (*wait)(void* udata, int timeout_ms));
void js_std_set_io_reactor_wait_us(JSContext* ctx,
    int (*wait)(void* udata, int64_t timeout_us));
void js_std_set_io_reactor_watch(JSContext* ctx,
    int (*watch)(void* udata, int fd, void (*ready)(void* arg), void* arg),
    int (*unwatch)(void* udata, int fd));

static _Thread_local dyn_aio_t* net_aio;
static _Thread_local int net_aio_refs;

typedef struct {
    void (*fn)(void*);
    void* udata;
    int tick;
} net_hook_t;
static _Thread_local net_hook_t* net_hooks;
static _Thread_local int net_n_hooks, net_cap_hooks, net_n_tick_hooks;
static _Thread_local net_hook_t* net_tick_hooks;
static _Thread_local int net_n_ticks, net_cap_ticks;
static _Thread_local uint64_t net_last_tick_ms;

static _Thread_local int net_draining;
static _Thread_local int net_release_deferred;
static _Thread_local int net_weak_holds;
static _Thread_local JSRuntime* net_rt;
static _Thread_local int net_n_regs;
#define NET_MAX_FREE_HOOKS 32
static _Thread_local void (*net_free_hooks[NET_MAX_FREE_HOOKS])(void);

typedef struct {
    JSRuntime* rt;
    void (*ready)(void* arg);
    void* arg;
} net_reg_t;
#define NET_MAX_RTS 8
static _Thread_local net_reg_t net_regs[NET_MAX_RTS];

static net_reg_t* net_reg_find(const JSRuntime* rt)
{
    int i;
    for (i = 0; i < NET_MAX_RTS; i++)
        if (net_regs[i].rt && net_regs[i].rt == rt)
            return &net_regs[i];
    return NULL;
}

static void net_set_weak(int weak)
{
    int i;
    for (i = 0; i < NET_MAX_RTS; i++)
        if (net_regs[i].rt)
            js_std_set_io_reactor_weak_rt(net_regs[i].rt, weak);
}

static void net_reactor_free(void)
{
    int i;
    if (!net_aio)
        return;
    for (i = 0; i < NET_MAX_RTS; i++) {
        if (net_regs[i].rt)
            js_std_set_io_reactor_rt(net_regs[i].rt, -1, NULL, NULL);
        net_regs[i].rt = NULL;
        net_regs[i].ready = NULL;
        net_regs[i].arg = NULL;
    }
    dyn_aio_free(net_aio);
    net_aio = NULL;
    for (i = 0; i < NET_MAX_FREE_HOOKS && net_free_hooks[i]; i++)
        net_free_hooks[i]();
    net_aio_refs = 0;
    free(net_hooks);
    net_hooks = NULL;
    net_n_hooks = 0;
    net_cap_hooks = 0;
    free(net_tick_hooks);
    net_tick_hooks = NULL;
    net_n_ticks = 0;
    net_cap_ticks = 0;
    net_last_tick_ms = 0;
    net_n_tick_hooks = 0;
    net_n_regs = 0;
    net_rt = NULL;
    net_release_deferred = 0;
}

int dyn_net_on_reactor_free(void (*fn)(void))
{
    int i;
    for (i = 0; i < NET_MAX_FREE_HOOKS; i++) {
        if (net_free_hooks[i] == fn)
            return 0;
        if (!net_free_hooks[i]) {
            net_free_hooks[i] = fn;
            return 0;
        }
    }
    return -1;
}

#define NET_TICK_THROTTLE_MS 10

static void net_run_hooks(void)
{
    int i;
    for (i = net_n_hooks - 1; i >= 0; i--)
        if (i < net_n_hooks && net_hooks[i].fn)
            net_hooks[i].fn(net_hooks[i].udata);
    if (net_n_ticks > 0) {
        uint64_t now = dyn_timer_now_ms();
        if (net_last_tick_ms == 0 || now - net_last_tick_ms >= NET_TICK_THROTTLE_MS) {
            net_last_tick_ms = now;
            for (i = net_n_ticks - 1; i >= 0; i--)
                if (i < net_n_ticks && net_tick_hooks[i].fn)
                    net_tick_hooks[i].fn(net_tick_hooks[i].udata);
        }
    }
}

static void dyn_net_drain(void* udata)
{
    if (!net_aio)
        return;
    (void)udata;
    net_draining++;
    dyn_aio_drain(net_aio);
    if (net_n_regs > 1 || !net_rt || !js_std_job_error_pending_rt(net_rt))
        net_run_hooks();
    if (--net_draining == 0 && net_release_deferred && net_aio_refs <= 0
        && net_weak_holds == 0)
        net_reactor_free();
}

static int dyn_net_wait(void* udata, int64_t timeout_us)
{
    if (!net_aio)
        return 0;
    (void)udata;
    net_draining++;
    (void)dyn_aio_run_us(net_aio, timeout_us);
    if (net_n_regs > 1 || !net_rt || !js_std_job_error_pending_rt(net_rt))
        net_run_hooks();
    if (--net_draining == 0 && net_release_deferred && net_aio_refs <= 0
        && net_weak_holds == 0)
        net_reactor_free();
    return 0;
}

static void dyn_net_watch_fired(dyn_aio_t* aio, int fd, void* ud)
{
    net_reg_t* r = ud;
    (void)aio;
    (void)fd;
    if (r->rt && r->ready)
        r->ready(r->arg);
}

static int dyn_net_watch(void* udata, int fd, void (*ready)(void* arg), void* arg)
{
    net_reg_t* r = net_reg_find(udata);
    if (!r || !net_aio)
        return -1;
    r->ready = ready;
    r->arg = arg;
    return dyn_aio_watch_fd(net_aio, fd, dyn_net_watch_fired, r);
}

static int dyn_net_unwatch(void* udata, int fd)
{
    net_reg_t* r = net_reg_find(udata);
    if (r) {
        r->ready = NULL;
        r->arg = NULL;
    }
    return net_aio ? dyn_aio_unwatch_fd(net_aio, fd) : -1;
}

static void dyn_net_detach(JSRuntime* rt)
{
    net_reg_t* r = net_reg_find(rt);
    int i;
    if (r) {
        r->rt = NULL;
        r->ready = NULL;
        r->arg = NULL;
        if (net_n_regs > 0)
            net_n_regs--;
    }
    if (net_rt == rt) {
        net_rt = NULL;
        for (i = 0; i < NET_MAX_RTS && !net_rt; i++)
            net_rt = net_regs[i].rt;
    }
    js_std_set_io_reactor_rt(rt, -1, NULL, NULL);
}

static int net_register(JSContext* ctx)
{
    JSRuntime* rt = JS_GetRuntime(ctx);
    int i;
    if (!JS_GetRuntimeOpaque(rt) || net_reg_find(rt))
        return 0;
    for (i = 0; i < NET_MAX_RTS && net_regs[i].rt; i++) {
    }
    if (i == NET_MAX_RTS)
        return -1;
    net_regs[i].rt = rt;
    net_regs[i].ready = NULL;
    net_regs[i].arg = NULL;
    net_n_regs++;
    js_std_set_io_reactor(ctx, dyn_aio_backend_fd(net_aio), dyn_net_drain, rt);
    js_std_set_io_reactor_wait_us(ctx, dyn_net_wait);
    js_std_set_io_reactor_watch(ctx, dyn_net_watch, dyn_net_unwatch);
    js_std_set_io_reactor_detach(ctx, dyn_net_detach);
    return 0;
}

#define NET_TICK_MS 250

int dyn_net_on_drain(void (*fn)(void*), void* udata)
{
    int i;
    for (i = 0; i < net_n_hooks; i++) {
        if (net_hooks[i].fn == fn && net_hooks[i].udata == udata) {
            if (!net_hooks[i].tick) {
                if (net_n_tick_hooks == 0 && net_aio && dyn_aio_set_timer(net_aio, NET_TICK_MS) < 0)
                    return -2;
                net_hooks[i].tick = 1;
                net_n_tick_hooks++;
            }
            return 0;
        }
    }
    if (net_n_hooks == net_cap_hooks) {
        int cap = net_cap_hooks ? net_cap_hooks * 2 : 8;
        net_hook_t* n = (net_hook_t*)realloc(net_hooks, (size_t)cap * sizeof(*n));
        if (!n)
            return -1;
        net_hooks = n;
        net_cap_hooks = cap;
    }
    if (net_n_tick_hooks == 0 && net_aio && dyn_aio_set_timer(net_aio, NET_TICK_MS) < 0)
        return -2;
    net_hooks[net_n_hooks].fn = fn;
    net_hooks[net_n_hooks].udata = udata;
    net_hooks[net_n_hooks].tick = 1;
    net_n_hooks++;
    net_n_tick_hooks++;
    return 0;
}

int dyn_net_on_drain_notick(void (*fn)(void*), void* udata)
{
    int i;
    for (i = 0; i < net_n_hooks; i++)
        if (net_hooks[i].fn == fn && net_hooks[i].udata == udata)
            return 0;
    if (net_n_hooks == net_cap_hooks) {
        int cap = net_cap_hooks ? net_cap_hooks * 2 : 8;
        net_hook_t* n = (net_hook_t*)realloc(net_hooks, (size_t)cap * sizeof(*n));
        if (!n)
            return -1;
        net_hooks = n;
        net_cap_hooks = cap;
    }
    net_hooks[net_n_hooks].fn = fn;
    net_hooks[net_n_hooks].udata = udata;
    net_hooks[net_n_hooks].tick = 0;
    net_n_hooks++;
    return 0;
}

int dyn_net_on_tick(void (*fn)(void*), void* udata)
{
    int i;
    for (i = 0; i < net_n_ticks; i++)
        if (net_tick_hooks[i].fn == fn && net_tick_hooks[i].udata == udata)
            return 0;
    if (net_n_ticks == net_cap_ticks) {
        int cap = net_cap_ticks ? net_cap_ticks * 2 : 8;
        net_hook_t* n = (net_hook_t*)realloc(net_tick_hooks, (size_t)cap * sizeof(*n));
        if (!n)
            return -1;
        net_tick_hooks = n;
        net_cap_ticks = cap;
    }
    if (net_n_tick_hooks == 0 && net_aio && dyn_aio_set_timer(net_aio, NET_TICK_MS) < 0)
        return -2;
    net_tick_hooks[net_n_ticks].fn = fn;
    net_tick_hooks[net_n_ticks].udata = udata;
    net_tick_hooks[net_n_ticks].tick = 1;
    net_n_ticks++;
    net_n_tick_hooks++;
    return 0;
}

void dyn_net_off_drain(void* udata)
{
    int i;
    for (i = 0; i < net_n_hooks; i++) {
        if (net_hooks[i].udata == udata) {
            int was_tick = net_hooks[i].tick;
            net_hooks[i] = net_hooks[net_n_hooks - 1];
            net_n_hooks--;
            if (was_tick && net_n_tick_hooks > 0) {
                net_n_tick_hooks--;
                if (net_n_tick_hooks == 0 && net_aio)
                    (void)dyn_aio_set_timer(net_aio, 0);
            }
            break;
        }
    }
    for (i = 0; i < net_n_ticks; i++) {
        if (net_tick_hooks[i].udata == udata) {
            net_tick_hooks[i] = net_tick_hooks[net_n_ticks - 1];
            net_n_ticks--;
            if (net_n_tick_hooks > 0) {
                net_n_tick_hooks--;
                if (net_n_tick_hooks == 0 && net_aio)
                    (void)dyn_aio_set_timer(net_aio, 0);
            }
            break;
        }
    }
}

static void dyn_net_after_dispatch(dyn_aio_t* aio)
{
    int i, n = net_n_regs <= 1 ? 1 : NET_MAX_RTS;
    (void)aio;
    for (i = 0; i < n; i++) {
        JSRuntime* rt = net_n_regs <= 1 ? net_rt : net_regs[i].rt;
        JSContext* jc = NULL;
        int err;
        if (!rt || !JS_IsJobPending(rt) || js_std_job_error_pending_rt(rt))
            continue;
        while ((err = JS_ExecutePendingJob(rt, &jc)) > 0) {
        }
        if (err < 0)
            js_std_set_job_error_rt(rt,
                jc && !JS_HasUncatchableException(jc) ? JS_GetException(jc) : JS_UNINITIALIZED);
    }
}

dyn_aio_t* dyn_net_reactor_acquire(JSContext* ctx)
{
    int created = 0;
    if (!net_aio) {
        net_aio = dyn_aio_new(4096, 0);
        if (!net_aio)
            return NULL;
        dyn_aio_set_after_dispatch(net_aio, dyn_net_after_dispatch);
        created = 1;
    }
    if (net_register(ctx) < 0) {
        if (created && net_aio_refs == 0 && net_weak_holds == 0) {
            dyn_aio_free(net_aio);
            net_aio = NULL;
        }
        return NULL;
    }
    net_rt = JS_GetRuntime(ctx);
    net_aio_refs++;
    net_release_deferred = 0;
    net_set_weak(0);
    return net_aio;
}

JSValue dyn_net_throw_no_reactor(JSContext* ctx, const char* who)
{
#ifdef CONFIG_IO_URING
    return JS_ThrowInternalError(ctx,
        "%s: the io reactor could not be created (io_uring is unavailable "
        "or denied here, for example by a seccomp profile)",
        who);
#else
    return JS_ThrowInternalError(ctx, "%s: the io reactor could not be created", who);
#endif
}

void dyn_net_reactor_weak_hold(void)
{
    net_weak_holds++;
}

void dyn_net_reactor_hold(void)
{
    if (!net_aio)
        return;
    net_aio_refs++;
    net_release_deferred = 0;
    net_set_weak(0);
}

void dyn_net_reactor_weak_drop(JSRuntime* rt)
{
    if (net_weak_holds <= 0 || --net_weak_holds > 0)
        return;
    (void)rt;
    if (!net_aio || net_aio_refs > 0)
        return;
    if (net_draining) {
        net_release_deferred = 1;
        return;
    }
    net_reactor_free();
}

void dyn_net_reactor_release_rt(JSRuntime* rt)
{
    (void)rt;
    if (net_aio && --net_aio_refs <= 0) {
        if (net_weak_holds > 0) {
            net_aio_refs = 0;
            net_set_weak(1);
            return;
        }
        if (net_draining) {
            net_release_deferred = 1;
            return;
        }
        net_reactor_free();
    }
}

void dyn_net_reactor_release(JSContext* ctx)
{
    dyn_net_reactor_release_rt(JS_GetRuntime(ctx));
}

#endif
