#include "s3-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_S3) && defined(CONFIG_NATIVE_MODULE_HTTP)

enum {
    S3_T_STR,
    S3_T_NUM,
    S3_T_BOOL,
    S3_T_DATE,
    S3_T_KEY
};

typedef struct {
    const char* from;
    const char* js;
    uint8_t type;
} s3_field_t;

int s3_set(JSContext* ctx, JSValueConst o, const char* k, JSValue v)
{
    if (JS_IsException(v))
        return -1;
    return JS_DefinePropertyValueStr(ctx, o, k, v, JS_PROP_C_W_E) < 0 ? -1 : 0;
}

static JSValue s3_string(JSContext* ctx, const char* s, size_t n)
{
    return JS_NewStringLen(ctx, s, n);
}

static JSValue s3_number(JSContext* ctx, const char* s, size_t n)
{
    double v = 0;
    size_t i;
    if (!n)
        return JS_UNDEFINED;
    for (i = 0; i < n; i++) {
        if (s[i] < '0' || s[i] > '9')
            return JS_UNDEFINED;
        v = v * 10 + (s[i] - '0');
    }
    return JS_NewFloat64(ctx, v);
}

static const s3_field_t S3_HEAD[] = {
    { "etag", "etag", S3_T_STR },
    { "x-amz-version-id", "versionId", S3_T_STR },
    { "content-type", "contentType", S3_T_STR },
    { "content-length", "contentLength", S3_T_NUM },
    { "last-modified", "lastModified", S3_T_DATE },
    { "cache-control", "cacheControl", S3_T_STR },
    { "content-disposition", "contentDisposition", S3_T_STR },
    { "content-encoding", "contentEncoding", S3_T_STR },
    { "content-language", "contentLanguage", S3_T_STR },
    { "expires", "expires", S3_T_STR },
    { "content-range", "contentRange", S3_T_STR },
    { "accept-ranges", "acceptRanges", S3_T_STR },
    { "x-amz-storage-class", "storageClass", S3_T_STR },
    { "x-amz-server-side-encryption", "serverSideEncryption", S3_T_STR },
    { "x-amz-server-side-encryption-aws-kms-key-id", "sseKmsKeyId", S3_T_STR },
    { "x-amz-server-side-encryption-bucket-key-enabled", "bucketKeyEnabled", S3_T_BOOL },
    { "x-amz-server-side-encryption-customer-algorithm", "sseCustomerAlgorithm", S3_T_STR },
    { "x-amz-delete-marker", "deleteMarker", S3_T_BOOL },
    { "x-amz-mp-parts-count", "partsCount", S3_T_NUM },
    { "x-amz-restore", "restore", S3_T_STR },
    { "x-amz-expiration", "expiration", S3_T_STR },
    { "x-amz-checksum-type", "checksumType", S3_T_STR },
    { "x-amz-tagging-count", "tagCount", S3_T_NUM },
    { "x-amz-request-id", "requestId", S3_T_STR },
    { "x-amz-copy-source-version-id", "copySourceVersionId", S3_T_STR },
    { "x-amz-checksum-crc32", "checksumCRC32", S3_T_STR },
    { "x-amz-checksum-crc32c", "checksumCRC32C", S3_T_STR },
    { "x-amz-checksum-crc64nvme", "checksumCRC64NVME", S3_T_STR },
    { "x-amz-checksum-sha1", "checksumSHA1", S3_T_STR },
    { "x-amz-checksum-sha256", "checksumSHA256", S3_T_STR },
};

JSValue s3_result_head(JSContext* ctx, s3_op_t* op)
{
    JSValue o = JS_NewObject(ctx), meta = JS_UNDEFINED;
    const hc_head_t* hd = &op->hd;
    size_t i, n = 0;
    int object = !strcmp(op->method, "GET") || !strcmp(op->method, "HEAD");
    if (JS_IsException(o))
        return o;
    for (i = 0; i < countof(S3_HEAD); i++) {
        const char* v = hd->raw ? hc_head_get(hd, S3_HEAD[i].from, &n) : NULL;
        JSValue x;
        if (!v || (!object && (!strcmp(S3_HEAD[i].from, "content-length") || !strcmp(S3_HEAD[i].from, "content-type"))))
            continue;
        if (S3_HEAD[i].type == S3_T_NUM) {
            x = s3_number(ctx, v, n);
        } else if (S3_HEAD[i].type == S3_T_BOOL) {
            x = JS_NewBool(ctx, n == 4 && !memcmp(v, "true", 4));
        } else if (S3_HEAD[i].type == S3_T_DATE) {
            int64_t t = httpk_http_date(v, n);
            x = t >= 0 ? JS_NewDate(ctx, (double)t * 1000.0) : JS_UNDEFINED;
        } else {
            x = s3_string(ctx, v, n);
        }
        if (s3_set(ctx, o, S3_HEAD[i].js, x))
            goto fail;
    }
    if (!object)
        return o;
    meta = JS_NewObject(ctx);
    if (JS_IsException(meta))
        goto fail;
    for (i = 0; hd->raw && i < hd->h.n_hdrs; i++) {
        const httpk_hdr_t* f = &hd->h.hdrs[i];
        const char* name = hd->raw + f->name;
        char key[256];
        size_t k;
        JSAtom atom;
        int rc;
        if (f->name_len <= 11 || f->name_len - 11 >= sizeof key || strncasecmp(name, "x-amz-meta-", 11))
            continue;
        for (k = 0; k < f->name_len - 11; k++) {
            char c = name[11 + k];
            key[k] = c >= 'A' && c <= 'Z' ? (char)(c + 32) : c;
        }
        atom = JS_NewAtomLen(ctx, key, f->name_len - 11);
        if (atom == JS_ATOM_NULL)
            goto fail;
        rc = JS_DefinePropertyValue(ctx, meta, atom, s3_string(ctx, hd->raw + f->value, f->value_len), JS_PROP_C_W_E);
        JS_FreeAtom(ctx, atom);
        if (rc < 0)
            goto fail;
    }
    if (s3_set(ctx, o, "metadata", meta)) {
        meta = JS_UNDEFINED;
        goto fail;
    }
    return o;
fail:
    JS_FreeValue(ctx, meta);
    JS_FreeValue(ctx, o);
    return JS_EXCEPTION;
}

int s3_result_xml(JSContext* ctx, s3_op_t* op, s3k_doc_t* d, const char* root)
{
    int rc;
    if (op->pstate) {
        rc = op->prc;
        if (rc == S3K_XML_OK) {
            *d = op->pdoc;
            memset(&op->pdoc, 0, sizeof op->pdoc);
        }
        op->pstate = 0;
    } else {
        rc = op->resp.n ? s3k_xml_parse(d, op->resp.p, op->resp.n, S3_XML_NODES) : S3K_XML_BAD;
    }
    if (rc == S3K_XML_OOM) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    if (rc != S3K_XML_OK || !s3k_name_is(d, 0, root)) {
        char msg[200];
        if (rc == S3K_XML_OK)
            s3k_doc_free(d);
        snprintf(msg, sizeof msg, "%s: the response is not a %s document", op->method, root);
        s3_error_msg(ctx, "MalformedResponse", msg);
        return -1;
    }
    return 0;
}

static int s3_fields(JSContext* ctx, JSValueConst o, const s3k_doc_t* d, int32_t node, const s3_field_t* f, size_t nf, int url)
{
    size_t i;
    for (i = 0; i < nf; i++) {
        int32_t at = s3k_child(d, node, f[i].from);
        size_t n = 0;
        const char* t;
        JSValue v;
        if (at < 0)
            continue;
        t = s3k_text(d, at, &n);
        switch (f[i].type) {
        case S3_T_NUM:
            v = s3_number(ctx, t, n);
            break;
        case S3_T_BOOL:
            v = JS_NewBool(ctx, n == 4 && !memcmp(t, "true", 4));
            break;
        case S3_T_DATE: {
            int64_t s = s3k_iso8601(t, n);
            v = s == INT64_MIN ? JS_UNDEFINED : JS_NewDate(ctx, (double)s * 1000.0);
            break;
        }
        case S3_T_KEY:
            if (url) {
                dyn_sb_t dec;
                dyn_sb_init(&dec);
                s3k_uri_decode(&dec, t, n, 1);
                v = dec.oom ? JS_ThrowOutOfMemory(ctx) : s3_string(ctx, dec.p ? dec.p : "", dec.n);
                dyn_sb_free(&dec);
                break;
            }
            v = s3_string(ctx, t, n);
            break;
        default:
            v = s3_string(ctx, t, n);
            break;
        }
        if (s3_set(ctx, o, f[i].js, v))
            return -1;
    }
    return 0;
}

#define S3_CHECKSUM_FIELDS                                                                      \
    { "ChecksumCRC32", "checksumCRC32", S3_T_STR }, { "ChecksumCRC32C", "checksumCRC32C", S3_T_STR }, \
        { "ChecksumCRC64NVME", "checksumCRC64NVME", S3_T_STR }, { "ChecksumSHA1", "checksumSHA1", S3_T_STR }, \
        { "ChecksumSHA256", "checksumSHA256", S3_T_STR }, { "ChecksumType", "checksumType", S3_T_STR }

static const s3_field_t S3_RESULT[] = {
    { "ETag", "etag", S3_T_STR },
    { "LastModified", "lastModified", S3_T_DATE },
    { "UploadId", "uploadId", S3_T_STR },
    { "Bucket", "bucket", S3_T_STR },
    { "Key", "key", S3_T_STR },
    { "Location", "location", S3_T_STR },
    S3_CHECKSUM_FIELDS,
};

JSValue s3_result_simple(JSContext* ctx, s3_op_t* op, const char* root)
{
    s3k_doc_t d;
    JSValue o, v;
    size_t n = 0;
    const char* h;
    if (s3_result_xml(ctx, op, &d, root))
        return JS_EXCEPTION;
    o = JS_NewObject(ctx);
    if (JS_IsException(o) || s3_fields(ctx, o, &d, 0, S3_RESULT, countof(S3_RESULT), 0))
        goto fail;
    h = hc_head_get(&op->hd, "x-amz-version-id", &n);
    if (h && s3_set(ctx, o, "versionId", s3_string(ctx, h, n)))
        goto fail;
    h = hc_head_get(&op->hd, "x-amz-copy-source-version-id", &n);
    if (h && s3_set(ctx, o, "copySourceVersionId", s3_string(ctx, h, n)))
        goto fail;
    s3k_doc_free(&d);
    return o;
fail:
    v = JS_EXCEPTION;
    JS_FreeValue(ctx, o);
    s3k_doc_free(&d);
    return v;
}

static const s3_field_t S3_OWNER[] = { { "ID", "id", S3_T_STR }, { "DisplayName", "displayName", S3_T_STR } };

static int s3_owner(JSContext* ctx, JSValueConst o, const s3k_doc_t* d, int32_t node)
{
    int32_t at = s3k_child(d, node, "Owner");
    JSValue own;
    if (at < 0)
        return 0;
    own = JS_NewObject(ctx);
    if (JS_IsException(own) || s3_fields(ctx, own, d, at, S3_OWNER, countof(S3_OWNER), 0)) {
        JS_FreeValue(ctx, own);
        return -1;
    }
    return s3_set(ctx, o, "owner", own);
}

static JSValue s3_list(JSContext* ctx, const s3k_doc_t* d, const char* element, const s3_field_t* f, size_t nf, int url, int scalar)
{
    JSValue a = JS_NewArray(ctx);
    int32_t at;
    uint32_t i = 0;
    if (JS_IsException(a))
        return a;
    for (at = s3k_child(d, 0, element); at >= 0; at = s3k_sibling(d, at, element), i++) {
        JSValue item = JS_NewObject(ctx);
        if (JS_IsException(item) || s3_fields(ctx, item, d, at, f, nf, url) || s3_owner(ctx, item, d, at))
            goto fail_item;
        if (scalar) {
            JSValue s = JS_GetPropertyStr(ctx, item, "prefix");
            JS_FreeValue(ctx, item);
            item = s;
            if (JS_IsException(item))
                goto fail_item;
        }
        if (JS_DefinePropertyValueUint32(ctx, a, i, item, JS_PROP_C_W_E) < 0)
            goto fail;
        continue;
    fail_item:
        JS_FreeValue(ctx, item);
        goto fail;
    }
    return a;
fail:
    JS_FreeValue(ctx, a);
    return JS_EXCEPTION;
}

static const s3_field_t S3_OBJECT[] = {
    { "Key", "key", S3_T_KEY },
    { "VersionId", "versionId", S3_T_STR },
    { "IsLatest", "isLatest", S3_T_BOOL },
    { "LastModified", "lastModified", S3_T_DATE },
    { "ETag", "etag", S3_T_STR },
    { "Size", "size", S3_T_NUM },
    { "StorageClass", "storageClass", S3_T_STR },
    { "ChecksumAlgorithm", "checksumAlgorithm", S3_T_STR },
    { "ChecksumType", "checksumType", S3_T_STR },
};
static const s3_field_t S3_PREFIX[] = { { "Prefix", "prefix", S3_T_KEY } };
static const s3_field_t S3_PART[] = {
    { "PartNumber", "partNumber", S3_T_NUM },
    { "LastModified", "lastModified", S3_T_DATE },
    { "ETag", "etag", S3_T_STR },
    { "Size", "size", S3_T_NUM },
    S3_CHECKSUM_FIELDS,
};
static const s3_field_t S3_UPLOAD[] = {
    { "Key", "key", S3_T_KEY },
    { "UploadId", "uploadId", S3_T_STR },
    { "Initiated", "initiated", S3_T_DATE },
    { "StorageClass", "storageClass", S3_T_STR },
    { "ChecksumAlgorithm", "checksumAlgorithm", S3_T_STR },
    { "ChecksumType", "checksumType", S3_T_STR },
};
static const s3_field_t S3_DELETED[] = {
    { "Key", "key", S3_T_STR },
    { "VersionId", "versionId", S3_T_STR },
    { "DeleteMarker", "deleteMarker", S3_T_BOOL },
    { "DeleteMarkerVersionId", "deleteMarkerVersionId", S3_T_STR },
    { "Code", "code", S3_T_STR },
    { "Message", "message", S3_T_STR },
};

JSValue s3_result_delete(JSContext* ctx, s3_op_t* op)
{
    s3k_doc_t d;
    JSValue o;
    if (s3_result_xml(ctx, op, &d, "DeleteResult"))
        return JS_EXCEPTION;
    o = JS_NewObject(ctx);
    if (JS_IsException(o)
        || s3_set(ctx, o, "deleted", s3_list(ctx, &d, "Deleted", S3_DELETED, countof(S3_DELETED), 0, 0))
        || s3_set(ctx, o, "errors", s3_list(ctx, &d, "Error", S3_DELETED, countof(S3_DELETED), 0, 0))) {
        JS_FreeValue(ctx, o);
        o = JS_EXCEPTION;
    }
    s3k_doc_free(&d);
    return o;
}

typedef struct {
    const char* root;
    const char* list;
    const char* js;
    const s3_field_t* f;
    size_t nf;
    const char* next1;
    const char* next2;
    uint8_t next1_key;
} s3_page_t;

static const s3_field_t S3_PAGE[] = {
    { "Name", "bucket", S3_T_STR },
    { "Bucket", "bucket", S3_T_STR },
    { "Prefix", "prefix", S3_T_KEY },
    { "Delimiter", "delimiter", S3_T_KEY },
    { "IsTruncated", "isTruncated", S3_T_BOOL },
    { "KeyCount", "keyCount", S3_T_NUM },
    { "MaxKeys", "maxKeys", S3_T_NUM },
    { "NextContinuationToken", "nextContinuationToken", S3_T_STR },
    { "NextKeyMarker", "nextKeyMarker", S3_T_KEY },
    { "NextVersionIdMarker", "nextVersionIdMarker", S3_T_STR },
    { "NextUploadIdMarker", "nextUploadIdMarker", S3_T_STR },
    { "NextPartNumberMarker", "nextPartNumberMarker", S3_T_NUM },
    { "StorageClass", "storageClass", S3_T_STR },
};

static const s3_page_t S3_PAGES[] = {
    { "ListBucketResult", "Contents", "contents", S3_OBJECT, countof(S3_OBJECT), "NextContinuationToken", NULL, 0 },
    { "ListVersionsResult", "Version", "versions", S3_OBJECT, countof(S3_OBJECT), "NextKeyMarker", "NextVersionIdMarker", 1 },
    { "ListPartsResult", "Part", "parts", S3_PART, countof(S3_PART), "NextPartNumberMarker", NULL, 0 },
    { "ListMultipartUploadsResult", "Upload", "uploads", S3_UPLOAD, countof(S3_UPLOAD), "NextKeyMarker", "NextUploadIdMarker", 1 },
};

static void s3_next_token(const s3k_doc_t* d, const char* name, int decode, dyn_sb_t* out)
{
    size_t n = 0;
    const char* t = s3k_child_text(d, 0, name, &n);
    out->n = 0;
    if (decode)
        s3k_uri_decode(out, t, n, 1);
    else
        dyn_sb_put(out, t, n);
}

JSValue s3_result_page(JSContext* ctx, s3_op_t* op, int kind, dyn_sb_t* next1, dyn_sb_t* next2, int* more)
{
    const s3_page_t* p = &S3_PAGES[kind];
    s3k_doc_t d;
    JSValue o;
    size_t n = 0;
    const char* t;
    int url, truncated;
    if (s3_result_xml(ctx, op, &d, p->root))
        return JS_EXCEPTION;
    t = s3k_child_text(&d, 0, "EncodingType", &n);
    url = n == 3 && !memcmp(t, "url", 3);
    t = s3k_child_text(&d, 0, "IsTruncated", &n);
    truncated = n == 4 && !memcmp(t, "true", 4);
    o = JS_NewObject(ctx);
    if (JS_IsException(o) || s3_fields(ctx, o, &d, 0, S3_PAGE, countof(S3_PAGE), url)
        || s3_set(ctx, o, p->js, s3_list(ctx, &d, p->list, p->f, p->nf, url, 0)))
        goto fail;
    if (kind == 1
        && s3_set(ctx, o, "deleteMarkers", s3_list(ctx, &d, "DeleteMarker", S3_OBJECT, countof(S3_OBJECT), url, 0)))
        goto fail;
    if (kind != 2
        && s3_set(ctx, o, "commonPrefixes", s3_list(ctx, &d, "CommonPrefixes", S3_PREFIX, countof(S3_PREFIX), url, 1)))
        goto fail;
    if (next1) {
        s3_next_token(&d, p->next1, p->next1_key && url, next1);
        if (next2 && p->next2)
            s3_next_token(&d, p->next2, 0, next2);
        *more = truncated && next1->n;
    }
    s3k_doc_free(&d);
    return o;
fail:
    JS_FreeValue(ctx, o);
    s3k_doc_free(&d);
    return JS_EXCEPTION;
}
#endif
