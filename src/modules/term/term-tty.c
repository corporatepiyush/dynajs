#include "term-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_TERM)

#include "../../core/dyn-errstr.h"
#include "dyna-aio.h"
#include "dyna-evloop.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#ifdef __APPLE__
#include <sys/sysctl.h>
#endif
#include <sys/types.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

struct dyn_aio* dyn_net_reactor_acquire(JSContext* ctx);
void dyn_net_reactor_release_rt(JSRuntime* rt);

#define TT_RBUF 65536
#define TT_SLICE 512
#define TT_QMAX 4096
#define TT_WMAX_DEFAULT ((size_t)1 << 20)
#define TT_WMAX_MAX ((size_t)1 << 30)
#define TT_LIVE DYN_TTY_SLOTS
#define TT_PROBE_MAX 5000

typedef struct tt_wr {
    struct tt_wr* next;
    uint64_t target;
    JSValue res, rej;
} tt_wr_t;

typedef struct tt {
    JSRuntime* rt;
    JSContext* ctx;
    JSValue obj;
    uint32_t serial, tgen;
    int pinned, npend, closed, eof, isig, guard;
    int fd, wake[2], slot, watch, raw;
    int fd_int, wk_int;
    struct termios saved;
    dyn_tty_modes_t modes;
    dyn_aio_t* aio;
    uint8_t* rbuf;
    size_t rr, rn;
    tk_t* dec;
    tm_evc_t* evc;
    JSValue* q;
    size_t qh, qn;
    JSValue err;
    int esc_ms;
    int64_t esc_at;
    int rows, cols, pw, ph;
    JSValue nx_res, nx_rej;
    int nx_pend;
    JSValue rd_buf, rd_res, rd_rej;
    int rd_pend;
    dyn_tty_probe_t probe;
    int pr_active;
    JSValue pr_res, pr_rej;
    uint8_t* wq;
    size_t wq_n, wq_off, wq_cap, wmax;
    uint64_t w_acc, w_del;
    tt_wr_t *wh, *wt;
    JSValue timer;
    int timer_set;
    int64_t timer_at;
} tt_t;

static JSClassID tt_class_id;
static tt_t* tt_live[TT_LIVE];
static uint32_t tt_next_serial = 1;

static void* tt_kalloc(void* ptr, size_t n)
{
    if (!n) {
        dyn_nat_free(ptr);
        return NULL;
    }
    return dyn_nat_realloc(ptr, n);
}

static int64_t tt_now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static JSValue tt_error(JSContext* ctx, const char* kind, const char* code, const char* fmt, ...) __attribute__((format(printf, 4, 5)));
static JSValue tt_error(JSContext* ctx, const char* kind, const char* code, const char* fmt, ...)
{
    char msg[256];
    va_list ap;
    JSValue ex;
    int lost = 0;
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
        if (!JS_IsException(ex))
            lost = JS_DefinePropertyValueStr(ctx, ex, "message", JS_NewString(ctx, msg), JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE) < 0;
        else
            ex = JS_GetException(ctx);
    }
    if (!lost && code && JS_IsObject(ex))
        lost = JS_DefinePropertyValueStr(ctx, ex, "code", JS_NewString(ctx, code), JS_PROP_C_W_E) < 0;
    if (lost) {
        JS_FreeValue(ctx, ex);
        return JS_GetException(ctx);
    }
    return ex;
}

static JSValue tt_throw(JSContext* ctx, const char* kind, const char* code, const char* fmt, ...) __attribute__((format(printf, 4, 5)));
static JSValue tt_throw(JSContext* ctx, const char* kind, const char* code, const char* fmt, ...)
{
    char msg[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    return JS_Throw(ctx, tt_error(ctx, kind, code, "%s", msg));
}

static const char* tt_errname(int e)
{
    switch (e) {
    case ENXIO: return "ENXIO";
    case ENOTTY: return "ENOTTY";
    case ENOENT: return "ENOENT";
    case EACCES: return "EACCES";
    case EMFILE: return "EMFILE";
    case ENFILE: return "ENFILE";
    case EIO: return "EIO";
    case ENOBUFS: return "ENOBUFS";
    case ENOSPC: return "ENOSPC";
    case ENOMEM: return "ENOMEM";
    case EBADF: return "EBADF";
    case EISDIR: return "EISDIR";
    case ENODEV: return "ENODEV";
    case ENOTDIR: return "ENOTDIR";
    case ELOOP: return "ELOOP";
    case ENAMETOOLONG: return "ENAMETOOLONG";
    case EINVAL: return "EINVAL";
    case EBUSY: return "EBUSY";
    case EROFS: return "EROFS";
    case EPIPE: return "EPIPE";
    case ECANCELED: return "ECANCELED";
    case EPERM: return "EPERM";
    default: return "EUNKNOWN";
    }
}

static JSValue tt_take_exception(JSContext* ctx);

static void tt_settle(JSContext* ctx, JSValue* res, JSValue* rej, JSValue val, int failed)
{
    JSValue f;
    if (JS_IsException(val)) {
        val = tt_take_exception(ctx);
        if (JS_IsUndefined(val))
            val = tt_error(ctx, "E", "ECANCELED", "tty: interrupted");
        failed = 1;
    }
    f = failed ? *rej : *res;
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

static JSValue tt_promise(JSContext* ctx, JSValue* res, JSValue* rej)
{
    JSValue f[2], p = JS_NewPromiseCapability(ctx, f);
    if (JS_IsException(p))
        return p;
    *res = f[0];
    *rej = f[1];
    return p;
}

static JSValue tt_unless_killed(JSContext* ctx, JSValue v)
{
    if (!JS_HasUncatchableException(ctx))
        return v;
    JS_FreeValue(ctx, v);
    return JS_EXCEPTION;
}

static JSValue tt_resolved(JSContext* ctx, JSValue v)
{
    JSValue res, rej, p = tt_promise(ctx, &res, &rej);
    if (JS_IsException(p)) {
        JS_FreeValue(ctx, v);
        return p;
    }
    tt_settle(ctx, &res, &rej, v, 0);
    return tt_unless_killed(ctx, p);
}

static JSValue tt_rejected(JSContext* ctx, JSValue exc)
{
    JSValue res, rej, p = tt_promise(ctx, &res, &rej);
    if (JS_IsException(p)) {
        JS_FreeValue(ctx, exc);
        return p;
    }
    tt_settle(ctx, &res, &rej, exc, 1);
    return tt_unless_killed(ctx, p);
}

static JSValue tt_iter_result(JSContext* ctx, JSValue value, int done)
{
    JSValue o = JS_NewObject(ctx);
    if (JS_IsException(o)) {
        JS_FreeValue(ctx, value);
        return o;
    }
    if (JS_DefinePropertyValueStr(ctx, o, "value", value, JS_PROP_C_W_E) < 0 || JS_DefinePropertyValueStr(ctx, o, "done", JS_NewBool(ctx, done), JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, o);
        return JS_EXCEPTION;
    }
    return o;
}

static void tt_drop_exception(JSContext* ctx)
{
    if (!JS_HasUncatchableException(ctx))
        JS_FreeValue(ctx, JS_GetException(ctx));
}

static JSValue tt_take_exception(JSContext* ctx)
{
    if (JS_HasUncatchableException(ctx))
        return JS_UNDEFINED;
    return JS_GetException(ctx);
}

static void tt_free_rt(tt_t* t, JSValue v)
{
    JS_FreeValueRT(t->rt, v);
}

static tt_t* tt_find(uint32_t serial)
{
    int i;
    for (i = 0; i < TT_LIVE; i++)
        if (tt_live[i] && tt_live[i]->serial == serial)
            return tt_live[i];
    return NULL;
}

static void tt_unlive(tt_t* t)
{
    int i;
    for (i = 0; i < TT_LIVE; i++)
        if (tt_live[i] == t)
            tt_live[i] = NULL;
}

static void tt_pend(tt_t* t, int d)
{
    t->npend += d;
    if (d > 0 && !t->pinned && !JS_IsUndefined(t->obj) && dyn_res_pin(t->ctx, t->obj, tt_class_id) == 0)
        t->pinned = 1;
}

static void tt_leave(tt_t* t)
{
    if (t->pinned && t->npend <= 0) {
        t->pinned = 0;
        dyn_res_unpin(t->rt, t->obj, tt_class_id);
    }
}

static void tt_on_fd(dyn_evloop_t* lp, int fd, int events, void* ud);
static void tt_on_wake(dyn_evloop_t* lp, int fd, int events, void* ud);

static int tt_reg(tt_t* t, int fd, int* cur, int want, dyn_ev_cb cb)
{
    dyn_evloop_t* lp = dyn_aio_evloop(t->aio);
    if (want == *cur)
        return 0;
    if (!want) {
        dyn_evloop_del(lp, fd);
        *cur = 0;
    } else if (!*cur) {
        if (dyn_evloop_add(lp, fd, want, cb, t) != 0)
            return -1;
        *cur = want;
    } else {
        if (dyn_evloop_mod(lp, fd, want) != 0)
            return -1;
        *cur = want;
    }
    return 0;
}

static void tt_unreg(tt_t* t)
{
    if (!t->aio)
        return;
    tt_reg(t, t->fd, &t->fd_int, 0, tt_on_fd);
    tt_reg(t, t->wake[0], &t->wk_int, 0, tt_on_wake);
    dyn_net_reactor_release_rt(t->rt);
    t->aio = NULL;
}

static int tt_sync(tt_t* t)
{
    int want = 0, active, wkw = 0;
    if (t->closed)
        return 0;
    active = t->nx_pend || t->rd_pend || t->pr_active || t->wq_n > t->wq_off;
    if (!active) {
        tt_unreg(t);
        return 0;
    }
    if (!t->aio) {
        t->aio = dyn_net_reactor_acquire(t->ctx);
        if (!t->aio)
            return -1;
    }
    if (!t->eof && t->rn < TT_RBUF && (t->nx_pend || t->rd_pend || t->pr_active))
        want |= DYN_EV_READ;
    if (t->wq_n > t->wq_off)
        want |= DYN_EV_WRITE;
    if (t->nx_pend || t->pr_active)
        wkw = DYN_EV_READ;
    if (tt_reg(t, t->fd, &t->fd_int, want, tt_on_fd) != 0 || tt_reg(t, t->wake[0], &t->wk_int, wkw, tt_on_wake) != 0)
        return -1;
    return 0;
}

static void tt_qpush(tt_t* t, JSValue v)
{
    if (t->qn >= TT_QMAX) {
        JS_FreeValue(t->ctx, v);
        return;
    }
    t->q[(t->qh + t->qn) % TT_QMAX] = v;
    t->qn++;
}

static JSValue tt_qpop(tt_t* t)
{
    JSValue v = t->q[t->qh];
    t->qh = (t->qh + 1) % TT_QMAX;
    t->qn--;
    return v;
}

static void tt_set_size(tt_t* t, int rows, int cols, int pw, int ph)
{
    t->rows = rows;
    t->cols = cols;
    t->pw = pw;
    t->ph = ph;
}

static int tt_query_size(tt_t* t, int* rows, int* cols, int* pw, int* ph)
{
    struct winsize ws;
    if (ioctl(t->fd, TIOCGWINSZ, &ws) != 0)
        return -1;
    *rows = ws.ws_row;
    *cols = ws.ws_col;
    *pw = ws.ws_xpixel;
    *ph = ws.ws_ypixel;
    return 0;
}

static void tt_ev_cb(void* ud, const tk_event_t* e)
{
    tt_t* t = (tt_t*)ud;
    JSValue o;
    if (!JS_IsUndefined(t->err))
        return;
    if (t->pr_active && dyn_tty_probe_feed(&t->probe, e))
        return;
    if (e->kind == TK_RESIZE)
        tt_set_size(t, e->a, e->b, e->c, e->d);
    o = tm_evc_object(t->evc, e);
    if (JS_IsException(o)) {
        t->err = tt_take_exception(t->ctx);
        return;
    }
    tt_qpush(t, o);
}

static void tt_check_size(tt_t* t)
{
    int r, c, w, h;
    tk_event_t e;
    if (tt_query_size(t, &r, &c, &w, &h) != 0 || (r == t->rows && c == t->cols && w == t->pw && h == t->ph))
        return;
    tt_set_size(t, r, c, w, h);
    memset(&e, 0, sizeof e);
    e.kind = TK_RESIZE;
    e.a = r;
    e.b = c;
    e.c = w;
    e.d = h;
    {
        JSValue o = tm_evc_object(t->evc, &e);
        if (JS_IsException(o)) {
            if (JS_IsUndefined(t->err))
                t->err = tt_take_exception(t->ctx);
            else
                tt_drop_exception(t->ctx);
            return;
        }
        tt_qpush(t, o);
    }
}

static void tt_fill(tt_t* t)
{
    while (!t->eof) {
        size_t room;
        ssize_t r;
        if (t->rr > 0 && t->rn == 0)
            t->rr = 0;
        if (t->rr + t->rn == TT_RBUF && t->rr > 0) {
            memmove(t->rbuf, t->rbuf + t->rr, t->rn);
            t->rr = 0;
        }
        room = TT_RBUF - (t->rr + t->rn);
        if (room == 0)
            return;
        r = read(t->fd, t->rbuf + t->rr + t->rn, room);
        if (r > 0) {
            t->rn += (size_t)r;
            if ((size_t)r < room)
                return;
        } else if (r == 0) {
            t->eof = 1;
        } else if (errno == EINTR) {
            continue;
        } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
            return;
        } else {
            t->eof = 1;
        }
    }
}

static void tt_decode(tt_t* t)
{
    size_t n = t->rn < TT_SLICE ? t->rn : TT_SLICE;
    t->esc_at = 0;
    (void)tk_feed(t->dec, t->rbuf + t->rr, n, tt_ev_cb, t);
    t->rr += n;
    t->rn -= n;
    if (t->rn == 0) {
        t->rr = 0;
        if (tk_pending(t->dec)) {
            if (t->esc_ms == 0)
                tk_flush(t->dec, tt_ev_cb, t);
            else
                t->esc_at = tt_now() + t->esc_ms;
        }
    }
}

static JSValue tt_caps_object(tt_t* t)
{
    JSContext* ctx = t->ctx;
    const dyn_tty_caps_t* c = &t->probe.caps;
    JSValue o = JS_NewObject(ctx), m, a;
    int i;
    if (JS_IsException(o))
        return o;
    m = JS_NewObject(ctx);
    a = JS_NewArray(ctx);
    if (JS_IsException(m) || JS_IsException(a))
        goto fail;
#define PUT(obj, key, val)                                                          \
    do {                                                                            \
        JSValue v_ = (val);                                                         \
        if (JS_IsException(v_) || JS_DefinePropertyValueStr(ctx, obj, key, v_, JS_PROP_C_W_E) < 0) \
            goto fail;                                                              \
    } while (0)
    PUT(m, "sync", JS_NewBool(ctx, c->sync));
    PUT(m, "paste", JS_NewBool(ctx, c->paste));
    PUT(m, "focus", JS_NewBool(ctx, c->focus));
    PUT(m, "mouse", JS_NewBool(ctx, c->sgr_mouse));
    PUT(m, "resize", JS_NewBool(ctx, c->resize));
    PUT(m, "scheme", JS_NewBool(ctx, c->scheme_mode));
    for (i = 0; i < c->nda1; i++)
        if (JS_DefinePropertyValueUint32(ctx, a, (uint32_t)i, JS_NewInt32(ctx, c->da1[i]), JS_PROP_C_W_E) < 0)
            goto fail;
    PUT(o, "complete", JS_NewBool(ctx, c->complete));
    PUT(o, "version", c->version_len ? dyn_utf8_lossy_string(ctx, c->version, c->version_len) : JS_NULL);
    {
        JSValue moved = a;
        a = JS_UNDEFINED;
        PUT(o, "attributes", moved);
    }
    PUT(o, "kittyFlags", c->kitty ? JS_NewInt32(ctx, c->kitty_flags) : JS_NULL);
    {
        JSValue moved = m;
        m = JS_UNDEFINED;
        PUT(o, "modes", moved);
    }
    PUT(o, "scheme", c->scheme ? JS_NewString(ctx, c->scheme == 1 ? "dark" : "light") : JS_NULL);
    for (i = 0; i < 2; i++) {
        const uint16_t* v = i ? c->bg : c->fg;
        JSValue arr = (i ? c->has_bg : c->has_fg) ? JS_NewArray(ctx) : JS_NULL;
        int k;
        if (JS_IsException(arr))
            goto fail;
        if (!JS_IsNull(arr))
            for (k = 0; k < 3; k++)
                if (JS_DefinePropertyValueUint32(ctx, arr, (uint32_t)k, JS_NewInt32(ctx, v[k] >> 8), JS_PROP_C_W_E) < 0) {
                    JS_FreeValue(ctx, arr);
                    goto fail;
                }
        PUT(o, i ? "background" : "foreground", arr);
    }
    PUT(o, "pixelWidth", c->has_pixels ? JS_NewUint32(ctx, c->pixel_w) : JS_NULL);
    PUT(o, "pixelHeight", c->has_pixels ? JS_NewUint32(ctx, c->pixel_h) : JS_NULL);
#undef PUT
    return o;
fail:
    JS_FreeValue(ctx, o);
    JS_FreeValue(ctx, m);
    JS_FreeValue(ctx, a);
    return JS_EXCEPTION;
}

static int tt_timer_sync(tt_t* t);
static void tt_shutdown(tt_t* t, JSContext* ctx);
static void tt_fail_all(tt_t* t, int code);

static void tt_fail_probe(tt_t* t, int code)
{
    JSValue res = t->pr_res, rej = t->pr_rej;
    t->pr_active = 0;
    t->pr_res = t->pr_rej = JS_UNDEFINED;
    tt_settle(t->ctx, &res, &rej, tt_error(t->ctx, "E", tt_errname(code), "tty.probe: %s", dyn_errstr(code)), 1);
    tt_pend(t, -1);
}

static void tt_finish_probe(tt_t* t)
{
    JSValue res = t->pr_res, rej = t->pr_rej, v;
    t->pr_active = 0;
    t->pr_res = t->pr_rej = JS_UNDEFINED;
    v = tt_caps_object(t);
    tt_settle(t->ctx, &res, &rej, v, JS_IsException(v));
    tt_pend(t, -1);
}

static void tt_pump(tt_t* t)
{
    JSContext* ctx = t->ctx;
    int progress;
    do {
        progress = 0;
        if (t->closed)
            return;
        if (t->rd_pend && t->rn > 0) {
            JSValue buf = t->rd_buf, res = t->rd_res, rej = t->rd_rej;
            size_t len = 0, off, bpe, ab, n;
            uint8_t* base = NULL;
            JSValue ab_v = JS_GetArrayBufferView(ctx, buf, &off, &len, &bpe);
            if (!JS_IsException(ab_v)) {
                base = JS_GetArrayBuffer(ctx, &ab, ab_v);
                JS_FreeValue(ctx, ab_v);
            }
            t->rd_pend = 0;
            t->rd_buf = t->rd_res = t->rd_rej = JS_UNDEFINED;
            if (!base || off > ab || len > ab - off) {
                JSValue ex = JS_HasException(ctx) && !JS_HasUncatchableException(ctx) ? JS_GetException(ctx) : tt_error(ctx, "T", NULL, "tty.read: the buffer was detached or resized");
                JS_FreeValue(ctx, buf);
                tt_settle(ctx, &res, &rej, ex, 1);
            } else {
                n = len < t->rn ? len : t->rn;
                memcpy(base + off, t->rbuf + t->rr, n);
                t->rr += n;
                t->rn -= n;
                if (!t->rn)
                    t->rr = 0;
                JS_FreeValue(ctx, buf);
                tt_settle(ctx, &res, &rej, JS_NewInt64(ctx, (int64_t)n), 0);
            }
            tt_pend(t, -1);
            progress = 1;
            continue;
        }
        if (!JS_IsUndefined(t->err) && t->nx_pend) {
            JSValue ex = t->err, res = t->nx_res, rej = t->nx_rej;
            t->err = JS_UNDEFINED;
            t->nx_pend = 0;
            t->nx_res = t->nx_rej = JS_UNDEFINED;
            tt_settle(ctx, &res, &rej, ex, 1);
            tt_pend(t, -1);
            progress = 1;
            continue;
        }
        if (t->rn > 0 && ((t->nx_pend && t->qn == 0) || (t->pr_active && t->qn + TT_SLICE + 8 <= TT_QMAX))) {
            tt_decode(t);
            progress = 1;
        }
        if (t->pr_active && (t->probe.done || dyn_tty_probe_poll(&t->probe, tt_now()))) {
            tt_finish_probe(t);
            progress = 1;
        }
        if (t->nx_pend && t->qn > 0) {
            JSValue res = t->nx_res, rej = t->nx_rej, ev = tt_qpop(t), out;
            t->nx_pend = 0;
            t->nx_res = t->nx_rej = JS_UNDEFINED;
            out = tt_iter_result(ctx, ev, 0);
            tt_settle(ctx, &res, &rej, out, JS_IsException(out));
            tt_pend(t, -1);
            progress = 1;
        } else if (t->nx_pend && t->qn == 0 && t->rn == 0 && t->eof) {
            JSValue res = t->nx_res, rej = t->nx_rej, out;
            tk_finish(t->dec, tt_ev_cb, t);
            if (t->qn > 0 || !JS_IsUndefined(t->err)) {
                progress = 1;
                continue;
            }
            t->nx_pend = 0;
            t->nx_res = t->nx_rej = JS_UNDEFINED;
            out = tt_iter_result(ctx, JS_UNDEFINED, 1);
            tt_settle(ctx, &res, &rej, out, JS_IsException(out));
            tt_pend(t, -1);
            progress = 1;
        }
    } while (progress);
}

static int tt_wake_drain(tt_t* t)
{
    uint8_t b[64];
    int any = 0;
    while (read(t->wake[0], b, sizeof b) > 0)
        any = 1;
    return any;
}

static void tt_service(tt_t* t)
{
    if (t->closed)
        return;
    if (tt_wake_drain(t))
        tt_check_size(t);
    if (t->nx_pend || t->rd_pend || t->pr_active)
        tt_fill(t);
    tt_pump(t);
    if (t->closed)
        return;
    if (tt_timer_sync(t) != 0) {
        if (JS_HasUncatchableException(t->ctx)) {
            tt_shutdown(t, NULL);
            return;
        }
        if (t->pr_active)
            tt_fail_probe(t, ENOMEM);
        if (t->esc_at) {
            t->esc_at = 0;
            tk_flush(t->dec, tt_ev_cb, t);
        }
        tt_pump(t);
        if (t->closed)
            return;
    }
    if (tt_sync(t) != 0)
        tt_fail_all(t, ENOMEM);
}

static void tt_wq_reset(tt_t* t)
{
    t->wq_n = t->wq_off = 0;
    if (t->wq_cap > ((size_t)1 << 16)) {
        dyn_nat_free(t->wq);
        t->wq = NULL;
        t->wq_cap = 0;
    }
}

static void tt_settle_writes(tt_t* t, int failed, int code)
{
    tt_wr_t* w;
    while ((w = t->wh) != NULL && (failed || w->target <= t->w_del)) {
        t->wh = w->next;
        if (!t->wh)
            t->wt = NULL;
        if (failed)
            tt_settle(t->ctx, &w->res, &w->rej, tt_error(t->ctx, "E", tt_errname(code), "tty.write: %s", dyn_errstr(code)), 1);
        else
            tt_settle(t->ctx, &w->res, &w->rej, JS_UNDEFINED, 0);
        dyn_nat_free(w);
        tt_pend(t, -1);
    }
}

static void tt_fail_all(tt_t* t, int code)
{
    JSContext* ctx = t->ctx;
    if (t->nx_pend) {
        JSValue res = t->nx_res, rej = t->nx_rej;
        t->nx_pend = 0;
        t->nx_res = t->nx_rej = JS_UNDEFINED;
        tt_settle(ctx, &res, &rej, tt_error(ctx, "E", tt_errname(code), "tty.next: %s", dyn_errstr(code)), 1);
        tt_pend(t, -1);
    }
    if (t->rd_pend) {
        JSValue buf = t->rd_buf, res = t->rd_res, rej = t->rd_rej;
        t->rd_pend = 0;
        t->rd_buf = t->rd_res = t->rd_rej = JS_UNDEFINED;
        JS_FreeValue(ctx, buf);
        tt_settle(ctx, &res, &rej, tt_error(ctx, "E", tt_errname(code), "tty.read: %s", dyn_errstr(code)), 1);
        tt_pend(t, -1);
    }
    if (t->pr_active)
        tt_fail_probe(t, code);
    if (t->wq_n > t->wq_off) {
        tt_wq_reset(t);
        t->w_del = t->w_acc;
        tt_settle_writes(t, 1, code);
    }
}

static void tt_flush_wq(tt_t* t)
{
    while (t->wq_off < t->wq_n) {
        ssize_t w = write(t->fd, t->wq + t->wq_off, t->wq_n - t->wq_off);
        if (w > 0) {
            t->wq_off += (size_t)w;
            t->w_del += (uint64_t)w;
        } else if (w < 0 && errno == EINTR) {
            continue;
        } else if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            break;
        } else {
            int e = errno ? errno : EIO;
            tt_wq_reset(t);
            t->w_del = t->w_acc;
            tt_settle_writes(t, 1, e);
            return;
        }
    }
    if (t->wq_off >= t->wq_n)
        tt_wq_reset(t);
    tt_settle_writes(t, 0, 0);
}

static int tt_wq_write(tt_t* t, const uint8_t* p, size_t n)
{
    size_t done = 0, pending = t->wq_n - t->wq_off;
    if (n > t->wmax || pending + n > t->wmax)
        return -ENOBUFS;
    if (pending == 0) {
        while (done < n) {
            ssize_t w = write(t->fd, p + done, n - done);
            if (w > 0)
                done += (size_t)w;
            else if (w < 0 && errno == EINTR)
                continue;
            else if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
                break;
            else
                return -(errno ? errno : EIO);
        }
    }
    t->w_acc += n;
    t->w_del += done;
    if (done < n) {
        size_t rest = n - done;
        if (t->wq_n + rest > t->wq_cap) {
            size_t nc = t->wq_cap ? t->wq_cap : 4096;
            uint8_t* nb;
            while (nc < t->wq_n + rest)
                nc *= 2;
            nb = (uint8_t*)dyn_nat_realloc(t->wq, nc);
            if (!nb) {
                t->w_acc -= n;
                t->w_del -= done;
                return -ENOMEM;
            }
            t->wq = nb;
            t->wq_cap = nc;
        }
        memcpy(t->wq + t->wq_n, p + done, rest);
        t->wq_n += rest;
    }
    return 0;
}

static JSValue tt_write_promise(tt_t* t, const uint8_t* p, size_t n, const char* fn)
{
    JSContext* ctx = t->ctx;
    int rc = tt_wq_write(t, p, n);
    JSValue res, rej, pr;
    tt_wr_t* w;
    if (rc == -ENOBUFS)
        return tt_rejected(ctx, tt_error(ctx, "R", "ENOBUFS", "%s: the write buffer is full (maxWrite %zu bytes)", fn, t->wmax));
    if (rc < 0)
        return tt_rejected(ctx, tt_error(ctx, "E", tt_errname(-rc), "%s: %s", fn, dyn_errstr(-rc)));
    if (t->wq_n == t->wq_off) {
        if (tt_sync(t) != 0)
            tt_fail_all(t, ENOMEM);
        return tt_resolved(ctx, JS_UNDEFINED);
    }
    w = (tt_wr_t*)dyn_nat_calloc(1, sizeof *w);
    if (!w)
        return JS_ThrowOutOfMemory(ctx);
    pr = tt_promise(ctx, &res, &rej);
    if (JS_IsException(pr)) {
        dyn_nat_free(w);
        return pr;
    }
    w->target = t->w_acc;
    w->res = res;
    w->rej = rej;
    if (t->wt)
        t->wt->next = w;
    else
        t->wh = w;
    t->wt = w;
    tt_pend(t, 1);
    if (tt_sync(t) != 0)
        tt_fail_all(t, ENOMEM);
    return pr;
}

static void tt_clear_timer(tt_t* t, JSContext* ctx)
{
    if (!t->timer_set)
        return;
    if (ctx) {
        JSValue g = JS_GetGlobalObject(ctx), f = JS_GetPropertyStr(ctx, g, "clearTimeout");
        JS_FreeValue(ctx, g);
        if (JS_IsException(f)) {
            tt_drop_exception(ctx);
        } else if (JS_IsFunction(ctx, f)) {
            JSValue r = JS_Call(ctx, f, JS_UNDEFINED, 1, (JSValueConst*)&t->timer);
            if (!JS_IsException(r))
                JS_FreeValue(ctx, r);
            else
                tt_drop_exception(ctx);
        }
        JS_FreeValue(ctx, f);
        JS_FreeValue(ctx, t->timer);
    } else {
        tt_free_rt(t, t->timer);
    }
    t->timer = JS_UNDEFINED;
    t->timer_set = 0;
    t->tgen++;
    t->npend--;
}

static JSValue tt_timer_fire(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic, JSValue* data)
{
    int64_t serial = 0, gen = 0;
    tt_t* t;
    JSValue keep;
    (void)this_val;
    (void)argc;
    (void)argv;
    (void)magic;
    if (JS_ToInt64(ctx, &serial, data[0]) || JS_ToInt64(ctx, &gen, data[1]))
        return JS_UNDEFINED;
    t = tt_find((uint32_t)serial);
    if (!t || t->closed || !t->timer_set || (uint32_t)gen != t->tgen)
        return JS_UNDEFINED;
    keep = JS_DupValue(ctx, t->obj);
    JS_FreeValue(ctx, t->timer);
    t->timer = JS_UNDEFINED;
    t->timer_set = 0;
    t->tgen++;
    t->npend--;
    if (t->esc_at && tt_now() >= t->esc_at) {
        t->esc_at = 0;
        tk_flush(t->dec, tt_ev_cb, t);
    }
    tt_service(t);
    tt_leave(t);
    JS_FreeValue(ctx, keep);
    return JS_UNDEFINED;
}

static int tt_timer_sync(tt_t* t)
{
    JSContext* ctx = t->ctx;
    int64_t want = t->esc_at, now;
    JSValue g, st, fn, ms, id, args[2], data[2];
    if (t->pr_active && (want == 0 || t->probe.deadline < want))
        want = t->probe.deadline;
    if (want == 0) {
        tt_clear_timer(t, ctx);
        return 0;
    }
    if (t->timer_set && t->timer_at == want)
        return 0;
    tt_clear_timer(t, ctx);
    now = tt_now();
    g = JS_GetGlobalObject(ctx);
    st = JS_GetPropertyStr(ctx, g, "setTimeout");
    JS_FreeValue(ctx, g);
    if (JS_IsException(st) || !JS_IsFunction(ctx, st)) {
        if (JS_IsException(st))
            tt_drop_exception(ctx);
        JS_FreeValue(ctx, st);
        return -1;
    }
    data[0] = JS_NewInt64(ctx, t->serial);
    data[1] = JS_NewInt64(ctx, t->tgen);
    fn = JS_NewCFunctionData(ctx, tt_timer_fire, 0, 0, 2, data);
    JS_FreeValue(ctx, data[0]);
    JS_FreeValue(ctx, data[1]);
    ms = JS_NewInt64(ctx, want > now ? want - now : 0);
    args[0] = fn;
    args[1] = ms;
    id = JS_IsException(fn) ? JS_EXCEPTION : JS_Call(ctx, st, JS_UNDEFINED, 2, (JSValueConst*)args);
    JS_FreeValue(ctx, fn);
    JS_FreeValue(ctx, ms);
    JS_FreeValue(ctx, st);
    if (JS_IsException(id)) {
        tt_drop_exception(ctx);
        return -1;
    }
    t->timer = id;
    t->timer_set = 1;
    t->timer_at = want;
    tt_pend(t, 1);
    return 0;
}

static void tt_on_fd(dyn_evloop_t* lp, int fd, int events, void* ud)
{
    tt_t* t = (tt_t*)ud;
    JSValue keep;
    (void)lp;
    (void)fd;
    if (t->closed)
        return;
    keep = JS_DupValue(t->ctx, t->obj);
    if (events & DYN_EV_WRITE)
        tt_flush_wq(t);
    if (events & (DYN_EV_READ | DYN_EV_ERROR))
        tt_fill(t);
    tt_service(t);
    tt_leave(t);
    JS_FreeValue(t->ctx, keep);
}

static void tt_on_wake(dyn_evloop_t* lp, int fd, int events, void* ud)
{
    tt_t* t = (tt_t*)ud;
    JSValue keep;
    (void)lp;
    (void)fd;
    (void)events;
    if (t->closed)
        return;
    keep = JS_DupValue(t->ctx, t->obj);
    tt_service(t);
    tt_leave(t);
    JS_FreeValue(t->ctx, keep);
}

static int tt_session_arm(tt_t* t)
{
    dyn_tty_install();
    t->slot = dyn_tty_arm(t->fd, &t->saved, t->wake[1]);
    if (t->slot < 0) {
        int e = -t->slot;
        t->slot = -1;
        return e;
    }
    return 0;
}

static void tt_undo_sync(tt_t* t)
{
    uint8_t u[DYN_TTY_UNDO_MAX];
    size_t n = dyn_tty_modes_undo(&t->modes, u, sizeof u);
    if (t->slot >= 0)
        dyn_tty_set_undo(t->slot, u, n);
    if (t->watch >= 0 && dyn_tty_watch_state(t->watch, NULL, u, n) != 0) {
        dyn_tty_watch_stop(t->watch);
        t->watch = -1;
    }
}

static void tt_watch_start(tt_t* t)
{
    if (!t->guard || t->watch >= 0)
        return;
    t->watch = dyn_tty_watch_start(t->fd);
    if (t->watch < 0) {
        t->watch = -1;
        return;
    }
    tt_undo_sync(t);
    if (dyn_tty_watch_state(t->watch, &t->saved, NULL, 0) != 0) {
        dyn_tty_watch_stop(t->watch);
        t->watch = -1;
        return;
    }
    tt_undo_sync(t);
}

static void tt_drain_sync(tt_t* t)
{
    if (t->wq_off < t->wq_n)
        dyn_tty_write_all(t->fd, t->wq + t->wq_off, t->wq_n - t->wq_off);
    t->w_del = t->w_acc;
    tt_wq_reset(t);
    tt_settle_writes(t, 0, 0);
}

static void tt_cooked(tt_t* t)
{
    uint8_t u[DYN_TTY_UNDO_MAX];
    size_t n;
    tt_drain_sync(t);
    n = dyn_tty_modes_undo(&t->modes, u, sizeof u);
    if (n)
        dyn_tty_write_all(t->fd, u, n);
    (void)tcsetattr(t->fd, TCSANOW, &t->saved);
    memset(&t->modes, 0, sizeof t->modes);
    if (t->slot >= 0)
        dyn_tty_set_undo(t->slot, NULL, 0);
    if (t->watch >= 0) {
        dyn_tty_watch_stop(t->watch);
        t->watch = -1;
    }
    t->raw = 0;
}

static void tt_shutdown(tt_t* t, JSContext* ctx)
{
    tt_wr_t *w, *n;
    if (t->closed)
        return;
    t->closed = 1;
    tt_unlive(t);
    tt_clear_timer(t, ctx);
    if (t->nx_pend) {
        JSValue res = t->nx_res, rej = t->nx_rej;
        t->nx_pend = 0;
        t->nx_res = t->nx_rej = JS_UNDEFINED;
        if (ctx)
            tt_settle(ctx, &res, &rej, tt_iter_result(ctx, JS_UNDEFINED, 1), 0);
        else {
            tt_free_rt(t, res);
            tt_free_rt(t, rej);
        }
    }
    if (t->rd_pend) {
        JSValue buf = t->rd_buf, res = t->rd_res, rej = t->rd_rej;
        t->rd_pend = 0;
        t->rd_buf = t->rd_res = t->rd_rej = JS_UNDEFINED;
        if (ctx) {
            JS_FreeValue(ctx, buf);
            tt_settle(ctx, &res, &rej, JS_NewInt32(ctx, 0), 0);
        } else {
            tt_free_rt(t, buf);
            tt_free_rt(t, res);
            tt_free_rt(t, rej);
        }
    }
    if (t->pr_active) {
        JSValue res = t->pr_res, rej = t->pr_rej;
        t->pr_active = 0;
        t->pr_res = t->pr_rej = JS_UNDEFINED;
        if (ctx)
            tt_settle(ctx, &res, &rej, tt_error(ctx, "E", "ECANCELED", "tty.probe: aborted by close()"), 1);
        else {
            tt_free_rt(t, res);
            tt_free_rt(t, rej);
        }
    }
    for (w = t->wh; w; w = n) {
        n = w->next;
        if (ctx)
            tt_settle(ctx, &w->res, &w->rej, tt_error(ctx, "E", "ECANCELED", "tty.write: aborted by close()"), 1);
        else {
            tt_free_rt(t, w->res);
            tt_free_rt(t, w->rej);
        }
        dyn_nat_free(w);
    }
    t->wh = t->wt = NULL;
    t->npend = 0;
    if (t->fd >= 0 && t->slot >= 0) {
        if (t->wq_off < t->wq_n)
            dyn_tty_write_all(t->fd, t->wq + t->wq_off, t->wq_n - t->wq_off);
        if (t->raw || t->modes.bits || t->modes.mouse || t->modes.kitty)
            dyn_tty_restore(t->slot);
        else
            dyn_tty_disarm(t->slot);
        t->slot = -1;
    }
    if (t->watch >= 0) {
        dyn_tty_watch_stop(t->watch);
        t->watch = -1;
    }
    memset(&t->modes, 0, sizeof t->modes);
    t->raw = 0;
    tt_unreg(t);
    if (t->fd >= 0)
        close(t->fd);
    if (t->wake[0] >= 0)
        close(t->wake[0]);
    if (t->wake[1] >= 0)
        close(t->wake[1]);
    t->fd = t->wake[0] = t->wake[1] = -1;
    while (t->qn > 0) {
        JSValue v = tt_qpop(t);
        tt_free_rt(t, v);
    }
    if (!JS_IsUndefined(t->err)) {
        tt_free_rt(t, t->err);
        t->err = JS_UNDEFINED;
    }
    tk_free(t->dec);
    t->dec = NULL;
    tm_evc_free(t->evc);
    t->evc = NULL;
    dyn_nat_free(t->rbuf);
    t->rbuf = NULL;
    dyn_nat_free(t->q);
    t->q = NULL;
    dyn_nat_free(t->wq);
    t->wq = NULL;
    t->wq_n = t->wq_off = t->wq_cap = 0;
}

static void tt_sweep(JSContext* ctx, JSRuntime* rt, void* opaque)
{
    tt_t* t = (tt_t*)opaque;
    (void)ctx;
    (void)rt;
    tt_shutdown(t, NULL);
}

static void tt_dispose(void* native)
{
    tt_t* t = (tt_t*)native;
    JS_RemoveShutdownSweep(t->rt, tt_sweep, t);
    tt_shutdown(t, NULL);
    tt_unlive(t);
    dyn_nat_free(t);
}

static void tt_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark_func)
{
    tt_t* t = (tt_t*)dyn_res_peek(val, tt_class_id);
    if (t && t->evc)
        tm_evc_mark(rt, t->evc, mark_func);
}

static const JSClassDef tt_class = {
    "Tty",
    .finalizer = dyn_res_finalizer,
    .gc_mark = tt_mark,
};

static tt_t* tt_this(JSContext* ctx, JSValueConst v)
{
    return (tt_t*)dyn_res_native(ctx, v, tt_class_id);
}

static JSValue tt_closed_error(JSContext* ctx)
{
    return JS_ThrowTypeError(ctx, "dyna:term tty: the tty is closed");
}

static JSValue tty_next(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    tt_t* t = tt_this(ctx, this_val);
    JSValue p;
    (void)argc;
    (void)argv;
    if (!t)
        return JS_EXCEPTION;
    if (t->closed)
        return tt_resolved(ctx, tt_iter_result(ctx, JS_UNDEFINED, 1));
    if (t->nx_pend || t->rd_pend || t->pr_active)
        return JS_ThrowTypeError(ctx, "dyna:term tty.next: another read or a probe is pending");
    p = tt_promise(ctx, &t->nx_res, &t->nx_rej);
    if (JS_IsException(p))
        return p;
    t->nx_pend = 1;
    tt_pend(t, 1);
    tt_service(t);
    return tt_unless_killed(ctx, p);
}

static JSValue tty_read(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    tt_t* t = tt_this(ctx, this_val);
    JSValue p, ab, buf;
    size_t off, len, bpe;
    if (!t)
        return JS_EXCEPTION;
    if (argc < 1 || JS_GetBufferKind(argv[0]) != JS_BUFFER_KIND_VIEW)
        return JS_ThrowTypeError(ctx, "dyna:term tty.read: a Uint8Array is required");
    ab = JS_GetArrayBufferView(ctx, argv[0], &off, &len, &bpe);
    if (JS_IsException(ab))
        return ab;
    JS_FreeValue(ctx, ab);
    if (bpe != 1)
        return JS_ThrowTypeError(ctx, "dyna:term tty.read: a byte-wide view (Uint8Array) is required");
    if (t->closed)
        return tt_resolved(ctx, JS_NewInt32(ctx, 0));
    if (t->nx_pend || t->rd_pend || t->pr_active)
        return JS_ThrowTypeError(ctx, "dyna:term tty.read: another read or a probe is pending");
    if (len == 0)
        return tt_resolved(ctx, JS_NewInt32(ctx, 0));
    p = tt_promise(ctx, &t->rd_res, &t->rd_rej);
    if (JS_IsException(p))
        return p;
    buf = JS_DupValue(ctx, argv[0]);
    t->rd_buf = buf;
    t->rd_pend = 1;
    tt_pend(t, 1);
    tt_service(t);
    return tt_unless_killed(ctx, p);
}

static JSValue tty_write(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    tt_t* t = tt_this(ctx, this_val);
    uint8_t* bytes = NULL;
    size_t n = 0;
    JSValue r;
    if (!t)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "dyna:term tty.write: a string or Uint8Array is required");
    if (tm_bytes(ctx, argv[0], "tty.write", TT_WMAX_MAX, &bytes, &n))
        return JS_EXCEPTION;
    if (t->closed) {
        js_free(ctx, bytes);
        return tt_closed_error(ctx);
    }
    r = tt_write_promise(t, bytes, n, "tty.write");
    js_free(ctx, bytes);
    return r;
}

int tm_tty_is(JSValueConst v)
{
    return JS_IsObject(v) && JS_GetOpaque(v, tt_class_id) != NULL;
}

JSValue tm_tty_write_bytes(JSContext* ctx, JSValueConst tty_val, const uint8_t* data, size_t len)
{
    tt_t* t = tt_this(ctx, tty_val);
    if (!t)
        return JS_EXCEPTION;
    if (t->closed)
        return tt_closed_error(ctx);
    return tt_write_promise(t, data, len, "Screen.present");
}

typedef struct {
    const char* name;
    unsigned bit, mouse;
    int kitty;
} tt_mode_name_t;

static const tt_mode_name_t TT_MODES[] = {
    { "alt", DYN_TTY_ALT, 0, 0 },
    { "paste", DYN_TTY_PASTE, 0, 0 },
    { "focus", DYN_TTY_FOCUS, 0, 0 },
    { "resize", DYN_TTY_RESIZE, 0, 0 },
    { "scheme", DYN_TTY_SCHEME, 0, 0 },
    { "hideCursor", DYN_TTY_HIDE_CURSOR, 0, 0 },
    { "modifyOtherKeys", DYN_TTY_MOK, 0, 0 },
    { "mouse", 0, DYN_TTY_MOUSE_CLICK, 0 },
    { "mouseDrag", 0, DYN_TTY_MOUSE_DRAG, 0 },
    { "mouseMove", 0, DYN_TTY_MOUSE_ANY, 0 },
    { "kitty", 0, 0, 1 },
};

static int tt_names(JSContext* ctx, JSValueConst arr, const char* fn, unsigned* bits, unsigned* mouse, int* kitty)
{
    JSValue lv, *fa = NULL;
    uint32_t fc = 0;
    double d;
    int i, k, fast, isarr = JS_IsArray(ctx, arr);
    if (isarr < 0)
        return -1;
    if (!isarr) {
        JS_ThrowTypeError(ctx, "dyna:term %s: modes must be an array of mode names", fn);
        return -1;
    }
    lv = JS_GetPropertyStr(ctx, arr, "length");
    if (JS_IsException(lv))
        return -1;
    if (!JS_IsNumber(lv) || JS_ToFloat64(ctx, &d, lv)) {
        JS_FreeValue(ctx, lv);
        if (!JS_HasException(ctx))
            JS_ThrowTypeError(ctx, "dyna:term %s: modes must be an array of mode names", fn);
        return -1;
    }
    JS_FreeValue(ctx, lv);
    if (!(d >= 0 && d <= 32)) {
        JS_ThrowRangeError(ctx, "dyna:term %s: at most 32 modes", fn);
        return -1;
    }
    *bits = *mouse = 0;
    *kitty = 0;
    fast = JS_GetFastArray(ctx, arr, &fa, &fc) && fc == (uint32_t)d;
    for (i = 0; i < (int)d; i++) {
        JSValue v = fast ? JS_DupValue(ctx, fa[i]) : JS_GetPropertyUint32(ctx, arr, (uint32_t)i);
        const char* s;
        size_t n;
        int found = 0;
        if (JS_IsException(v))
            return -1;
        if (tm_text(ctx, v, fn, "mode", &s, &n)) {
            JS_FreeValue(ctx, v);
            return -1;
        }
        for (k = 0; k < (int)(sizeof TT_MODES / sizeof TT_MODES[0]); k++)
            if (strlen(TT_MODES[k].name) == n && !memcmp(TT_MODES[k].name, s, n)) {
                *bits |= TT_MODES[k].bit;
                if (TT_MODES[k].mouse > *mouse)
                    *mouse = TT_MODES[k].mouse;
                if (TT_MODES[k].kitty)
                    *kitty = 1;
                found = 1;
            }
        JS_FreeCString(ctx, s);
        JS_FreeValue(ctx, v);
        if (!found) {
            JS_ThrowTypeError(ctx, "dyna:term %s: unknown mode (alt, paste, focus, resize, scheme, hideCursor, modifyOtherKeys, mouse, mouseDrag, mouseMove, kitty)", fn);
            return -1;
        }
    }
    return 0;
}

static int tt_modes_to(tt_t* t, const dyn_tty_modes_t* want, uint8_t* out, size_t cap, ptrdiff_t* n, JSContext* ctx, const char* fn)
{
    dyn_tty_modes_t cur = t->modes;
    int e;
    *n = dyn_tty_modes_apply(&cur, want, out, cap);
    if (*n < 0) {
        JS_ThrowRangeError(ctx, "dyna:term %s: mode set out of range", fn);
        return -1;
    }
    (void)e;
    t->modes = cur;
    tt_watch_start(t);
    tt_undo_sync(t);
    return 0;
}

static JSValue tty_modes_change(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int enter)
{
    tt_t* t = tt_this(ctx, this_val);
    const char* fn = enter ? "tty.enter" : "tty.leave";
    unsigned bits = 0, mouse = 0;
    int kitty = 0, kf = 3;
    dyn_tty_modes_t want;
    uint8_t out[DYN_TTY_UNDO_MAX * 2];
    ptrdiff_t n;
    if (!t)
        return JS_EXCEPTION;
    if (t->closed)
        return tt_closed_error(ctx);
    if (argc >= 1 && !JS_IsUndefined(argv[0])) {
        if (tt_names(ctx, argv[0], fn, &bits, &mouse, &kitty))
            return JS_EXCEPTION;
    } else if (enter) {
        return JS_ThrowTypeError(ctx, "dyna:term %s: an array of mode names is required", fn);
    } else {
        bits = DYN_TTY_BITS_ALL;
        mouse = DYN_TTY_MOUSE_ANY;
        kitty = 1;
    }
    if (enter && argc >= 2 && !JS_IsUndefined(argv[1]) && !JS_IsNull(argv[1])) {
        static const char* const keys[] = { "kitty" };
        JSValue v;
        int r;
        if (dyn_opts_bag(ctx, argc, argv, 1, keys, 1, fn))
            return JS_EXCEPTION;
        if (tm_prop(ctx, argv[1], "kitty", &v))
            return JS_EXCEPTION;
        if (!JS_IsUndefined(v)) {
            r = tm_int(ctx, v, fn, "kitty", 1, 31, &kf);
            JS_FreeValue(ctx, v);
            if (r)
                return JS_EXCEPTION;
        }
    }
    want = t->modes;
    if (enter) {
        want.bits |= bits;
        if (mouse)
            want.mouse = mouse;
        if (kitty)
            want.kitty = (unsigned)kf;
    } else {
        want.bits &= ~bits;
        if (mouse || argc < 1 || JS_IsUndefined(argv[0]))
            want.mouse = 0;
        if (kitty)
            want.kitty = 0;
    }
    if (tt_modes_to(t, &want, out, sizeof out, &n, ctx, fn))
        return JS_EXCEPTION;
    if (n == 0)
        return tt_resolved(ctx, JS_UNDEFINED);
    return tt_write_promise(t, out, (size_t)n, fn);
}

static JSValue tty_enter(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    return tty_modes_change(ctx, this_val, argc, argv, 1);
}

static JSValue tty_leave_m(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    return tty_modes_change(ctx, this_val, argc, argv, 0);
}

static JSValue tty_raw(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    tt_t* t = tt_this(ctx, this_val);
    int on = 1, armed;
    struct termios r;
    if (!t)
        return JS_EXCEPTION;
    if (t->closed)
        return tt_closed_error(ctx);
    if (argc >= 1 && !JS_IsUndefined(argv[0]) && tm_bool(ctx, argv[0], "tty.raw", "on", &on))
        return JS_EXCEPTION;
    if (!on) {
        tt_cooked(t);
        return JS_UNDEFINED;
    }
    dyn_tty_raw_attrs(&t->saved, &r, t->isig);
    armed = t->watch >= 0;
    tt_watch_start(t);
    if (tcsetattr(t->fd, TCSANOW, &r) != 0) {
        int e = errno;
        if (!armed && t->watch >= 0) {
            dyn_tty_watch_stop(t->watch);
            t->watch = -1;
        }
        return tt_throw(ctx, "E", tt_errname(e), "dyna:term tty.raw: %s", dyn_errstr(e));
    }
    t->raw = 1;
    return JS_UNDEFINED;
}

static JSValue tty_probe(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    tt_t* t = tt_this(ctx, this_val);
    static const char* const keys[] = { "timeoutMs" };
    int ms = 200;
    uint8_t q[DYN_TTY_QUERY_MAX];
    size_t n;
    JSValue p, w;
    if (!t)
        return JS_EXCEPTION;
    if (t->closed)
        return tt_closed_error(ctx);
    if (argc >= 1 && !JS_IsUndefined(argv[0]) && !JS_IsNull(argv[0])) {
        JSValue v;
        int r = 0;
        if (dyn_opts_bag(ctx, argc, argv, 0, keys, 1, "tty.probe"))
            return JS_EXCEPTION;
        if (tm_prop(ctx, argv[0], "timeoutMs", &v))
            return JS_EXCEPTION;
        if (!JS_IsUndefined(v))
            r = tm_int(ctx, v, "tty.probe", "timeoutMs", 1, TT_PROBE_MAX, &ms);
        JS_FreeValue(ctx, v);
        if (r)
            return JS_EXCEPTION;
    }
    if (!t->raw)
        return JS_ThrowTypeError(ctx, "dyna:term tty.probe: call raw() first (replies would be echoed and line-buffered)");
    if (t->pr_active || t->rd_pend || t->nx_pend)
        return JS_ThrowTypeError(ctx, "dyna:term tty.probe: a probe, read or next is already pending");
    n = dyn_tty_probe_begin(&t->probe, tt_now(), ms, q, sizeof q);
    p = tt_promise(ctx, &t->pr_res, &t->pr_rej);
    if (JS_IsException(p))
        return p;
    t->pr_active = 1;
    tt_pend(t, 1);
    w = tt_write_promise(t, q, n, "tty.probe");
    if (JS_IsException(w)) {
        JSValue res = t->pr_res, rej = t->pr_rej;
        t->pr_active = 0;
        t->pr_res = t->pr_rej = JS_UNDEFINED;
        tt_pend(t, -1);
        JS_FreeValue(ctx, res);
        JS_FreeValue(ctx, rej);
        JS_FreeValue(ctx, p);
        return w;
    }
    JS_FreeValue(ctx, w);
    tt_service(t);
    return tt_unless_killed(ctx, p);
}

static JSValue tty_close(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    tt_t* t = tt_this(ctx, this_val);
    (void)argc;
    (void)argv;
    if (!t)
        return JS_EXCEPTION;
    tt_shutdown(t, ctx);
    tt_leave(t);
    return JS_UNDEFINED;
}

static JSValue tty_aclose(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    JSValue r = tty_close(ctx, this_val, argc, argv);
    if (JS_IsException(r))
        return r;
    return tt_resolved(ctx, JS_UNDEFINED);
}

static JSValue tty_return(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    JSValue r = tty_close(ctx, this_val, argc, argv);
    if (JS_IsException(r))
        return r;
    return tt_resolved(ctx, tt_iter_result(ctx, JS_UNDEFINED, 1));
}

static JSValue tty_self(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    (void)ctx;
    return JS_DupValue(ctx, this_val);
}

static JSValue tty_get_size_field(JSContext* ctx, JSValueConst this_val, int magic)
{
    tt_t* t = (tt_t*)dyn_res_native(ctx, this_val, tt_class_id);
    if (!t)
        return JS_EXCEPTION;
    if (!t->closed && tt_wake_drain(t))
        tt_check_size(t);
    return JS_NewInt32(ctx, magic == 0 ? t->rows : magic == 1 ? t->cols : magic == 2 ? t->pw : t->ph);
}

static JSValue tty_get_flag(JSContext* ctx, JSValueConst this_val, int magic)
{
    tt_t* t = (tt_t*)dyn_res_native(ctx, this_val, tt_class_id);
    if (!t)
        return JS_EXCEPTION;
    return JS_NewBool(ctx, magic == 0 ? t->closed : magic == 1 ? t->raw : t->watch >= 0);
}

static JSValue tty_get_modes(JSContext* ctx, JSValueConst this_val)
{
    tt_t* t = (tt_t*)dyn_res_native(ctx, this_val, tt_class_id);
    JSValue a;
    uint32_t n = 0;
    size_t k;
    if (!t)
        return JS_EXCEPTION;
    a = JS_NewArray(ctx);
    if (JS_IsException(a))
        return a;
    for (k = 0; k < sizeof TT_MODES / sizeof TT_MODES[0]; k++) {
        int on = TT_MODES[k].bit ? (t->modes.bits & TT_MODES[k].bit) != 0 : TT_MODES[k].mouse ? t->modes.mouse == TT_MODES[k].mouse : t->modes.kitty != 0;
        if (on && JS_DefinePropertyValueUint32(ctx, a, n++, JS_NewString(ctx, TT_MODES[k].name), JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, a);
            return JS_EXCEPTION;
        }
    }
    return a;
}

static JSValue tty_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    (void)new_target;
    (void)argc;
    (void)argv;
    return JS_ThrowTypeError(ctx, "dyna:term Tty cannot be constructed: use tty.open()");
}

static const JSCFunctionListEntry tt_proto[] = {
    JS_CFUNC_DEF("next", 0, tty_next),
    JS_CFUNC_DEF("return", 0, tty_return),
    JS_CFUNC_DEF("read", 1, tty_read),
    JS_CFUNC_DEF("write", 1, tty_write),
    JS_CFUNC_DEF("raw", 1, tty_raw),
    JS_CFUNC_DEF("enter", 2, tty_enter),
    JS_CFUNC_DEF("leave", 1, tty_leave_m),
    JS_CFUNC_DEF("probe", 1, tty_probe),
    JS_CFUNC_DEF("close", 0, tty_close),
    JS_CFUNC_DEF("dispose", 0, tty_close),
    JS_CFUNC_DEF("[Symbol.dispose]", 0, tty_close),
    JS_CFUNC_DEF("[Symbol.asyncDispose]", 0, tty_aclose),
    JS_CFUNC_DEF("[Symbol.asyncIterator]", 0, tty_self),
    JS_CGETSET_MAGIC_DEF("rows", tty_get_size_field, NULL, 0),
    JS_CGETSET_MAGIC_DEF("cols", tty_get_size_field, NULL, 1),
    JS_CGETSET_MAGIC_DEF("pixelWidth", tty_get_size_field, NULL, 2),
    JS_CGETSET_MAGIC_DEF("pixelHeight", tty_get_size_field, NULL, 3),
    JS_CGETSET_MAGIC_DEF("closed", tty_get_flag, NULL, 0),
    JS_CGETSET_MAGIC_DEF("isRaw", tty_get_flag, NULL, 1),
    JS_CGETSET_MAGIC_DEF("guarded", tty_get_flag, NULL, 2),
    JS_CGETSET_DEF("modes", tty_get_modes, NULL),
};

static int tt_real_path(int fd, char* out, size_t cap)
{
    if (ttyname_r(fd, out, cap) != 0)
        return -1;
#ifdef __APPLE__
    if (strcmp(out, "/dev/tty") == 0) {
        int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_PID, (int)getpid() };
        struct kinfo_proc kp;
        size_t kl = sizeof kp;
        char nm[64];
        if (sysctl(mib, 4, &kp, &kl, NULL, 0) != 0 || kl < sizeof kp || kp.kp_eproc.e_tdev == (dev_t)-1 || !devname_r(kp.kp_eproc.e_tdev, S_IFCHR, nm, sizeof nm))
            return -1;
        if ((size_t)snprintf(out, cap, "/dev/%s", nm) >= cap)
            return -1;
    }
#endif
    return 0;
}

static void tt_set_cloexec_nb(int fd)
{
    int fl = fcntl(fd, F_GETFL);
    if (fl >= 0)
        (void)fcntl(fd, F_SETFL, fl | O_NONBLOCK);
    (void)fcntl(fd, F_SETFD, FD_CLOEXEC);
}

static JSValue tty_open(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "path", "escapeMs", "maxPaste", "maxString", "rawPaste", "isig", "guardian", "maxWrite" };
    char path[PATH_MAX];
    tk_cfg_t cfg;
    tt_t* t;
    JSValue obj;
    int k, esc = 25, isig = 0, guard = 1, mw = (int)TT_WMAX_DEFAULT, i;
    (void)this_val;
    memcpy(path, "/dev/tty", 9);
    memset(&cfg, 0, sizeof cfg);
    if (argc >= 1 && !JS_IsUndefined(argv[0]) && !JS_IsNull(argv[0])) {
        if (dyn_opts_bag(ctx, argc, argv, 0, keys, 8, "tty.open"))
            return JS_EXCEPTION;
        for (k = 0; k < 8; k++) {
            JSValue v;
            int r = 0, x;
            if (tm_prop(ctx, argv[0], keys[k], &v))
                return JS_EXCEPTION;
            if (!JS_IsUndefined(v)) {
                switch (k) {
                case 0: {
                    const char* s;
                    size_t n;
                    r = tm_text(ctx, v, "tty.open", "path", &s, &n);
                    if (!r) {
                        if (n == 0 || n >= sizeof path || strlen(s) != n) {
                            JS_ThrowTypeError(ctx, "dyna:term tty.open: path must be a non-empty string without NUL, shorter than %zu bytes", sizeof path);
                            r = -1;
                        } else {
                            memcpy(path, s, n + 1);
                        }
                        JS_FreeCString(ctx, s);
                    }
                    break;
                }
                case 1:
                    r = tm_int(ctx, v, "tty.open", "escapeMs", 0, 1000, &esc);
                    break;
                case 2:
                case 3:
                    r = tm_int(ctx, v, "tty.open", keys[k], (int)TK_LIMIT_MIN, (int)TK_LIMIT_MAX, &x);
                    if (!r)
                        *(k == 2 ? &cfg.max_paste : &cfg.max_str) = (uint32_t)x;
                    break;
                case 4:
                    r = tm_bool(ctx, v, "tty.open", "rawPaste", &x);
                    if (!r && x)
                        cfg.flags |= TK_PASTE_RAW;
                    break;
                case 5:
                    r = tm_bool(ctx, v, "tty.open", "isig", &isig);
                    break;
                case 6:
                    r = tm_bool(ctx, v, "tty.open", "guardian", &guard);
                    break;
                default:
                    r = tm_int(ctx, v, "tty.open", "maxWrite", 1024, (int)(TT_WMAX_MAX < (size_t)INT_MAX ? TT_WMAX_MAX : (size_t)INT_MAX), &mw);
                    break;
                }
            }
            JS_FreeValue(ctx, v);
            if (r)
                return JS_EXCEPTION;
        }
    }
    t = (tt_t*)dyn_nat_calloc(1, sizeof *t);
    if (!t)
        return JS_ThrowOutOfMemory(ctx);
    t->rt = JS_GetRuntime(ctx);
    t->ctx = ctx;
    t->obj = JS_UNDEFINED;
    t->fd = t->wake[0] = t->wake[1] = -1;
    t->slot = t->watch = -1;
    t->err = t->nx_res = t->nx_rej = t->rd_buf = t->rd_res = t->rd_rej = t->pr_res = t->pr_rej = t->timer = JS_UNDEFINED;
    t->esc_ms = esc;
    t->isig = isig;
    t->guard = guard;
    t->wmax = (size_t)mw;
    for (i = 0; i < TT_LIVE && tt_live[i]; i++) {
    }
    if (i == TT_LIVE) {
        tt_dispose(t);
        return tt_throw(ctx, "E", "EMFILE", "dyna:term tty.open: too many open terminals");
    }
    t->serial = tt_next_serial++;
    tt_live[i] = t;
    t->fd = open(path, O_RDWR | O_NOCTTY | O_CLOEXEC | O_NONBLOCK);
    if (t->fd < 0) {
        int e = errno;
        tt_dispose(t);
        return tt_throw(ctx, "E", tt_errname(e), "dyna:term tty.open: cannot open %s: %s", path, dyn_errstr(e));
    }
    if (!isatty(t->fd)) {
        tt_dispose(t);
        return tt_throw(ctx, "E", "ENOTTY", "dyna:term tty.open: %s is not a terminal", path);
    }
    {
        char tn[PATH_MAX];
        if (tt_real_path(t->fd, tn, sizeof tn) == 0 && strcmp(tn, path) != 0) {
            int nfd = open(tn, O_RDWR | O_NOCTTY | O_CLOEXEC | O_NONBLOCK);
            if (nfd >= 0) {
                close(t->fd);
                t->fd = nfd;
            }
        }
    }
    tt_set_cloexec_nb(t->fd);
    {
        int p[2];
        if (pipe(p) != 0) {
            int e = errno;
            tt_dispose(t);
            return tt_throw(ctx, "E", tt_errname(e), "dyna:term tty.open: %s", dyn_errstr(e));
        }
        t->wake[0] = p[0];
        t->wake[1] = p[1];
        tt_set_cloexec_nb(p[0]);
        tt_set_cloexec_nb(p[1]);
    }
    if (tcgetattr(t->fd, &t->saved) != 0) {
        int e = errno;
        tt_dispose(t);
        return tt_throw(ctx, "E", tt_errname(e), "dyna:term tty.open: %s", dyn_errstr(e));
    }
    cfg.alloc = tt_kalloc;
    t->dec = tk_new(&cfg);
    t->evc = tm_evc_new(ctx);
    t->rbuf = (uint8_t*)dyn_nat_malloc(TT_RBUF);
    t->q = (JSValue*)dyn_nat_calloc(TT_QMAX, sizeof(JSValue));
    if (!t->dec || !t->evc || !t->rbuf || !t->q) {
        tt_dispose(t);
        return JS_ThrowOutOfMemory(ctx);
    }
    k = tt_session_arm(t);
    if (k) {
        tt_dispose(t);
        return tt_throw(ctx, "E", tt_errname(k), "dyna:term tty.open: too many terminals are open in this process");
    }
    if (tt_query_size(t, &t->rows, &t->cols, &t->pw, &t->ph) != 0)
        tt_set_size(t, 0, 0, 0, 0);
    if (JS_AddShutdownSweep(t->rt, tt_sweep, t) < 0) {
        tt_dispose(t);
        return JS_ThrowOutOfMemory(ctx);
    }
    obj = dyn_res_wrap(ctx, JS_UNDEFINED, tt_class_id, t, tt_dispose);
    if (!JS_IsException(obj))
        t->obj = obj;
    return obj;
}

static const JSCFunctionListEntry tt_funcs[] = {
    JS_CFUNC_DEF("open", 1, tty_open),
};

static int tt_register(JSContext* ctx, JSValueConst target)
{
    return dyn_register_target_class(ctx, target, &tt_class_id, &tt_class, tt_proto, (int)countof(tt_proto), tty_ctor, 0, "Tty", 0);
}

int tm_tty_declare(JSContext* ctx, JSModuleDef* m)
{
    return JS_AddModuleExport(ctx, m, "tty");
}

int tm_tty_export(JSContext* ctx, JSModuleDef* m)
{
    JSValue o = JS_NewObject(ctx);
    if (JS_IsException(o))
        return -1;
    if (JS_SetPropertyFunctionList(ctx, o, tt_funcs, (int)countof(tt_funcs)) < 0 || tt_register(ctx, o) < 0) {
        JS_FreeValue(ctx, o);
        return -1;
    }
    return JS_SetModuleExport(ctx, m, "tty", o);
}

#endif
