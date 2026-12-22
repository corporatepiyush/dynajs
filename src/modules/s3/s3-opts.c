#include "s3-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_S3) && defined(CONFIG_NATIVE_MODULE_HTTP)

enum {
    S3_K_HDR,
    S3_K_DATE,
    S3_K_BOOLHDR,
    S3_K_META,
    S3_K_SSE,
    S3_K_SSECTX,
    S3_K_SSEC,
    S3_K_CSSEC,
    S3_K_RANGE,
    S3_K_QSTR,
    S3_K_QNUM,
    S3_K_QBOOL,
    S3_K_CHECKSUM,
    S3_K_CTYPE,
    S3_K_VERIFY,
    S3_K_LENGTH,
    S3_K_PARTSIZE,
    S3_K_CONC,
    S3_K_MAXBYTES,
    S3_K_EXPIRES,
    S3_K_QUIET
};

#define S3_F_CREATE 1
#define S3_F_PART 2
#define S3_F_COMPLETE 4
#define S3_F_ALL (S3_F_CREATE | S3_F_PART | S3_F_COMPLETE)

typedef struct {
    const char* name;
    const char* wire;
    uint8_t kind, flags;
    uint32_t ops;
} s3_opt_t;

#define O_WRITE (S3_O_PUT | S3_O_COPY | S3_O_CREATE | S3_O_UPLOAD)
#define O_READ (S3_O_GET | S3_O_HEAD | S3_O_BYTES)
#define O_SSEC (O_READ | O_WRITE | S3_O_PART | S3_O_PARTCOPY | S3_O_COMPLETE | S3_O_LISTPARTS)
#define O_COPYSRC (S3_O_COPY | S3_O_PARTCOPY)
#define O_ALL 0x3ffffu

static const s3_opt_t S3_OPTS[] = {
    { "contentType", "content-type", S3_K_HDR, S3_F_CREATE, O_WRITE | S3_O_PRESIGN },
    { "cacheControl", "cache-control", S3_K_HDR, S3_F_CREATE, O_WRITE },
    { "contentDisposition", "content-disposition", S3_K_HDR, S3_F_CREATE, O_WRITE },
    { "contentEncoding", "content-encoding", S3_K_HDR, S3_F_CREATE, O_WRITE },
    { "contentLanguage", "content-language", S3_K_HDR, S3_F_CREATE, O_WRITE },
    { "expires", "expires", S3_K_DATE, S3_F_CREATE, O_WRITE },
    { "storageClass", "x-amz-storage-class", S3_K_HDR, S3_F_CREATE, O_WRITE },
    { "acl", "x-amz-acl", S3_K_HDR, S3_F_CREATE, O_WRITE },
    { "tagging", "x-amz-tagging", S3_K_HDR, S3_F_CREATE, O_WRITE },
    { "websiteRedirectLocation", "x-amz-website-redirect-location", S3_K_HDR, S3_F_CREATE, O_WRITE },
    { "metadata", "x-amz-meta-", S3_K_META, S3_F_CREATE, O_WRITE },
    { "metadataDirective", "x-amz-metadata-directive", S3_K_HDR, 0, S3_O_COPY },
    { "taggingDirective", "x-amz-tagging-directive", S3_K_HDR, 0, S3_O_COPY },
    { "ifMatch", "if-match", S3_K_HDR, S3_F_COMPLETE, O_READ | S3_O_PUT | S3_O_DEL | S3_O_COMPLETE | S3_O_UPLOAD },
    { "ifNoneMatch", "if-none-match", S3_K_HDR, S3_F_COMPLETE, O_READ | S3_O_PUT | S3_O_COPY | S3_O_COMPLETE | S3_O_UPLOAD },
    { "ifModifiedSince", "if-modified-since", S3_K_DATE, 0, O_READ },
    { "ifUnmodifiedSince", "if-unmodified-since", S3_K_DATE, 0, O_READ },
    { "copySourceIfMatch", "x-amz-copy-source-if-match", S3_K_HDR, 0, O_COPYSRC },
    { "copySourceIfNoneMatch", "x-amz-copy-source-if-none-match", S3_K_HDR, 0, O_COPYSRC },
    { "copySourceIfModifiedSince", "x-amz-copy-source-if-modified-since", S3_K_DATE, 0, O_COPYSRC },
    { "copySourceIfUnmodifiedSince", "x-amz-copy-source-if-unmodified-since", S3_K_DATE, 0, O_COPYSRC },
    { "range", "range", S3_K_RANGE, 0, S3_O_GET | S3_O_BYTES | S3_O_PARTCOPY },
    { "expectedBucketOwner", "x-amz-expected-bucket-owner", S3_K_HDR, S3_F_ALL, O_ALL & ~(uint32_t)S3_O_PRESIGN },
    { "requestPayer", "x-amz-request-payer", S3_K_HDR, S3_F_ALL, O_ALL & ~(uint32_t)S3_O_PRESIGN },
    { "serverSideEncryption", "x-amz-server-side-encryption", S3_K_SSE, S3_F_CREATE, O_WRITE },
    { "sseKmsKeyId", "x-amz-server-side-encryption-aws-kms-key-id", S3_K_HDR, S3_F_CREATE, O_WRITE },
    { "bucketKeyEnabled", "x-amz-server-side-encryption-bucket-key-enabled", S3_K_BOOLHDR, S3_F_CREATE, O_WRITE },
    { "sseKmsEncryptionContext", "x-amz-server-side-encryption-context", S3_K_SSECTX, S3_F_CREATE, O_WRITE },
    { "sseCustomerKey", "x-amz-server-side-encryption-customer-", S3_K_SSEC, S3_F_ALL, O_SSEC },
    { "copySourceSSECustomerKey", "x-amz-copy-source-server-side-encryption-customer-", S3_K_CSSEC, 0, O_COPYSRC },
    { "bypassGovernanceRetention", "x-amz-bypass-governance-retention", S3_K_BOOLHDR, 0, S3_O_DEL | S3_O_DELMANY },
    { "mfa", "x-amz-mfa", S3_K_HDR, 0, S3_O_DEL | S3_O_DELMANY },
    { "checksumType", "x-amz-checksum-type", S3_K_CTYPE, S3_F_CREATE, S3_O_CREATE | S3_O_UPLOAD },
    { "versionId", "versionId", S3_K_QSTR, 0, O_READ | S3_O_DEL | S3_O_PRESIGN },
    { "partNumber", "partNumber", S3_K_QNUM, 0, O_READ | S3_O_PRESIGN },
    { "uploadId", "uploadId", S3_K_QSTR, 0, S3_O_PRESIGN },
    { "responseContentType", "response-content-type", S3_K_QSTR, 0, O_READ | S3_O_PRESIGN },
    { "responseContentDisposition", "response-content-disposition", S3_K_QSTR, 0, O_READ | S3_O_PRESIGN },
    { "responseContentEncoding", "response-content-encoding", S3_K_QSTR, 0, O_READ | S3_O_PRESIGN },
    { "responseContentLanguage", "response-content-language", S3_K_QSTR, 0, O_READ | S3_O_PRESIGN },
    { "responseCacheControl", "response-cache-control", S3_K_QSTR, 0, O_READ | S3_O_PRESIGN },
    { "responseExpires", "response-expires", S3_K_QSTR, 0, O_READ | S3_O_PRESIGN },
    { "prefix", "prefix", S3_K_QSTR, 0, S3_O_LIST | S3_O_LISTV | S3_O_LISTMPU },
    { "delimiter", "delimiter", S3_K_QSTR, 0, S3_O_LIST | S3_O_LISTV | S3_O_LISTMPU },
    { "maxKeys", "max-keys", S3_K_QNUM, 0, S3_O_LIST | S3_O_LISTV },
    { "continuationToken", "continuation-token", S3_K_QSTR, 0, S3_O_LIST },
    { "startAfter", "start-after", S3_K_QSTR, 0, S3_O_LIST },
    { "fetchOwner", "fetch-owner", S3_K_QBOOL, 0, S3_O_LIST },
    { "keyMarker", "key-marker", S3_K_QSTR, 0, S3_O_LISTV | S3_O_LISTMPU },
    { "versionIdMarker", "version-id-marker", S3_K_QSTR, 0, S3_O_LISTV },
    { "uploadIdMarker", "upload-id-marker", S3_K_QSTR, 0, S3_O_LISTMPU },
    { "maxUploads", "max-uploads", S3_K_QNUM, 0, S3_O_LISTMPU },
    { "maxParts", "max-parts", S3_K_QNUM, 0, S3_O_LISTPARTS },
    { "partNumberMarker", "part-number-marker", S3_K_QNUM, 0, S3_O_LISTPARTS },
    { "checksum", NULL, S3_K_CHECKSUM, 0, S3_O_PUT | S3_O_PART | S3_O_CREATE | S3_O_UPLOAD | S3_O_DELMANY },
    { "verifyChecksum", NULL, S3_K_VERIFY, 0, S3_O_GET | S3_O_BYTES },
    { "contentLength", NULL, S3_K_LENGTH, 0, S3_O_PUT | S3_O_PART | S3_O_UPLOAD },
    { "partSize", NULL, S3_K_PARTSIZE, 0, S3_O_UPLOAD },
    { "concurrency", NULL, S3_K_CONC, 0, S3_O_UPLOAD },
    { "maxBytes", NULL, S3_K_MAXBYTES, 0, S3_O_BYTES },
    { "expiresIn", NULL, S3_K_EXPIRES, 0, S3_O_PRESIGN },
    { "quiet", NULL, S3_K_QUIET, 0, S3_O_DELMANY },
};

void s3_opts_init(s3_opts_t* o, const s3_client_t* cl)
{
    memset(o, 0, sizeof *o);
    dyn_sb_init(&o->h);
    dyn_sb_init(&o->create);
    dyn_sb_init(&o->part);
    dyn_sb_init(&o->complete);
    dyn_sb_init(&o->query);
    o->sum_algo = cl->checksum;
    o->verify = cl->verify;
    o->content_length = -1;
    o->part_size = cl->part_size;
    o->concurrency = cl->concurrency;
    o->max_bytes = S3_BYTES_DEFAULT;
    o->expires_in = 900;
}

void s3_opts_free(s3_opts_t* o)
{
    dyn_sb_free(&o->h);
    dyn_sb_free(&o->create);
    dyn_sb_free(&o->part);
    dyn_sb_free(&o->complete);
    dyn_sb_free(&o->query);
}

void s3_query_join(dyn_sb_t* q, const char* s, size_t n)
{
    if (q->n && n)
        dyn_sb_putc(q, '&');
    dyn_sb_put(q, s, n);
    dyn_sb_putc(q, 0);
    if (!q->oom)
        q->n--;
}

void s3_query_add(dyn_sb_t* q, const char* name, const char* v, size_t n)
{
    if (q->n && !q->p[q->n - 1])
        q->n--;
    if (q->n)
        dyn_sb_putc(q, '&');
    dyn_sb_puts(q, name);
    dyn_sb_putc(q, '=');
    s3k_uri_encode(q, v, n, 0);
    dyn_sb_putc(q, 0);
    if (!q->oom)
        q->n--;
}

int s3_header_add(dyn_sb_t* h, const char* name, const char* v, size_t n)
{
    if (!httpk_value_ok(v, n))
        return -1;
    dyn_sb_puts(h, name);
    dyn_sb_put(h, ": ", 2);
    dyn_sb_put(h, v, n);
    dyn_sb_put(h, "\r\n", 2);
    return 0;
}

static int s3_emit(JSContext* ctx, s3_opts_t* o, const s3_opt_t* d, const char* name, const char* v, size_t n, const char* who)
{
    if (s3_header_add(&o->h, name, v, n)) {
        JS_ThrowTypeError(ctx, "%s: %s holds a character not allowed in a header", who, d->name);
        return -1;
    }
    if ((d->flags & S3_F_CREATE) && s3_header_add(&o->create, name, v, n))
        return -1;
    if ((d->flags & S3_F_PART) && s3_header_add(&o->part, name, v, n))
        return -1;
    if ((d->flags & S3_F_COMPLETE) && s3_header_add(&o->complete, name, v, n))
        return -1;
    return 0;
}

static char* s3_value_string(JSContext* ctx, JSValueConst v, const char* who, const char* name, size_t* n)
{
    char label[128];
    char* s;
    snprintf(label, sizeof label, "%s: %s", who, name);
    s = s3_dup_string(ctx, v, label, n);
    if (s && strlen(s) != *n) {
        free(s);
        JS_ThrowTypeError(ctx, "%s must not hold NUL", label);
        return NULL;
    }
    return s;
}

static int s3_value_int(JSContext* ctx, JSValueConst v, const char* who, const char* name, double lo, double hi, int64_t* out)
{
    double d = 0;
    if (!JS_IsNumber(v) || JS_ToFloat64(ctx, &d, v) || !(d >= lo && d <= hi) || d != (double)(int64_t)d) {
        JS_ThrowRangeError(ctx, "%s: %s must be an integer in %.0f..%.0f", who, name, lo, hi);
        return -1;
    }
    *out = (int64_t)d;
    return 0;
}

static int s3_value_bool(JSContext* ctx, JSValueConst v, const char* who, const char* name)
{
    if (!JS_IsBool(v)) {
        JS_ThrowTypeError(ctx, "%s: %s must be a boolean", who, name);
        return -1;
    }
    return JS_ToBool(ctx, v);
}

static int s3_range_ok(const char* s)
{
    const char* p;
    int a = 0, b = 0;
    if (strncmp(s, "bytes=", 6))
        return 0;
    for (p = s + 6; *p >= '0' && *p <= '9'; p++)
        a++;
    if (*p++ != '-')
        return 0;
    for (; *p >= '0' && *p <= '9'; p++)
        b++;
    return !*p && (a || b) && a <= 19 && b <= 19;
}

static int s3_opt_date(JSContext* ctx, s3_opts_t* o, const s3_opt_t* d, JSValueConst v, const char* who)
{
    char out[64];
    double ms = 0;
    if (JS_IsString(v)) {
        size_t n;
        char* s = s3_value_string(ctx, v, who, d->name, &n);
        int rc = s ? s3_emit(ctx, o, d, d->wire, s, n, who) : -1;
        free(s);
        return rc;
    }
    if (!JS_IsObject(v)) {
        JS_ThrowTypeError(ctx, "%s: %s must be a Date or an HTTP date string", who, d->name);
        return -1;
    }
    if (JS_ToFloat64(ctx, &ms, v))
        return -1;
    if (!(ms >= 0 && ms < 253402300800000.0)) {
        JS_ThrowRangeError(ctx, "%s: %s is not a valid date", who, d->name);
        return -1;
    }
    return s3_emit(ctx, o, d, d->wire, out, httpk_imf_fixdate((int64_t)(ms / 1000.0), out), who);
}

static int s3_opt_meta(JSContext* ctx, s3_opts_t* o, const s3_opt_t* d, JSValueConst v, const char* who)
{
    JSPropertyEnum* tab = NULL;
    uint32_t len = 0, i;
    int rc = 0;
    if (!JS_IsObject(v)) {
        JS_ThrowTypeError(ctx, "%s: metadata must be an object of strings", who);
        return -1;
    }
    if (JS_GetOwnPropertyNames(ctx, &tab, &len, v, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) < 0)
        return -1;
    for (i = 0; i < len && !rc; i++) {
        const char* k = dyn_nat_atom_key(ctx, tab[i].atom);
        JSValue item;
        char name[256];
        char* s = NULL;
        size_t n = 0, kn;
        if (!k) {
            rc = -1;
            break;
        }
        rc = -1;
        item = JS_GetProperty(ctx, v, tab[i].atom);
        if (JS_IsException(item))
            goto next;
        kn = strlen(k);
        if (!kn || kn > 200 || !httpk_name_ok(k, kn)) {
            JS_ThrowTypeError(ctx, "%s: metadata names must be HTTP tokens of at most 200 bytes", who);
            goto next;
        }
        s = s3_value_string(ctx, item, who, "metadata value", &n);
        if (!s)
            goto next;
        snprintf(name, sizeof name, "%s%s", d->wire, k);
        {
            char* p;
            for (p = name; *p; p++)
                if (*p >= 'A' && *p <= 'Z')
                    *p = (char)(*p + 32);
        }
        rc = s3_emit(ctx, o, d, name, s, n, who);
    next:
        free(s);
        JS_FreeValue(ctx, item);
        JS_FreeCString(ctx, k);
    }
    JS_FreePropertyEnum(ctx, tab, len);
    return rc;
}

static int s3_opt_ssec(JSContext* ctx, s3_opts_t* o, const s3_opt_t* d, JSValueConst v, const s3_client_t* cl, const char* who)
{
    const uint8_t* p;
    size_t n = 0;
    uint8_t key[32], md5[16];
    char b64[48], md[28], name[96];
    int rc = -1;
    int loopback = !strncmp(cl->host, "127.", 4) || !strcmp(cl->host, "localhost") || !strcmp(cl->host, "[::1]");
    if (!cl->https && !loopback) {
        JS_ThrowTypeError(ctx, "%s: SSE-C sends the key to the server: it needs an https endpoint", who);
        return -1;
    }
    if (s3_view(ctx, v, &p, &n))
        return -1;
    if (n != 32) {
        JS_ThrowRangeError(ctx, "%s: %s must be 32 bytes (AES-256)", who, d->name);
        return -1;
    }
    memcpy(key, p, 32);
    b64[dyn_codec_base64_encode(key, 32, b64)] = 0;
    dyn_md5(key, 32, md5);
    md[dyn_codec_base64_encode(md5, 16, md)] = 0;
    snprintf(name, sizeof name, "%salgorithm", d->wire);
    if (s3_emit(ctx, o, d, name, "AES256", 6, who))
        goto out;
    snprintf(name, sizeof name, "%skey", d->wire);
    if (s3_emit(ctx, o, d, name, b64, strlen(b64), who))
        goto out;
    snprintf(name, sizeof name, "%skey-md5", d->wire);
    if (s3_emit(ctx, o, d, name, md, strlen(md), who))
        goto out;
    if (d->kind == S3_K_SSEC)
        o->ssec = 1;
    rc = 0;
out:
    memset(key, 0, sizeof key);
    memset(b64, 0, sizeof b64);
    return rc;
}

static int s3_opt_context(JSContext* ctx, s3_opts_t* o, const s3_opt_t* d, JSValueConst v, const char* who)
{
    JSValue js;
    const char* s;
    size_t n = 0;
    char* b64;
    int rc = -1;
    if (!JS_IsObject(v)) {
        JS_ThrowTypeError(ctx, "%s: %s must be an object", who, d->name);
        return -1;
    }
    js = JS_JSONStringify(ctx, v, JS_UNDEFINED, JS_UNDEFINED);
    if (JS_IsException(js))
        return -1;
    s = JS_ToCStringLen(ctx, &n, js);
    JS_FreeValue(ctx, js);
    if (!s)
        return -1;
    b64 = (char*)malloc(dyn_codec_base64_encode_cap(n) + 1);
    if (b64) {
        size_t bn = dyn_codec_base64_encode((const uint8_t*)s, n, b64);
        rc = s3_emit(ctx, o, d, d->wire, b64, bn, who);
        free(b64);
    } else {
        JS_ThrowOutOfMemory(ctx);
    }
    JS_FreeCString(ctx, s);
    return rc;
}

static int s3_opt_one(JSContext* ctx, s3_opts_t* o, const s3_opt_t* d, JSValueConst v, const s3_client_t* cl, const char* who, int op)
{
    size_t n = 0;
    char* s = NULL;
    int64_t i = 0;
    int rc = -1, b;
    char num[24];
    switch (d->kind) {
    case S3_K_HDR:
    case S3_K_SSE:
    case S3_K_CTYPE:
        s = s3_value_string(ctx, v, who, d->name, &n);
        if (!s)
            return -1;
        if (d->kind == S3_K_SSE && strcmp(s, "AES256") && strcmp(s, "aws:kms") && strcmp(s, "aws:kms:dsse")) {
            JS_ThrowTypeError(ctx, "%s: serverSideEncryption must be AES256, aws:kms or aws:kms:dsse", who);
        } else if (d->kind == S3_K_CTYPE && strcmp(s, "FULL_OBJECT") && strcmp(s, "COMPOSITE")) {
            JS_ThrowTypeError(ctx, "%s: checksumType must be FULL_OBJECT or COMPOSITE", who);
        } else {
            if (d->kind == S3_K_CTYPE)
                o->full_object = !strcmp(s, "FULL_OBJECT");
            rc = s3_emit(ctx, o, d, d->wire, s, n, who);
        }
        break;
    case S3_K_RANGE:
        s = s3_value_string(ctx, v, who, d->name, &n);
        if (!s)
            return -1;
        if (!s3_range_ok(s)) {
            JS_ThrowTypeError(ctx, "%s: range must be one byte range, \"bytes=a-b\", \"bytes=a-\" or \"bytes=-n\"", who);
        } else {
            o->has_range = 1;
            rc = s3_emit(ctx, o, d, op == S3_O_PARTCOPY ? "x-amz-copy-source-range" : d->wire, s, n, who);
        }
        break;
    case S3_K_DATE:
        return s3_opt_date(ctx, o, d, v, who);
    case S3_K_BOOLHDR:
        b = s3_value_bool(ctx, v, who, d->name);
        return b < 0 ? -1 : s3_emit(ctx, o, d, d->wire, b ? "true" : "false", b ? 4 : 5, who);
    case S3_K_META:
        return s3_opt_meta(ctx, o, d, v, who);
    case S3_K_SSECTX:
        return s3_opt_context(ctx, o, d, v, who);
    case S3_K_SSEC:
    case S3_K_CSSEC:
        return s3_opt_ssec(ctx, o, d, v, cl, who);
    case S3_K_QSTR:
        s = s3_value_string(ctx, v, who, d->name, &n);
        if (!s)
            return -1;
        s3_query_add(&o->query, d->wire, s, n);
        rc = 0;
        break;
    case S3_K_QNUM:
        if (s3_value_int(ctx, v, who, d->name, 0, 2147483647.0, &i))
            return -1;
        if (!strcmp(d->name, "partNumber") && (i < 1 || i > S3_PARTS_MAX)) {
            JS_ThrowRangeError(ctx, "%s: partNumber must be in 1..10000", who);
            return -1;
        }
        snprintf(num, sizeof num, "%lld", (long long)i);
        s3_query_add(&o->query, d->wire, num, strlen(num));
        return 0;
    case S3_K_QBOOL:
        b = s3_value_bool(ctx, v, who, d->name);
        if (b < 0)
            return -1;
        s3_query_add(&o->query, d->wire, b ? "true" : "false", b ? 4 : 5);
        return 0;
    case S3_K_CHECKSUM:
        if (JS_IsBool(v) && !JS_ToBool(ctx, v)) {
            o->sum_algo = S3K_SUM_NONE;
            return 0;
        }
        s = s3_value_string(ctx, v, who, d->name, &n);
        if (!s)
            return -1;
        o->sum_algo = s3k_sum_by_name(s, n);
        if (!o->sum_algo)
            JS_ThrowTypeError(ctx, "%s: checksum must be CRC32, CRC32C, CRC64NVME, SHA1, SHA256 or false", who);
        else
            rc = 0;
        break;
    case S3_K_VERIFY:
        b = s3_value_bool(ctx, v, who, d->name);
        o->verify = b > 0;
        return b < 0 ? -1 : 0;
    case S3_K_QUIET:
        b = s3_value_bool(ctx, v, who, d->name);
        o->quiet = b > 0;
        return b < 0 ? -1 : 0;
    case S3_K_LENGTH:
        if (s3_value_int(ctx, v, who, d->name, 0, (double)S3_PUT_MAX, &i))
            return -1;
        o->content_length = i;
        return 0;
    case S3_K_PARTSIZE:
        if (s3_value_int(ctx, v, who, d->name, (double)S3_PART_MIN, (double)S3_PART_MAX, &i))
            return -1;
        o->part_size = (uint64_t)i;
        return 0;
    case S3_K_CONC:
        if (s3_value_int(ctx, v, who, d->name, 1, S3_CONC_MAX, &i))
            return -1;
        o->concurrency = (int)i;
        return 0;
    case S3_K_MAXBYTES:
        if (s3_value_int(ctx, v, who, d->name, 0, 9007199254740991.0, &i))
            return -1;
        o->max_bytes = (uint64_t)i;
        return 0;
    case S3_K_EXPIRES:
        if (s3_value_int(ctx, v, who, d->name, 1, S3_PRESIGN_MAX, &i))
            return -1;
        o->expires_in = i;
        return 0;
    default:
        break;
    }
    free(s);
    return rc;
}

int s3_opts_parse(JSContext* ctx, JSValueConst v, int op, const char* who, const s3_client_t* cl, s3_opts_t* o)
{
    JSPropertyEnum* tab = NULL;
    uint32_t len = 0, i;
    int rc = 0;
    if (JS_IsUndefined(v))
        return 0;
    if (!JS_IsObject(v)) {
        JS_ThrowTypeError(ctx, "%s: options must be an object", who);
        return -1;
    }
    if (JS_GetOwnPropertyNames(ctx, &tab, &len, v, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) < 0)
        return -1;
    for (i = 0; i < len && !rc; i++) {
        const char* k = dyn_nat_atom_key(ctx, tab[i].atom);
        const s3_opt_t* d = NULL;
        JSValue item;
        size_t j;
        if (!k) {
            rc = -1;
            break;
        }
        for (j = 0; j < countof(S3_OPTS); j++)
            if ((S3_OPTS[j].ops & (uint32_t)op) && !strcmp(S3_OPTS[j].name, k)) {
                d = &S3_OPTS[j];
                break;
            }
        if (!d) {
            JS_ThrowTypeError(ctx, "%s: unknown option \"%s\"", who, k);
            rc = -1;
        } else {
            item = JS_GetProperty(ctx, v, tab[i].atom);
            if (JS_IsException(item))
                rc = -1;
            else if (!JS_IsUndefined(item))
                rc = s3_opt_one(ctx, o, d, item, cl, who, op);
            JS_FreeValue(ctx, item);
        }
        JS_FreeCString(ctx, k);
    }
    JS_FreePropertyEnum(ctx, tab, len);
    if (!rc && (o->h.oom || o->create.oom || o->part.oom || o->complete.oom || o->query.oom)) {
        JS_ThrowOutOfMemory(ctx);
        rc = -1;
    }
    return rc;
}
#endif
