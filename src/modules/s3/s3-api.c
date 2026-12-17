#include "s3-internal.h"
#include "core/dyn-errstr.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_S3) && defined(CONFIG_NATIVE_MODULE_HTTP)

enum {
    S3_R_HEAD,
    S3_R_PUT,
    S3_R_PART,
    S3_R_STREAM,
    S3_R_BYTES,
    S3_R_SIMPLE,
    S3_R_DELMANY,
    S3_R_PAGE
};

typedef struct {
    s3_op_t op;
    int result;
    int verify;
    int partial;
    int page;
    int part_number;
    const char* root;
    int vfy_algo, vfy_ok;
} s3_job_t;

int s3_view(JSContext* ctx, JSValueConst v, const uint8_t** p, size_t* n)
{
    size_t off = 0, len = 0, bpe = 0, total = 0;
    int kind = JS_GetBufferKind(v);
    uint8_t* base;
    JSValue ab;
    if (kind == JS_BUFFER_KIND_BUFFER) {
        base = JS_GetArrayBuffer(ctx, &total, v);
        if (!base && JS_HasException(ctx))
            return -1;
        *p = base ? base : (const uint8_t*)"";
        *n = total;
        return 0;
    }
    ab = JS_GetArrayBufferView(ctx, v, &off, &len, &bpe);
    if (JS_IsException(ab))
        return -1;
    base = JS_GetArrayBuffer(ctx, &total, ab);
    JS_FreeValue(ctx, ab);
    if (!base && JS_HasException(ctx))
        return -1;
    if (off > total || len > total - off) {
        JS_ThrowRangeError(ctx, "typed array out of bounds");
        return -1;
    }
    *p = base ? base + off : (const uint8_t*)"";
    *n = len;
    return 0;
}

char* s3_dup_string(JSContext* ctx, JSValueConst v, const char* who, size_t* len)
{
    const char* s;
    char* out;
    size_t n = 0;
    if (!JS_IsString(v)) {
        JS_ThrowTypeError(ctx, "%s must be a string", who);
        return NULL;
    }
    s = JS_ToCStringLen(ctx, &n, v);
    if (!s)
        return NULL;
    if (dyn_wtf8_has_surrogate(s, n)) {
        JS_FreeCString(ctx, s);
        JS_ThrowTypeError(ctx, "%s holds a lone surrogate", who);
        return NULL;
    }
    out = (char*)malloc(n + 1);
    if (!out) {
        JS_FreeCString(ctx, s);
        JS_ThrowOutOfMemory(ctx);
        return NULL;
    }
    memcpy(out, s, n);
    out[n] = 0;
    JS_FreeCString(ctx, s);
    *len = n;
    return out;
}

char* s3_name_arg(JSContext* ctx, JSValueConst v, const char* who, size_t max, size_t* len)
{
    size_t n = 0, i;
    char* s = s3_dup_string(ctx, v, who, &n);
    if (!s)
        return NULL;
    if (!n || strlen(s) != n) {
        JS_ThrowTypeError(ctx, "%s must be non-empty and hold no NUL", who);
        goto fail;
    }
    if (n > max) {
        JS_ThrowRangeError(ctx, "%s is longer than %u bytes", who, (unsigned)max);
        goto fail;
    }
    if (max == 255)
        for (i = 0; i < n; i++)
            if ((unsigned char)s[i] <= 0x20 || s[i] == '/' || s[i] == '\\' || s[i] == '?' || s[i] == '#'
                || (unsigned char)s[i] == 0x7f) {
                JS_ThrowTypeError(ctx, "%s holds a character a bucket name cannot", who);
                goto fail;
            }
    if (len)
        *len = n;
    return s;
fail:
    free(s);
    return NULL;
}

static JSValueConst s3_arg(int argc, JSValueConst* argv, int i)
{
    return i < argc ? argv[i] : JS_UNDEFINED;
}

static s3_job_t* s3_job_new(JSContext* ctx, JSValueConst this_val, const char* method, int argc, JSValueConst* argv, int need_key)
{
    s3_client_t* cl = s3_client_this(ctx, this_val);
    s3_job_t* j;
    if (!cl)
        return NULL;
    j = (s3_job_t*)calloc(1, sizeof *j);
    if (!j) {
        JS_ThrowOutOfMemory(ctx);
        return NULL;
    }
    s3_op_init(&j->op, cl, method);
    j->op.bucket = s3_name_arg(ctx, s3_arg(argc, argv, 0), "S3: bucket", 255, NULL);
    if (!j->op.bucket)
        goto fail;
    if (need_key) {
        j->op.key = s3_name_arg(ctx, s3_arg(argc, argv, 1), "S3: key", S3_KEY_MAX, &j->op.key_len);
        if (!j->op.key)
            goto fail;
    }
    return j;
fail:
    s3_op_free(&j->op);
    free(j);
    return NULL;
}

static void s3_job_free(s3_job_t* j)
{
    s3_op_free(&j->op);
    free(j);
}

static int s3_closed_check(JSContext* ctx, const s3_client_t* cl)
{
    if (!atomic_load(&cl->closed))
        return 0;
    JS_ThrowTypeError(ctx, "use of a closed native resource");
    return -1;
}

static int s3_job_opts(JSContext* ctx, s3_job_t* j, JSValueConst v, int bit, const char* who, s3_opts_t* o)
{
    s3_opts_init(o, j->op.cl);
    if (s3_opts_parse(ctx, v, bit, who, j->op.cl, o) || s3_closed_check(ctx, j->op.cl))
        return -1;
    dyn_sb_put(&j->op.headers, o->h.p, o->h.n);
    s3_query_join(&j->op.query, o->query.p, o->query.n);
    if (j->op.headers.oom || j->op.query.oom) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    return 0;
}

static int s3_expected_sum(const hc_head_t* hd, char expect[S3K_SUM_B64_MAX])
{
    size_t n = 0;
    const char* t = hc_head_get(hd, "x-amz-checksum-type", &n);
    int a;
    if (t && n == 9 && !memcmp(t, "COMPOSITE", 9))
        return 0;
    for (a = 1; a < S3K_SUM_COUNT; a++) {
        const char* v = hc_head_get(hd, s3k_sum_header(a), &n);
        if (v && n < S3K_SUM_B64_MAX && !memchr(v, '-', n)) {
            memcpy(expect, v, n);
            expect[n] = 0;
            return a;
        }
    }
    return 0;
}

static JSValue s3_bytes_result(JSContext* ctx, s3_job_t* j)
{
    s3_op_t* op = &j->op;
    JSValue o, ab, u8, args[3];
    if (j->vfy_algo && !j->vfy_ok) {
        op->code = S3_E_CHECKSUM;
        snprintf(op->why, sizeof op->why, "the %s of the body does not match the response header", s3k_sum_name(j->vfy_algo));
        return s3_error_throw(ctx, op);
    }
    o = s3_result_head(ctx, op);
    if (JS_IsException(o))
        return o;
    if (op->resp.n) {
        ab = dyn_nat_ab_take(ctx, op->resp.p, op->resp.n);
        op->resp.p = NULL;
        op->resp.n = op->resp.cap = 0;
    } else {
        ab = JS_NewArrayBufferCopy(ctx, (const uint8_t*)"", 0);
    }
    if (JS_IsException(ab))
        goto fail;
    args[0] = ab;
    args[1] = args[2] = JS_UNDEFINED;
    u8 = JS_NewTypedArray(ctx, 3, args, JS_TYPED_ARRAY_UINT8);
    JS_FreeValue(ctx, ab);
    if (s3_set(ctx, o, "body", u8))
        goto fail;
    return o;
fail:
    JS_FreeValue(ctx, o);
    return JS_EXCEPTION;
}

static JSValue s3_put_result(JSContext* ctx, s3_op_t* op, int part_number)
{
    JSValue o = s3_result_head(ctx, op);
    size_t n = 0;
    if (JS_IsException(o))
        return o;
    if (op->sum_algo && op->sum_b64[0] && !hc_head_get(&op->hd, s3k_sum_header(op->sum_algo), &n)) {
        char name[24];
        snprintf(name, sizeof name, "checksum%s", s3k_sum_name(op->sum_algo));
        if (s3_set(ctx, o, name, JS_NewString(ctx, op->sum_b64)))
            goto fail;
    }
    if (part_number && s3_set(ctx, o, "partNumber", JS_NewInt32(ctx, part_number)))
        goto fail;
    return o;
fail:
    JS_FreeValue(ctx, o);
    return JS_EXCEPTION;
}

static void s3_job_post(s3_job_t* j)
{
    s3_op_t* op = &j->op;
    char expect[S3K_SUM_B64_MAX], got[S3K_SUM_B64_MAX];
    s3k_sum_t sum;
    if (!s3_op_ok(op))
        return;
    if (j->result == S3_R_SIMPLE || j->result == S3_R_DELMANY || j->result == S3_R_PAGE)
        s3_op_preparse(op);
    if (j->result != S3_R_BYTES || !j->verify || j->partial || op->status != 200)
        return;
    j->vfy_algo = s3_expected_sum(&op->hd, expect);
    if (!j->vfy_algo)
        return;
    s3k_sum_init(&sum, j->vfy_algo);
    s3k_sum_update(&sum, (const uint8_t*)op->resp.p, op->resp.n);
    s3k_sum_b64(&sum, got);
    j->vfy_ok = !strcmp(got, expect);
}

static JSValue s3_job_entry(JSContext* ctx, void* arg)
{
    s3_job_t* j = (s3_job_t*)arg;
    JSValue v;
    dyn_fiber_offload();
    s3_exec(&j->op);
    s3_job_post(j);
    dyn_fiber_onjs();
    if (!s3_op_ok(&j->op)) {
        v = s3_error_throw(ctx, &j->op);
    } else {
        switch (j->result) {
        case S3_R_PUT:
        case S3_R_PART:
            v = s3_put_result(ctx, &j->op, j->part_number);
            break;
        case S3_R_STREAM:
            v = s3_result_head(ctx, &j->op);
            if (!JS_IsException(v)) {
                JSValue body = s3_body_stream(ctx, &j->op, j->verify && !j->partial);
                if (s3_set(ctx, v, "body", body)) {
                    JS_FreeValue(ctx, v);
                    v = JS_EXCEPTION;
                }
            }
            break;
        case S3_R_BYTES:
            v = s3_bytes_result(ctx, j);
            break;
        case S3_R_SIMPLE:
            v = s3_result_simple(ctx, &j->op, j->root);
            if (!JS_IsException(v) && j->part_number && s3_set(ctx, v, "partNumber", JS_NewInt32(ctx, j->part_number))) {
                JS_FreeValue(ctx, v);
                v = JS_EXCEPTION;
            }
            break;
        case S3_R_DELMANY:
            v = s3_result_delete(ctx, &j->op);
            break;
        case S3_R_PAGE:
            v = s3_result_page(ctx, &j->op, j->page, NULL, NULL, NULL);
            break;
        default:
            v = s3_result_head(ctx, &j->op);
            break;
        }
    }
    s3_job_free(j);
    return v;
}

static JSValue s3_job_start(JSContext* ctx, s3_job_t* j)
{
    JSValue p = dyn_fiber_start(ctx, s3_job_entry, j);
    if (JS_IsException(p))
        s3_job_free(j);
    return p;
}

static int s3_is_stream(JSContext* ctx, JSValueConst v)
{
    JSValue f;
    int is;
    if (!JS_IsObject(v))
        return 0;
    f = JS_GetPropertyStr(ctx, v, "getReader");
    if (JS_IsException(f))
        return -1;
    is = JS_IsFunction(ctx, f);
    JS_FreeValue(ctx, f);
    return is;
}

static int s3_body_arg(JSContext* ctx, JSValueConst v, s3_op_t* op, const char* who)
{
    const uint8_t* p = NULL;
    size_t n = 0;
    const char* s = NULL;
    int stream;
    if (JS_IsString(v)) {
        s = JS_ToCStringLen(ctx, &n, v);
        if (!s)
            return -1;
        if (dyn_wtf8_has_surrogate(s, n)) {
            JS_FreeCString(ctx, s);
            JS_ThrowTypeError(ctx, "%s: the body string holds a lone surrogate", who);
            return -1;
        }
        p = (const uint8_t*)s;
    } else if (JS_IsObject(v) && JS_GetBufferKind(v) != 0) {
        if (s3_view(ctx, v, &p, &n))
            return -1;
    } else {
        stream = s3_is_stream(ctx, v);
        if (stream < 0)
            return -1;
        if (stream)
            return 1;
        JS_ThrowTypeError(ctx, "%s: the body must be a string, an ArrayBuffer, a view or a ReadableStream", who);
        return -1;
    }
    if (n > S3_PUT_MAX) {
        JS_FreeCString(ctx, s);
        JS_ThrowRangeError(ctx, "%s: one request carries at most 5 GiB", who);
        return -1;
    }
    op->body.own = (uint8_t*)malloc(n ? n : 1);
    if (op->body.own)
        memcpy(op->body.own, p, n);
    JS_FreeCString(ctx, s);
    if (!op->body.own) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    op->body.kind = S3_BODY_BYTES;
    op->body.data = op->body.own;
    op->body.len = n;
    return 0;
}

static int s3_file_arg(JSContext* ctx, JSValueConst v, s3_op_t* op, uint64_t max, const char* who)
{
    size_t n = 0;
    struct stat st;
    char* path = s3_dup_string(ctx, v, "S3: path", &n);
    if (!path)
        return -1;
    if (!n || strlen(path) != n) {
        free(path);
        JS_ThrowTypeError(ctx, "%s: the path must be non-empty and hold no NUL", who);
        return -1;
    }
    op->body.fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (op->body.fd < 0 || fstat(op->body.fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        JS_ThrowTypeError(ctx, "%s: cannot open \"%.200s\" as a regular file: %s", who, path, dyn_errstr(errno));
        free(path);
        return -1;
    }
    free(path);
    if ((uint64_t)st.st_size > max) {
        JS_ThrowRangeError(ctx, "%s: the file is larger than the limit", who);
        return -1;
    }
    op->body.kind = S3_BODY_FILE;
    op->body.len = (uint64_t)st.st_size;
    return 0;
}

static JSValue s3_get_like(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, const char* method, int bit, int result, const char* who)
{
    s3_job_t* j = s3_job_new(ctx, this_val, method, argc, argv, 1);
    s3_opts_t o;
    if (!j)
        return JS_EXCEPTION;
    j->result = result;
    if (s3_job_opts(ctx, j, s3_arg(argc, argv, 2), bit, who, &o))
        goto fail;
    j->verify = o.verify && result != S3_R_HEAD;
    j->partial = o.has_range;
    if (j->verify && s3_header_add(&j->op.headers, "x-amz-checksum-mode", "ENABLED", 7))
        goto fail;
    if (result == S3_R_STREAM)
        j->op.stream_out = 1;
    if (result == S3_R_BYTES)
        j->op.max_resp = o.max_bytes ? o.max_bytes : 1;
    s3_opts_free(&o);
    return s3_job_start(ctx, j);
fail:
    s3_opts_free(&o);
    s3_job_free(j);
    return JS_EXCEPTION;
}

static JSValue s3_get_object(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    return s3_get_like(ctx, this_val, argc, argv, "GET", S3_O_GET, S3_R_STREAM, "getObject");
}

static JSValue s3_get_bytes(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    return s3_get_like(ctx, this_val, argc, argv, "GET", S3_O_BYTES, S3_R_BYTES, "getObjectBytes");
}

static JSValue s3_head_object(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    return s3_get_like(ctx, this_val, argc, argv, "HEAD", S3_O_HEAD, S3_R_HEAD, "headObject");
}

static JSValue s3_delete_object(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    return s3_get_like(ctx, this_val, argc, argv, "DELETE", S3_O_DEL, S3_R_HEAD, "deleteObject");
}

enum { S3_PUT_BODY,
    S3_PUT_FILE,
    S3_PUT_UPLOAD,
    S3_PUT_UPLOAD_FILE };

static JSValue s3_put_common(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int mode, const char* who)
{
    s3_job_t* j = s3_job_new(ctx, this_val, "PUT", argc, argv, 1);
    s3_opts_t o;
    int stream = 0, upload = mode == S3_PUT_UPLOAD || mode == S3_PUT_UPLOAD_FILE;
    JSValueConst body = s3_arg(argc, argv, 2);
    JSValue r;
    if (!j)
        return JS_EXCEPTION;
    s3_opts_init(&o, j->op.cl);
    s3_opts_free(&o);
    if (mode == S3_PUT_FILE || mode == S3_PUT_UPLOAD_FILE) {
        if (s3_file_arg(ctx, body, &j->op, upload ? S3_PART_MAX * S3_PARTS_MAX : S3_PUT_MAX, who))
            goto fail_noopts;
    } else {
        stream = s3_body_arg(ctx, body, &j->op, who);
        if (stream < 0)
            goto fail_noopts;
    }
    if (s3_job_opts(ctx, j, s3_arg(argc, argv, 3), upload ? S3_O_UPLOAD : S3_O_PUT, who, &o))
        goto fail;
    j->op.sum_algo = o.sum_algo;
    j->result = S3_R_PUT;
    if (stream) {
        if (!upload && o.content_length < 0) {
            JS_ThrowTypeError(ctx, "%s: a stream body needs options.contentLength (or use upload())", who);
            goto fail;
        }
        r = upload ? s3_start_upload(ctx, &j->op, body, &o) : s3_start_put_stream(ctx, &j->op, body, &o);
        free(j);
        s3_opts_free(&o);
        return r;
    }
    if (o.content_length >= 0 && (uint64_t)o.content_length != j->op.body.len) {
        JS_ThrowRangeError(ctx, "%s: contentLength does not match the body", who);
        goto fail;
    }
    if (upload) {
        r = s3_start_upload(ctx, &j->op, JS_UNDEFINED, &o);
        free(j);
        s3_opts_free(&o);
        return r;
    }
    s3_opts_free(&o);
    return s3_job_start(ctx, j);
fail:
    s3_opts_free(&o);
fail_noopts:
    s3_job_free(j);
    return JS_EXCEPTION;
}

static JSValue s3_put_object(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    return s3_put_common(ctx, this_val, argc, argv, S3_PUT_BODY, "putObject");
}

static JSValue s3_put_file(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    return s3_put_common(ctx, this_val, argc, argv, S3_PUT_FILE, "putFile");
}

static JSValue s3_upload_body(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    return s3_put_common(ctx, this_val, argc, argv, S3_PUT_UPLOAD, "upload");
}

static JSValue s3_upload_file(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    return s3_put_common(ctx, this_val, argc, argv, S3_PUT_UPLOAD_FILE, "uploadFile");
}

static int s3_copy_source(JSContext* ctx, JSValueConst v, s3_op_t* op, const char* who)
{
    static const char* const keys[] = { "bucket", "key", "versionId" };
    char* part[3] = { NULL, NULL, NULL };
    size_t len[3] = { 0, 0, 0 };
    dyn_sb_t h;
    int i, rc = -1;
    dyn_sb_init(&h);
    if (!JS_IsObject(v)) {
        JS_ThrowTypeError(ctx, "%s: source must be { bucket, key, versionId? }", who);
        goto out;
    }
    if (dyn_opts_strict(ctx, v, keys, 3))
        goto out;
    for (i = 0; i < 3; i++) {
        JSValue x;
        if (dyn_get(ctx, v, keys[i], &x))
            goto out;
        if (!JS_IsUndefined(x) || i < 2) {
            part[i] = s3_name_arg(ctx, x, i == 0 ? "S3: source.bucket" : i == 1 ? "S3: source.key"
                                                                          : "S3: source.versionId",
                i == 0 ? 255 : S3_KEY_MAX, &len[i]);
            JS_FreeValue(ctx, x);
            if (!part[i])
                goto out;
        }
    }
    dyn_sb_puts(&h, "/");
    s3k_uri_encode(&h, part[0], len[0], 0);
    dyn_sb_putc(&h, '/');
    s3k_uri_encode(&h, part[1], len[1], 1);
    if (part[2]) {
        dyn_sb_puts(&h, "?versionId=");
        s3k_uri_encode(&h, part[2], len[2], 0);
    }
    if (h.oom || s3_header_add(&op->headers, "x-amz-copy-source", h.p, h.n)) {
        JS_ThrowOutOfMemory(ctx);
        goto out;
    }
    rc = 0;
out:
    for (i = 0; i < 3; i++)
        free(part[i]);
    dyn_sb_free(&h);
    return rc;
}

static JSValue s3_copy_object(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    s3_job_t* j = s3_job_new(ctx, this_val, "PUT", argc, argv, 1);
    s3_opts_t o;
    if (!j)
        return JS_EXCEPTION;
    if (s3_copy_source(ctx, s3_arg(argc, argv, 2), &j->op, "copyObject"))
        goto fail;
    if (s3_job_opts(ctx, j, s3_arg(argc, argv, 3), S3_O_COPY, "copyObject", &o)) {
        s3_opts_free(&o);
        goto fail;
    }
    s3_opts_free(&o);
    j->result = S3_R_SIMPLE;
    j->root = "CopyObjectResult";
    j->op.embedded_error = 1;
    return s3_job_start(ctx, j);
fail:
    s3_job_free(j);
    return JS_EXCEPTION;
}

static int s3_upload_id(JSContext* ctx, JSValueConst v, s3_op_t* op)
{
    size_t n = 0;
    char* id = s3_name_arg(ctx, v, "S3: uploadId", S3_KEY_MAX, &n);
    if (!id)
        return -1;
    s3_query_add(&op->query, "uploadId", id, n);
    free(id);
    return 0;
}

int s3_part_number(JSContext* ctx, JSValueConst v, int* out)
{
    double d = 0;
    if (!JS_IsNumber(v) || JS_ToFloat64(ctx, &d, v) || !(d >= 1 && d <= S3_PARTS_MAX) || d != (double)(int)d) {
        JS_ThrowRangeError(ctx, "S3: partNumber must be an integer in 1..10000");
        return -1;
    }
    *out = (int)d;
    return 0;
}

static s3_job_t* s3_part_job(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    s3_job_t* j = s3_job_new(ctx, this_val, "PUT", argc, argv, 1);
    char num[16];
    if (!j)
        return NULL;
    if (s3_upload_id(ctx, s3_arg(argc, argv, 2), &j->op) || s3_part_number(ctx, s3_arg(argc, argv, 3), &j->part_number)) {
        s3_job_free(j);
        return NULL;
    }
    snprintf(num, sizeof num, "%d", j->part_number);
    s3_query_add(&j->op.query, "partNumber", num, strlen(num));
    return j;
}

static JSValue s3_upload_part(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    s3_job_t* j = s3_part_job(ctx, this_val, argc, argv);
    s3_opts_t o;
    int stream;
    JSValue r;
    if (!j)
        return JS_EXCEPTION;
    stream = s3_body_arg(ctx, s3_arg(argc, argv, 4), &j->op, "uploadPart");
    if (stream < 0) {
        s3_job_free(j);
        return JS_EXCEPTION;
    }
    if (s3_job_opts(ctx, j, s3_arg(argc, argv, 5), S3_O_PART, "uploadPart", &o))
        goto fail;
    j->op.sum_algo = o.sum_algo;
    j->result = S3_R_PART;
    if (stream) {
        if (o.content_length < 0) {
            JS_ThrowTypeError(ctx, "uploadPart: a stream body needs options.contentLength");
            goto fail;
        }
        r = s3_start_put_stream(ctx, &j->op, s3_arg(argc, argv, 4), &o);
        free(j);
        s3_opts_free(&o);
        return r;
    }
    s3_opts_free(&o);
    return s3_job_start(ctx, j);
fail:
    s3_opts_free(&o);
    s3_job_free(j);
    return JS_EXCEPTION;
}

static JSValue s3_upload_part_copy(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    s3_job_t* j = s3_part_job(ctx, this_val, argc, argv);
    s3_opts_t o;
    if (!j)
        return JS_EXCEPTION;
    if (s3_copy_source(ctx, s3_arg(argc, argv, 4), &j->op, "uploadPartCopy"))
        goto fail;
    if (s3_job_opts(ctx, j, s3_arg(argc, argv, 5), S3_O_PARTCOPY, "uploadPartCopy", &o)) {
        s3_opts_free(&o);
        goto fail;
    }
    s3_opts_free(&o);
    j->result = S3_R_SIMPLE;
    j->root = "CopyPartResult";
    j->op.embedded_error = 1;
    return s3_job_start(ctx, j);
fail:
    s3_job_free(j);
    return JS_EXCEPTION;
}

static JSValue s3_create_mpu(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    s3_job_t* j = s3_job_new(ctx, this_val, "POST", argc, argv, 1);
    s3_opts_t o;
    if (!j)
        return JS_EXCEPTION;
    s3_query_add(&j->op.query, "uploads", "", 0);
    if (s3_job_opts(ctx, j, s3_arg(argc, argv, 2), S3_O_CREATE, "createMultipartUpload", &o))
        goto fail;
    if (o.sum_algo) {
        const char* name = s3k_sum_name(o.sum_algo);
        if (s3_header_add(&j->op.headers, "x-amz-checksum-algorithm", name, strlen(name))
            || (o.sum_algo == S3K_SUM_CRC64NVME && !o.full_object && s3_header_add(&j->op.headers, "x-amz-checksum-type", "FULL_OBJECT", 11)))
            goto fail;
    }
    s3_opts_free(&o);
    j->result = S3_R_SIMPLE;
    j->root = "InitiateMultipartUploadResult";
    return s3_job_start(ctx, j);
fail:
    s3_opts_free(&o);
    s3_job_free(j);
    return JS_EXCEPTION;
}

static void s3_take_xml(s3_op_t* op, dyn_sb_t* xml)
{
    op->body.kind = S3_BODY_BYTES;
    op->body.own = (uint8_t*)xml->p;
    op->body.data = op->body.own;
    op->body.len = xml->n;
    xml->p = NULL;
    xml->n = xml->cap = 0;
}

static JSValue s3_complete_mpu(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    s3_job_t* j = s3_job_new(ctx, this_val, "POST", argc, argv, 1);
    s3_opts_t o;
    dyn_sb_t xml;
    if (!j)
        return JS_EXCEPTION;
    dyn_sb_init(&xml);
    if (s3_upload_id(ctx, s3_arg(argc, argv, 2), &j->op) || s3_parts_xml(ctx, s3_arg(argc, argv, 3), &xml))
        goto fail;
    s3_take_xml(&j->op, &xml);
    if (s3_job_opts(ctx, j, s3_arg(argc, argv, 4), S3_O_COMPLETE, "completeMultipartUpload", &o)) {
        s3_opts_free(&o);
        goto fail;
    }
    s3_opts_free(&o);
    j->result = S3_R_SIMPLE;
    j->root = "CompleteMultipartUploadResult";
    j->op.embedded_error = 1;
    return s3_job_start(ctx, j);
fail:
    dyn_sb_free(&xml);
    s3_job_free(j);
    return JS_EXCEPTION;
}

static JSValue s3_abort_mpu(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    s3_job_t* j = s3_job_new(ctx, this_val, "DELETE", argc, argv, 1);
    s3_opts_t o;
    if (!j)
        return JS_EXCEPTION;
    if (s3_upload_id(ctx, s3_arg(argc, argv, 2), &j->op))
        goto fail;
    if (s3_job_opts(ctx, j, s3_arg(argc, argv, 3), S3_O_ABORT, "abortMultipartUpload", &o)) {
        s3_opts_free(&o);
        goto fail;
    }
    s3_opts_free(&o);
    j->result = S3_R_HEAD;
    return s3_job_start(ctx, j);
fail:
    s3_job_free(j);
    return JS_EXCEPTION;
}

static JSValue s3_delete_objects(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    s3_job_t* j = s3_job_new(ctx, this_val, "POST", argc, argv, 0);
    s3_opts_t o;
    dyn_sb_t xml;
    if (!j)
        return JS_EXCEPTION;
    dyn_sb_init(&xml);
    s3_query_add(&j->op.query, "delete", "", 0);
    if (s3_job_opts(ctx, j, s3_arg(argc, argv, 2), S3_O_DELMANY, "deleteObjects", &o)) {
        s3_opts_free(&o);
        goto fail;
    }
    j->op.sum_algo = o.sum_algo;
    j->op.want_md5 = 1;
    {
        int quiet = o.quiet;
        s3_opts_free(&o);
        if (s3_delete_xml(ctx, s3_arg(argc, argv, 1), quiet, &xml) || s3_closed_check(ctx, j->op.cl))
            goto fail;
    }
    s3_take_xml(&j->op, &xml);
    j->result = S3_R_DELMANY;
    j->op.embedded_error = 1;
    return s3_job_start(ctx, j);
fail:
    dyn_sb_free(&xml);
    s3_job_free(j);
    return JS_EXCEPTION;
}

enum { S3_PG_OBJECTS,
    S3_PG_VERSIONS,
    S3_PG_PARTS,
    S3_PG_UPLOADS };

static s3_job_t* s3_list_job(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int kind, const char* who)
{
    static const int bits[] = { S3_O_LIST, S3_O_LISTV, S3_O_LISTPARTS, S3_O_LISTMPU };
    s3_job_t* j = s3_job_new(ctx, this_val, "GET", argc, argv, kind == S3_PG_PARTS);
    s3_opts_t o;
    int at = 1;
    if (!j)
        return NULL;
    switch (kind) {
    case S3_PG_OBJECTS:
        s3_query_add(&j->op.query, "list-type", "2", 1);
        s3_query_add(&j->op.query, "encoding-type", "url", 3);
        break;
    case S3_PG_VERSIONS:
        s3_query_add(&j->op.query, "versions", "", 0);
        s3_query_add(&j->op.query, "encoding-type", "url", 3);
        break;
    case S3_PG_PARTS:
        if (s3_upload_id(ctx, s3_arg(argc, argv, 2), &j->op))
            goto fail;
        at = 3;
        break;
    default:
        s3_query_add(&j->op.query, "uploads", "", 0);
        s3_query_add(&j->op.query, "encoding-type", "url", 3);
        break;
    }
    if (s3_job_opts(ctx, j, s3_arg(argc, argv, at), bits[kind], who, &o)) {
        s3_opts_free(&o);
        goto fail;
    }
    s3_opts_free(&o);
    j->result = S3_R_PAGE;
    j->page = kind;
    return j;
fail:
    s3_job_free(j);
    return NULL;
}

static JSValue s3_list_magic(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    static const char* const names[] = { "listObjectsV2", "listObjectVersions", "listParts", "listMultipartUploads" };
    s3_job_t* j = s3_list_job(ctx, this_val, argc, argv, magic, names[magic]);
    return j ? s3_job_start(ctx, j) : JS_EXCEPTION;
}

static JSValue s3_paginate_magic(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    static const char* const names[] = { "paginateObjects", "paginateVersions", "paginateParts", "paginateUploads" };
    s3_job_t* j = s3_list_job(ctx, this_val, argc, argv, magic, names[magic]);
    JSValue r;
    if (!j)
        return JS_EXCEPTION;
    r = s3_pager_new(ctx, &j->op, magic);
    free(j);
    return r;
}

typedef struct {
    s3_op_t op;
    int64_t expires;
} s3_presign_t;

static JSValue s3_presign_entry(JSContext* ctx, void* arg)
{
    s3_presign_t* p = (s3_presign_t*)arg;
    s3_op_t* op = &p->op;
    s3_client_t* cl = op->cl;
    dyn_sb_t host, path, q, url;
    s3_creds_t cr;
    JSValue v;
    char date[17];
    int rc = -1, got;
    dyn_sb_init(&host);
    dyn_sb_init(&path);
    dyn_sb_init(&q);
    dyn_sb_init(&url);
    dyn_fiber_offload();
    got = s3_creds_get(cl, &cr, op->why, sizeof op->why);
    dyn_fiber_onjs();
    if (got) {
        op->code = S3_E_CREDS;
        v = s3_error_throw(ctx, op);
        goto out;
    }
    if (s3_target(cl, op->bucket, op->key, op->key_len, &host, &path) == 0) {
        dyn_sb_puts(&url, cl->https ? "https://" : "http://");
        dyn_sb_puts(&url, host.p);
        dyn_sb_puts(&url, path.p);
        if (!cr.ak) {
            if (op->query.n) {
                dyn_sb_putc(&url, '?');
                dyn_sb_put(&url, op->query.p, op->query.n);
            }
            rc = 0;
        } else {
            s3k_cred_t c = { cr.ak, cr.sk, cl->region, "s3" };
            s3k_req_t r = { op->method, path.p, op->query.n ? op->query.p : "", host.p, op->headers.p, op->headers.n, "UNSIGNED-PAYLOAD" };
            s3k_amz_date((int64_t)time(NULL) + cl->skew_s, date);
            rc = s3k_presign(&c, &r, cr.token, date, p->expires, &q);
            dyn_sb_putc(&url, '?');
            dyn_sb_put(&url, q.p, q.n);
        }
    }
    s3_creds_free(&cr);
    v = rc || url.oom ? JS_ThrowOutOfMemory(ctx) : JS_NewStringLen(ctx, url.p, url.n);
out:
    dyn_sb_free(&host);
    dyn_sb_free(&path);
    dyn_sb_free(&q);
    dyn_sb_free(&url);
    s3_op_free(op);
    free(p);
    return v;
}

static JSValue s3_presign(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const methods[] = { "GET", "PUT", "HEAD", "DELETE", "POST" };
    s3_client_t* cl = s3_client_this(ctx, this_val);
    s3_presign_t* p;
    s3_opts_t o;
    const char* m;
    size_t i;
    JSValue r;
    if (!cl)
        return JS_EXCEPTION;
    m = dyn_nat_cstring_nonul(ctx, s3_arg(argc, argv, 0), "presign: method");
    if (!m)
        return JS_EXCEPTION;
    for (i = 0; i < countof(methods); i++)
        if (!strcmp(m, methods[i]))
            break;
    JS_FreeCString(ctx, m);
    if (i == countof(methods))
        return JS_ThrowTypeError(ctx, "presign: method must be GET, PUT, HEAD, DELETE or POST");
    cl = s3_client_this(ctx, this_val);
    if (!cl)
        return JS_EXCEPTION;
    p = (s3_presign_t*)calloc(1, sizeof *p);
    if (!p)
        return JS_ThrowOutOfMemory(ctx);
    s3_op_init(&p->op, cl, methods[i]);
    p->op.bucket = s3_name_arg(ctx, s3_arg(argc, argv, 1), "S3: bucket", 255, NULL);
    if (!p->op.bucket)
        goto fail;
    p->op.key = s3_name_arg(ctx, s3_arg(argc, argv, 2), "S3: key", S3_KEY_MAX, &p->op.key_len);
    if (!p->op.key)
        goto fail;
    s3_opts_init(&o, p->op.cl);
    if (s3_opts_parse(ctx, s3_arg(argc, argv, 3), S3_O_PRESIGN, "presign", p->op.cl, &o) || s3_closed_check(ctx, p->op.cl)) {
        s3_opts_free(&o);
        goto fail;
    }
    dyn_sb_put(&p->op.headers, o.h.p, o.h.n);
    s3_query_join(&p->op.query, o.query.p, o.query.n);
    p->expires = o.expires_in;
    s3_opts_free(&o);
    r = dyn_fiber_start(ctx, s3_presign_entry, p);
    if (JS_IsException(r)) {
        s3_op_free(&p->op);
        free(p);
    }
    return r;
fail:
    s3_op_free(&p->op);
    free(p);
    return JS_EXCEPTION;
}

const JSCFunctionListEntry s3_client_methods[] = {
    JS_CFUNC_DEF("getObject", 2, s3_get_object),
    JS_CFUNC_DEF("getObjectBytes", 2, s3_get_bytes),
    JS_CFUNC_DEF("headObject", 2, s3_head_object),
    JS_CFUNC_DEF("putObject", 3, s3_put_object),
    JS_CFUNC_DEF("putFile", 3, s3_put_file),
    JS_CFUNC_DEF("upload", 3, s3_upload_body),
    JS_CFUNC_DEF("uploadFile", 3, s3_upload_file),
    JS_CFUNC_DEF("deleteObject", 2, s3_delete_object),
    JS_CFUNC_DEF("deleteObjects", 2, s3_delete_objects),
    JS_CFUNC_DEF("copyObject", 3, s3_copy_object),
    JS_CFUNC_DEF("createMultipartUpload", 2, s3_create_mpu),
    JS_CFUNC_DEF("uploadPart", 5, s3_upload_part),
    JS_CFUNC_DEF("uploadPartCopy", 5, s3_upload_part_copy),
    JS_CFUNC_DEF("completeMultipartUpload", 4, s3_complete_mpu),
    JS_CFUNC_DEF("abortMultipartUpload", 3, s3_abort_mpu),
    JS_CFUNC_MAGIC_DEF("listObjectsV2", 1, s3_list_magic, S3_PG_OBJECTS),
    JS_CFUNC_MAGIC_DEF("listObjectVersions", 1, s3_list_magic, S3_PG_VERSIONS),
    JS_CFUNC_MAGIC_DEF("listParts", 3, s3_list_magic, S3_PG_PARTS),
    JS_CFUNC_MAGIC_DEF("listMultipartUploads", 1, s3_list_magic, S3_PG_UPLOADS),
    JS_CFUNC_MAGIC_DEF("paginateObjects", 1, s3_paginate_magic, S3_PG_OBJECTS),
    JS_CFUNC_MAGIC_DEF("paginateVersions", 1, s3_paginate_magic, S3_PG_VERSIONS),
    JS_CFUNC_MAGIC_DEF("paginateParts", 3, s3_paginate_magic, S3_PG_PARTS),
    JS_CFUNC_MAGIC_DEF("paginateUploads", 1, s3_paginate_magic, S3_PG_UPLOADS),
    JS_CFUNC_DEF("presign", 3, s3_presign),
};
const int s3_client_nmethods = (int)countof(s3_client_methods);
#endif
