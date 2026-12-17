#include "libc-wsn.h"
#include "dyna-aio.h"

#include <sys/uio.h>

#if defined(CONFIG_NATIVE_MODULES)

#define STREAM_SINK_MIN_BUF 4096u
#define STREAM_SINK_MAX_BUF (1u << 26)

struct stream_sink_job_s {
    stream_sink_t* w;
    JSContext* ctx;
    JSRuntime* rt;
    dyn_aio_t* aio;
    JSValue resolve;
    JSValue reject;
    // self: pins the ByteSink JS object until completion, rejection, or shutdown sweep
    JSValue self;
    uint8_t* buf1;
    size_t buf1_len;
    uint8_t* buf2;
    size_t buf2_len;
    size_t user_len;
    const char* path;
    const char* op_name;
    struct stream_sink_job_s* qnext;
    struct stream_sink_job_s* prev;
    struct stream_sink_job_s* next;
    unsigned buf1_cap;
    int fd;
    int opened_fd;
    int append;
    int is_flush;
    int err;
    int held;
    int linked;
    int submitted;
    int dead;
};

typedef struct stream_sink_rt {
    struct stream_sink_rt* next;
    JSRuntime* rt;
} stream_sink_rt_t;

static _Thread_local stream_sink_job_t* sink_jobs;
static _Thread_local stream_sink_rt_t* sink_rts;

unsigned stream_sink_clamp_bufsize(int64_t v)
{
    if (v <= 0)
        return STREAM_SINK_DEFAULT_BUF;
    if (v < STREAM_SINK_MIN_BUF)
        return STREAM_SINK_MIN_BUF;
    if (v > STREAM_SINK_MAX_BUF)
        return STREAM_SINK_MAX_BUF;
    return (unsigned)v;
}

int stream_sink_flush_native(stream_sink_t* w)
{
    size_t done = 0;
    if (!w->buf || w->len == 0)
        return 0;
    while (done < w->len) {
        ssize_t n = write(w->fd, w->buf + done, w->len - done);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        done += (size_t)n;
    }
    w->len = 0;
    return 0;
}

// Frees w and closes w->fd only after all in-flight worker ops complete (prevents FD-reuse ABA).
static void sink_free_native(stream_sink_t* w)
{
    if (w->fd >= 0 && !w->sticky_errno)
        stream_sink_flush_native(w);
    if (w->fd >= 0) {
        close(w->fd);
        w->fd = -1;
    }
    free(w->buf);
    free(w->path);
    free(w);
}

void stream_sink_dispose(void* native)
{
    stream_sink_t* w = (stream_sink_t*)native;
    w->want_close = 1;
    if (w->inflight == 0)
        sink_free_native(w);
}

static int stream_sink_open_fd(stream_sink_t* w, JSContext* ctx)
{
    int flags;
    int fd, fl;
    if (w->fd >= 0)
        return 0;
    if (stream_piped_reads(w->path)) {
        JS_ThrowTypeError(ctx, "File.writable(\"%s\"): a pipe is still reading this file", w->path);
        return -1;
    }
    flags = O_WRONLY | O_CREAT | O_CLOEXEC | O_NONBLOCK | (w->append ? O_APPEND : O_TRUNC);
    fd = open(w->path, flags, 0644);
    if (fd >= 0) {
        fl = fcntl(fd, F_GETFL);
        if (fl < 0 || fcntl(fd, F_SETFL, fl & ~O_NONBLOCK) < 0) {
            int e = errno;
            close(fd);
            errno = e;
            fd = -1;
        }
    }
    if (fd < 0) {
        w->sticky_errno = errno;
        stream_errno_throw(ctx, w->sticky_errno, "File.writable", w->path);
        return -1;
    }
    w->fd = fd;
    return 0;
}

int stream_sink_open(stream_sink_t* w, JSContext* ctx)
{
    if (!w->buf) {
        w->buf = (unsigned char*)malloc(w->cap);
        if (!w->buf) {
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
    }
    return stream_sink_open_fd(w, ctx);
}

static int stream_sink_writev2(int fd, const uint8_t* a, size_t an, const uint8_t* b, size_t bn)
{
    while (an + bn > 0) {
        struct iovec iov[2];
        int k = 0;
        ssize_t r;
        if (an) {
            iov[k].iov_base = (void*)(uintptr_t)a;
            iov[k++].iov_len = an;
        }
        if (bn) {
            iov[k].iov_base = (void*)(uintptr_t)b;
            iov[k++].iov_len = bn;
        }
        r = writev(fd, iov, k);
        if (r < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        if ((size_t)r >= an) {
            b += (size_t)r - an;
            bn -= (size_t)r - an;
            an = 0;
        } else {
            a += r;
            an -= (size_t)r;
        }
    }
    return 0;
}

static void sink_job_free(stream_sink_job_t* j)
{
    if (j->linked) {
        if (j->prev)
            j->prev->next = j->next;
        else
            sink_jobs = j->next;
        if (j->next)
            j->next->prev = j->prev;
        j->linked = 0;
    }
    if (j->opened_fd >= 0) {
        close(j->opened_fd);
        j->opened_fd = -1;
    }
    free(j->buf1);
    free(j->buf2);
    free(j);
}

// Runs after dyn_aio_free joins all worker threads so deferred fds and jobs can be freed safely.
static void sink_reap(void)
{
    while (sink_jobs) {
        stream_sink_job_t* j = sink_jobs;
        stream_sink_t* w = j->w;
        sink_jobs = j->next;
        if (sink_jobs)
            sink_jobs->prev = NULL;
        j->prev = NULL;
        j->next = NULL;
        j->linked = 0;
        j->w = NULL;
        if (w) {
            if (w->cur == j)
                w->cur = NULL;
            if (j->submitted && w->inflight > 0)
                w->inflight--;
            if (w->inflight == 0 && w->want_close)
                sink_free_native(w);
        }
        sink_job_free(j);
    }
}

static void sink_rt_sweep(JSContext* ctx, JSRuntime* rt, void* opaque)
{
    stream_sink_rt_t *h = (stream_sink_rt_t*)opaque, **pp;
    stream_sink_job_t *j, *next;
    (void)ctx;

    for (j = sink_jobs; j; j = next) {
        next = j->next;
        if (j->rt != rt)
            continue;
        if (!j->dead) {
            JSValue self = j->self;
            JS_FreeValueRT(rt, j->resolve);
            JS_FreeValueRT(rt, j->reject);
            j->resolve = JS_UNDEFINED;
            j->reject = JS_UNDEFINED;
            j->self = JS_UNDEFINED;
            j->dead = 1;
            j->ctx = NULL;
            if (j->held) {
                j->held = 0;
                dyn_net_reactor_release_rt(rt);
            }
            if (!j->submitted && j->w) {
                j->w->qhead = NULL;
                j->w->qtail = NULL;
                j->w = NULL;
            }
            JS_FreeValueRT(rt, self);
        }
        if (!j->submitted) {
            if (j->w) {
                j->w->qhead = NULL;
                j->w->qtail = NULL;
                j->w = NULL;
            }
            sink_job_free(j);
        }
    }
    for (pp = &sink_rts; *pp; pp = &(*pp)->next)
        if (*pp == h) {
            *pp = h->next;
            break;
        }
    free(h);
    dyn_net_reactor_weak_drop(rt);
}

static int sink_rt_arm(JSRuntime* rt)
{
    stream_sink_rt_t* h;
    for (h = sink_rts; h; h = h->next)
        if (h->rt == rt)
            return 0;
    h = (stream_sink_rt_t*)malloc(sizeof(*h));
    if (!h)
        return -1;
    h->rt = rt;
    if (JS_AddShutdownSweep(rt, sink_rt_sweep, h) < 0) {
        free(h);
        return -1;
    }
    h->next = sink_rts;
    sink_rts = h;
    dyn_net_reactor_weak_hold();
    return 0;
}

static void sink_job_reject_finish(JSContext* ctx, stream_sink_job_t* j, JSValue err)
{
    JSRuntime* rt = j->rt;
    if (!JS_IsException(err)) {
        JSValue r = JS_Call(ctx, j->reject, JS_UNDEFINED, 1, (JSValueConst*)&err);
        if (JS_IsException(r))
            stream_drop_exc(ctx);
        JS_FreeValue(ctx, r);
        JS_FreeValue(ctx, err);
    }
    JS_FreeValue(ctx, j->resolve);
    JS_FreeValue(ctx, j->reject);
    JS_FreeValue(ctx, j->self);
    j->resolve = JS_UNDEFINED;
    j->reject = JS_UNDEFINED;
    j->self = JS_UNDEFINED;
    if (j->held) {
        j->held = 0;
        dyn_net_reactor_release_rt(rt);
    }
    j->w = NULL;
    sink_job_free(j);
}

static void sink_job_work(void* arg)
{
    stream_sink_job_t* j = (stream_sink_job_t*)arg;
    int fd = j->fd;

    if (fd < 0) {
        int flags = O_WRONLY | O_CREAT | O_CLOEXEC | O_NONBLOCK | (j->append ? O_APPEND : O_TRUNC);
        int fl;
        fd = open(j->path, flags, 0644);
        if (fd >= 0) {
            fl = fcntl(fd, F_GETFL);
            if (fl < 0 || fcntl(fd, F_SETFL, fl & ~O_NONBLOCK) < 0) {
                int e = errno;
                close(fd);
                errno = e;
                fd = -1;
            }
        }
        if (fd < 0) {
            j->err = errno;
            j->op_name = "File.writable";
            return;
        }
        j->opened_fd = fd;
    }
    if (j->buf1_len + j->buf2_len > 0) {
        if (stream_sink_writev2(fd, j->buf1, j->buf1_len, j->buf2, j->buf2_len) < 0) {
            j->err = errno;
            j->op_name = j->is_flush ? "flush" : "write";
            return;
        }
    }
}

static void sink_job_done(void* arg);

static void sink_pump_queue(JSContext* ctx, stream_sink_t* w)
{
    if (w->want_close) {
        while (w->qhead) {
            stream_sink_job_t* n = w->qhead;
            w->qhead = n->qnext;
            if (!w->qhead)
                w->qtail = NULL;
            n->qnext = NULL;
            stream_errno_throw(ctx, EBADF, n->is_flush ? "flush" : "write", w->path);
            sink_job_reject_finish(ctx, n, stream_take_exc(ctx));
        }
        if (w->inflight == 0)
            sink_free_native(w);
        return;
    }
    if (w->sticky_errno) {
        while (w->qhead) {
            stream_sink_job_t* n = w->qhead;
            w->qhead = n->qnext;
            if (!w->qhead)
                w->qtail = NULL;
            n->qnext = NULL;
            stream_errno_throw(ctx, w->sticky_errno, n->is_flush ? "flush" : "write", w->path);
            sink_job_reject_finish(ctx, n, stream_take_exc(ctx));
        }
        return;
    }
    while (!w->cur && w->qhead) {
        stream_sink_job_t* n = w->qhead;
        int rc;
        w->qhead = n->qnext;
        if (!w->qhead)
            w->qtail = NULL;
        n->qnext = NULL;
        n->fd = w->fd;
        n->submitted = 1;
        w->cur = n;
        w->inflight++;
        rc = dyn_aio_offload(n->aio, sink_job_work, sink_job_done, n);
        if (rc >= 0)
            return;
        w->cur = NULL;
        w->inflight--;
        n->submitted = 0;
        JS_ThrowInternalError(ctx, "File.writable: the I/O pool refused the request");
        sink_job_reject_finish(ctx, n, stream_take_exc(ctx));
    }
}

static void sink_job_done(void* arg)
{
    stream_sink_job_t* j = (stream_sink_job_t*)arg;
    stream_sink_t* w = j->w;
    JSContext* ctx = j->ctx;
    JSRuntime* rt = j->rt;

    if (j->dead) {
        if (w) {
            if (w->cur == j)
                w->cur = NULL;
            if (w->inflight > 0)
                w->inflight--;
            if (w->inflight == 0 && w->want_close)
                sink_free_native(w);
        }
        j->w = NULL;
        sink_job_free(j);
        return;
    }
    if (j->opened_fd >= 0) {
        if (w->want_close)
            close(j->opened_fd);
        else
            w->fd = j->opened_fd;
        j->opened_fd = -1;
    }
    // Reclaim the transferred write buffer to avoid repeated malloc/free on steady-state writes.
    if (!w->want_close && !w->buf && j->buf1 && j->buf1_cap == w->cap) {
        w->buf = j->buf1;
        j->buf1 = NULL;
    }
    if (w->cur == j)
        w->cur = NULL;
    if (w->inflight > 0)
        w->inflight--;

    // Pin this_val across sink_pump_queue so finalization cannot free w before the queue finishes.
    JSValue self_pin = j->self;
    j->self = JS_UNDEFINED;
    if (j->err) {
        w->sticky_errno = j->err;
        stream_errno_throw(ctx, j->err, j->op_name ? j->op_name : "write", w->path);
        sink_job_reject_finish(ctx, j, stream_take_exc(ctx));
    } else {
        JSValue val = j->is_flush ? JS_UNDEFINED : JS_NewInt64(ctx, (int64_t)j->user_len);
        JSValue r;
        w->total += j->user_len;
        r = JS_Call(ctx, j->resolve, JS_UNDEFINED, 1, (JSValueConst*)&val);
        if (JS_IsException(r))
            stream_drop_exc(ctx);
        JS_FreeValue(ctx, r);
        JS_FreeValue(ctx, val);
        JS_FreeValue(ctx, j->resolve);
        JS_FreeValue(ctx, j->reject);
        j->resolve = JS_UNDEFINED;
        j->reject = JS_UNDEFINED;
        if (j->held) {
            j->held = 0;
            dyn_net_reactor_release_rt(rt);
        }
        j->w = NULL;
        sink_job_free(j);
    }
    sink_pump_queue(ctx, w);
    JS_FreeValue(ctx, self_pin);
}

static void sink_job_link(stream_sink_job_t* j, stream_sink_t* w)
{
    j->held = 1;
    j->linked = 1;
    j->next = sink_jobs;
    if (sink_jobs)
        sink_jobs->prev = j;
    sink_jobs = j;
    j->w = w;
}

static void sink_job_submit(JSContext* ctx, stream_sink_t* w, stream_sink_job_t* j)
{
    if (w->cur || w->qhead) {
        if (w->qtail)
            w->qtail->qnext = j;
        else
            w->qhead = j;
        w->qtail = j;
        return;
    }
    if (w->len > 0 && w->buf) {
        j->buf1 = w->buf;
        j->buf1_len = w->len;
        j->buf1_cap = w->cap;
        w->buf = NULL;
        w->len = 0;
    }
    j->fd = w->fd;
    j->submitted = 1;
    w->cur = j;
    w->inflight++;
    if (dyn_aio_offload(j->aio, sink_job_work, sink_job_done, j) < 0) {
        w->cur = NULL;
        w->inflight--;
        j->submitted = 0;
        if (j->buf1) {
            w->buf = j->buf1;
            w->len = (unsigned)j->buf1_len;
            j->buf1 = NULL;
            j->buf1_len = 0;
        }
        JS_ThrowInternalError(ctx, "File.writable: the I/O pool refused the request");
        sink_job_reject_finish(ctx, j, stream_take_exc(ctx));
    }
}

static JSValue sink_enqueue(JSContext* ctx, JSValueConst self_val, stream_sink_t* w, const uint8_t* data, size_t len, int is_flush)
{
    stream_sink_job_t* j;
    JSValue funcs[2], promise;

    j = (stream_sink_job_t*)calloc(1, sizeof(*j));
    if (!j)
        return JS_ThrowOutOfMemory(ctx);
    if (len > 0) {
        j->buf2 = (uint8_t*)malloc(len);
        if (!j->buf2) {
            free(j);
            return JS_ThrowOutOfMemory(ctx);
        }
        memcpy(j->buf2, data, len);
        j->buf2_len = len;
    }
    j->resolve = JS_UNDEFINED;
    j->reject = JS_UNDEFINED;
    j->self = JS_UNDEFINED;
    j->fd = -1;
    j->opened_fd = -1;
    j->append = w->append;
    j->is_flush = is_flush;
    j->user_len = is_flush ? 0 : len;
    j->path = w->path;
    j->op_name = is_flush ? "flush" : "write";

    promise = JS_NewPromiseCapability(ctx, funcs);
    if (JS_IsException(promise)) {
        sink_job_free(j);
        return promise;
    }
    j->ctx = ctx;
    j->rt = JS_GetRuntime(ctx);
    j->resolve = funcs[0];
    j->reject = funcs[1];
    j->self = JS_DupValue(ctx, self_val);
    j->aio = dyn_net_reactor_acquire(ctx);
    if (!j->aio) {
        dyn_net_throw_no_reactor(ctx, "File.writable");
        if (JS_HasUncatchableException(ctx)) {
            JS_FreeValue(ctx, j->resolve);
            JS_FreeValue(ctx, j->reject);
            JS_FreeValue(ctx, j->self);
            JS_FreeValue(ctx, promise);
            sink_job_free(j);
            return JS_EXCEPTION;
        }
        sink_job_reject_finish(ctx, j, JS_GetException(ctx));
        return stream_ret(ctx, promise);
    }
    if (sink_rt_arm(j->rt) < 0 || dyn_net_on_reactor_free(sink_reap) != 0) {
        dyn_net_reactor_release_rt(j->rt);
        JS_FreeValue(ctx, j->resolve);
        JS_FreeValue(ctx, j->reject);
        JS_FreeValue(ctx, j->self);
        JS_FreeValue(ctx, promise);
        sink_job_free(j);
        return JS_ThrowOutOfMemory(ctx);
    }
    sink_job_link(j, w);
    sink_job_submit(ctx, w, j);
    return stream_ret(ctx, promise);
}

JSValue stream_sink_write(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    stream_sink_t* w;
    const uint8_t* data;
    size_t len = 0;

    if (argc < 1)
        return JS_ThrowTypeError(ctx,
            "ByteSink.write: buf must be a byte view (Uint8Array or similar)");
    data = stream_view_bytes(ctx, argv[0], &len, 1);
    if (!data)
        return JS_EXCEPTION;
    w = (stream_sink_t*)dyn_res_native(ctx, this_val, stream_sink_class_id);
    if (!w)
        return JS_EXCEPTION;
    if (w->sticky_errno)
        return stream_promise_rejected(ctx,
            stream_errno_throw(ctx, w->sticky_errno, "write", w->path));
    if (len == 0)
        return stream_promise_resolved(ctx, JS_NewInt64(ctx, 0));
    if (w->fd < 0 && !w->cur && !w->qhead && stream_piped_reads(w->path)) {
        JS_ThrowTypeError(ctx, "File.writable(\"%s\"): a pipe is still reading this file", w->path);
        return stream_promise_rejected(ctx, JS_EXCEPTION);
    }
    // Buffer small writes in memory when already open and idle; offload once full or unopened.
    if (w->fd >= 0 && !w->cur && !w->qhead && len < w->cap) {
        if (!w->buf) {
            w->buf = (unsigned char*)malloc(w->cap);
            if (!w->buf)
                return JS_ThrowOutOfMemory(ctx);
        }
        if (len < (size_t)(w->cap - w->len)) {
            memcpy(w->buf + w->len, data, len);
            w->len += (unsigned)len;
            w->total += len;
            return stream_promise_resolved(ctx, JS_NewInt64(ctx, (int64_t)len));
        }
    }
    return sink_enqueue(ctx, this_val, w, data, len, 0);
}

int stream_sink_direct(JSContext* ctx, JSValueConst sink, JSValueConst write_fn, const uint8_t* p, size_t n)
{
    stream_sink_t* w;
    if (JS_GetClassID(sink) != stream_sink_class_id || !JS_IsCFunctionOf(write_fn, stream_sink_write))
        return 0;
    w = (stream_sink_t*)dyn_res_native(ctx, sink, stream_sink_class_id);
    if (!w)
        return -1;
    if (w->sticky_errno) {
        stream_errno_throw(ctx, w->sticky_errno, "write", w->path);
        return -1;
    }
    if (n == 0)
        return 1;
    if (w->fd < 0 || w->cur || w->qhead)
        return 0;
    if (!w->buf) {
        if (n >= w->cap)
            return 0;
        w->buf = (unsigned char*)malloc(w->cap);
        if (!w->buf) {
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
    }
    if (n >= (size_t)(w->cap - w->len))
        return 0;
    memcpy(w->buf + w->len, p, n);
    w->len += (unsigned)n;
    w->total += n;
    return 1;
}

JSValue stream_sink_flush(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    stream_sink_t* w;
    (void)argc;
    (void)argv;

    w = (stream_sink_t*)dyn_res_native(ctx, this_val, stream_sink_class_id);
    if (!w)
        return JS_EXCEPTION;
    if (w->sticky_errno)
        return stream_promise_rejected(ctx,
            stream_errno_throw(ctx, w->sticky_errno, "flush", w->path));
    if (w->fd < 0 && !w->cur && !w->qhead && stream_piped_reads(w->path)) {
        JS_ThrowTypeError(ctx, "File.writable(\"%s\"): a pipe is still reading this file", w->path);
        return stream_promise_rejected(ctx, JS_EXCEPTION);
    }
    if (w->fd >= 0 && !w->cur && !w->qhead && w->len == 0)
        return stream_promise_resolved(ctx, JS_UNDEFINED);
    return sink_enqueue(ctx, this_val, w, NULL, 0, 1);
}

#endif
