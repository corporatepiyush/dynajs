#include "ftp-cli.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_FTP)
#include <math.h>
#include <pthread.h>

#define FCM_QUEUE_MAX 1024
#define FCM_STR_MAX 1024u

enum { M_CONNECT, M_LIST, M_STAT, M_SIZE, M_PWD, M_CD, M_MKDIR, M_RMDIR, M_REMOVE, M_RENAME, M_DOWNLOAD, M_DOWNLOAD_FILE, M_UPLOAD, M_UPLOAD_FILE, M_QUIT };

static JSClassID fcm_class_id;

typedef struct fcm fcm_t;

// One call: owned by the queue, then by the running job; freed by job_free, or parked as a zombie by the sweep
typedef struct fcm_job {
    struct fcm_job* next;
    // m: the job holds one reference on it until freed; unused once dead
    fcm_t* m;
    JSContext* ctx;
    // self, resolve, reject: owned, freed by job_free or the shutdown sweep
    JSValue self, resolve, reject;
    int kind, dead;
    fc_op_t op;
} fcm_job_t;

struct fcm {
    // refs: 1 JS object (fcm_dispose) + 1 per job + 1 while fcm_start runs
    int refs, nq, running;
    fcm_job_t *head, *tail, *active;
    pthread_mutex_t mu;
    pthread_cond_t cv;
    JSRuntime* rt;
    fc_t fc;
};

// zombies: jobs whose runtime died while running; freed by their completion or when the reactor is freed
static _Thread_local fcm_job_t* zombies;

static void fcm_unref(fcm_t* m)
{
    if (--m->refs)
        return;
    fc_free(&m->fc);
    pthread_cond_destroy(&m->cv);
    pthread_mutex_destroy(&m->mu);
    free(m);
}

static void job_free(JSRuntime* rt, fcm_job_t* j)
{
    JSValue self = j->self;
    fc_op_free(&j->op);
    JS_FreeValueRT(rt, j->resolve);
    JS_FreeValueRT(rt, j->reject);
    fcm_unref(j->m);
    free(j);
    JS_FreeValueRT(rt, self);
}

static void reap_zombies(void)
{
    while (zombies) {
        fcm_job_t* j = zombies;
        zombies = j->next;
        free(j);
    }
}

static JSValue fcm_error(JSContext* ctx, int kind, const char* msg, int reply)
{
    static const char* const codes[] = { "", "FTP_REPLY", "FTP_AUTH", "FTP_CONNECTION", "FTP_TLS", "FTP_TIMEOUT", "FTP_PROTOCOL", "FTP_CLOSED", "FTP_LIMIT", "FTP_LOCAL", "FTP_STATE" };
    JSValue e;
    if (kind == FC_E_NOMEM)
        return JS_ThrowOutOfMemory(ctx);
    e = JS_NewError(ctx);
    if (JS_IsException(e))
        return e;
    if (JS_DefinePropertyValueStr(ctx, e, "message", JS_NewString(ctx, msg), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, e, "code", JS_NewString(ctx, codes[kind]), JS_PROP_C_W_E) < 0
        || (reply && JS_DefinePropertyValueStr(ctx, e, "replyCode", JS_NewInt32(ctx, reply), JS_PROP_C_W_E) < 0)) {
        JS_FreeValue(ctx, e);
        return JS_EXCEPTION;
    }
    return e;
}

static void settle(JSContext* ctx, fcm_job_t* j, JSValue v, int reject)
{
    JSValue r;
    if (JS_IsException(v)) {
        if (JS_HasUncatchableException(ctx)) {
            dyn_exc_forward(ctx);
            return;
        }
        v = JS_GetException(ctx);
        reject = 1;
    }
    r = JS_Call(ctx, reject ? j->reject : j->resolve, JS_UNDEFINED, 1, (JSValueConst*)&v);
    if (JS_IsException(r))
        dyn_exc_drop(ctx);
    else
        JS_FreeValue(ctx, r);
    JS_FreeValue(ctx, v);
}

static int put(JSContext* ctx, JSValueConst o, const char* k, JSValue v)
{
    if (JS_IsException(v))
        return -1;
    return JS_DefinePropertyValueStr(ctx, o, k, v, JS_PROP_C_W_E) < 0 ? -1 : 0;
}

static JSValue entry_obj(JSContext* ctx, const ftpk_mlsx_t* e)
{
    static const char* const types[] = { "other", "file", "dir", "dir", "dir", "link", "other" };
    JSValue o = JS_NewObject(ctx);
    if (JS_IsException(o))
        return o;
    if (put(ctx, o, "name", dyn_utf8_lossy_string(ctx, e->name, e->namen))
        || ((e->have & FTPK_F_TYPE) && put(ctx, o, "type", JS_NewString(ctx, types[e->type < countof(types) ? e->type : 0])))
        || ((e->have & FTPK_F_SIZE) && put(ctx, o, "size", JS_NewFloat64(ctx, (double)e->size)))
        || ((e->have & FTPK_F_MODIFY) && put(ctx, o, "modified", JS_NewFloat64(ctx, (double)e->mtime * 1000.0)))
        || ((e->have & FTPK_F_MODE) && put(ctx, o, "mode", JS_NewInt32(ctx, (int32_t)e->mode)))
        || ((e->have & FTPK_F_PERM) && put(ctx, o, "perm", dyn_utf8_lossy_string(ctx, e->perm, e->permn)))) {
        JS_FreeValue(ctx, o);
        return JS_EXCEPTION;
    }
    return o;
}

static JSValue take_bytes(JSContext* ctx, fc_op_t* op)
{
    JSValue ab, args[3], v;
    if (op->out && op->outn) {
        uint8_t* q = (uint8_t*)realloc(op->out, op->outn);
        if (q)
            op->out = q;
        ab = dyn_nat_ab_take(ctx, op->out, op->outn);
        op->out = NULL;
    } else
        ab = JS_NewArrayBufferCopy(ctx, (const uint8_t*)"", 0);
    if (JS_IsException(ab))
        return ab;
    args[0] = ab;
    args[1] = JS_NewInt32(ctx, 0);
    args[2] = JS_NewFloat64(ctx, (double)op->outn);
    v = JS_NewTypedArray(ctx, 3, args, JS_TYPED_ARRAY_UINT8);
    JS_FreeValue(ctx, ab);
    return v;
}

static JSValue job_result(JSContext* ctx, fcm_job_t* j)
{
    fc_op_t* op = &j->op;
    JSValue a;
    size_t i;
    switch (j->kind) {
    case M_LIST:
        a = JS_NewArray(ctx);
        for (i = 0; !JS_IsException(a) && i < op->nent; i++) {
            JSValue o = entry_obj(ctx, &op->ent[i]);
            if (JS_IsException(o) || JS_DefinePropertyValueUint32(ctx, a, (uint32_t)i, o, JS_PROP_C_W_E) < 0) {
                JS_FreeValue(ctx, a);
                return JS_EXCEPTION;
            }
        }
        return a;
    case M_STAT:
        return entry_obj(ctx, &op->ent[0]);
    case M_PWD:
        return dyn_utf8_lossy_string(ctx, op->out ? op->out : (const uint8_t*)"", op->outn);
    case M_DOWNLOAD:
        return take_bytes(ctx, op);
    case M_SIZE:
    case M_DOWNLOAD_FILE:
    case M_UPLOAD:
    case M_UPLOAD_FILE:
        return JS_NewFloat64(ctx, (double)op->num);
    default:
        return JS_UNDEFINED;
    }
}

static void fcm_work(void* arg)
{
    fcm_job_t* j = (fcm_job_t*)arg;
    fcm_t* m = j->m;
    fc_run(&m->fc, &j->op);
    pthread_mutex_lock(&m->mu);
    m->running = 0;
    pthread_cond_signal(&m->cv);
    pthread_mutex_unlock(&m->mu);
}

static void fcm_start(fcm_t* m);
static void fcm_sweep(JSContext* ctx, JSRuntime* rt, void* opaque);

static void fcm_done(void* arg)
{
    fcm_job_t* j = (fcm_job_t*)arg;
    fcm_t* m;
    JSContext* ctx;
    JSRuntime* rt;
    JSValue v;
    int reject;
    if (j->dead) {
        fcm_job_t** pp = &zombies;
        while (*pp && *pp != j)
            pp = &(*pp)->next;
        if (*pp)
            *pp = j->next;
        free(j);
        return;
    }
    m = j->m;
    ctx = j->ctx;
    rt = m->rt;
    JS_RemoveShutdownSweep(rt, fcm_sweep, j);
    m->active = NULL;
    reject = j->op.err.kind != 0;
    v = reject ? fcm_error(ctx, j->op.err.kind, j->op.err.msg, j->op.err.reply) : job_result(ctx, j);
    // take a failure off the context before fcm_start runs anything else on it
    if (JS_IsException(v) && !JS_HasUncatchableException(ctx)) {
        v = JS_GetException(ctx);
        reject = 1;
    }
    fcm_start(m);
    settle(ctx, j, v, reject);
    job_free(rt, j);
    dyn_net_reactor_release_rt(rt);
}

static void fcm_start(fcm_t* m)
{
    m->refs++;
    while (!m->active && m->head) {
        fcm_job_t* j = m->head;
        dyn_aio_t* aio;
        m->head = j->next;
        if (!m->head)
            m->tail = NULL;
        m->nq--;
        aio = dyn_net_reactor_acquire(j->ctx);
        if (aio && JS_AddShutdownSweep(m->rt, fcm_sweep, j) < 0) {
            dyn_net_reactor_release_rt(m->rt);
            aio = NULL;
        }
        if (!aio) {
            settle(j->ctx, j, fcm_error(j->ctx, FC_E_STATE, "the I/O reactor could not be created", 0), 1);
            job_free(m->rt, j);
            continue;
        }
        m->active = j;
        m->running = 1;
        dyn_aio_offload(aio, fcm_work, fcm_done, j);
        break;
    }
    fcm_unref(m);
}

static void fcm_sweep(JSContext* ctx, JSRuntime* rt, void* opaque)
{
    fcm_job_t* j = (fcm_job_t*)opaque;
    fcm_t* m = j->m;
    fcm_job_t* q;
    JSValue self = j->self;
    (void)ctx;
    fc_cancel(&m->fc);
    pthread_mutex_lock(&m->mu);
    while (m->running)
        pthread_cond_wait(&m->cv, &m->mu);
    pthread_mutex_unlock(&m->mu);
    m->refs++;
    m->active = NULL;
    q = m->head;
    m->head = m->tail = NULL;
    m->nq = 0;
    while (q) {
        fcm_job_t* n = q->next;
        job_free(rt, q);
        q = n;
    }
    fc_op_free(&j->op);
    JS_FreeValueRT(rt, j->resolve);
    JS_FreeValueRT(rt, j->reject);
    j->dead = 1;
    j->next = zombies;
    zombies = j;
    (void)dyn_net_on_reactor_free(reap_zombies);
    m->refs--;
    fcm_unref(m);
    dyn_net_reactor_release_rt(rt);
    JS_FreeValueRT(rt, self);
}

static void fcm_dispose(void* native)
{
    fcm_t* m = (fcm_t*)native;
    fcm_job_t* q = m->head;
    m->head = m->tail = NULL;
    m->nq = 0;
    fc_cancel(&m->fc);
    while (q) {
        fcm_job_t* n = q->next;
        settle(q->ctx, q, fcm_error(q->ctx, FC_E_CLOSED, "the client was closed", 0), 1);
        job_free(m->rt, q);
        q = n;
    }
    if (!m->active)
        fc_close(&m->fc);
    fcm_unref(m);
}

static char* str_value(JSContext* ctx, JSValueConst v, const char* what, size_t max, int allow_empty)
{
    size_t n = 0;
    const char* s = dyn_nat_cstring_nonul_len(ctx, &n, v, what);
    char* d = NULL;
    if (!s)
        return NULL;
    if (n > max || (!n && !allow_empty))
        JS_ThrowRangeError(ctx, "FtpClient: %s must be %d..%u bytes", what, allow_empty ? 0 : 1, (unsigned)max);
    else if (memchr(s, '\r', n) || memchr(s, '\n', n) || dyn_wtf8_has_surrogate(s, n))
        JS_ThrowTypeError(ctx, "FtpClient: %s must not contain CR, LF or a lone surrogate", what);
    else if (!(d = (char*)malloc(n + 1)))
        JS_ThrowOutOfMemory(ctx);
    else
        memcpy(d, s, n + 1);
    JS_FreeCString(ctx, s);
    return d;
}

static int opt_str(JSContext* ctx, JSValueConst o, const char* k, size_t max, int allow_empty, char** out)
{
    JSValue v = JS_GetPropertyStr(ctx, o, k);
    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v))
        return 0;
    *out = str_value(ctx, v, k, max, allow_empty);
    JS_FreeValue(ctx, v);
    return *out ? 0 : -1;
}

static int opt_uint(JSContext* ctx, JSValueConst o, const char* k, uint64_t lo, uint64_t hi, uint64_t* out)
{
    JSValue v = JS_GetPropertyStr(ctx, o, k);
    double d = 0;
    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v))
        return 0;
    if (!JS_IsNumber(v)) {
        JS_FreeValue(ctx, v);
        JS_ThrowTypeError(ctx, "FtpClient: %s must be a number", k);
        return -1;
    }
    if (JS_ToFloat64(ctx, &d, v))
        return -1;
    if (!(d >= (double)lo && d <= (double)hi) || d != floor(d)) {
        JS_ThrowRangeError(ctx, "FtpClient: %s must be an integer in %llu..%llu", k, (unsigned long long)lo, (unsigned long long)hi);
        return -1;
    }
    *out = (uint64_t)d;
    return 0;
}

static int bag(JSContext* ctx, int argc, JSValueConst* argv, int idx, const char* const* keys, int nkeys)
{
    if (argc <= idx || JS_IsUndefined(argv[idx]))
        return 0;
    if (!JS_IsObject(argv[idx])) {
        JS_ThrowTypeError(ctx, "FtpClient: options must be an object");
        return -1;
    }
    return dyn_opts_strict(ctx, argv[idx], keys, nkeys) ? -1 : 1;
}

static int data_arg(JSContext* ctx, JSValueConst v, fc_op_t* op)
{
    int k = JS_GetBufferKind(v);
    const uint8_t* p = NULL;
    size_t len = 0;
    if (k == JS_BUFFER_KIND_BUFFER) {
        p = JS_GetArrayBuffer(ctx, &len, v);
        if (!p && JS_HasException(ctx))
            return -1;
    } else if (k == JS_BUFFER_KIND_VIEW) {
        size_t off = 0, vl = 0, bpe = 0, bl = 0;
        JSValue b = JS_GetTypedArrayBuffer(ctx, v, &off, &vl, &bpe);
        const uint8_t* base;
        if (JS_IsException(b))
            return -1;
        base = JS_GetArrayBuffer(ctx, &bl, b);
        JS_FreeValue(ctx, b);
        if (!base && JS_HasException(ctx))
            return -1;
        if ((!base && vl) || off > bl || vl > bl - off) {
            JS_ThrowTypeError(ctx, "FtpClient: the view is out of bounds");
            return -1;
        }
        p = base ? base + off : NULL;
        len = vl;
    } else {
        JS_ThrowTypeError(ctx, "FtpClient: expected a Uint8Array or ArrayBuffer");
        return -1;
    }
    if (!p)
        len = 0;
    op->data = (uint8_t*)malloc(len ? len : 1);
    if (!op->data) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    if (len)
        memcpy(op->data, p, len);
    op->datan = len;
    return 0;
}

static int path_arg(JSContext* ctx, int argc, JSValueConst* argv, int idx, const char* what, char** out)
{
    *out = str_value(ctx, argc > idx ? argv[idx] : JS_UNDEFINED, what, FTPK_PATH_MAX, 0);
    return *out ? 0 : -1;
}

static int call_args(JSContext* ctx, fc_op_t* op, int magic, int argc, JSValueConst* argv)
{
    static const char* const get_keys[] = { "offset" };
    static const char* const resume_keys[] = { "resume" };
    static const char* const put_keys[] = { "offset", "append" };
    int has;
    switch (magic) {
    case M_CONNECT:
    case M_PWD:
    case M_QUIT:
        return 0;
    case M_LIST:
        if (argc < 1 || JS_IsUndefined(argv[0]))
            return 0;
        return path_arg(ctx, argc, argv, 0, "path", &op->a);
    case M_RENAME:
        return path_arg(ctx, argc, argv, 0, "from", &op->a) || path_arg(ctx, argc, argv, 1, "to", &op->b) ? -1 : 0;
    case M_DOWNLOAD:
        if (path_arg(ctx, argc, argv, 0, "path", &op->a) || (has = bag(ctx, argc, argv, 1, get_keys, 1)) < 0)
            return -1;
        return has ? opt_uint(ctx, argv[1], "offset", 0, (uint64_t)1 << 53, &op->offset) : 0;
    case M_DOWNLOAD_FILE:
    case M_UPLOAD_FILE: {
        int up = magic == M_UPLOAD_FILE;
        if (path_arg(ctx, argc, argv, 0, up ? "local" : "remote", up ? &op->b : &op->a)
            || path_arg(ctx, argc, argv, 1, up ? "remote" : "local", up ? &op->a : &op->b)
            || (has = bag(ctx, argc, argv, 2, resume_keys, 1)) < 0)
            return -1;
        return has ? dyn_opt_bool(ctx, argv[2], "resume", "FtpClient", &op->resume) < 0 ? -1 : 0 : 0;
    }
    case M_UPLOAD:
        if (path_arg(ctx, argc, argv, 0, "path", &op->a) || (has = bag(ctx, argc, argv, 2, put_keys, 2)) < 0)
            return -1;
        if (has && (opt_uint(ctx, argv[2], "offset", 0, (uint64_t)1 << 53, &op->offset) || dyn_opt_bool(ctx, argv[2], "append", "FtpClient", &op->append) < 0))
            return -1;
        if (op->append && op->offset) {
            JS_ThrowTypeError(ctx, "FtpClient: offset and append exclude each other");
            return -1;
        }
        return data_arg(ctx, argc > 1 ? argv[1] : JS_UNDEFINED, op);
    default:
        return path_arg(ctx, argc, argv, 0, "path", &op->a);
    }
}

static JSValue fcm_call(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    static const int ops[] = { FC_CONNECT, FC_LIST, FC_STAT, FC_SIZE, FC_PWD, FC_CWD, FC_MKD, FC_RMD, FC_DELE, FC_RENAME, FC_RETR, FC_RETR, FC_STOR, FC_STOR, FC_QUIT };
    fcm_job_t* j = (fcm_job_t*)calloc(1, sizeof *j);
    fcm_t* m;
    JSValue p, f[2];
    int bad, closed;
    if (!j)
        return JS_ThrowOutOfMemory(ctx);
    j->self = j->resolve = j->reject = JS_UNDEFINED;
    j->kind = magic;
    j->ctx = ctx;
    j->op.op = ops[magic];
    m = (fcm_t*)dyn_res_native(ctx, this_val, fcm_class_id);
    if (!m)
        goto fail;
    // pin: an option getter or trap may dispose the client; this reference keeps m until the arguments are read
    m->refs++;
    bad = call_args(ctx, &j->op, magic, argc, argv);
    closed = !bad && !dyn_res_native(ctx, this_val, fcm_class_id);
    if (bad || closed) {
        fcm_unref(m);
        goto fail;
    }
    p = JS_NewPromiseCapability(ctx, f);
    if (JS_IsException(p)) {
        fcm_unref(m);
        goto fail;
    }
    j->resolve = f[0];
    j->reject = f[1];
    j->self = JS_DupValue(ctx, this_val);
    j->m = m;
    // the pin becomes the job's reference
    if (m->nq >= FCM_QUEUE_MAX) {
        settle(ctx, j, fcm_error(ctx, FC_E_STATE, "too many pending calls", 0), 1);
        job_free(m->rt, j);
        return p;
    }
    if (m->tail)
        m->tail->next = j;
    else
        m->head = j;
    m->tail = j;
    m->nq++;
    fcm_start(m);
    return p;
fail:
    fc_op_free(&j->op);
    free(j);
    return JS_EXCEPTION;
}

static int ctor_opts(JSContext* ctx, JSValueConst o, fc_cfg_t* cfg)
{
    static const char* const lim_keys[] = { "listBytes", "downloadBytes" };
    uint64_t port = 0, timeout = 30000;
    char* mode = NULL;
    JSValue lim;
    int anon;
    cfg->tls = FTP_TLS_EXPLICIT;
    cfg->list_max = 16u << 20;
    cfg->get_max = 256u << 20;
    if (opt_str(ctx, o, "tls", 16, 0, &mode))
        return -1;
    if (mode) {
        cfg->tls = !strcmp(mode, "explicit") ? FTP_TLS_EXPLICIT : !strcmp(mode, "implicit") ? FTP_TLS_IMPLICIT : !strcmp(mode, "none") ? FTP_TLS_NONE : -1;
        free(mode);
        if (cfg->tls < 0) {
            JS_ThrowTypeError(ctx, "FtpClient: tls must be \"explicit\", \"implicit\" or \"none\"");
            return -1;
        }
    }
    if (opt_str(ctx, o, "host", 255, 0, &cfg->host) || opt_uint(ctx, o, "port", 1, 65535, &port)
        || opt_str(ctx, o, "user", FCM_STR_MAX, 0, &cfg->user) || opt_str(ctx, o, "password", FCM_STR_MAX, 1, &cfg->password)
        || opt_str(ctx, o, "ca", FTPK_PATH_MAX, 0, &cfg->ca) || opt_str(ctx, o, "servername", 255, 0, &cfg->servername)
        || opt_uint(ctx, o, "timeoutMs", 1, 3600000, &timeout))
        return -1;
    if (!cfg->host) {
        JS_ThrowTypeError(ctx, "FtpClient: host is required");
        return -1;
    }
    if (cfg->tls == FTP_TLS_NONE && (cfg->ca || cfg->servername)) {
        JS_ThrowTypeError(ctx, "FtpClient: ca and servername need tls");
        return -1;
    }
#ifndef CONFIG_TLS
    if (cfg->tls != FTP_TLS_NONE) {
        dyn_tls_missing(ctx, "FtpClient", "tls");
        return -1;
    }
#endif
    cfg->port = (uint16_t)(port ? port : cfg->tls == FTP_TLS_IMPLICIT ? 990 : 21);
    cfg->timeout_ms = (uint32_t)timeout;
    anon = !cfg->user;
    if (!cfg->user && !(cfg->user = (char*)calloc(1, 16)))
        goto oom;
    if (anon)
        memcpy(cfg->user, "anonymous", 10);
    if (!cfg->password) {
        if (!(cfg->password = (char*)calloc(1, 16)))
            goto oom;
        if (anon)
            memcpy(cfg->password, "anonymous@", 11);
    }
    if (!cfg->servername) {
        size_t n = strlen(cfg->host) + 1;
        if (!(cfg->servername = (char*)malloc(n)))
            goto oom;
        memcpy(cfg->servername, cfg->host, n);
    }
    lim = JS_GetPropertyStr(ctx, o, "limits");
    if (JS_IsException(lim))
        return -1;
    if (!JS_IsUndefined(lim)) {
        int bad;
        if (!JS_IsObject(lim)) {
            JS_FreeValue(ctx, lim);
            JS_ThrowTypeError(ctx, "FtpClient: limits must be an object");
            return -1;
        }
        bad = dyn_opts_strict(ctx, lim, lim_keys, 2) || opt_uint(ctx, lim, "listBytes", 1024, (uint64_t)1 << 30, &cfg->list_max)
            || opt_uint(ctx, lim, "downloadBytes", 0, (uint64_t)1 << 32, &cfg->get_max);
        JS_FreeValue(ctx, lim);
        if (bad)
            return -1;
    }
    return 0;
oom:
    JS_ThrowOutOfMemory(ctx);
    return -1;
}

static JSValue fcm_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "host", "port", "user", "password", "tls", "ca", "servername", "timeoutMs", "limits" };
    JSValueConst o = argc > 0 ? argv[0] : JS_UNDEFINED;
    fcm_t* m;
    if (!JS_IsObject(o))
        return JS_ThrowTypeError(ctx, "FtpClient: expects an options object with host");
    if (dyn_opts_strict(ctx, o, keys, (int)countof(keys)))
        return JS_EXCEPTION;
    m = (fcm_t*)calloc(1, sizeof *m);
    if (!m)
        return JS_ThrowOutOfMemory(ctx);
    m->refs = 1;
    m->rt = JS_GetRuntime(ctx);
    if (pthread_mutex_init(&m->mu, NULL)) {
        free(m);
        return JS_ThrowInternalError(ctx, "FtpClient: cannot create a lock");
    }
    if (pthread_cond_init(&m->cv, NULL)) {
        pthread_mutex_destroy(&m->mu);
        free(m);
        return JS_ThrowInternalError(ctx, "FtpClient: cannot create a lock");
    }
    if (fc_init(&m->fc)) {
        fcm_unref(m);
        return JS_ThrowInternalError(ctx, "FtpClient: cannot create a pipe");
    }
    if (ctor_opts(ctx, o, &m->fc.cfg)) {
        fcm_unref(m);
        return JS_EXCEPTION;
    }
    return dyn_res_wrap(ctx, new_target, fcm_class_id, m, fcm_dispose);
}

static const JSCFunctionListEntry fcm_proto[] = {
    JS_CFUNC_MAGIC_DEF("connect", 0, fcm_call, M_CONNECT),
    JS_CFUNC_MAGIC_DEF("list", 0, fcm_call, M_LIST),
    JS_CFUNC_MAGIC_DEF("stat", 1, fcm_call, M_STAT),
    JS_CFUNC_MAGIC_DEF("size", 1, fcm_call, M_SIZE),
    JS_CFUNC_MAGIC_DEF("pwd", 0, fcm_call, M_PWD),
    JS_CFUNC_MAGIC_DEF("cd", 1, fcm_call, M_CD),
    JS_CFUNC_MAGIC_DEF("mkdir", 1, fcm_call, M_MKDIR),
    JS_CFUNC_MAGIC_DEF("rmdir", 1, fcm_call, M_RMDIR),
    JS_CFUNC_MAGIC_DEF("remove", 1, fcm_call, M_REMOVE),
    JS_CFUNC_MAGIC_DEF("rename", 2, fcm_call, M_RENAME),
    JS_CFUNC_MAGIC_DEF("download", 1, fcm_call, M_DOWNLOAD),
    JS_CFUNC_MAGIC_DEF("downloadFile", 2, fcm_call, M_DOWNLOAD_FILE),
    JS_CFUNC_MAGIC_DEF("upload", 2, fcm_call, M_UPLOAD),
    JS_CFUNC_MAGIC_DEF("uploadFile", 2, fcm_call, M_UPLOAD_FILE),
    JS_CFUNC_MAGIC_DEF("quit", 0, fcm_call, M_QUIT),
};

static const JSClassDef fcm_class = {
    "FtpClient",
    .finalizer = dyn_res_finalizer,
};

int ftp_client_register(JSContext* ctx, JSModuleDef* m)
{
    return dyn_register_class(ctx, m, &fcm_class_id, &fcm_class, fcm_proto, countof(fcm_proto), fcm_ctor, "FtpClient");
}
#endif
