#include "pty-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_PTY)

#include <stdarg.h>

JSClassID pty_class_id;

static const struct {
    const char* nm;
    int sig;
} pty_sigs[] = {
    { "HUP", SIGHUP }, { "INT", SIGINT }, { "QUIT", SIGQUIT }, { "ILL", SIGILL }, { "ABRT", SIGABRT },
    { "FPE", SIGFPE }, { "KILL", SIGKILL }, { "SEGV", SIGSEGV }, { "PIPE", SIGPIPE }, { "ALRM", SIGALRM },
    { "TERM", SIGTERM }, { "BUS", SIGBUS }, { "USR1", SIGUSR1 }, { "USR2", SIGUSR2 }, { "CHLD", SIGCHLD },
    { "CONT", SIGCONT }, { "STOP", SIGSTOP }, { "TSTP", SIGTSTP }, { "TTIN", SIGTTIN }, { "TTOU", SIGTTOU },
    { "WINCH", SIGWINCH }, { "TRAP", SIGTRAP },
};

const char* pty_signame(int sig)
{
    size_t i;
    for (i = 0; i < sizeof pty_sigs / sizeof pty_sigs[0]; i++)
        if (pty_sigs[i].sig == sig)
            return pty_sigs[i].nm;
    return NULL;
}

int pty_signum(const char* name)
{
    size_t i;
    if (!strncasecmp(name, "SIG", 3))
        name += 3;
    for (i = 0; i < sizeof pty_sigs / sizeof pty_sigs[0]; i++)
        if (!strcasecmp(pty_sigs[i].nm, name))
            return pty_sigs[i].sig;
    return 0;
}

const char* pty_errname(int e)
{
    switch (e) {
    case ENOENT: return "ENOENT";
    case EACCES: return "EACCES";
    case ENOEXEC: return "ENOEXEC";
    case ENOMEM: return "ENOMEM";
    case EMFILE: return "EMFILE";
    case ENFILE: return "ENFILE";
    case E2BIG: return "E2BIG";
    case ENOTDIR: return "ENOTDIR";
    case EISDIR: return "EISDIR";
    case EPERM: return "EPERM";
    case EIO: return "EIO";
    case ENOBUFS: return "ENOBUFS";
    case EAGAIN: return "EAGAIN";
    case ENAMETOOLONG: return "ENAMETOOLONG";
    case ELOOP: return "ELOOP";
    case EINVAL: return "EINVAL";
    case ESRCH: return "ESRCH";
    case EBADF: return "EBADF";
    default: return "EUNKNOWN";
    }
}

int64_t pty_now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static int pty_put(JSContext* ctx, JSValueConst o, const char* key, const char* text, int flags)
{
    JSValue v = JS_NewString(ctx, text);
    return JS_IsException(v) || JS_DefinePropertyValueStr(ctx, o, key, v, flags) < 0 ? -1 : 0;
}

JSValue pty_error(JSContext* ctx, const char* kind, const char* code, const char* fmt, ...)
{
    char msg[256];
    va_list ap;
    JSValue ex;
    if (JS_HasUncatchableException(ctx))
        return JS_UNDEFINED;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    if (kind[0] == 'T') {
        JS_ThrowTypeError(ctx, "%s", msg);
        ex = JS_GetException(ctx);
    } else if (kind[0] == 'R') {
        JS_ThrowRangeError(ctx, "%s", msg);
        ex = JS_GetException(ctx);
    } else {
        ex = JS_NewError(ctx);
        if (!JS_IsException(ex) && pty_put(ctx, ex, "message", msg, JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE) < 0) {
            JS_FreeValue(ctx, ex);
            ex = JS_EXCEPTION;
        }
    }
    if (code && JS_IsObject(ex) && pty_put(ctx, ex, "code", code, JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, ex);
        ex = JS_EXCEPTION;
    }
    if (!JS_IsException(ex))
        return ex;
    return JS_HasUncatchableException(ctx) ? JS_UNDEFINED : JS_GetException(ctx);
}

void pty_settle(JSContext* ctx, JSValue* res, JSValue* rej, JSValue val, int failed)
{
    JSValue f = failed ? *rej : *res;
    if (!JS_IsUndefined(f) && !JS_HasUncatchableException(ctx)) {
        JSValue r = JS_Call(ctx, f, JS_UNDEFINED, 1, (JSValueConst*)&val);
        if (!JS_IsException(r))
            JS_FreeValue(ctx, r);
        else if (!JS_HasUncatchableException(ctx))
            JS_FreeValue(ctx, JS_GetException(ctx));
    }
    JS_FreeValue(ctx, *res);
    JS_FreeValue(ctx, *rej);
    *res = *rej = JS_UNDEFINED;
    JS_FreeValue(ctx, val);
}

JSValue pty_promise(JSContext* ctx, JSValue* res, JSValue* rej)
{
    JSValue f[2], p = JS_NewPromiseCapability(ctx, f);
    if (JS_IsException(p))
        return p;
    *res = f[0];
    *rej = f[1];
    return p;
}

JSValue pty_resolved(JSContext* ctx, JSValue v)
{
    JSValue res, rej, p = pty_promise(ctx, &res, &rej);
    if (JS_IsException(p)) {
        JS_FreeValue(ctx, v);
        return p;
    }
    pty_settle(ctx, &res, &rej, v, 0);
    return p;
}

JSValue pty_rejected(JSContext* ctx, JSValue exc)
{
    JSValue res, rej, p = pty_promise(ctx, &res, &rej);
    if (JS_IsException(p)) {
        JS_FreeValue(ctx, exc);
        return p;
    }
    pty_settle(ctx, &res, &rej, exc, 1);
    return p;
}

uint8_t* pty_view_bytes(JSContext* ctx, JSValueConst v, size_t* plen)
{
    size_t off, len, bpe, ab;
    uint8_t* base;
    if (JS_GetBufferKind(v) == JS_BUFFER_KIND_VIEW) {
        JSValue buf = JS_GetArrayBufferView(ctx, v, &off, &len, &bpe);
        if (JS_IsException(buf))
            return NULL;
        if (bpe != 1) {
            JS_FreeValue(ctx, buf);
            JS_ThrowTypeError(ctx, "pty: expected a byte-wide view (Uint8Array)");
            return NULL;
        }
        base = JS_GetArrayBuffer(ctx, &ab, buf);
        JS_FreeValue(ctx, buf);
        if (!base || off > ab || len > ab - off) {
            if (base)
                JS_ThrowRangeError(ctx, "pty: view out of bounds");
            return NULL;
        }
        *plen = len;
        return base + off;
    }
    base = JS_GetArrayBuffer(ctx, &ab, v);
    if (!base) {
        if (JS_HasUncatchableException(ctx))
            return NULL;
        if (JS_HasException(ctx))
            JS_FreeValue(ctx, JS_GetException(ctx));
        JS_ThrowTypeError(ctx, "pty: expected a Uint8Array, ArrayBuffer or string");
        return NULL;
    }
    *plen = ab;
    return base;
}

void pty_ref(jspty_t* jp)
{
    jp->refs++;
}

static void pty_teardown(jspty_t* jp)
{
    if (jp->aio && jp->k) {
        dyn_evloop_t* lp = dyn_aio_evloop(jp->aio);
        int fd = dyn_pty_fd(jp->k), ef = dyn_pty_exec_fd(jp->k);
        if (fd >= 0)
            dyn_evloop_del(lp, fd);
        if (ef >= 0)
            dyn_evloop_del(lp, ef);
        if (jp->xfd >= 0)
            dyn_evloop_del(lp, jp->xfd);
    }
    if (jp->xfd >= 0) {
        close(jp->xfd);
        jp->xfd = -1;
    }
    if (jp->hooked) {
        dyn_net_off_drain(jp);
        jp->hooked = 0;
    }
    if (jp->k) {
        dyn_pty_free(jp->k);
        jp->k = NULL;
    }
    if (jp->aio) {
        dyn_net_reactor_release_rt(jp->rt);
        jp->aio = NULL;
    }
}

void pty_release(jspty_t* jp)
{
    pty_wr_t *w, *n;
    if (--jp->refs > 0)
        return;
    JS_RemoveShutdownSweep(jp->rt, pty_sweep, jp);
    pty_teardown(jp);
    JS_FreeValueRT(jp->rt, jp->rd_buf);
    JS_FreeValueRT(jp->rt, jp->rd_res);
    JS_FreeValueRT(jp->rt, jp->rd_rej);
    JS_FreeValueRT(jp->rt, jp->wait_promise);
    JS_FreeValueRT(jp->rt, jp->wait_res);
    JS_FreeValueRT(jp->rt, jp->wait_rej);
    JS_FreeValueRT(jp->rt, jp->spawn_val);
    JS_FreeValueRT(jp->rt, jp->spawn_res);
    JS_FreeValueRT(jp->rt, jp->spawn_rej);
    for (w = jp->wr_head; w; w = n) {
        n = w->next;
        JS_FreeValueRT(jp->rt, w->resolve);
        JS_FreeValueRT(jp->rt, w->reject);
        free(w);
    }
    jp->dead = 1;
    free(jp);
}

static JSValue pty_wait_result(jspty_t* jp)
{
    JSContext* ctx = jp->ctx;
    JSValue o = JS_NewObject(ctx), v;
    const char* nm;
    if (JS_IsException(o))
        return o;
    v = jp->sig ? JS_NULL : JS_NewInt32(ctx, jp->code);
    if (JS_DefinePropertyValueStr(ctx, o, "code", v, JS_PROP_C_W_E) < 0)
        goto fail;
    if (jp->sig) {
        char nb[16];
        nm = pty_signame(jp->sig);
        if (!nm) {
            snprintf(nb, sizeof nb, "SIG%d", jp->sig);
            v = JS_NewString(ctx, nb);
        } else {
            snprintf(nb, sizeof nb, "SIG%s", nm);
            v = JS_NewString(ctx, nb);
        }
        if (JS_IsException(v) || JS_DefinePropertyValueStr(ctx, o, "signal", v, JS_PROP_C_W_E) < 0)
            goto fail;
    } else if (JS_DefinePropertyValueStr(ctx, o, "signal", JS_NULL, JS_PROP_C_W_E) < 0) {
        goto fail;
    }
    return o;
fail:
    JS_FreeValue(ctx, o);
    return JS_EXCEPTION;
}

static void pty_idle_release(jspty_t* jp)
{
    if (!jp->aio || !jp->k || !jp->exited || jp->hooked || jp->spawn_pending)
        return;
    if (!jp->eof && !jp->closed)
        return;
    {
        int fd = dyn_pty_fd(jp->k);
        if (fd >= 0)
            dyn_evloop_del(dyn_aio_evloop(jp->aio), fd);
        jp->interest = 0;
    }
    dyn_net_reactor_release_rt(jp->rt);
    jp->aio = NULL;
}

static void pty_tick(void* ud);

static void pty_hook_sync(jspty_t* jp)
{
    int need = jp->k && !jp->exited && (jp->xfd < 0 || jp->kill_at);
    if (need && !jp->hooked) {
        if (dyn_net_on_drain(pty_tick, jp) == 0)
            jp->hooked = 1;
    } else if (!need && jp->hooked) {
        dyn_net_off_drain(jp);
        jp->hooked = 0;
    }
}

void pty_try_reap(jspty_t* jp)
{
    int code = 0, sig = 0;
    if (!jp->k)
        return;
    if (jp->exited) {
        pty_idle_release(jp);
        return;
    }
    if (dyn_pty_reap(jp->k, &code, &sig) != 1)
        return;
    jp->exited = 1;
    jp->code = code;
    jp->sig = sig;
    jp->kill_at = 0;
    if (jp->xfd >= 0) {
        if (jp->aio)
            dyn_evloop_del(dyn_aio_evloop(jp->aio), jp->xfd);
        close(jp->xfd);
        jp->xfd = -1;
    }
    if (!JS_IsUndefined(jp->wait_res)) {
        JSValue r = JS_HasUncatchableException(jp->ctx) ? JS_UNDEFINED : pty_wait_result(jp);
        JS_FreeValue(jp->ctx, jp->wait_promise);
        jp->wait_promise = JS_UNDEFINED;
        pty_settle(jp->ctx, &jp->wait_res, &jp->wait_rej, r, JS_IsException(r));
        jp->refs--;
    }
    pty_hook_sync(jp);
    pty_idle_release(jp);
}

static void pty_tick(void* ud)
{
    jspty_t* jp = (jspty_t*)ud;
    pty_ref(jp);
    if (!jp->dead && jp->k) {
        pty_try_reap(jp);
        if (!jp->dead && jp->k && !jp->exited && jp->kill_at && pty_now_ms() >= jp->kill_at) {
            dyn_pty_kill(jp->k, SIGKILL);
            jp->kill_at = 0;
            pty_hook_sync(jp);
        }
    }
    pty_release(jp);
}

void pty_update_watch(jspty_t* jp)
{
    int want = 0, fd;
    if (!jp->aio || !jp->k)
        return;
    fd = dyn_pty_fd(jp->k);
    if (fd < 0)
        return;
    if (!jp->closed && !dyn_pty_eof(jp->k) && dyn_pty_room(jp->k) > 0)
        want |= DYN_EV_READ;
    if (!jp->closed && dyn_pty_queued(jp->k) > 0)
        want |= DYN_EV_WRITE;
    if (want == jp->interest)
        return;
    if (dyn_evloop_mod(dyn_aio_evloop(jp->aio), fd, want) == 0)
        jp->interest = want;
}

static JSValue pty_iter_result(JSContext* ctx, JSValue value, int done)
{
    JSValue o = JS_NewObject(ctx);
    if (JS_IsException(o)) {
        JS_FreeValue(ctx, value);
        return o;
    }
    if (JS_DefinePropertyValueStr(ctx, o, "value", value, JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, o, "done", JS_NewBool(ctx, done), JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, o);
        return JS_EXCEPTION;
    }
    return o;
}

static void pty_feed_read(jspty_t* jp)
{
    JSContext* ctx = jp->ctx;
    JSValue buf = jp->rd_buf, res = jp->rd_res, rej = jp->rd_rej, out;
    ptrdiff_t n;
    uint8_t chunk[PTY_CHUNK];
    if (!jp->rd_pending || !jp->k)
        return;
    if (jp->rd_chunk) {
        n = dyn_pty_read(jp->k, chunk, sizeof chunk);
    } else {
        size_t len = 0;
        uint8_t* base = pty_view_bytes(ctx, buf, &len);
        if (!base) {
            JSValue ex;
            if (JS_HasUncatchableException(ctx))
                return;
            ex = JS_GetException(ctx);
            if (JS_IsUndefined(ex))
                ex = pty_error(ctx, "T", NULL, "pty.read: the buffer was detached or resized");
            jp->rd_pending = 0;
            jp->rd_buf = jp->rd_res = jp->rd_rej = JS_UNDEFINED;
            JS_FreeValue(ctx, buf);
            pty_settle(ctx, &res, &rej, ex, 1);
            pty_release(jp);
            return;
        }
        n = len ? dyn_pty_read(jp->k, base, len) : 0;
    }
    if (n == -EAGAIN)
        return;
    jp->rd_pending = 0;
    jp->rd_buf = jp->rd_res = jp->rd_rej = JS_UNDEFINED;
    JS_FreeValue(ctx, buf);
    if (n < 0) {
        jp->rd_err = (int)-n;
        pty_settle(ctx, &res, &rej, pty_error(ctx, "E", pty_errname((int)-n), "pty.read: %s", dyn_errstr((int)-n)), 1);
    } else if (jp->rd_chunk) {
        if (n == 0)
            out = pty_iter_result(ctx, JS_UNDEFINED, 1);
        else {
            JSValue u = dyn_nat_u8_copy(ctx, chunk, (size_t)n);
            out = JS_IsException(u) ? u : pty_iter_result(ctx, u, 0);
        }
        pty_settle(ctx, &res, &rej, out, JS_IsException(out));
    } else {
        pty_settle(ctx, &res, &rej, JS_NewInt64(ctx, (int64_t)n), 0);
    }
    pty_release(jp);
}

static void pty_flush_writes(jspty_t* jp)
{
    ptrdiff_t q;
    pty_wr_t* w;
    if (!jp->k || !jp->wr_head)
        return;
    q = dyn_pty_flush(jp->k);
    if (q < 0) {
        while ((w = jp->wr_head) != NULL) {
            jp->wr_head = w->next;
            pty_settle(jp->ctx, &w->resolve, &w->reject, pty_error(jp->ctx, "E", pty_errname((int)-q), "pty.write: %s", dyn_errstr((int)-q)), 1);
            free(w);
            pty_release(jp);
            if (jp->dead)
                return;
        }
        jp->wr_tail = NULL;
        return;
    }
    while ((w = jp->wr_head) != NULL && w->target <= dyn_pty_delivered(jp->k)) {
        jp->wr_head = w->next;
        if (!jp->wr_head)
            jp->wr_tail = NULL;
        pty_settle(jp->ctx, &w->resolve, &w->reject, JS_UNDEFINED, 0);
        free(w);
        pty_release(jp);
        if (jp->dead)
            return;
    }
}

static void pty_on_master(dyn_evloop_t* lp, int fd, int events, void* ud)
{
    jspty_t* jp = (jspty_t*)ud;
    (void)lp;
    (void)fd;
    pty_ref(jp);
    if (jp->dead || !jp->k || jp->closed)
        goto out;
    if ((events & DYN_EV_WRITE) || jp->wr_head)
        pty_flush_writes(jp);
    if (jp->dead || !jp->k)
        goto out;
    if (events & (DYN_EV_READ | DYN_EV_ERROR)) {
        if (jp->rd_pending) {
            pty_feed_read(jp);
        } else {
            int e = dyn_pty_pump(jp->k);
            if (e < 0 && e != -ENOMEM)
                jp->rd_err = -e;
        }
    }
    if (jp->dead || !jp->k)
        goto out;
    if (dyn_pty_eof(jp->k)) {
        jp->eof = 1;
        pty_flush_writes(jp);
        if (jp->dead || !jp->k)
            goto out;
        pty_try_reap(jp);
    }
    if (!jp->dead && jp->k)
        pty_update_watch(jp);
out:
    pty_release(jp);
}

static void pty_on_xfd(dyn_evloop_t* lp, int fd, int events, void* ud)
{
    jspty_t* jp = (jspty_t*)ud;
    (void)lp;
    (void)fd;
    (void)events;
    pty_ref(jp);
    if (!jp->dead && jp->k)
        pty_try_reap(jp);
    pty_release(jp);
}

static void pty_on_exec(dyn_evloop_t* lp, int fd, int events, void* ud)
{
    jspty_t* jp = (jspty_t*)ud;
    int r;
    (void)events;
    pty_ref(jp);
    if (jp->dead || !jp->k)
        goto out;
    r = dyn_pty_exec_done(jp->k);
    if (r == 0)
        goto out;
    dyn_evloop_forget(lp, fd);
    if (jp->spawn_pending) {
        JSContext* ctx = jp->ctx;
        JSValue v = jp->spawn_val;
        jp->spawn_pending = 0;
        jp->spawn_val = JS_UNDEFINED;
        if (r > 0) {
            pty_settle(ctx, &jp->spawn_res, &jp->spawn_rej, v, 0);
        } else {
            JS_FreeValue(ctx, v);
            pty_settle(ctx, &jp->spawn_res, &jp->spawn_rej,
                pty_error(ctx, "E", pty_errname(-r), "pty.spawn: %s", dyn_errstr(-r)), 1);
        }
        pty_release(jp);
    }
out:
    if (!jp->dead && jp->k)
        pty_try_reap(jp);
    pty_release(jp);
}

int pty_attach(jspty_t* jp)
{
    dyn_evloop_t* lp = dyn_aio_evloop(jp->aio);
    int fd = dyn_pty_fd(jp->k), ef = dyn_pty_exec_fd(jp->k);
    int e = 0;
    jp->xfd = dyn_proc_exit_fd(dyn_pty_pid(jp->k));
    if (dyn_evloop_add(lp, fd, DYN_EV_READ, pty_on_master, jp) == 0)
        jp->interest = DYN_EV_READ;
    else
        e = errno ? errno : EIO;
    if (ef >= 0)
        dyn_evloop_add(lp, ef, DYN_EV_READ, pty_on_exec, jp);
    if (jp->xfd >= 0)
        dyn_evloop_add(lp, jp->xfd, DYN_EV_READ, pty_on_xfd, jp);
    pty_hook_sync(jp);
    return jp->interest ? 0 : -e;
}

void pty_sweep(JSContext* ctx, JSRuntime* rt, void* opaque)
{
    jspty_t* jp = (jspty_t*)opaque;
    pty_wr_t* w;
    pty_ref(jp);
    if (jp->rd_pending) {
        JSValue buf = jp->rd_buf, res = jp->rd_res, rej = jp->rd_rej;
        jp->rd_pending = 0;
        jp->rd_buf = jp->rd_res = jp->rd_rej = JS_UNDEFINED;
        if (ctx) {
            JS_FreeValue(ctx, buf);
            pty_settle(ctx, &res, &rej, pty_error(ctx, "E", NULL, "pty.read: aborted at engine shutdown"), 1);
        } else {
            JS_FreeValueRT(rt, buf);
            JS_FreeValueRT(rt, res);
            JS_FreeValueRT(rt, rej);
        }
        pty_release(jp);
    }
    if (!JS_IsUndefined(jp->wait_res)) {
        if (ctx) {
            JS_FreeValue(ctx, jp->wait_promise);
            jp->wait_promise = JS_UNDEFINED;
            pty_settle(ctx, &jp->wait_res, &jp->wait_rej, pty_error(ctx, "E", NULL, "pty.wait: aborted at engine shutdown"), 1);
        } else {
            JS_FreeValueRT(rt, jp->wait_promise);
            JS_FreeValueRT(rt, jp->wait_res);
            JS_FreeValueRT(rt, jp->wait_rej);
            jp->wait_promise = jp->wait_res = jp->wait_rej = JS_UNDEFINED;
        }
        pty_release(jp);
    }
    if (jp->spawn_pending) {
        jp->spawn_pending = 0;
        if (ctx) {
            JS_FreeValue(ctx, jp->spawn_val);
            jp->spawn_val = JS_UNDEFINED;
            pty_settle(ctx, &jp->spawn_res, &jp->spawn_rej, pty_error(ctx, "E", NULL, "pty.spawn: aborted at engine shutdown"), 1);
        } else {
            JS_FreeValueRT(rt, jp->spawn_val);
            JS_FreeValueRT(rt, jp->spawn_res);
            JS_FreeValueRT(rt, jp->spawn_rej);
            jp->spawn_val = jp->spawn_res = jp->spawn_rej = JS_UNDEFINED;
        }
        pty_release(jp);
    }
    while ((w = jp->wr_head) != NULL) {
        jp->wr_head = w->next;
        if (ctx)
            pty_settle(ctx, &w->resolve, &w->reject, pty_error(ctx, "E", NULL, "pty.write: aborted at engine shutdown"), 1);
        else {
            JS_FreeValueRT(rt, w->resolve);
            JS_FreeValueRT(rt, w->reject);
        }
        free(w);
        pty_release(jp);
    }
    jp->wr_tail = NULL;
    pty_release(jp);
}

static jspty_t* pty_this(JSContext* ctx, JSValueConst v)
{
    jspty_t* jp = (jspty_t*)JS_GetOpaque(v, pty_class_id);
    if (!jp || jp->dead) {
        JS_ThrowTypeError(ctx, "pty: not a Pty");
        return NULL;
    }
    return jp;
}

static JSValue pty_read_impl(JSContext* ctx, JSValueConst this_val, JSValueConst buf, int chunk)
{
    jspty_t* jp = pty_this(ctx, this_val);
    JSValue res, rej, p;
    size_t len = 0;
    uint8_t* base = NULL;
    uint8_t scratch[PTY_CHUNK];
    ptrdiff_t n;
    if (!jp)
        return JS_EXCEPTION;
    if (!chunk && !(base = pty_view_bytes(ctx, buf, &len)))
        return JS_EXCEPTION;
    if (jp->closed)
        return JS_ThrowTypeError(ctx, "pty: the pty is closed");
    if (jp->rd_pending)
        return JS_ThrowTypeError(ctx, "pty: a read is already pending");
    if (!chunk && len == 0)
        return pty_resolved(ctx, JS_NewInt32(ctx, 0));
    if (jp->rd_err)
        return pty_rejected(ctx, pty_error(ctx, "E", pty_errname(jp->rd_err), "pty.read: %s", dyn_errstr(jp->rd_err)));
    n = chunk ? dyn_pty_read(jp->k, scratch, sizeof scratch) : dyn_pty_read(jp->k, base, len);
    if (n >= 0) {
        JSValue v;
        if (n == 0 && dyn_pty_eof(jp->k)) {
            jp->eof = 1;
            pty_try_reap(jp);
        }
        if (!jp->dead && jp->k)
            pty_update_watch(jp);
        if (chunk) {
            JSValue u = n ? dyn_nat_u8_copy(ctx, scratch, (size_t)n) : JS_UNDEFINED;
            if (JS_IsException(u))
                return u;
            v = pty_iter_result(ctx, u, n == 0);
            if (JS_IsException(v))
                return v;
        } else {
            v = JS_NewInt64(ctx, (int64_t)n);
        }
        return pty_resolved(ctx, v);
    }
    if (n != -EAGAIN) {
        jp->rd_err = (int)-n;
        return pty_rejected(ctx, pty_error(ctx, "E", pty_errname((int)-n), "pty.read: %s", dyn_errstr((int)-n)));
    }
    p = pty_promise(ctx, &res, &rej);
    if (JS_IsException(p))
        return p;
    jp->rd_pending = 1;
    jp->rd_chunk = chunk;
    jp->rd_buf = chunk ? JS_UNDEFINED : JS_DupValue(ctx, buf);
    jp->rd_res = res;
    jp->rd_rej = rej;
    pty_ref(jp);
    pty_update_watch(jp);
    return p;
}

JSValue pty_read(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "pty.read(buf) needs a Uint8Array");
    return pty_read_impl(ctx, this_val, argv[0], 0);
}

JSValue pty_next(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return pty_read_impl(ctx, this_val, JS_UNDEFINED, 1);
}

JSValue pty_write(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    jspty_t* jp = pty_this(ctx, this_val);
    const char* s = NULL;
    const uint8_t* data;
    size_t n = 0;
    int rc;
    JSValue res, rej, p;
    pty_wr_t* w;
    if (!jp)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "pty.write(data) needs a string or Uint8Array");
    if (JS_IsString(argv[0])) {
        s = JS_ToCStringLen(ctx, &n, argv[0]);
        if (!s)
            return JS_EXCEPTION;
        data = (const uint8_t*)s;
    } else {
        data = pty_view_bytes(ctx, argv[0], &n);
        if (!data)
            return JS_EXCEPTION;
    }
    if (jp->closed) {
        if (s)
            JS_FreeCString(ctx, s);
        return JS_ThrowTypeError(ctx, "pty: the pty is closed");
    }
    rc = dyn_pty_write(jp->k, data, n);
    if (s)
        JS_FreeCString(ctx, s);
    if (rc == -ENOBUFS)
        return pty_rejected(ctx, pty_error(ctx, "R", "ENOBUFS", "pty.write: the write buffer is full (maxWrite %zu bytes)", jp->wmax));
    if (rc < 0)
        return pty_rejected(ctx, pty_error(ctx, "E", pty_errname(-rc), "pty.write: %s", dyn_errstr(-rc)));
    if (dyn_pty_queued(jp->k) == 0) {
        pty_update_watch(jp);
        return pty_resolved(ctx, JS_UNDEFINED);
    }
    w = (pty_wr_t*)calloc(1, sizeof *w);
    if (!w)
        return JS_ThrowOutOfMemory(ctx);
    p = pty_promise(ctx, &res, &rej);
    if (JS_IsException(p)) {
        free(w);
        return p;
    }
    w->target = dyn_pty_accepted(jp->k);
    w->resolve = res;
    w->reject = rej;
    if (jp->wr_tail)
        jp->wr_tail->next = w;
    else
        jp->wr_head = w;
    jp->wr_tail = w;
    pty_ref(jp);
    pty_update_watch(jp);
    return p;
}

JSValue pty_wait(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    jspty_t* jp = pty_this(ctx, this_val);
    JSValue p;
    (void)argc;
    (void)argv;
    if (!jp)
        return JS_EXCEPTION;
    if (!jp->exited)
        pty_try_reap(jp);
    if (jp->exited) {
        JSValue r = pty_wait_result(jp);
        return JS_IsException(r) ? r : pty_resolved(ctx, r);
    }
    if (!JS_IsUndefined(jp->wait_promise))
        return JS_DupValue(ctx, jp->wait_promise);
    p = pty_promise(ctx, &jp->wait_res, &jp->wait_rej);
    if (JS_IsException(p))
        return p;
    jp->wait_promise = JS_DupValue(ctx, p);
    pty_ref(jp);
    return p;
}

JSValue pty_close(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    jspty_t* jp = pty_this(ctx, this_val);
    pty_wr_t* w;
    (void)argc;
    (void)argv;
    if (!jp)
        return JS_EXCEPTION;
    pty_ref(jp);
    if (!jp->closed && jp->k) {
        jp->closed = 1;
        if (jp->rd_pending) {
            JSValue buf = jp->rd_buf, res = jp->rd_res, rej = jp->rd_rej;
            jp->rd_pending = 0;
            jp->rd_buf = jp->rd_res = jp->rd_rej = JS_UNDEFINED;
            JS_FreeValue(ctx, buf);
            pty_settle(ctx, &res, &rej, pty_error(ctx, "T", NULL, "pty.read: aborted by close()"), 1);
            jp->refs--;
        }
        while ((w = jp->wr_head) != NULL) {
            jp->wr_head = w->next;
            pty_settle(ctx, &w->resolve, &w->reject, pty_error(ctx, "T", NULL, "pty.write: aborted by close()"), 1);
            free(w);
            jp->refs--;
        }
        jp->wr_tail = NULL;
        if (jp->aio) {
            int fd = dyn_pty_fd(jp->k);
            if (fd >= 0)
                dyn_evloop_del(dyn_aio_evloop(jp->aio), fd);
            jp->interest = 0;
        }
        dyn_pty_close_master(jp->k);
        if (!jp->exited) {
            if (jp->grace_ms == 0) {
                dyn_pty_kill(jp->k, SIGKILL);
            } else {
                dyn_pty_kill(jp->k, SIGHUP);
                jp->kill_at = pty_now_ms() + jp->grace_ms;
            }
            pty_hook_sync(jp);
        }
        pty_try_reap(jp);
    }
    {
        JSValue r = pty_wait(ctx, this_val, 0, NULL);
        pty_release(jp);
        return r;
    }
}

JSValue pty_kill(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    jspty_t* jp = pty_this(ctx, this_val);
    int sig = SIGTERM;
    if (!jp)
        return JS_EXCEPTION;
    if (argc >= 1 && !JS_IsUndefined(argv[0]) && !JS_IsNull(argv[0])) {
        if (JS_IsString(argv[0])) {
            const char* s = JS_ToCString(ctx, argv[0]);
            if (!s)
                return JS_EXCEPTION;
            sig = pty_signum(s);
            JS_FreeCString(ctx, s);
            if (sig <= 0)
                return JS_ThrowRangeError(ctx, "pty.kill: unknown signal name");
        } else if (JS_IsNumber(argv[0])) {
            double d;
            if (JS_ToFloat64(ctx, &d, argv[0]) < 0)
                return JS_EXCEPTION;
            if (!(d >= 1 && d <= 31) || d != (double)(int)d)
                return JS_ThrowRangeError(ctx, "pty.kill: signal number must be an integer 1..31");
            sig = (int)d;
        } else {
            return JS_ThrowTypeError(ctx, "pty.kill(signal) takes a number or a SIGxxx name");
        }
    }
    if (jp->exited)
        return JS_FALSE;
    pty_ref(jp);
    pty_try_reap(jp);
    if (jp->exited || !jp->k) {
        pty_release(jp);
        return JS_FALSE;
    }
    {
        JSValue r = JS_NewBool(ctx, dyn_pty_kill(jp->k, sig) == 0);
        pty_release(jp);
        return r;
    }
}

#endif
