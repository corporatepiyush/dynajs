#include "s3-internal.h"
#include "dyna-arg.h"
#include <fcntl.h>
#include "dyna-libc.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_S3) && defined(CONFIG_NATIVE_MODULE_HTTP)

JSClassID s3_body_class_id;
JSClassID s3_pager_class_id;

// Body stream behind an S3Body object; s3_bs_unref at 0 drops the stream and headers and releases cl
typedef struct {
    // refs: 1 for the S3Body object (finalizer) + 1 per read fiber in flight; plain int
    int refs;
    int busy;
    int closed;
    int done;
    int algo;
    // st, hd: moved in from the op (op->st is NULLed); st is disposed by s3_bs_drop
    hc_stream_t* st;
    hc_head_t hd;
    // cl: one s3_client_ref taken by s3_body_stream, released by s3_bs_unref
    s3_client_t* cl;
    char conn_key[320];
    char expect[S3K_SUM_B64_MAX];
    s3k_sum_t sum;
    uint8_t scratch[S3_READ_CHUNK];
} s3_bs_t;

static void s3_bs_drop(s3_bs_t* b)
{
    if (b->st)
        hc_stream_dispose(b->st);
    b->st = NULL;
}

static void s3_bs_unref(s3_bs_t* b)
{
    if (!b || --b->refs > 0)
        return;
    s3_bs_drop(b);
    hc_head_free(&b->hd);
    s3_client_unref(b->cl);
    free(b);
}

static void s3_body_finalizer(JSRuntime* rt, JSValue val)
{
    (void)rt;
    s3_bs_unref((s3_bs_t*)JS_GetOpaque(val, s3_body_class_id));
}

static JSClassDef s3_body_class = { "S3Body", s3_body_finalizer, NULL, NULL, NULL };

typedef struct {
    s3_bs_t* b;
    JSValue holder;
    JSValue view;
} s3_read_t;

static long long s3_finish(JSContext* ctx, s3_bs_t* b)
{
    if (b->algo) {
        char got[S3K_SUM_B64_MAX];
        s3k_sum_b64(&b->sum, got);
        if (strcmp(got, b->expect)) {
            s3_bs_drop(b);
            b->done = 1;
            s3_error_msg(ctx, "ChecksumMismatch", "S3 body: the checksum does not match the response header");
            return -1;
        }
    }
    s3_conn_release(b->cl, b->conn_key, b->st, &b->hd, 0);
    b->st = NULL;
    b->done = 1;
    return 0;
}

static JSValue s3_read_entry(JSContext* ctx, void* arg)
{
    s3_read_t* r = (s3_read_t*)arg;
    s3_bs_t* b = r->b;
    uint8_t* p = NULL;
    size_t cap = 0;
    long long n;
    char why[256];
    JSValue ret = JS_EXCEPTION;
    why[0] = 0;
    if (dyn_arg_bytes_w_len(ctx, r->view, "S3 body", "buf", &cap) < 0)
        goto out;
    if (cap > S3_READ_CHUNK)
        cap = S3_READ_CHUNK;
    dyn_fiber_offload();
    n = cap ? hc_stream_some(b->st, b->scratch, cap, why, sizeof why) : 0;
    if (n > 0 && b->algo)
        s3k_sum_update(&b->sum, b->scratch, (size_t)n);
    dyn_fiber_onjs();
    if (b->closed) {
        s3_bs_drop(b);
        ret = JS_NewInt32(ctx, 0);
        goto out;
    }
    if (n < 0) {
        char msg[320];
        s3_bs_drop(b);
        b->done = 1;
        snprintf(msg, sizeof msg, "S3 body: %s", why[0] ? why : "receiving failed");
        s3_error_msg(ctx, "NetworkError", msg);
        goto out;
    }
    if (n == 0) {
        if (cap && s3_finish(ctx, b))
            goto out;
        ret = JS_NewInt32(ctx, 0);
        goto out;
    }
    {
        size_t room = 0;
        if (dyn_arg_bytes_w(ctx, r->view, "S3 body", "buf", &p, &room) < 0)
            goto out;
        if (room < (size_t)n) {
            s3_bs_drop(b);
            b->done = 1;
            JS_ThrowTypeError(ctx, "S3 body: the read buffer shrank during the read");
            goto out;
        }
        memcpy(p, b->scratch, (size_t)n);
        ret = JS_NewInt64(ctx, n);
    }
out:
    b->busy = 0;
    JS_FreeValue(ctx, r->view);
    JS_FreeValue(ctx, r->holder);
    s3_bs_unref(b);
    free(r);
    return ret;
}

static JSValue s3_body_call(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic, JSValueConst* data)
{
    s3_bs_t* b = (s3_bs_t*)JS_GetOpaque(data[0], s3_body_class_id);
    s3_read_t* r;
    JSValue p;
    (void)this_val;
    if (!b)
        return JS_UNDEFINED;
    if (magic) {
        b->closed = 1;
        if (!b->busy)
            s3_bs_drop(b);
        else if (b->st && b->st->conn.fd >= 0)
            shutdown(b->st->conn.fd, SHUT_RDWR);
        return JS_UNDEFINED;
    }
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "S3 body read: needs a Uint8Array");
    if (b->busy)
        return JS_ThrowTypeError(ctx, "S3 body: a read is already pending");
    if (b->closed || b->done || !b->st)
        return JS_NewInt32(ctx, 0);
    r = (s3_read_t*)malloc(sizeof *r);
    if (!r)
        return JS_ThrowOutOfMemory(ctx);
    r->b = b;
    r->holder = JS_DupValue(ctx, data[0]);
    r->view = JS_DupValue(ctx, argv[0]);
    b->refs++;
    b->busy = 1;
    p = dyn_fiber_start(ctx, s3_read_entry, r);
    if (JS_IsException(p)) {
        b->busy = 0;
        b->refs--;
        JS_FreeValue(ctx, r->view);
        JS_FreeValue(ctx, r->holder);
        free(r);
    }
    return p;
}

JSValue s3_body_stream(JSContext* ctx, s3_op_t* op, int verify)
{
    static const char* const names[] = { "read", "close" };
    JSValue holder, src, body;
    s3_bs_t* b;
    int i, a;
    if (!op->st) {
        return JS_ThrowInternalError(ctx, "S3: no body stream");
    }
    b = (s3_bs_t*)calloc(1, sizeof *b);
    if (!b)
        return JS_ThrowOutOfMemory(ctx);
    holder = JS_NewObjectClass(ctx, (int)s3_body_class_id);
    if (JS_IsException(holder)) {
        free(b);
        return holder;
    }
    b->refs = 1;
    b->cl = s3_client_ref(op->cl);
    b->st = op->st;
    op->st = NULL;
    b->hd = op->hd;
    memset(&op->hd, 0, sizeof op->hd);
    b->hd.h.hdrs = b->hd.f;
    memcpy(b->conn_key, op->conn_key, sizeof b->conn_key);
    if (verify && op->status == 200) {
        size_t n = 0;
        const char* t = hc_head_get(&b->hd, "x-amz-checksum-type", &n);
        if (!(t && n == 9 && !memcmp(t, "COMPOSITE", 9)))
            for (a = 1; a < S3K_SUM_COUNT; a++) {
                const char* v = hc_head_get(&b->hd, s3k_sum_header(a), &n);
                if (v && n < S3K_SUM_B64_MAX && !memchr(v, '-', n)) {
                    memcpy(b->expect, v, n);
                    b->algo = a;
                    s3k_sum_init(&b->sum, a);
                    break;
                }
            }
    }
    JS_SetOpaque(holder, b);
    src = JS_NewObject(ctx);
    if (JS_IsException(src)) {
        JS_FreeValue(ctx, holder);
        return src;
    }
    for (i = 0; i < 2; i++) {
        JSValue fn = JS_NewCFunctionData(ctx, s3_body_call, 1, i, 1, &holder);
        if (JS_IsException(fn) || JS_DefinePropertyValueStr(ctx, src, names[i], fn, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, holder);
            JS_FreeValue(ctx, src);
            return JS_EXCEPTION;
        }
    }
    JS_FreeValue(ctx, holder);
    body = js_streams_call(ctx, "toReadableStream", 1, (JSValueConst*)&src);
    JS_FreeValue(ctx, src);
    return body;
}

typedef struct {
    JSContext* ctx;
    JSValue reader;
    JSValue exc;
    uint8_t* buf;
    size_t n, cap, at;
    int done;
    int failed;
} s3_puller_t;

static JSValue s3_take_exc(JSContext* ctx)
{
    int unc = JS_HasUncatchableException(ctx);
    JSValue e = JS_GetException(ctx);
    if (unc)
        js_std_set_job_error_rt(JS_GetRuntime(ctx), JS_DupValue(ctx, e));
    return e;
}

static void s3_puller_fail(s3_puller_t* p)
{
    p->failed = 1;
    p->exc = s3_take_exc(p->ctx);
}

static void s3_pull_next(s3_puller_t* p)
{
    JSContext* ctx = p->ctx;
    JSValue read, r, done, value;
    const uint8_t* v = NULL;
    size_t n = 0;
    read = JS_GetPropertyStr(ctx, p->reader, "read");
    if (JS_IsException(read)) {
        s3_puller_fail(p);
        return;
    }
    r = JS_Call(ctx, read, p->reader, 0, NULL);
    JS_FreeValue(ctx, read);
    r = dyn_fiber_await(ctx, r);
    if (JS_IsException(r)) {
        s3_puller_fail(p);
        return;
    }
    done = JS_IsObject(r) ? JS_GetPropertyStr(ctx, r, "done") : JS_EXCEPTION;
    if (JS_IsException(done)) {
        if (!JS_HasException(ctx))
            JS_ThrowTypeError(ctx, "S3: the body stream read did not resolve to a result object");
        goto fail;
    }
    if (JS_ToBool(ctx, done)) {
        JS_FreeValue(ctx, done);
        JS_FreeValue(ctx, r);
        p->done = 1;
        p->n = p->at = 0;
        return;
    }
    JS_FreeValue(ctx, done);
    value = JS_GetPropertyStr(ctx, r, "value");
    if (JS_IsException(value))
        goto fail;
    if (!JS_IsObject(value) || !JS_GetBufferKind(value)) {
        JS_FreeValue(ctx, value);
        JS_ThrowTypeError(ctx, "S3: a body stream must yield ArrayBuffer views");
        goto fail;
    }
    if (s3_view(ctx, value, &v, &n)) {
        JS_FreeValue(ctx, value);
        goto fail;
    }
    if (n > p->cap) {
        uint8_t* nb = (uint8_t*)realloc(p->buf, n);
        if (!nb) {
            JS_FreeValue(ctx, value);
            JS_ThrowOutOfMemory(ctx);
            goto fail;
        }
        p->buf = nb;
        p->cap = n;
    }
    if (n)
        memcpy(p->buf, v, n);
    p->n = n;
    p->at = 0;
    JS_FreeValue(ctx, value);
    JS_FreeValue(ctx, r);
    return;
fail:
    JS_FreeValue(ctx, r);
    s3_puller_fail(p);
}

static long s3_pull(void* ud, uint8_t* dst, size_t want)
{
    s3_puller_t* p = (s3_puller_t*)ud;
    size_t k;
    while (p->at == p->n) {
        if (p->failed)
            return -1;
        if (p->done)
            return 0;
        dyn_fiber_onjs();
        s3_pull_next(p);
        dyn_fiber_offload();
    }
    k = p->n - p->at < want ? p->n - p->at : want;
    memcpy(dst, p->buf + p->at, k);
    p->at += k;
    return (long)k;
}

static int s3_puller_open(JSContext* ctx, s3_puller_t* p, JSValueConst stream)
{
    JSValue get;
    memset(p, 0, sizeof *p);
    p->ctx = ctx;
    p->exc = JS_UNDEFINED;
    p->reader = JS_UNDEFINED;
    get = JS_GetPropertyStr(ctx, stream, "getReader");
    if (JS_IsException(get))
        return -1;
    p->reader = JS_Call(ctx, get, stream, 0, NULL);
    JS_FreeValue(ctx, get);
    if (JS_IsException(p->reader)) {
        p->reader = JS_UNDEFINED;
        return -1;
    }
    if (!JS_IsObject(p->reader)) {
        JS_ThrowTypeError(ctx, "S3: getReader() did not return a reader");
        return -1;
    }
    return 0;
}

static void s3_puller_close(s3_puller_t* p, int cancel)
{
    JSContext* ctx = p->ctx;
    if (cancel && !p->done && JS_IsObject(p->reader)) {
        JSValue f = JS_GetPropertyStr(ctx, p->reader, "cancel");
        if (JS_IsException(f)) {
            dyn_exc_drop(ctx);
        } else if (JS_IsFunction(ctx, f)) {
            JSValue r = JS_Call(ctx, f, p->reader, 0, NULL);
            if (JS_IsException(r))
                dyn_exc_drop(ctx);
            else
                JS_PromiseMarkHandled(ctx, r);
            JS_FreeValue(ctx, r);
        }
        JS_FreeValue(ctx, f);
    }
    JS_FreeValue(ctx, p->reader);
    JS_FreeValue(ctx, p->exc);
    free(p->buf);
}

typedef struct {
    char etag[200];
    char sum[S3K_SUM_B64_MAX];
} s3_part_done_t;

typedef struct {
    uint32_t number;
    uint8_t* data;
    size_t len;
    uint64_t off;
} s3_part_t;

struct s3_upload {
    s3_op_t op;
    s3_opts_t opts;
    s3_puller_t pull;
    int streaming;
    int part_number;
    int sum_algo;
    pthread_mutex_t mu;
    pthread_cond_t changed;
    s3_part_t queue[S3_CONC_MAX];
    int head, count, active, closing, lost;
    s3_part_done_t* done;
    uint32_t ndone;
    s3_op_t* failure;
    char* upload_id;
};

static void s3_upload_free(JSContext* ctx, s3_upload_t* u)
{
    (void)ctx;
    if (u->streaming)
        s3_puller_close(&u->pull, 0);
    s3_op_free(&u->op);
    s3_opts_free(&u->opts);
    if (u->failure) {
        s3_op_free(u->failure);
        free(u->failure);
    }
    free(u->done);
    free(u->upload_id);
    pthread_mutex_destroy(&u->mu);
    pthread_cond_destroy(&u->changed);
    free(u);
}

static s3_op_t* s3_sub_op(s3_upload_t* u, const char* method)
{
    s3_op_t* w = (s3_op_t*)malloc(sizeof *w);
    if (!w)
        return NULL;
    s3_op_init(w, u->op.cl, method);
    w->bucket = strdup(u->op.bucket);
    w->key = strdup(u->op.key);
    w->key_len = u->op.key_len;
    if (!w->bucket || !w->key) {
        s3_op_free(w);
        free(w);
        return NULL;
    }
    return w;
}

static void s3_record_failure(s3_upload_t* u, s3_op_t* w)
{
    pthread_mutex_lock(&u->mu);
    if (!u->failure) {
        u->failure = w;
        w = NULL;
    }
    pthread_cond_broadcast(&u->changed);
    pthread_mutex_unlock(&u->mu);
    if (w) {
        s3_op_free(w);
        free(w);
    }
}

static void s3_upload_part_run(s3_upload_t* u, s3_part_t* part)
{
    s3_op_t* w = s3_sub_op(u, "PUT");
    char num[16];
    size_t n = 0;
    const char* etag;
    if (!w) {
        free(part->data);
        w = (s3_op_t*)malloc(sizeof *w);
        if (w) {
            s3_op_init(w, u->op.cl, "PUT");
            w->code = S3_E_OOM;
            s3_record_failure(u, w);
        } else {
            pthread_mutex_lock(&u->mu);
            u->lost = 1;
            pthread_mutex_unlock(&u->mu);
        }
        return;
    }
    snprintf(num, sizeof num, "%u", (unsigned)part->number);
    s3_query_add(&w->query, "partNumber", num, strlen(num));
    s3_query_add(&w->query, "uploadId", u->upload_id, strlen(u->upload_id));
    dyn_sb_put(&w->headers, u->opts.part.p, u->opts.part.n);
    w->sum_algo = u->sum_algo;
    if (part->data || u->op.body.kind != S3_BODY_FILE) {
        w->body.kind = S3_BODY_BYTES;
        w->body.own = part->data;
        w->body.data = part->data ? part->data : u->op.body.data + part->off;
    } else {
        w->body.kind = S3_BODY_FILE;
        w->body.fd = fcntl(u->op.body.fd, F_DUPFD_CLOEXEC, 0);
        w->body.off = part->off;
    }
    w->body.len = part->len;
    s3_exec(w);
    etag = s3_op_ok(w) ? hc_head_get(&w->hd, "etag", &n) : NULL;
    if (!etag || n >= sizeof u->done->etag) {
        if (s3_op_ok(w)) {
            w->code = HC_CALL_E_PARSE;
            snprintf(w->why, sizeof w->why, "UploadPart returned no usable ETag");
        }
        s3_record_failure(u, w);
        return;
    }
    pthread_mutex_lock(&u->mu);
    memcpy(u->done[part->number - 1].etag, etag, n);
    u->done[part->number - 1].etag[n] = 0;
    memcpy(u->done[part->number - 1].sum, w->sum_b64, sizeof w->sum_b64);
    pthread_mutex_unlock(&u->mu);
    s3_op_free(w);
    free(w);
}

static void* s3_worker(void* arg)
{
    s3_upload_t* u = (s3_upload_t*)arg;
    for (;;) {
        s3_part_t part;
        int failed;
        pthread_mutex_lock(&u->mu);
        while (!u->count && !u->closing)
            pthread_cond_wait(&u->changed, &u->mu);
        if (!u->count) {
            pthread_mutex_unlock(&u->mu);
            return NULL;
        }
        part = u->queue[u->head];
        u->head = (u->head + 1) % S3_CONC_MAX;
        u->count--;
        u->active++;
        failed = u->failure != NULL;
        pthread_mutex_unlock(&u->mu);
        if (failed)
            free(part.data);
        else
            s3_upload_part_run(u, &part);
        pthread_mutex_lock(&u->mu);
        u->active--;
        pthread_cond_broadcast(&u->changed);
        pthread_mutex_unlock(&u->mu);
    }
}

static int s3_push_part(s3_upload_t* u, const s3_part_t* part)
{
    int failed;
    pthread_mutex_lock(&u->mu);
    while (u->count + u->active >= u->opts.concurrency && !u->failure)
        pthread_cond_wait(&u->changed, &u->mu);
    failed = u->failure != NULL;
    if (!failed) {
        u->queue[(u->head + u->count) % S3_CONC_MAX] = *part;
        u->count++;
        pthread_cond_broadcast(&u->changed);
    }
    pthread_mutex_unlock(&u->mu);
    return failed ? -1 : 0;
}

static int s3_fill_part(s3_upload_t* u, uint8_t** out, size_t* len)
{
    s3_puller_t* p = &u->pull;
    size_t want = (size_t)u->opts.part_size, n = 0, cap = 0;
    uint8_t* buf = NULL;
    while (n < want) {
        size_t k;
        if (p->at == p->n) {
            if (p->done)
                break;
            s3_pull_next(p);
            if (p->failed) {
                free(buf);
                return -1;
            }
            continue;
        }
        k = p->n - p->at < want - n ? p->n - p->at : want - n;
        if (n + k > cap) {
            size_t nc = cap ? cap * 2 : S3_CHUNK;
            uint8_t* nb;
            if (nc < n + k)
                nc = n + k;
            if (nc > want)
                nc = want;
            nb = (uint8_t*)realloc(buf, nc);
            if (!nb) {
                free(buf);
                JS_ThrowOutOfMemory(p->ctx);
                s3_puller_fail(p);
                return -1;
            }
            buf = nb;
            cap = nc;
        }
        memcpy(buf + n, p->buf + p->at, k);
        p->at += k;
        n += k;
    }
    *out = buf;
    *len = n;
    return 0;
}

static JSValue s3_upload_fail(JSContext* ctx, s3_upload_t* u)
{
    if (u->streaming && u->pull.failed) {
        JSValue e = JS_DupValue(ctx, u->pull.exc);
        return JS_Throw(ctx, e);
    }
    if (u->failure)
        return s3_error_throw(ctx, u->failure);
    return JS_ThrowOutOfMemory(ctx);
}

static JSValue s3_single_result(JSContext* ctx, s3_upload_t* u)
{
    JSValue o;
    if (!s3_op_ok(&u->op))
        return s3_error_throw(ctx, &u->op);
    o = s3_result_head(ctx, &u->op);
    if (!JS_IsException(o) && s3_set(ctx, o, "partsCount", JS_NewInt32(ctx, 1))) {
        JS_FreeValue(ctx, o);
        return JS_EXCEPTION;
    }
    return o;
}

static void s3_abort_upload(s3_upload_t* u)
{
    s3_op_t* w = s3_sub_op(u, "DELETE");
    if (!w)
        return;
    s3_query_add(&w->query, "uploadId", u->upload_id, strlen(u->upload_id));
    dyn_sb_put(&w->headers, u->opts.part.p, u->opts.part.n);
    s3_exec(w);
    s3_op_free(w);
    free(w);
}

static int s3_create_upload(s3_upload_t* u)
{
    s3_op_t* w = s3_sub_op(u, "POST");
    const char* name;
    s3k_doc_t d;
    size_t n = 0;
    const char* id;
    if (!w)
        return -1;
    s3_query_add(&w->query, "uploads", "", 0);
    dyn_sb_put(&w->headers, u->opts.create.p, u->opts.create.n);
    if (u->sum_algo) {
        name = s3k_sum_name(u->sum_algo);
        if (s3_header_add(&w->headers, "x-amz-checksum-algorithm", name, strlen(name))
            || (u->sum_algo == S3K_SUM_CRC64NVME && !u->opts.full_object
                && s3_header_add(&w->headers, "x-amz-checksum-type", "FULL_OBJECT", 11))) {
            w->code = S3_E_OOM;
            u->failure = w;
            return -1;
        }
    }
    s3_exec(w);
    if (s3_op_ok(w) && w->resp.n && s3k_xml_parse(&d, w->resp.p, w->resp.n, 64) == S3K_XML_OK) {
        id = s3k_child_text(&d, 0, "UploadId", &n);
        if (n && n <= S3_KEY_MAX && s3k_name_is(&d, 0, "InitiateMultipartUploadResult"))
            u->upload_id = strndup(id, n);
        s3k_doc_free(&d);
    }
    if (!u->upload_id) {
        if (s3_op_ok(w)) {
            w->code = HC_CALL_E_PARSE;
            snprintf(w->why, sizeof w->why, "CreateMultipartUpload returned no UploadId");
        }
        u->failure = w;
        return -1;
    }
    s3_op_free(w);
    free(w);
    return 0;
}

static JSValue s3_complete_upload(JSContext* ctx, s3_upload_t* u, uint32_t nparts)
{
    s3_op_t* w = s3_sub_op(u, "POST");
    dyn_sb_t xml;
    uint32_t i;
    JSValue o;
    if (!w) {
        dyn_fiber_offload();
        s3_abort_upload(u);
        dyn_fiber_onjs();
        return JS_ThrowOutOfMemory(ctx);
    }
    dyn_sb_init(&xml);
    dyn_sb_puts(&xml, "<CompleteMultipartUpload xmlns=\"http://s3.amazonaws.com/doc/2006-03-01/\">");
    for (i = 0; i < nparts; i++) {
        char num[16];
        dyn_sb_puts(&xml, "<Part>");
        s3k_xml_elem(&xml, "ETag", u->done[i].etag, strlen(u->done[i].etag));
        if (u->sum_algo)
            s3k_xml_elem(&xml, s3k_sum_xml(u->sum_algo), u->done[i].sum, strlen(u->done[i].sum));
        snprintf(num, sizeof num, "%u", (unsigned)(i + 1));
        s3k_xml_elem(&xml, "PartNumber", num, strlen(num));
        dyn_sb_puts(&xml, "</Part>");
    }
    dyn_sb_puts(&xml, "</CompleteMultipartUpload>");
    s3_query_add(&w->query, "uploadId", u->upload_id, strlen(u->upload_id));
    dyn_sb_put(&w->headers, u->opts.complete.p, u->opts.complete.n);
    w->body.kind = S3_BODY_BYTES;
    w->body.own = (uint8_t*)xml.p;
    w->body.data = w->body.own;
    w->body.len = xml.n;
    w->embedded_error = 1;
    dyn_fiber_offload();
    if (xml.oom)
        w->code = S3_E_OOM;
    else
        s3_exec(w);
    if (!s3_op_ok(w))
        s3_abort_upload(u);
    dyn_fiber_onjs();
    if (!s3_op_ok(w)) {
        o = s3_error_throw(ctx, w);
    } else {
        o = s3_result_simple(ctx, w, "CompleteMultipartUploadResult");
        if (!JS_IsException(o) && s3_set(ctx, o, "partsCount", JS_NewInt32(ctx, (int32_t)nparts))) {
            JS_FreeValue(ctx, o);
            o = JS_EXCEPTION;
        }
    }
    s3_op_free(w);
    free(w);
    return o;
}

static JSValue s3_upload_run(JSContext* ctx, s3_upload_t* u)
{
    pthread_t threads[S3_CONC_MAX];
    int nthreads = 0, want, i, broken = 0;
    uint64_t size = u->streaming ? 0 : u->op.body.len, part_size = u->opts.part_size;
    uint32_t number = 0, expected = 0;
    uint64_t sent = 0;
    uint8_t* first = NULL;
    size_t first_len = 0;
    if (u->streaming) {
        if (s3_fill_part(u, &first, &first_len))
            return s3_upload_fail(ctx, u);
        while (u->pull.at == u->pull.n && !u->pull.done) {
            s3_pull_next(&u->pull);
            if (u->pull.failed) {
                free(first);
                return s3_upload_fail(ctx, u);
            }
        }
        if (u->pull.at == u->pull.n && u->pull.done) {
            u->op.body.kind = S3_BODY_BYTES;
            u->op.body.own = first;
            u->op.body.data = first ? first : (const uint8_t*)"";
            u->op.body.len = first_len;
            if (u->opts.content_length >= 0 && (uint64_t)u->opts.content_length != first_len)
                return JS_ThrowRangeError(ctx, "upload: contentLength does not match the stream");
            dyn_fiber_offload();
            s3_exec(&u->op);
            dyn_fiber_onjs();
            return s3_single_result(ctx, u);
        }
    } else if (size <= part_size) {
        dyn_fiber_offload();
        s3_exec(&u->op);
        dyn_fiber_onjs();
        return s3_single_result(ctx, u);
    } else {
        if (size / part_size >= S3_PARTS_MAX)
            part_size = (size + S3_PARTS_MAX - 1) / S3_PARTS_MAX;
        expected = (uint32_t)((size + part_size - 1) / part_size);
    }
    u->done = (s3_part_done_t*)calloc(S3_PARTS_MAX, sizeof *u->done);
    if (!u->done) {
        free(first);
        return JS_ThrowOutOfMemory(ctx);
    }
    dyn_fiber_offload();
    if (s3_create_upload(u)) {
        dyn_fiber_onjs();
        free(first);
        return s3_upload_fail(ctx, u);
    }
    want = u->opts.concurrency;
    if (expected && expected < (uint32_t)want)
        want = (int)expected;
    for (i = 0; i < want; i++) {
        if (pthread_create(&threads[nthreads], NULL, s3_worker, u))
            break;
        nthreads++;
    }
    if (!nthreads) {
        s3_abort_upload(u);
        dyn_fiber_onjs();
        free(first);
        return JS_ThrowInternalError(ctx, "upload: cannot start a worker thread");
    }
    if (u->streaming) {
        uint8_t* data = first;
        size_t len = first_len;
        while (data && len) {
            s3_part_t part = { ++number, data, len, 0 };
            if (number > S3_PARTS_MAX) {
                broken = 2;
                break;
            }
            if (s3_push_part(u, &part))
                break;
            sent += part.len;
            data = NULL;
            len = 0;
            dyn_fiber_onjs();
            if (s3_fill_part(u, &data, &len))
                broken = 1;
            dyn_fiber_offload();
            if (broken)
                break;
        }
        free(data);
    } else {
        for (number = 0; number < expected; number++) {
            uint64_t off = (uint64_t)number * part_size;
            s3_part_t part = { number + 1, NULL, (size_t)(size - off < part_size ? size - off : part_size), off };
            if (s3_push_part(u, &part))
                break;
        }
    }
    pthread_mutex_lock(&u->mu);
    u->closing = 1;
    pthread_cond_broadcast(&u->changed);
    pthread_mutex_unlock(&u->mu);
    for (i = 0; i < nthreads; i++)
        pthread_join(threads[i], NULL);
    if (u->streaming && u->opts.content_length >= 0 && !broken && !u->failure
        && (uint64_t)u->opts.content_length != sent)
        broken = 3;
    if (u->failure || u->lost || broken) {
        s3_abort_upload(u);
        dyn_fiber_onjs();
        if (broken == 2)
            return JS_ThrowRangeError(ctx, "upload: the stream needs more than 10000 parts: raise partSize");
        if (broken == 3)
            return JS_ThrowRangeError(ctx, "upload: contentLength does not match the stream");
        return s3_upload_fail(ctx, u);
    }
    dyn_fiber_onjs();
    return s3_complete_upload(ctx, u, number);
}

static JSValue s3_upload_entry(JSContext* ctx, void* arg)
{
    s3_upload_t* u = (s3_upload_t*)arg;
    JSValue v = s3_upload_run(ctx, u);
    if (JS_IsException(v) && u->streaming) {
        JSValue exc = s3_take_exc(ctx);
        s3_puller_close(&u->pull, 1);
        u->streaming = 0;
        JS_Throw(ctx, exc);
    }
    s3_upload_free(ctx, u);
    return v;
}

static int s3_move_opts(s3_opts_t* dst, s3_opts_t* src)
{
    *dst = *src;
    memset(src, 0, sizeof *src);
    return 0;
}

JSValue s3_start_upload(JSContext* ctx, s3_op_t* op, JSValueConst stream, s3_opts_t* o)
{
    s3_upload_t* u = (s3_upload_t*)calloc(1, sizeof *u);
    JSValue p;
    if (!u) {
        s3_op_free(op);
        return JS_ThrowOutOfMemory(ctx);
    }
    pthread_mutex_init(&u->mu, NULL);
    pthread_cond_init(&u->changed, NULL);
    u->op = *op;
    u->sum_algo = o->sum_algo;
    s3_move_opts(&u->opts, o);
    if (!JS_IsUndefined(stream)) {
        u->streaming = 1;
        if (s3_puller_open(ctx, &u->pull, stream)) {
            s3_upload_free(ctx, u);
            return JS_EXCEPTION;
        }
        u->op.body.pull = NULL;
    }
    p = dyn_fiber_start(ctx, s3_upload_entry, u);
    if (JS_IsException(p))
        s3_upload_free(ctx, u);
    return p;
}

typedef struct {
    s3_op_t op;
    s3_puller_t pull;
    int part_number;
} s3_stream_put_t;

static JSValue s3_put_stream_entry(JSContext* ctx, void* arg)
{
    s3_stream_put_t* s = (s3_stream_put_t*)arg;
    JSValue v;
    dyn_fiber_offload();
    s3_exec(&s->op);
    dyn_fiber_onjs();
    if (s->pull.failed) {
        v = JS_Throw(ctx, JS_DupValue(ctx, s->pull.exc));
    } else if (!s3_op_ok(&s->op)) {
        v = s3_error_throw(ctx, &s->op);
    } else {
        v = s3_result_head(ctx, &s->op);
        if (!JS_IsException(v) && s->op.sum_algo && s->op.sum_b64[0]) {
            char name[24];
            snprintf(name, sizeof name, "checksum%s", s3k_sum_name(s->op.sum_algo));
            if (s3_set(ctx, v, name, JS_NewString(ctx, s->op.sum_b64))) {
                JS_FreeValue(ctx, v);
                v = JS_EXCEPTION;
            }
        }
        if (!JS_IsException(v) && s->part_number && s3_set(ctx, v, "partNumber", JS_NewInt32(ctx, s->part_number))) {
            JS_FreeValue(ctx, v);
            v = JS_EXCEPTION;
        }
    }
    if (JS_IsException(v)) {
        JSValue exc = s3_take_exc(ctx);
        s3_puller_close(&s->pull, 1);
        JS_Throw(ctx, exc);
    } else {
        s3_puller_close(&s->pull, 0);
    }
    s3_op_free(&s->op);
    free(s);
    return v;
}

JSValue s3_start_put_stream(JSContext* ctx, s3_op_t* op, JSValueConst stream, s3_opts_t* o)
{
    s3_stream_put_t* s = (s3_stream_put_t*)calloc(1, sizeof *s);
    JSValue p;
    size_t at;
    if (!s) {
        s3_op_free(op);
        return JS_ThrowOutOfMemory(ctx);
    }
    s->op = *op;
    for (at = 0; at + 11 <= s->op.query.n; at++)
        if (!memcmp(s->op.query.p + at, "partNumber=", 11)) {
            s->part_number = atoi(s->op.query.p + at + 11);
            break;
        }
    if (s3_puller_open(ctx, &s->pull, stream)) {
        s3_puller_close(&s->pull, 0);
        s3_op_free(&s->op);
        free(s);
        return JS_EXCEPTION;
    }
    s->op.body.kind = S3_BODY_PULL;
    s->op.body.len = (uint64_t)o->content_length;
    s->op.body.pull = s3_pull;
    s->op.body.pull_ud = &s->pull;
    p = dyn_fiber_start(ctx, s3_put_stream_entry, s);
    if (JS_IsException(p)) {
        s3_puller_close(&s->pull, 0);
        s3_op_free(&s->op);
        free(s);
    }
    return p;
}

typedef struct {
    s3_op_t tmpl;
    int kind;
    int busy;
    int done;
    dyn_sb_t next1, next2;
    int pages;
} s3_pager_t;

static void s3_pager_dispose(void* native)
{
    s3_pager_t* g = (s3_pager_t*)native;
    s3_op_free(&g->tmpl);
    dyn_sb_free(&g->next1);
    dyn_sb_free(&g->next2);
    free(g);
}

static JSClassDef s3_pager_class = { "S3Pager", dyn_res_finalizer, NULL, NULL, NULL };

static const char* const s3_page_params[4][2] = {
    { "continuation-token", NULL },
    { "key-marker", "version-id-marker" },
    { "part-number-marker", NULL },
    { "key-marker", "upload-id-marker" },
};

static int s3_param_is(const char* p, size_t n, const char* name)
{
    size_t k;
    if (!name)
        return 0;
    k = strlen(name);
    return n > k && !memcmp(p, name, k) && p[k] == '=';
}

static void s3_pager_query(const s3_pager_t* g, dyn_sb_t* out)
{
    const char* q = g->tmpl.query.p;
    size_t n = g->tmpl.query.n, at = 0;
    while (at < n) {
        const char* amp = (const char*)memchr(q + at, '&', n - at);
        size_t l = amp ? (size_t)(amp - (q + at)) : n - at;
        if (!g->pages || !(s3_param_is(q + at, l, s3_page_params[g->kind][0]) || s3_param_is(q + at, l, s3_page_params[g->kind][1]))) {
            if (out->n)
                dyn_sb_putc(out, '&');
            dyn_sb_put(out, q + at, l);
        }
        at += l + 1;
    }
    dyn_sb_putc(out, 0);
    if (!out->oom)
        out->n--;
    if (g->pages) {
        s3_query_add(out, s3_page_params[g->kind][0], g->next1.p ? g->next1.p : "", g->next1.n);
        if (s3_page_params[g->kind][1] && g->next2.n)
            s3_query_add(out, s3_page_params[g->kind][1], g->next2.p, g->next2.n);
    }
}

typedef struct {
    s3_pager_t* g;
    JSValue self;
} s3_next_t;

static JSValue s3_iter_result(JSContext* ctx, JSValue v, int done)
{
    JSValue o = JS_NewObject(ctx);
    if (JS_IsException(o)) {
        JS_FreeValue(ctx, v);
        return o;
    }
    if (s3_set(ctx, o, "value", v) || s3_set(ctx, o, "done", JS_NewBool(ctx, done))) {
        JS_FreeValue(ctx, o);
        return JS_EXCEPTION;
    }
    return o;
}

static JSValue s3_next_entry(JSContext* ctx, void* arg)
{
    s3_next_t* x = (s3_next_t*)arg;
    s3_pager_t* g = x->g;
    s3_op_t op;
    JSValue v = JS_EXCEPTION;
    int more = 0;
    s3_op_init(&op, g->tmpl.cl, "GET");
    op.bucket = strdup(g->tmpl.bucket);
    op.key = g->tmpl.key ? strdup(g->tmpl.key) : NULL;
    op.key_len = g->tmpl.key_len;
    dyn_sb_put(&op.headers, g->tmpl.headers.p, g->tmpl.headers.n);
    s3_pager_query(g, &op.query);
    if (!op.bucket || (g->tmpl.key && !op.key) || op.query.oom || op.headers.oom) {
        JS_ThrowOutOfMemory(ctx);
        goto out;
    }
    dyn_fiber_offload();
    s3_exec(&op);
    if (s3_op_ok(&op))
        s3_op_preparse(&op);
    dyn_fiber_onjs();
    if (!s3_op_ok(&op)) {
        s3_error_throw(ctx, &op);
        goto out;
    }
    v = s3_result_page(ctx, &op, g->kind, &g->next1, &g->next2, &more);
    if (!JS_IsException(v)) {
        g->pages++;
        g->done = !more;
        v = s3_iter_result(ctx, v, 0);
    }
out:
    if (JS_IsException(v))
        g->done = 1;
    s3_op_free(&op);
    g->busy = 0;
    JS_FreeValue(ctx, x->self);
    free(x);
    return v;
}

static JSValue s3_pager_next(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    s3_pager_t* g = (s3_pager_t*)dyn_res_native(ctx, this_val, s3_pager_class_id);
    s3_next_t* x;
    JSValue p;
    (void)argc;
    (void)argv;
    if (!g)
        return hc_promise_rejected(ctx, JS_EXCEPTION);
    if (g->busy)
        return hc_promise_rejected(ctx, JS_ThrowTypeError(ctx, "S3Pager: await the pending next() first"));
    if (g->done)
        return hc_promise_resolved(ctx, s3_iter_result(ctx, JS_UNDEFINED, 1));
    x = (s3_next_t*)malloc(sizeof *x);
    if (!x)
        return hc_promise_rejected(ctx, JS_ThrowOutOfMemory(ctx));
    x->g = g;
    x->self = JS_DupValue(ctx, this_val);
    g->busy = 1;
    p = dyn_fiber_start(ctx, s3_next_entry, x);
    if (JS_IsException(p)) {
        g->busy = 0;
        JS_FreeValue(ctx, x->self);
        free(x);
    }
    return p;
}

static JSValue s3_pager_return(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    DynResource* r = dyn_res_get(ctx, this_val, s3_pager_class_id);
    (void)argc;
    (void)argv;
    if (!r)
        dyn_exc_drop(ctx);
    else if (r->native)
        ((s3_pager_t*)r->native)->done = 1;
    return hc_promise_resolved(ctx, s3_iter_result(ctx, JS_UNDEFINED, 1));
}

static JSValue s3_pager_self(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return JS_DupValue(ctx, this_val);
}

static const JSCFunctionListEntry s3_pager_proto[] = {
    JS_CFUNC_DEF("next", 0, s3_pager_next),
    JS_CFUNC_DEF("return", 0, s3_pager_return),
    JS_CFUNC_DEF("[Symbol.asyncIterator]", 0, s3_pager_self),
};

static JSValue s3_pager_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    (void)new_target;
    (void)argc;
    (void)argv;
    return JS_ThrowTypeError(ctx, "S3Pager: use client.paginateObjects() and friends");
}

JSValue s3_pager_new(JSContext* ctx, s3_op_t* op, int kind)
{
    s3_pager_t* g = (s3_pager_t*)calloc(1, sizeof *g);
    if (!g) {
        s3_op_free(op);
        return JS_ThrowOutOfMemory(ctx);
    }
    g->tmpl = *op;
    g->kind = kind;
    return dyn_res_wrap(ctx, JS_UNDEFINED, s3_pager_class_id, g, s3_pager_dispose);
}

int s3_pager_register(JSContext* ctx, JSModuleDef* m)
{
    return dyn_register_class(ctx, m, &s3_pager_class_id, &s3_pager_class, s3_pager_proto,
        (int)countof(s3_pager_proto), (JSCFunction*)s3_pager_ctor, "S3Pager");
}

int s3_body_register(JSContext* ctx, JSModuleDef* m)
{
    (void)m;
    return dyn_class_ensure(ctx, &s3_body_class_id, &s3_body_class) < 0 ? -1 : 0;
}
#endif
