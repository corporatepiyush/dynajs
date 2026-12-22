#include "libc-wsn.h"
#include "dyna-aio.h"
#include "dyna-io.h"
#include "libc-internal.h"

#include <sys/stat.h>

#if defined(CONFIG_NATIVE_MODULES)

struct stream_src_job_s {
    stream_source_t* s;
    JSContext* ctx;
    JSRuntime* rt;
    dyn_aio_t* aio;
    JSValue resolve;
    JSValue reject;
    JSValue view;
    // self: pins the ByteSource JS object until completion, rejection, or shutdown sweep
    JSValue self;
    uint8_t* buf;
    size_t len;
    size_t got;
    const char* path;
    const char* op_name;
    int fd;
    int opened_fd;
    int err;
    int held;
    int linked;
    int submitted;
    int dead;
    dev_t dev;
    ino_t ino;
    struct stream_src_job_s* qnext;
    struct stream_src_job_s* prev;
    struct stream_src_job_s* next;
};

typedef struct stream_src_rt {
    struct stream_src_rt* next;
    JSRuntime* rt;
} stream_src_rt_t;

static _Thread_local stream_source_t* stream_piped;
static _Thread_local stream_src_job_t* src_jobs;
static _Thread_local stream_src_rt_t* src_rts;

static int stream_reads_file(const stream_source_t* s, const struct stat* to)
{
    struct stat st;
    dev_t dev = s->dev;
    ino_t ino = s->ino;
    if (s->fd < 0) {
        if (stat(s->path, &st))
            return 0;
        dev = st.st_dev;
        ino = st.st_ino;
    }
    return dev == to->st_dev && ino == to->st_ino && !S_ISCHR(to->st_mode) && !S_ISSOCK(to->st_mode);
}

int stream_piped_reads(const char* path)
{
    struct stat to;
    const stream_source_t* s;
    if (!stream_piped || stat(path, &to))
        return 0;
    for (s = stream_piped; s; s = s->next)
        if (stream_reads_file(s, &to))
            return 1;
    return 0;
}

int stream_pipe_guard(JSContext* ctx, JSValueConst src, JSValueConst dst)
{
    DynResource* rs = (DynResource*)JS_GetOpaque(src, stream_source_class_id);
    DynResource* rw = (DynResource*)JS_GetOpaque(dst, stream_sink_class_id);
    stream_source_t* s;
    struct stat to;
    if (!rs || rs->closed)
        return 0;
    s = (stream_source_t*)rs->native;
    if (rw && !rw->closed) {
        stream_sink_t* w = (stream_sink_t*)rw->native;
        if (!(w->fd >= 0 ? fstat(w->fd, &to) : stat(w->path, &to)) && stream_reads_file(s, &to)) {
            JS_ThrowTypeError(ctx, "pipeTo: the source and destination are the same file");
            return -1;
        }
    }
    if (!s->link) {
        s->next = stream_piped;
        if (stream_piped)
            stream_piped->link = &s->next;
        s->link = &stream_piped;
        stream_piped = s;
    }
    return 0;
}

int stream_source_open(stream_source_t* s, uint8_t* dst, size_t room, size_t* got)
{
    struct stat st;
    ssize_t n = 0;
    int fd, fl, e;

    *got = 0;
    fd = open(s->path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0)
        return -1;
    if (fstat(fd, &st) < 0)
        goto fail;
    s->dev = st.st_dev;
    s->ino = st.st_ino;
    if (dyn_io_fifo_named(fd, &st)) {
        do
            n = read(fd, dst, room);
        while (n < 0 && errno == EINTR);
        if (n == 0)
            errno = ENXIO;
        if (n == 0 || (n < 0 && errno != EAGAIN))
            goto fail;
    }
    fl = fcntl(fd, F_GETFL);
    if (fl < 0 || fcntl(fd, F_SETFL, fl & ~O_NONBLOCK) < 0)
        goto fail;
    s->fd = fd;
    if (n > 0)
        *got = (size_t)n;
    return 0;
fail:
    e = errno;
    close(fd);
    errno = e;
    return -1;
}

// Frees s and closes s->fd only after all in-flight worker ops complete (prevents FD-reuse ABA).
static void src_free_native(stream_source_t* s)
{
    if (s->fd >= 0) {
        close(s->fd);
        s->fd = -1;
    }
    free(s->path);
    free(s);
}

void stream_source_dispose(void* native)
{
    stream_source_t* s = (stream_source_t*)native;
    if (s->link) {
        *s->link = s->next;
        if (s->next)
            s->next->link = s->link;
        s->link = NULL;
        s->next = NULL;
    }
    s->want_close = 1;
    if (s->inflight == 0)
        src_free_native(s);
}

static void src_job_free(stream_src_job_t* j)
{
    if (j->linked) {
        if (j->prev)
            j->prev->next = j->next;
        else
            src_jobs = j->next;
        if (j->next)
            j->next->prev = j->prev;
        j->linked = 0;
    }
    if (j->opened_fd >= 0) {
        close(j->opened_fd);
        j->opened_fd = -1;
    }
    free(j->buf);
    free(j);
}

// Runs after dyn_aio_free joins all worker threads so deferred fds and jobs can be freed safely.
static void src_reap(void)
{
    while (src_jobs) {
        stream_src_job_t* j = src_jobs;
        stream_source_t* s = j->s;
        src_jobs = j->next;
        if (src_jobs)
            src_jobs->prev = NULL;
        j->prev = NULL;
        j->next = NULL;
        j->linked = 0;
        j->s = NULL;
        if (s) {
            if (s->cur == j)
                s->cur = NULL;
            if (j->submitted && s->inflight > 0)
                s->inflight--;
            if (s->inflight == 0 && s->want_close)
                src_free_native(s);
        }
        src_job_free(j);
    }
}

static void src_rt_sweep(JSContext* ctx, JSRuntime* rt, void* opaque)
{
    stream_src_rt_t *h = (stream_src_rt_t*)opaque, **pp;
    stream_src_job_t *j, *next;
    (void)ctx;

    for (j = src_jobs; j; j = next) {
        next = j->next;
        if (j->rt != rt)
            continue;
        if (!j->dead) {
            JSValue self = j->self;
            JS_FreeValueRT(rt, j->resolve);
            JS_FreeValueRT(rt, j->reject);
            JS_FreeValueRT(rt, j->view);
            j->resolve = JS_UNDEFINED;
            j->reject = JS_UNDEFINED;
            j->view = JS_UNDEFINED;
            j->self = JS_UNDEFINED;
            j->dead = 1;
            j->ctx = NULL;
            if (j->held) {
                j->held = 0;
                dyn_net_reactor_release_rt(rt);
            }
            if (!j->submitted && j->s) {
                j->s->qhead = NULL;
                j->s->qtail = NULL;
                j->s = NULL;
            }
            JS_FreeValueRT(rt, self);
        }
        if (!j->submitted) {
            if (j->s) {
                j->s->qhead = NULL;
                j->s->qtail = NULL;
                j->s = NULL;
            }
            src_job_free(j);
        }
    }
    for (pp = &src_rts; *pp; pp = &(*pp)->next)
        if (*pp == h) {
            *pp = h->next;
            break;
        }
    free(h);
    dyn_net_reactor_weak_drop(rt);
}

static int src_rt_arm(JSRuntime* rt)
{
    stream_src_rt_t* h;
    for (h = src_rts; h; h = h->next)
        if (h->rt == rt)
            return 0;
    h = (stream_src_rt_t*)malloc(sizeof(*h));
    if (!h)
        return -1;
    h->rt = rt;
    if (JS_AddShutdownSweep(rt, src_rt_sweep, h) < 0) {
        free(h);
        return -1;
    }
    h->next = src_rts;
    src_rts = h;
    dyn_net_reactor_weak_hold();
    return 0;
}

static void src_job_reject_finish(JSContext* ctx, stream_src_job_t* j, JSValue err)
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
    JS_FreeValue(ctx, j->view);
    JS_FreeValue(ctx, j->self);
    j->resolve = JS_UNDEFINED;
    j->reject = JS_UNDEFINED;
    j->view = JS_UNDEFINED;
    j->self = JS_UNDEFINED;
    if (j->held) {
        j->held = 0;
        dyn_net_reactor_release_rt(rt);
    }
    j->s = NULL;
    src_job_free(j);
}

static void src_job_work(void* arg)
{
    stream_src_job_t* j = (stream_src_job_t*)arg;
    int fd = j->fd;
    ssize_t r;

    if (fd < 0) {
        struct stat st;
        ssize_t n = 0;
        int fl, e;
        fd = open(j->path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
        if (fd < 0) {
            j->err = errno;
            j->op_name = "File.readable";
            return;
        }
        if (fstat(fd, &st) < 0) {
            e = errno;
            close(fd);
            j->err = e;
            j->op_name = "File.readable";
            return;
        }
        j->dev = st.st_dev;
        j->ino = st.st_ino;
        if (dyn_io_fifo_named(fd, &st)) {
            do
                n = read(fd, j->buf, j->len);
            while (n < 0 && errno == EINTR);
            if (n == 0)
                errno = ENXIO;
            if (n == 0 || (n < 0 && errno != EAGAIN)) {
                e = errno;
                close(fd);
                j->err = e;
                j->op_name = "File.readable";
                return;
            }
        }
        fl = fcntl(fd, F_GETFL);
        if (fl < 0 || fcntl(fd, F_SETFL, fl & ~O_NONBLOCK) < 0) {
            e = errno;
            close(fd);
            j->err = e;
            j->op_name = "File.readable";
            return;
        }
        j->opened_fd = fd;
        if (n > 0) {
            j->got = (size_t)n;
            return;
        }
    }
    for (;;) {
        r = read(fd, j->buf, j->len);
        if (r < 0) {
            if (errno == EINTR)
                continue;
            j->err = errno;
            j->op_name = "read";
            return;
        }
        j->got = (size_t)r;
        return;
    }
}

static uint8_t* src_peek_view_bytes(JSContext* ctx, JSValueConst v, size_t* plen)
{
    size_t n = 0;
    *plen = 0;
    if (JS_GetBufferKind(v) == JS_BUFFER_KIND_BUFFER) {
        uint8_t* p = JS_PeekArrayBuffer(v, &n);
        if (!p) {
            JS_ThrowTypeError(ctx, "ArrayBuffer is detached");
            return NULL;
        }
        *plen = n;
        return p;
    }
    {
        size_t off, len, bpe, ab_size = 0;
        JSValue ab = JS_GetArrayBufferView(ctx, v, &off, &len, &bpe);
        uint8_t* base;
        if (JS_IsException(ab))
            return NULL;
        base = JS_PeekArrayBuffer(ab, &ab_size);
        JS_FreeValue(ctx, ab);
        if (!base) {
            JS_ThrowTypeError(ctx, "ArrayBuffer is detached");
            return NULL;
        }
        if (off > ab_size || len > ab_size - off) {
            JS_ThrowRangeError(ctx, "typed array out of bounds");
            return NULL;
        }
        *plen = len;
        return base + off;
    }
}

static void src_job_done(void* arg);

static void src_pump_queue(JSContext* ctx, stream_source_t* s)
{
    if (s->want_close) {
        while (s->qhead) {
            stream_src_job_t* n = s->qhead;
            s->qhead = n->qnext;
            if (!s->qhead)
                s->qtail = NULL;
            n->qnext = NULL;
            stream_errno_throw(ctx, EBADF, "read", s->path);
            src_job_reject_finish(ctx, n, stream_take_exc(ctx));
        }
        if (s->inflight == 0)
            src_free_native(s);
        return;
    }
    while (!s->cur && s->qhead) {
        stream_src_job_t* n = s->qhead;
        int rc;
        s->qhead = n->qnext;
        if (!s->qhead)
            s->qtail = NULL;
        n->qnext = NULL;
        n->fd = s->fd;
        n->submitted = 1;
        s->cur = n;
        s->inflight++;
        rc = dyn_aio_offload(n->aio, src_job_work, src_job_done, n);
        if (rc >= 0)
            return;
        s->cur = NULL;
        s->inflight--;
        n->submitted = 0;
        JS_ThrowInternalError(ctx, "File.readable: the I/O pool refused the request");
        src_job_reject_finish(ctx, n, stream_take_exc(ctx));
    }
}

static void src_job_done(void* arg)
{
    stream_src_job_t* j = (stream_src_job_t*)arg;
    stream_source_t* s = j->s;
    JSContext* ctx = j->ctx;
    JSRuntime* rt = j->rt;

    if (j->dead) {
        if (s) {
            if (s->cur == j)
                s->cur = NULL;
            if (s->inflight > 0)
                s->inflight--;
            if (s->inflight == 0 && s->want_close)
                src_free_native(s);
        }
        j->s = NULL;
        src_job_free(j);
        return;
    }
    if (j->opened_fd >= 0) {
        if (s->want_close) {
            close(j->opened_fd);
        } else {
            s->fd = j->opened_fd;
            s->dev = j->dev;
            s->ino = j->ino;
        }
        j->opened_fd = -1;
    }
    if (s->cur == j)
        s->cur = NULL;
    if (s->inflight > 0)
        s->inflight--;

    // Pin this_val across src_pump_queue so finalization cannot free s before the queue finishes.
    JSValue self_pin = j->self;
    j->self = JS_UNDEFINED;
    if (j->err) {
        stream_errno_throw(ctx, j->err, j->op_name ? j->op_name : "read", s->path);
        src_job_reject_finish(ctx, j, stream_take_exc(ctx));
    } else {
        size_t cur_len = 0;
        uint8_t* base = src_peek_view_bytes(ctx, j->view, &cur_len);
        if (!base) {
            src_job_reject_finish(ctx, j, stream_take_exc(ctx));
        } else {
            size_t n = j->got <= cur_len ? j->got : cur_len;
            JSValue nv, r;
            if (n)
                memcpy(base, j->buf, n);
            s->off += n;
            nv = JS_NewInt64(ctx, (int64_t)n);
            r = JS_Call(ctx, j->resolve, JS_UNDEFINED, 1, (JSValueConst*)&nv);
            if (JS_IsException(r))
                stream_drop_exc(ctx);
            JS_FreeValue(ctx, r);
            JS_FreeValue(ctx, nv);
            JS_FreeValue(ctx, j->resolve);
            JS_FreeValue(ctx, j->reject);
            JS_FreeValue(ctx, j->view);
            j->resolve = JS_UNDEFINED;
            j->reject = JS_UNDEFINED;
            j->view = JS_UNDEFINED;
            if (j->held) {
                j->held = 0;
                dyn_net_reactor_release_rt(rt);
            }
            j->s = NULL;
            src_job_free(j);
        }
    }
    src_pump_queue(ctx, s);
    JS_FreeValue(ctx, self_pin);
}

JSValue stream_source_read(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    stream_source_t* s;
    stream_src_job_t* j;
    JSValue funcs[2], promise;
    size_t len = 0;

    if (argc < 1)
        return JS_ThrowTypeError(ctx,
            "ByteSource.read: buf must be a byte-wide view (Uint8Array)");
    if (!stream_view_bytes(ctx, argv[0], &len, 1))
        return JS_EXCEPTION;
    s = (stream_source_t*)dyn_res_native(ctx, this_val,
        stream_source_class_id);
    if (!s)
        return JS_EXCEPTION;

    if (len == 0)
        return stream_promise_resolved(ctx, JS_NewInt32(ctx, 0));

    j = (stream_src_job_t*)calloc(1, sizeof(*j));
    if (!j)
        return JS_ThrowOutOfMemory(ctx);
    j->buf = (uint8_t*)malloc(len);
    if (!j->buf) {
        free(j);
        return JS_ThrowOutOfMemory(ctx);
    }
    j->resolve = JS_UNDEFINED;
    j->reject = JS_UNDEFINED;
    j->view = JS_UNDEFINED;
    j->self = JS_UNDEFINED;
    j->fd = -1;
    j->opened_fd = -1;
    j->len = len;
    j->path = s->path;
    j->op_name = "read";

    promise = JS_NewPromiseCapability(ctx, funcs);
    if (JS_IsException(promise)) {
        src_job_free(j);
        return promise;
    }
    j->ctx = ctx;
    j->rt = JS_GetRuntime(ctx);
    j->resolve = funcs[0];
    j->reject = funcs[1];
    j->view = JS_DupValue(ctx, argv[0]);
    j->self = JS_DupValue(ctx, this_val);
    j->aio = dyn_net_reactor_acquire(ctx);
    if (!j->aio) {
        dyn_net_throw_no_reactor(ctx, "File.readable");
        if (JS_HasUncatchableException(ctx)) {
            JS_FreeValue(ctx, j->resolve);
            JS_FreeValue(ctx, j->reject);
            JS_FreeValue(ctx, j->view);
            JS_FreeValue(ctx, j->self);
            JS_FreeValue(ctx, promise);
            src_job_free(j);
            return JS_EXCEPTION;
        }
        src_job_reject_finish(ctx, j, JS_GetException(ctx));
        return stream_ret(ctx, promise);
    }
    if (src_rt_arm(j->rt) < 0 || dyn_net_on_reactor_free(src_reap) != 0) {
        dyn_net_reactor_release_rt(j->rt);
        JS_FreeValue(ctx, j->resolve);
        JS_FreeValue(ctx, j->reject);
        JS_FreeValue(ctx, j->view);
        JS_FreeValue(ctx, j->self);
        JS_FreeValue(ctx, promise);
        src_job_free(j);
        return JS_ThrowOutOfMemory(ctx);
    }
    j->held = 1;
    j->linked = 1;
    j->next = src_jobs;
    if (src_jobs)
        src_jobs->prev = j;
    src_jobs = j;
    j->s = s;

    if (s->cur || s->qhead) {
        if (s->qtail)
            s->qtail->qnext = j;
        else
            s->qhead = j;
        s->qtail = j;
        return promise;
    }
    j->fd = s->fd;
    j->submitted = 1;
    s->cur = j;
    s->inflight++;
    if (dyn_aio_offload(j->aio, src_job_work, src_job_done, j) < 0) {
        s->cur = NULL;
        s->inflight--;
        j->submitted = 0;
        JS_ThrowInternalError(ctx, "File.readable: the I/O pool refused the request");
        src_job_reject_finish(ctx, j, stream_take_exc(ctx));
        return stream_ret(ctx, promise);
    }
    return promise;
}

#endif
