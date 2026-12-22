#include "grpc-internal.h"
#include "dyna-arg.h"
#include "../../core/dyn-errstr.h"
#include "dyna-class.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_GRPC)

JSClassID grpc_meta_class_id;
JSClassID grpc_err_holder_id;
JSClassID grpc_client_class_id;
JSClassID grpc_server_class_id;
JSClassID grpc_rstream_class_id;
JSClassID grpc_wcall_class_id;
JSClassID grpc_bidi_class_id;
JSClassID grpc_sctx_class_id;
JSClassID grpc_sstream_class_id;
JSClassID grpc_settled_cb_class_id;
JSClassID grpc_flush_box_class_id;
_Thread_local int grpc_in_final;

static const char* const grpc_client_opts_keys[] = {
    "tls",
    "ca",
    "cert",
    "key",
    "insecure",
    "authority",
    "maxMessageBytes",
    "connectTimeoutMs",
    "defaultTimeoutMs",
    "encoding",
};

static const char* const grpc_call_opts_keys[] = {
    "metadata",
    "timeoutMs",
    "encoding",
    "codec",
};

static const char* const grpc_server_opts_keys[] = {
    "tls",
    "maxMessageBytes",
    "maxConcurrentStreams",
    "maxConnections",
    "prefaceTimeoutMs",
    "idleTimeoutMs",
    "encoding",
};

static const char* const grpc_server_tls_keys[] = {
    "cert",
    "key",
    "ca",
    "requestCert",
};

static const char* const grpc_register_opts_keys[] = {
    "codec",
};

static const char* const grpc_listen_opts_keys[] = {
    "host",
    "port",
    "path",
};

static const char* const grpc_codec_keys[] = {
    "encode",
    "decode",
};

static const char* const grpc_enc_names[3] = {
    "identity",
    "gzip",
    "deflate",
};

static const char* const grpc_kind_names[4] = {
    "unary",
    "serverStream",
    "clientStream",
    "bidiStream",
};

/* ByteSource & Codec Helpers */

int grpc_get_byte_view(JSContext* ctx, JSValueConst val,
    const uint8_t** out_ptr, size_t* out_len, JSValue* out_keep)
{
    const char* owned;
    *out_ptr = NULL;
    *out_len = 0;
    *out_keep = JS_UNDEFINED;
    return dyn_arg_bytes(ctx, val, DYN_ARG_BYTEVIEW, "gRPC", "value", out_ptr, out_len, &owned);
}

// A promise nobody may await (headers, trailers): marked handled, so a cancel is not unhandled; awaiters still see it.
static JSValue grpc_new_quiet_promise(JSContext* ctx, JSValue* fns)
{
    JSValue prom = JS_NewPromiseCapability(ctx, fns);
    if (JS_IsException(prom))
        return prom;
    JS_PromiseMarkHandled(ctx, prom);
    return prom;
}

int grpc_encode_msg_val(JSContext* ctx, JSValueConst val, JSValueConst codec_encode,
    uint8_t** out_buf, size_t* out_len)
{
    JSValue encoded = JS_UNDEFINED;
    JSValueConst target = val;
    const uint8_t* ptr = NULL;
    size_t len = 0;
    JSValue keep = JS_UNDEFINED;

    *out_buf = NULL;
    *out_len = 0;

    if (JS_IsFunction(ctx, codec_encode)) {
        JSValueConst a[1] = { val };
        encoded = JS_Call(ctx, codec_encode, JS_UNDEFINED, 1, a);
        if (JS_IsException(encoded))
            return -1;
        target = encoded;
    }
    if (grpc_get_byte_view(ctx, target, &ptr, &len, &keep) < 0) {
        JS_FreeValue(ctx, encoded);
        return -1;
    }
    uint8_t* copy = (uint8_t*)malloc(len ? len : 1u);
    if (!copy) {
        JS_FreeValue(ctx, keep);
        JS_FreeValue(ctx, encoded);
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    if (len > 0)
        memcpy(copy, ptr, len);
    JS_FreeValue(ctx, keep);
    JS_FreeValue(ctx, encoded);
    *out_buf = copy;
    *out_len = len;
    return 0;
}

static JSValue grpc_new_u8_copy(JSContext* ctx, const uint8_t* p, size_t n)
{
    uint8_t zero = 0;
    JSValue ab = JS_NewArrayBufferCopy(ctx, (n && p) ? p : &zero, n);
    if (JS_IsException(ab))
        return JS_EXCEPTION;
    JSValueConst ta[3] = { ab, JS_NewInt32(ctx, 0), JS_NewInt64(ctx, (int64_t)n) };
    JSValue out = JS_NewTypedArray(ctx, 3, ta, JS_TYPED_ARRAY_UINT8);
    JS_FreeValue(ctx, ab);
    return out;
}

JSValue grpc_decode_msg_val(JSContext* ctx, const uint8_t* data, size_t len,
    JSValueConst codec_decode)
{
    JSValue u8 = grpc_new_u8_copy(ctx, data, len);
    if (JS_IsException(u8))
        return JS_EXCEPTION;
    if (JS_IsFunction(ctx, codec_decode)) {
        JSValue fn = JS_DupValue(ctx, codec_decode);
        JSValueConst a[1] = { u8 };
        JSValue dec = JS_Call(ctx, fn, JS_UNDEFINED, 1, a);
        JS_FreeValue(ctx, fn);
        JS_FreeValue(ctx, u8);
        return dec;
    }
    return u8;
}

/* Option Parsing Helpers */

static int grpc_opt_str(JSContext* ctx, JSValueConst o, const char* k, char** out)
{
    JSValue v = JS_GetPropertyStr(ctx, o, k);
    const char* s;
    size_t n = 0;
    *out = NULL;
    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v))
        return 0;
    if (!JS_IsString(v)) {
        JS_FreeValue(ctx, v);
        JS_ThrowTypeError(ctx, "gRPC: %s must be a string", k);
        return -1;
    }
    s = JS_ToCStringLen(ctx, &n, v);
    JS_FreeValue(ctx, v);
    if (!s)
        return -1;
    if (memchr(s, 0, n)) {
        JS_FreeCString(ctx, s);
        JS_ThrowTypeError(ctx, "gRPC: %s contains a NUL byte", k);
        return -1;
    }
    *out = (char*)malloc(n + 1u);
    if (!*out) {
        JS_FreeCString(ctx, s);
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    if (n > 0)
        memcpy(*out, s, n);
    (*out)[n] = '\0';
    JS_FreeCString(ctx, s);
    return 0;
}

static int grpc_opt_bool(JSContext* ctx, JSValueConst o, const char* k, int* out, int* seen)
{
    JSValue v = JS_GetPropertyStr(ctx, o, k);
    if (seen)
        *seen = 0;
    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v))
        return 0;
    if (!JS_IsBool(v)) {
        JS_FreeValue(ctx, v);
        JS_ThrowTypeError(ctx, "gRPC: %s must be a boolean", k);
        return -1;
    }
    *out = JS_ToBool(ctx, v);
    if (seen)
        *seen = 1;
    return 0;
}

static int grpc_opt_int(JSContext* ctx, JSValueConst o, const char* k, int* out, int* seen)
{
    JSValue v = JS_GetPropertyStr(ctx, o, k);
    double d = 0;
    if (seen)
        *seen = 0;
    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v))
        return 0;
    if (!JS_IsNumber(v)) {
        JS_FreeValue(ctx, v);
        JS_ThrowTypeError(ctx, "gRPC: %s must be a number", k);
        return -1;
    }
    if (JS_ToFloat64(ctx, &d, v) < 0) {
        JS_FreeValue(ctx, v);
        return -1;
    }
    JS_FreeValue(ctx, v);
    if (!isfinite(d) || d < (double)INT_MIN || d > (double)INT_MAX || trunc(d) != d) {
        JS_ThrowRangeError(ctx, "gRPC: %s must be a 32-bit integer", k);
        return -1;
    }
    *out = (int)d;
    if (seen)
        *seen = 1;
    return 0;
}

static int grpc_opt_enum(JSContext* ctx, JSValueConst o, const char* k,
    const char* const* names, int n, const char* msg, int* out, int* seen)
{
    JSValue v = JS_GetPropertyStr(ctx, o, k);
    const char* s;
    size_t sl = 0;
    int i;
    if (seen)
        *seen = 0;
    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v))
        return 0;
    if (!JS_IsString(v)) {
        JS_FreeValue(ctx, v);
        JS_ThrowTypeError(ctx, "%s", msg);
        return -1;
    }
    s = JS_ToCStringLen(ctx, &sl, v);
    JS_FreeValue(ctx, v);
    if (!s)
        return -1;
    for (i = 0; i < n; i++) {
        if (sl == strlen(names[i]) && memcmp(s, names[i], sl) == 0)
            break;
    }
    JS_FreeCString(ctx, s);
    if (i == n) {
        JS_ThrowTypeError(ctx, "%s", msg);
        return -1;
    }
    *out = i;
    if (seen)
        *seen = 1;
    return 0;
}

static int grpc_parse_codec_opt(JSContext* ctx, JSValueConst codec,
    JSValue* out_enc, JSValue* out_dec)
{
    *out_enc = JS_UNDEFINED;
    *out_dec = JS_UNDEFINED;
    if (JS_IsUndefined(codec))
        return 0;
    if (!JS_IsObject(codec)) {
        JS_ThrowTypeError(ctx, "gRPC: codec must be an object with encode and decode functions");
        return -1;
    }
    if (dyn_opts_strict(ctx, codec, grpc_codec_keys, (int)countof(grpc_codec_keys)))
        return -1;
    JSValue enc = JS_GetPropertyStr(ctx, codec, "encode");
    if (JS_IsException(enc))
        return -1;
    JSValue dec = JS_GetPropertyStr(ctx, codec, "decode");
    if (JS_IsException(dec)) {
        JS_FreeValue(ctx, enc);
        return -1;
    }
    if (!JS_IsFunction(ctx, enc) || !JS_IsFunction(ctx, dec)) {
        JS_FreeValue(ctx, enc);
        JS_FreeValue(ctx, dec);
        JS_ThrowTypeError(ctx, "gRPC: codec must provide encode and decode functions");
        return -1;
    }
    *out_enc = enc;
    *out_dec = dec;
    return 0;
}

/* GrpcMetadata */

void grpc_meta_free_fields(grpc_meta_t* m)
{
    if (!m)
        return;
    for (size_t i = 0; i < m->len; i++) {
        free(m->items[i].key);
        free(m->items[i].val);
    }
    free(m->items);
    m->items = NULL;
    m->len = 0;
    m->cap = 0;
}

int grpc_meta_add_raw(grpc_meta_t* m, const char* k, size_t klen,
    const uint8_t* v, size_t vlen, int is_bin)
{
    if (m->len == m->cap) {
        size_t ncap = m->cap ? m->cap * 2u : 8u;
        grpc_meta_entry_t* ni = (grpc_meta_entry_t*)realloc(m->items, ncap * sizeof(*ni));
        if (!ni)
            return -1;
        m->items = ni;
        m->cap = ncap;
    }
    char* kc = (char*)malloc(klen + 1u);
    uint8_t* vc = (uint8_t*)malloc(vlen + 1u);
    if (!kc || !vc) {
        free(kc);
        free(vc);
        return -1;
    }
    if (klen > 0)
        memcpy(kc, k, klen);
    kc[klen] = '\0';
    if (vlen > 0)
        memcpy(vc, v, vlen);
    vc[vlen] = '\0';
    grpc_meta_entry_t* e = &m->items[m->len++];
    e->key = kc;
    e->key_len = klen;
    e->val = vc;
    e->val_len = vlen;
    e->is_bin = is_bin;
    return 0;
}

static int grpc_meta_delete_key(grpc_meta_t* m, const char* k, size_t klen)
{
    size_t out = 0;
    int removed = 0;
    for (size_t i = 0; i < m->len; i++) {
        if (m->items[i].key_len == klen && memcmp(m->items[i].key, k, klen) == 0) {
            free(m->items[i].key);
            free(m->items[i].val);
            removed = 1;
        } else {
            m->items[out++] = m->items[i];
        }
    }
    m->len = out;
    return removed;
}

int grpc_meta_set_raw(grpc_meta_t* m, const char* k, size_t klen,
    const uint8_t* v, size_t vlen, int is_bin)
{
    (void)grpc_meta_delete_key(m, k, klen);
    return grpc_meta_add_raw(m, k, klen, v, vlen, is_bin);
}

int grpc_meta_copy(grpc_meta_t* dst, const grpc_meta_t* src)
{
    if (!dst || !src)
        return 0;
    for (size_t i = 0; i < src->len; i++) {
        const grpc_meta_entry_t* e = &src->items[i];
        if (grpc_meta_add_raw(dst, e->key, e->key_len, e->val, e->val_len, e->is_bin) < 0)
            return -1;
    }
    return 0;
}

grpc_meta_t* grpc_meta_get(JSValueConst val)
{
    return (grpc_meta_t*)JS_GetOpaque(val, grpc_meta_class_id);
}

JSValue grpc_meta_new_js(JSContext* ctx, grpc_meta_t** out_m)
{
    grpc_meta_t* m = (grpc_meta_t*)calloc(1, sizeof(*m));
    if (!m)
        return JS_ThrowOutOfMemory(ctx);
    JSValue obj = JS_NewObjectClass(ctx, (int)grpc_meta_class_id);
    if (JS_IsException(obj)) {
        free(m);
        return JS_EXCEPTION;
    }
    JS_SetOpaque(obj, m);
    if (out_m)
        *out_m = m;
    return obj;
}

static int grpc_meta_validate_key(JSContext* ctx, JSValueConst kv,
    char** out_key, size_t* out_len, int* out_bin)
{
    if (!JS_IsString(kv)) {
        JS_ThrowTypeError(ctx, "GrpcMetadata: key must be a string");
        return -1;
    }
    size_t klen = 0;
    const char* s = JS_ToCStringLen(ctx, &klen, kv);
    if (!s)
        return -1;
    if (memchr(s, 0, klen) || !grpck_meta_key_valid(s, klen)) {
        JS_FreeCString(ctx, s);
        JS_ThrowTypeError(ctx, "GrpcMetadata: invalid metadata key");
        return -1;
    }
    char* copy = (char*)malloc(klen + 1u);
    if (!copy) {
        JS_FreeCString(ctx, s);
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    memcpy(copy, s, klen + 1u);
    JS_FreeCString(ctx, s);
    *out_key = copy;
    *out_len = klen;
    *out_bin = grpck_meta_is_bin(copy, klen);
    return 0;
}

static int grpc_meta_put_js(JSContext* ctx, grpc_meta_t* m,
    JSValueConst kv, JSValueConst vv, int replace)
{
    char* key = NULL;
    size_t klen = 0;
    int is_bin = 0;
    if (grpc_meta_validate_key(ctx, kv, &key, &klen, &is_bin) < 0)
        return -1;

    if (is_bin) {
        const uint8_t* ptr = NULL;
        size_t len = 0;
        JSValue keep = JS_UNDEFINED;
        if (grpc_get_byte_view(ctx, vv, &ptr, &len, &keep) < 0) {
            free(key);
            return -1;
        }
        int rc = replace
            ? grpc_meta_set_raw(m, key, klen, ptr, len, 1)
            : grpc_meta_add_raw(m, key, klen, ptr, len, 1);
        JS_FreeValue(ctx, keep);
        free(key);
        if (rc < 0) {
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        return 0;
    }

    if (!JS_IsString(vv)) {
        free(key);
        JS_ThrowTypeError(ctx, "GrpcMetadata: ASCII metadata value must be a string");
        return -1;
    }
    size_t vlen = 0;
    const char* vs = JS_ToCStringLen(ctx, &vlen, vv);
    if (!vs) {
        free(key);
        return -1;
    }
    if (memchr(vs, 0, vlen) || !grpck_meta_val_ascii_valid(vs, vlen)) {
        JS_FreeCString(ctx, vs);
        free(key);
        JS_ThrowTypeError(ctx, "GrpcMetadata: invalid ASCII metadata value");
        return -1;
    }
    int rc = replace
        ? grpc_meta_set_raw(m, key, klen, (const uint8_t*)vs, vlen, 0)
        : grpc_meta_add_raw(m, key, klen, (const uint8_t*)vs, vlen, 0);
    JS_FreeCString(ctx, vs);
    free(key);
    if (rc < 0) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    return 0;
}

static JSValue grpc_meta_entry_val_js(JSContext* ctx, const grpc_meta_entry_t* e)
{
    if (e->is_bin)
        return grpc_new_u8_copy(ctx, e->val, e->val_len);
    return JS_NewStringLen(ctx, (const char*)e->val, e->val_len);
}

static void grpc_meta_finalizer(JSRuntime* rt, JSValue val)
{
    grpc_meta_t* m = (grpc_meta_t*)JS_GetOpaque(val, grpc_meta_class_id);
    (void)rt;
    if (!m)
        return;
    grpc_meta_free_fields(m);
    free(m);
}

static JSValue grpc_meta_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    JSValue proto = JS_GetPropertyStr(ctx, new_target, "prototype");
    if (JS_IsException(proto))
        return JS_EXCEPTION;
    JSValue obj = JS_NewObjectProtoClass(ctx, proto, grpc_meta_class_id);
    JS_FreeValue(ctx, proto);
    if (JS_IsException(obj))
        return JS_EXCEPTION;
    grpc_meta_t* m = (grpc_meta_t*)calloc(1, sizeof(*m));
    if (!m) {
        JS_FreeValue(ctx, obj);
        return JS_ThrowOutOfMemory(ctx);
    }
    JS_SetOpaque(obj, m);

    if (argc > 0 && !JS_IsUndefined(argv[0]) && !JS_IsNull(argv[0])) {
        grpc_meta_t* src = grpc_meta_get(argv[0]);
        if (src) {
            if (grpc_meta_copy(m, src) < 0) {
                JS_FreeValue(ctx, obj);
                return JS_ThrowOutOfMemory(ctx);
            }
        } else if (JS_IsArray(ctx, argv[0])) {
            JSValue* fvals = NULL;
            uint32_t fcnt = 0;
            int is_fast = JS_GetFastArray(ctx, argv[0], &fvals, &fcnt);
            int64_t len = (int64_t)fcnt;
            if (!is_fast) {
                JSValue lv = JS_GetPropertyStr(ctx, argv[0], "length");
                if (JS_IsException(lv) || JS_ToInt64(ctx, &len, lv) < 0) {
                    JS_FreeValue(ctx, lv);
                    JS_FreeValue(ctx, obj);
                    return JS_EXCEPTION;
                }
                JS_FreeValue(ctx, lv);
            }
            for (int64_t i = 0; i < len; i++) {
                JSValue pair = (is_fast && JS_GetFastArray(ctx, argv[0], &fvals, &fcnt) && (uint64_t)i < (uint64_t)fcnt)
                    ? JS_DupValue(ctx, fvals[i])
                    : JS_GetPropertyUint32(ctx, argv[0], (uint32_t)i);
                if (JS_IsException(pair)) {
                    JS_FreeValue(ctx, obj);
                    return JS_EXCEPTION;
                }
                if (!JS_IsArray(ctx, pair)) {
                    JS_FreeValue(ctx, pair);
                    JS_FreeValue(ctx, obj);
                    return JS_ThrowTypeError(ctx, "GrpcMetadata: entry must be a [key, value] pair");
                }
                JSValue k = JS_GetPropertyUint32(ctx, pair, 0);
                if (JS_IsException(k)) {
                    JS_FreeValue(ctx, pair);
                    JS_FreeValue(ctx, obj);
                    return JS_EXCEPTION;
                }
                JSValue v = JS_GetPropertyUint32(ctx, pair, 1);
                JS_FreeValue(ctx, pair);
                if (JS_IsException(v) || grpc_meta_put_js(ctx, m, k, v, 0) < 0) {
                    JS_FreeValue(ctx, k);
                    JS_FreeValue(ctx, v);
                    JS_FreeValue(ctx, obj);
                    return JS_EXCEPTION;
                }
                JS_FreeValue(ctx, k);
                JS_FreeValue(ctx, v);
            }
        } else if (JS_IsObject(argv[0])) {
            JSPropertyEnum* ptab = NULL;
            uint32_t plen = 0;
            if (JS_GetOwnPropertyNames(ctx, &ptab, &plen, argv[0], JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) < 0) {
                JS_FreeValue(ctx, obj);
                return JS_EXCEPTION;
            }
            for (uint32_t i = 0; i < plen; i++) {
                JSValue k = JS_AtomToString(ctx, ptab[i].atom);
                if (JS_IsException(k)) {
                    JS_FreePropertyEnum(ctx, ptab, plen);
                    JS_FreeValue(ctx, obj);
                    return JS_EXCEPTION;
                }
                JSValue v = JS_GetProperty(ctx, argv[0], ptab[i].atom);
                if (JS_IsException(v)) {
                    JS_FreeValue(ctx, k);
                    JS_FreePropertyEnum(ctx, ptab, plen);
                    JS_FreeValue(ctx, obj);
                    return JS_EXCEPTION;
                }
                if (JS_IsArray(ctx, v)) {
                    JSValue* fvals = NULL;
                    uint32_t fcnt = 0;
                    int is_fast = JS_GetFastArray(ctx, v, &fvals, &fcnt);
                    int64_t alen = (int64_t)fcnt;
                    if (!is_fast) {
                        JSValue lv = JS_GetPropertyStr(ctx, v, "length");
                        if (JS_IsException(lv) || JS_ToInt64(ctx, &alen, lv) < 0) {
                            JS_FreeValue(ctx, lv);
                            JS_FreeValue(ctx, k);
                            JS_FreeValue(ctx, v);
                            JS_FreePropertyEnum(ctx, ptab, plen);
                            JS_FreeValue(ctx, obj);
                            return JS_EXCEPTION;
                        }
                        JS_FreeValue(ctx, lv);
                    }
                    for (int64_t j = 0; j < alen; j++) {
                        JSValue elem = (is_fast && JS_GetFastArray(ctx, v, &fvals, &fcnt) && (uint64_t)j < (uint64_t)fcnt)
                            ? JS_DupValue(ctx, fvals[j])
                            : JS_GetPropertyUint32(ctx, v, (uint32_t)j);
                        if (JS_IsException(elem) || grpc_meta_put_js(ctx, m, k, elem, 0) < 0) {
                            JS_FreeValue(ctx, elem);
                            JS_FreeValue(ctx, k);
                            JS_FreeValue(ctx, v);
                            JS_FreePropertyEnum(ctx, ptab, plen);
                            JS_FreeValue(ctx, obj);
                            return JS_EXCEPTION;
                        }
                        JS_FreeValue(ctx, elem);
                    }
                } else if (grpc_meta_put_js(ctx, m, k, v, 0) < 0) {
                    JS_FreeValue(ctx, k);
                    JS_FreeValue(ctx, v);
                    JS_FreePropertyEnum(ctx, ptab, plen);
                    JS_FreeValue(ctx, obj);
                    return JS_EXCEPTION;
                }
                JS_FreeValue(ctx, k);
                JS_FreeValue(ctx, v);
            }
            JS_FreePropertyEnum(ctx, ptab, plen);
        } else {
            JS_FreeValue(ctx, obj);
            return JS_ThrowTypeError(ctx, "GrpcMetadata: init must be an object, array, or GrpcMetadata");
        }
    }
    return obj;
}

static grpc_meta_t* grpc_meta_this(JSContext* ctx, JSValueConst this_val)
{
    grpc_meta_t* m = (grpc_meta_t*)JS_GetOpaque2(ctx, this_val, grpc_meta_class_id);
    return m;
}

static JSValue grpc_meta_set(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    grpc_meta_t* m = grpc_meta_this(ctx, this_val);
    if (!m)
        return JS_EXCEPTION;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "GrpcMetadata.set: key and value are required");
    if (grpc_meta_put_js(ctx, m, argv[0], argv[1], 1) < 0)
        return JS_EXCEPTION;
    return JS_DupValue(ctx, this_val);
}

static JSValue grpc_meta_add(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    grpc_meta_t* m = grpc_meta_this(ctx, this_val);
    if (!m)
        return JS_EXCEPTION;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "GrpcMetadata.add: key and value are required");
    if (grpc_meta_put_js(ctx, m, argv[0], argv[1], 0) < 0)
        return JS_EXCEPTION;
    return JS_DupValue(ctx, this_val);
}

static JSValue grpc_meta_get_method(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    grpc_meta_t* m = grpc_meta_this(ctx, this_val);
    if (!m)
        return JS_EXCEPTION;
    if (argc < 1 || !JS_IsString(argv[0]))
        return JS_ThrowTypeError(ctx, "GrpcMetadata.get: key must be a string");
    size_t klen = 0;
    const char* k = JS_ToCStringLen(ctx, &klen, argv[0]);
    if (!k)
        return JS_EXCEPTION;
    JSValue arr = JS_NewArray(ctx);
    if (JS_IsException(arr)) {
        JS_FreeCString(ctx, k);
        return JS_EXCEPTION;
    }
    uint32_t idx = 0;
    for (size_t i = 0; i < m->len; i++) {
        if (m->items[i].key_len == klen && memcmp(m->items[i].key, k, klen) == 0) {
            JSValue v = grpc_meta_entry_val_js(ctx, &m->items[i]);
            if (JS_IsException(v) || JS_DefinePropertyValueUint32(ctx, arr, idx++, v, JS_PROP_C_W_E) < 0) {
                JS_FreeCString(ctx, k);
                JS_FreeValue(ctx, arr);
                return JS_EXCEPTION;
            }
        }
    }
    JS_FreeCString(ctx, k);
    return arr;
}

static JSValue grpc_meta_get_first(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    grpc_meta_t* m = grpc_meta_this(ctx, this_val);
    if (!m)
        return JS_EXCEPTION;
    if (argc < 1 || !JS_IsString(argv[0]))
        return JS_ThrowTypeError(ctx, "GrpcMetadata.getFirst: key must be a string");
    size_t klen = 0;
    const char* k = JS_ToCStringLen(ctx, &klen, argv[0]);
    if (!k)
        return JS_EXCEPTION;
    for (size_t i = 0; i < m->len; i++) {
        if (m->items[i].key_len == klen && memcmp(m->items[i].key, k, klen) == 0) {
            JS_FreeCString(ctx, k);
            return grpc_meta_entry_val_js(ctx, &m->items[i]);
        }
    }
    JS_FreeCString(ctx, k);
    return JS_UNDEFINED;
}

static JSValue grpc_meta_has(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    grpc_meta_t* m = grpc_meta_this(ctx, this_val);
    if (!m)
        return JS_EXCEPTION;
    if (argc < 1 || !JS_IsString(argv[0]))
        return JS_ThrowTypeError(ctx, "GrpcMetadata.has: key must be a string");
    size_t klen = 0;
    const char* k = JS_ToCStringLen(ctx, &klen, argv[0]);
    if (!k)
        return JS_EXCEPTION;
    int found = 0;
    for (size_t i = 0; i < m->len; i++) {
        if (m->items[i].key_len == klen && memcmp(m->items[i].key, k, klen) == 0) {
            found = 1;
            break;
        }
    }
    JS_FreeCString(ctx, k);
    return JS_NewBool(ctx, found);
}

static JSValue grpc_meta_delete(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    grpc_meta_t* m = grpc_meta_this(ctx, this_val);
    if (!m)
        return JS_EXCEPTION;
    if (argc < 1 || !JS_IsString(argv[0]))
        return JS_ThrowTypeError(ctx, "GrpcMetadata.delete: key must be a string");
    size_t klen = 0;
    const char* k = JS_ToCStringLen(ctx, &klen, argv[0]);
    if (!k)
        return JS_EXCEPTION;
    int removed = grpc_meta_delete_key(m, k, klen);
    JS_FreeCString(ctx, k);
    return JS_NewBool(ctx, removed);
}

static JSValue grpc_meta_keys(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    grpc_meta_t* m = grpc_meta_this(ctx, this_val);
    (void)argc;
    (void)argv;
    if (!m)
        return JS_EXCEPTION;
    JSValue arr = JS_NewArray(ctx);
    if (JS_IsException(arr))
        return JS_EXCEPTION;
    uint32_t idx = 0;
    for (size_t i = 0; i < m->len; i++) {
        int seen = 0;
        for (size_t j = 0; j < i; j++) {
            if (m->items[j].key_len == m->items[i].key_len
                && memcmp(m->items[j].key, m->items[i].key, m->items[i].key_len) == 0) {
                seen = 1;
                break;
            }
        }
        if (seen)
            continue;
        JSValue ks = JS_NewStringLen(ctx, m->items[i].key, m->items[i].key_len);
        if (JS_IsException(ks) || JS_DefinePropertyValueUint32(ctx, arr, idx++, ks, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
    }
    return arr;
}

static JSValue grpc_meta_entries(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    grpc_meta_t* m = grpc_meta_this(ctx, this_val);
    (void)argc;
    (void)argv;
    if (!m)
        return JS_EXCEPTION;
    JSValue arr = JS_NewArray(ctx);
    if (JS_IsException(arr))
        return JS_EXCEPTION;
    for (size_t i = 0; i < m->len; i++) {
        JSValue pair = JS_NewArray(ctx);
        if (JS_IsException(pair)) {
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
        JSValue ks = JS_NewStringLen(ctx, m->items[i].key, m->items[i].key_len);
        if (JS_IsException(ks)) {
            JS_FreeValue(ctx, pair);
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
        JSValue vs = grpc_meta_entry_val_js(ctx, &m->items[i]);
        if (JS_IsException(vs)) {
            JS_FreeValue(ctx, ks);
            JS_FreeValue(ctx, pair);
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
        if (JS_DefinePropertyValueUint32(ctx, pair, 0, ks, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, vs);
            JS_FreeValue(ctx, pair);
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
        if (JS_DefinePropertyValueUint32(ctx, pair, 1, vs, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, pair);
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
        if (JS_DefinePropertyValueUint32(ctx, arr, (uint32_t)i, pair, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
    }
    return arr;
}

static JSValue grpc_meta_clone(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    grpc_meta_t* m = grpc_meta_this(ctx, this_val);
    (void)argc;
    (void)argv;
    if (!m)
        return JS_EXCEPTION;
    grpc_meta_t* nm = NULL;
    JSValue obj = grpc_meta_new_js(ctx, &nm);
    if (JS_IsException(obj))
        return JS_EXCEPTION;
    if (grpc_meta_copy(nm, m) < 0) {
        JS_FreeValue(ctx, obj);
        return JS_ThrowOutOfMemory(ctx);
    }
    return obj;
}

static JSValue grpc_meta_get_size(JSContext* ctx, JSValueConst this_val)
{
    grpc_meta_t* m = grpc_meta_this(ctx, this_val);
    if (!m)
        return JS_EXCEPTION;
    return JS_NewUint32(ctx, (uint32_t)m->len);
}

static const JSClassDef grpc_meta_class = {
    "GrpcMetadata",
    .finalizer = grpc_meta_finalizer,
};

static const JSCFunctionListEntry grpc_meta_proto[] = {
    JS_CFUNC_DEF("set", 2, grpc_meta_set),
    JS_CFUNC_DEF("add", 2, grpc_meta_add),
    JS_CFUNC_DEF("get", 1, grpc_meta_get_method),
    JS_CFUNC_DEF("getFirst", 1, grpc_meta_get_first),
    JS_CFUNC_DEF("has", 1, grpc_meta_has),
    JS_CFUNC_DEF("delete", 1, grpc_meta_delete),
    JS_CFUNC_DEF("keys", 0, grpc_meta_keys),
    JS_CFUNC_DEF("entries", 0, grpc_meta_entries),
    JS_CFUNC_DEF("clone", 0, grpc_meta_clone),
    JS_CGETSET_DEF("size", grpc_meta_get_size, NULL),
};

/* GrpcStatus & GrpcError */

static JSValue grpc_status_name_fn(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    int32_t code = 2;
    (void)this_val;
    if (argc < 1 || !JS_IsNumber(argv[0]))
        return JS_ThrowTypeError(ctx, "GrpcStatus.statusName: code must be a number");
    if (JS_ToInt32(ctx, &code, argv[0]) < 0)
        return JS_EXCEPTION;
    return JS_NewString(ctx, grpck_status_name(code));
}

static JSValue grpc_build_status_obj(JSContext* ctx)
{
    JSValue obj = JS_NewObject(ctx);
    if (JS_IsException(obj))
        return JS_EXCEPTION;
    for (int i = 0; i <= 16; i++) {
        if (JS_DefinePropertyValueStr(ctx, obj, grpck_status_name(i),
                JS_NewInt32(ctx, i), JS_PROP_ENUMERABLE)
            < 0) {
            JS_FreeValue(ctx, obj);
            return JS_EXCEPTION;
        }
    }
    JSValue fn = JS_NewCFunction(ctx, grpc_status_name_fn, "statusName", 1);
    if (JS_IsException(fn)
        || JS_DefinePropertyValueStr(ctx, obj, "statusName", fn, JS_PROP_ENUMERABLE) < 0) {
        JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    JSValue g = JS_GetGlobalObject(ctx);
    JSValue octor = JS_GetPropertyStr(ctx, g, "Object");
    JS_FreeValue(ctx, g);
    if (JS_IsException(octor)) {
        JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    JSValue fr = JS_GetPropertyStr(ctx, octor, "freeze");
    if (JS_IsException(fr)) {
        JS_FreeValue(ctx, octor);
        JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    if (JS_IsFunction(ctx, fr)) {
        JSValueConst a[1] = { obj };
        JSValue r = JS_Call(ctx, fr, octor, 1, a);
        if (JS_IsException(r)) {
            JS_FreeValue(ctx, fr);
            JS_FreeValue(ctx, octor);
            JS_FreeValue(ctx, obj);
            return JS_EXCEPTION;
        }
        JS_FreeValue(ctx, r);
    }
    JS_FreeValue(ctx, fr);
    JS_FreeValue(ctx, octor);
    return obj;
}

JSValue grpc_make_error(JSContext* ctx, int code, const char* details, JSValueConst meta)
{
    JSValue err = JS_NewError(ctx);
    JSValue holder, s, md;
    const char* sname = grpck_status_name(code);
    const char* det = details ? details : "";
    if (JS_IsException(err))
        return JS_EXCEPTION;
    holder = JS_GetClassProto(ctx, grpc_err_holder_id);
    if (JS_IsObject(holder)) {
        JSValue proto = JS_GetPropertyStr(ctx, holder, "proto");
        if (JS_IsException(proto)) {
            JS_FreeValue(ctx, holder);
            JS_FreeValue(ctx, err);
            return JS_EXCEPTION;
        }
        if (JS_IsObject(proto))
            (void)JS_SetPrototype(ctx, err, proto);
        JS_FreeValue(ctx, proto);
    }
    JS_FreeValue(ctx, holder);

    size_t sn_len = strlen(sname);
    size_t det_len = strlen(det);
    size_t msg_len = sn_len + (det_len ? (2u + det_len) : 0u);
    char* msg = (char*)malloc(msg_len + 1u);
    if (!msg) {
        JS_FreeValue(ctx, err);
        return JS_ThrowOutOfMemory(ctx);
    }
    memcpy(msg, sname, sn_len);
    if (det_len) {
        msg[sn_len] = ':';
        msg[sn_len + 1u] = ' ';
        memcpy(msg + sn_len + 2u, det, det_len);
    }
    msg[msg_len] = '\0';

    s = JS_NewStringLen(ctx, msg, msg_len);
    free(msg);
    if (JS_IsException(s)
        || JS_DefinePropertyValueStr(ctx, err, "message", s, JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE) < 0)
        goto fail;
    if (JS_DefinePropertyValueStr(ctx, err, "code", JS_NewInt32(ctx, code), JS_PROP_C_W_E) < 0)
        goto fail;
    s = JS_NewString(ctx, sname);
    if (JS_IsException(s)
        || JS_DefinePropertyValueStr(ctx, err, "statusName", s, JS_PROP_C_W_E) < 0)
        goto fail;
    s = JS_NewStringLen(ctx, det, det_len);
    if (JS_IsException(s)
        || JS_DefinePropertyValueStr(ctx, err, "details", s, JS_PROP_C_W_E) < 0)
        goto fail;

    if (!JS_IsUndefined(meta) && grpc_meta_get(meta)) {
        md = JS_DupValue(ctx, meta);
    } else {
        md = grpc_meta_new_js(ctx, NULL);
        if (JS_IsException(md))
            goto fail;
    }
    if (JS_DefinePropertyValueStr(ctx, err, "metadata", md, JS_PROP_C_W_E) < 0)
        goto fail;
    return err;
fail:
    JS_FreeValue(ctx, err);
    return JS_EXCEPTION;
}

int grpc_extract_error(JSContext* ctx, JSValueConst err, int* out_code,
    char** out_details, grpc_meta_t** out_meta)
{
    *out_code = GRPCK_STATUS_INTERNAL;
    *out_details = NULL;
    *out_meta = NULL;
    if (JS_IsObject(err)) {
        JSValue cv = JS_GetPropertyStr(ctx, err, "code");
        if (!JS_IsException(cv) && JS_IsNumber(cv)) {
            int32_t c = 0;
            if (JS_ToInt32(ctx, &c, cv) == 0 && c >= 0 && c <= 16)
                *out_code = c;
        } else if (JS_IsException(cv) && !JS_HasUncatchableException(ctx)) {
            dyn_exc_drop(ctx);
        }
        JS_FreeValue(ctx, cv);

        JSValue dv = JS_GetPropertyStr(ctx, err, "details");
        if (JS_IsException(dv)) {
            if (!JS_HasUncatchableException(ctx))
                dyn_exc_drop(ctx);
            dv = JS_UNDEFINED;
        }
        if (!JS_IsString(dv)) {
            JS_FreeValue(ctx, dv);
            dv = JS_GetPropertyStr(ctx, err, "message");
            if (JS_IsException(dv)) {
                if (!JS_HasUncatchableException(ctx))
                    dyn_exc_drop(ctx);
                dv = JS_UNDEFINED;
            }
        }
        if (JS_IsString(dv)) {
            size_t dlen = 0;
            const char* ds = JS_ToCStringLen(ctx, &dlen, dv);
            if (ds) {
                *out_details = (char*)malloc(dlen + 1u);
                if (*out_details) {
                    memcpy(*out_details, ds, dlen + 1u);
                }
                JS_FreeCString(ctx, ds);
            }
        }
        JS_FreeValue(ctx, dv);

        JSValue mv = JS_GetPropertyStr(ctx, err, "metadata");
        if (!JS_IsException(mv)) {
            grpc_meta_t* src = grpc_meta_get(mv);
            if (src && src->len > 0) {
                grpc_meta_t* cp = (grpc_meta_t*)calloc(1, sizeof(*cp));
                if (cp && grpc_meta_copy(cp, src) == 0)
                    *out_meta = cp;
                else {
                    grpc_meta_free_fields(cp);
                    free(cp);
                }
            }
        } else if (!JS_HasUncatchableException(ctx)) {
            dyn_exc_drop(ctx);
        }
        JS_FreeValue(ctx, mv);
    } else if (JS_IsString(err)) {
        size_t dlen = 0;
        const char* ds = JS_ToCStringLen(ctx, &dlen, err);
        if (ds) {
            *out_details = (char*)malloc(dlen + 1u);
            if (*out_details)
                memcpy(*out_details, ds, dlen + 1u);
            JS_FreeCString(ctx, ds);
        }
    }
    return 0;
}

static JSValue grpc_error_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    int32_t code = GRPCK_STATUS_UNKNOWN;
    const char* details = "";
    JSValueConst meta = JS_UNDEFINED;
    (void)new_target;

    if (argc < 1 || !JS_IsNumber(argv[0]))
        return JS_ThrowTypeError(ctx, "GrpcError: code must be a number");
    if (JS_ToInt32(ctx, &code, argv[0]) < 0)
        return JS_EXCEPTION;
    if (code < 0 || code > 16)
        return JS_ThrowRangeError(ctx, "GrpcError: code must be 0..16");
    if (argc > 1 && !JS_IsUndefined(argv[1])) {
        details = JS_ToCString(ctx, argv[1]);
        if (!details)
            return JS_EXCEPTION;
    }
    if (argc > 2 && !JS_IsUndefined(argv[2])) {
        if (!grpc_meta_get(argv[2])) {
            if (argc > 1 && !JS_IsUndefined(argv[1]))
                JS_FreeCString(ctx, details);
            return JS_ThrowTypeError(ctx, "GrpcError: metadata must be a GrpcMetadata instance");
        }
        meta = argv[2];
    }
    JSValue err = grpc_make_error(ctx, code, details, meta);
    if (argc > 1 && !JS_IsUndefined(argv[1]))
        JS_FreeCString(ctx, details);
    return err;
}

static const JSClassDef grpc_err_holder_class = {
    "GrpcErrorHolder",
};

static int grpc_register_error(JSContext* ctx, JSModuleDef* m)
{
    JSValue base, errproto, proto, ctor, holder;

    if (dyn_class_ensure(ctx, &grpc_err_holder_id, &grpc_err_holder_class) < 0)
        return -1;
    holder = JS_GetClassProto(ctx, grpc_err_holder_id);
    if (JS_IsObject(holder)) {
        ctor = JS_GetPropertyStr(ctx, holder, "ctor");
        JS_FreeValue(ctx, holder);
        if (JS_IsException(ctor))
            return -1;
        return JS_SetModuleExport(ctx, m, "GrpcError", ctor);
    }
    JS_FreeValue(ctx, holder);
    base = JS_NewError(ctx);
    if (JS_IsException(base))
        return -1;
    errproto = JS_GetPrototype(ctx, base);
    JS_FreeValue(ctx, base);
    if (JS_IsException(errproto))
        return -1;
    proto = JS_NewObjectProto(ctx, errproto);
    JS_FreeValue(ctx, errproto);
    if (JS_IsException(proto))
        return -1;
    JSValue nstr = JS_NewString(ctx, "GrpcError");
    if (JS_IsException(nstr)
        || JS_DefinePropertyValueStr(ctx, proto, "name", nstr,
               JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE)
            < 0) {
        JS_FreeValue(ctx, proto);
        return -1;
    }
    ctor = JS_NewCFunction2(ctx, grpc_error_ctor, "GrpcError", 3, JS_CFUNC_constructor_or_func, 0);
    if (JS_IsException(ctor)) {
        JS_FreeValue(ctx, proto);
        return -1;
    }
    if (JS_SetConstructor(ctx, ctor, proto) < 0) {
        JS_FreeValue(ctx, proto);
        JS_FreeValue(ctx, ctor);
        return -1;
    }
    holder = JS_NewObjectProto(ctx, JS_NULL);
    if (JS_IsException(holder)
        || JS_SetPropertyStr(ctx, holder, "ctor", JS_DupValue(ctx, ctor)) < 0
        || JS_SetPropertyStr(ctx, holder, "proto", JS_DupValue(ctx, proto)) < 0) {
        JS_FreeValue(ctx, holder);
        JS_FreeValue(ctx, proto);
        JS_FreeValue(ctx, ctor);
        return -1;
    }
    JS_FreeValue(ctx, proto);
    JS_SetClassProto(ctx, grpc_err_holder_id, holder);
    return JS_SetModuleExport(ctx, m, "GrpcError", ctor);
}

/* Pure Wire Helpers */

static JSValue grpc_fn_encode_frame(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    const uint8_t* ptr = NULL;
    size_t len = 0;
    JSValue keep = JS_UNDEFINED;
    uint8_t compressed = 0;
    grpck_buf_t out;
    (void)this_val;

    if (argc < 1)
        return JS_ThrowTypeError(ctx, "encodeFrame: payload is required");
    if (grpc_get_byte_view(ctx, argv[0], &ptr, &len, &keep) < 0)
        return JS_EXCEPTION;
    if (argc > 1 && !JS_IsUndefined(argv[1])) {
        if (!JS_IsBool(argv[1])) {
            JS_FreeValue(ctx, keep);
            return JS_ThrowTypeError(ctx, "encodeFrame: compressed must be a boolean");
        }
        compressed = JS_ToBool(ctx, argv[1]) ? 1u : 0u;
    }
    grpck_buf_init(&out);
    grpck_err_t rc = grpck_lpm_encode(&out, compressed, ptr, len, GRPC_MAX_MSG_CAP);
    JS_FreeValue(ctx, keep);
    if (rc != GRPCK_OK) {
        grpck_buf_free(&out);
        if (rc == GRPCK_ERR_LIMIT)
            return JS_ThrowRangeError(ctx, "encodeFrame: payload exceeds max message size");
        return JS_ThrowOutOfMemory(ctx);
    }
    JSValue u8 = grpc_new_u8_copy(ctx, out.p, out.len);
    grpck_buf_free(&out);
    return u8;
}

static JSValue grpc_fn_decode_frame(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    const uint8_t* ptr = NULL;
    size_t len = 0;
    JSValue keep = JS_UNDEFINED;
    uint32_t max_msg = GRPC_DEFAULT_MAX_MSG;
    uint8_t compressed = 0;
    const uint8_t* pl = NULL;
    uint32_t plen = 0;
    size_t consumed = 0;
    (void)this_val;

    if (argc < 1)
        return JS_ThrowTypeError(ctx, "decodeFrame: bytes is required");
    if (grpc_get_byte_view(ctx, argv[0], &ptr, &len, &keep) < 0)
        return JS_EXCEPTION;
    if (argc > 1 && !JS_IsUndefined(argv[1])) {
        double d = 0;
        if (!JS_IsNumber(argv[1]) || JS_ToFloat64(ctx, &d, argv[1]) < 0) {
            JS_FreeValue(ctx, keep);
            return JS_ThrowTypeError(ctx, "decodeFrame: maxMessageBytes must be a number");
        }
        if (!isfinite(d) || d < 1 || d > (double)GRPC_MAX_MSG_CAP || trunc(d) != d) {
            JS_FreeValue(ctx, keep);
            return JS_ThrowRangeError(ctx, "decodeFrame: maxMessageBytes out of range");
        }
        max_msg = (uint32_t)d;
    }

    grpck_err_t rc = grpck_lpm_decode_one(ptr, len, max_msg, &compressed, &pl, &plen, &consumed);
    if (rc == GRPCK_MORE) {
        JS_FreeValue(ctx, keep);
        return JS_NULL;
    }
    if (rc != GRPCK_OK) {
        JS_FreeValue(ctx, keep);
        if (rc == GRPCK_ERR_LIMIT)
            return JS_ThrowRangeError(ctx, "decodeFrame: message exceeds maxMessageBytes");
        return JS_ThrowTypeError(ctx, "decodeFrame: invalid gRPC frame");
    }
    JSValue payload = grpc_new_u8_copy(ctx, pl, plen);
    JS_FreeValue(ctx, keep);
    if (JS_IsException(payload))
        return JS_EXCEPTION;
    JSValue obj = JS_NewObject(ctx);
    if (JS_IsException(obj)) {
        JS_FreeValue(ctx, payload);
        return JS_EXCEPTION;
    }
    if (JS_DefinePropertyValueStr(ctx, obj, "compressed", JS_NewBool(ctx, compressed != 0), JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, payload);
        JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    if (JS_DefinePropertyValueStr(ctx, obj, "payload", payload, JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, obj, "bytesConsumed", JS_NewUint32(ctx, (uint32_t)consumed), JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    return obj;
}

static JSValue grpc_fn_encode_timeout(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    double d = 0;
    char out[16];
    size_t out_len = 0;
    (void)this_val;

    if (argc < 1 || !JS_IsNumber(argv[0]))
        return JS_ThrowTypeError(ctx, "encodeTimeout: ms must be a number");
    if (JS_ToFloat64(ctx, &d, argv[0]) < 0)
        return JS_EXCEPTION;
    if (!isfinite(d) || d <= 0 || d > 9007199254740991.0 || trunc(d) != d)
        return JS_ThrowRangeError(ctx, "encodeTimeout: ms must be a positive integer");
    if (grpck_timeout_encode_ms((uint64_t)d, out, &out_len) != GRPCK_OK)
        return JS_ThrowRangeError(ctx, "encodeTimeout: timeout out of range");
    return JS_NewStringLen(ctx, out, out_len);
}

static JSValue grpc_fn_decode_timeout(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    size_t slen = 0;
    const char* s;
    uint64_t ns = 0;
    (void)this_val;

    if (argc < 1 || !JS_IsString(argv[0]))
        return JS_ThrowTypeError(ctx, "decodeTimeout: header must be a string");
    s = JS_ToCStringLen(ctx, &slen, argv[0]);
    if (!s)
        return JS_EXCEPTION;
    if (memchr(s, 0, slen) || grpck_timeout_decode_ns(s, slen, &ns) != GRPCK_OK) {
        JS_FreeCString(ctx, s);
        return JS_ThrowTypeError(ctx, "decodeTimeout: invalid grpc-timeout header");
    }
    JS_FreeCString(ctx, s);
    return JS_NewFloat64(ctx, (double)ns / 1000000.0);
}

/* Client Stream Wrappers: GrpcReadableStream, GrpcWritableCall, GrpcBidiStream */

static void grpc_stream_wrap_finalizer(JSRuntime* rt, JSValue val)
{
    JSClassID cid = JS_GetClassID(val);
    grpc_stream_t* st = (grpc_stream_t*)JS_GetOpaque(val, cid);
    if (st)
        grpc_stream_unref_rt(rt, st);
}

static void grpc_stream_wrap_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark_func)
{
    JSClassID cid = JS_GetClassID(val);
    grpc_stream_t* st = (grpc_stream_t*)JS_GetOpaque(val, cid);
    if (st)
        grpc_stream_mark(rt, st, mark_func);
}

static grpc_stream_t* grpc_stream_from_any(JSContext* ctx, JSValueConst this_val, JSClassID cid)
{
    return (grpc_stream_t*)JS_GetOpaque2(ctx, this_val, cid);
}

static JSValue grpc_no_direct_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    (void)new_target;
    (void)argc;
    (void)argv;
    return JS_ThrowTypeError(ctx, "gRPC: stream objects cannot be constructed directly");
}

static JSValue grpc_stream_async_iter_self(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return JS_DupValue(ctx, this_val);
}

static grpc_stream_t* grpc_stream_by_kind(JSContext* ctx, JSValueConst this_val, int kind)
{
    JSClassID cid = kind == 0 ? grpc_rstream_class_id : (kind == 1 ? grpc_wcall_class_id : grpc_bidi_class_id);
    return grpc_stream_from_any(ctx, this_val, cid);
}

static JSValue grpc_stream_closed_get(JSContext* ctx, JSValueConst this_val, int kind)
{
    grpc_stream_t* st = grpc_stream_by_kind(ctx, this_val, kind);
    if (!st)
        return JS_EXCEPTION;
    return JS_NewBool(ctx, st->closed || !st->conn);
}

static JSValue grpc_stream_async_dispose(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int kind)
{
    grpc_stream_t* st = grpc_stream_by_kind(ctx, this_val, kind);
    JSValue fns[2], prom, r;
    (void)argc;
    (void)argv;
    if (!st)
        return JS_EXCEPTION;
    grpc_stream_cancel(st, GRPCK_STATUS_CANCELLED, "Cancelled");
    if (JS_HasUncatchableException(ctx))
        return JS_EXCEPTION;
    prom = JS_NewPromiseCapability(ctx, fns);
    if (JS_IsException(prom))
        return JS_EXCEPTION;
    JSValueConst a[1] = { JS_UNDEFINED };
    r = JS_Call(ctx, fns[0], JS_UNDEFINED, 1, a);
    JS_FreeValue(ctx, fns[0]);
    JS_FreeValue(ctx, fns[1]);
    if (JS_IsException(r)) {
        if (JS_HasUncatchableException(ctx)) {
            JS_FreeValue(ctx, prom);
            return JS_EXCEPTION;
        }
        dyn_exc_drop(ctx);
    }
    JS_FreeValue(ctx, r);
    return prom;
}

static JSValue grpc_stream_r_closed(JSContext* ctx, JSValueConst this_val) { return grpc_stream_closed_get(ctx, this_val, 0); }
static JSValue grpc_stream_w_closed(JSContext* ctx, JSValueConst this_val) { return grpc_stream_closed_get(ctx, this_val, 1); }
static JSValue grpc_stream_b_closed(JSContext* ctx, JSValueConst this_val) { return grpc_stream_closed_get(ctx, this_val, 2); }

static JSValue grpc_rstream_next(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    grpc_stream_t* st = grpc_stream_from_any(ctx, this_val, grpc_rstream_class_id);
    (void)argc;
    (void)argv;
    if (!st)
        return JS_EXCEPTION;
    return grpc_stream_iter_next(ctx, st);
}

static JSValue grpc_rstream_return(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    grpc_stream_t* st = grpc_stream_from_any(ctx, this_val, grpc_rstream_class_id);
    (void)argc;
    (void)argv;
    if (!st)
        return JS_EXCEPTION;
    return grpc_stream_iter_return(ctx, st);
}

static JSValue grpc_rstream_cancel(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    grpc_stream_t* st = grpc_stream_from_any(ctx, this_val, grpc_rstream_class_id);
    (void)argc;
    (void)argv;
    if (!st)
        return JS_EXCEPTION;
    grpc_stream_cancel(st, GRPCK_STATUS_CANCELLED, "Cancelled");
    return JS_UNDEFINED;
}

static JSValue grpc_rstream_get_headers(JSContext* ctx, JSValueConst this_val)
{
    grpc_stream_t* st = grpc_stream_from_any(ctx, this_val, grpc_rstream_class_id);
    if (!st)
        return JS_EXCEPTION;
    return JS_DupValue(ctx, st->hdr_prom);
}

static JSValue grpc_rstream_get_trailers(JSContext* ctx, JSValueConst this_val)
{
    grpc_stream_t* st = grpc_stream_from_any(ctx, this_val, grpc_rstream_class_id);
    if (!st)
        return JS_EXCEPTION;
    return JS_DupValue(ctx, st->trl_prom);
}

static JSValue grpc_stream_send_common(JSContext* ctx, grpc_stream_t* st, int argc, JSValueConst* argv)
{
    JSValue fns[2];
    JSValue prom;
    uint8_t* buf = NULL;
    size_t len = 0;

    if (argc < 1)
        return JS_ThrowTypeError(ctx, "gRPC: send() requires a message");
    if (st->closed || st->local_end || !st->conn) {
        prom = JS_NewPromiseCapability(ctx, fns);
        if (JS_IsException(prom))
            return JS_EXCEPTION;
        JSValue err = grpc_make_error(ctx, GRPCK_STATUS_CANCELLED, "Stream is closed", JS_UNDEFINED);
        if (JS_IsException(err)) {
            JS_FreeValue(ctx, fns[0]);
            JS_FreeValue(ctx, fns[1]);
            JS_FreeValue(ctx, prom);
            return JS_EXCEPTION;
        }
        JSValueConst a[1] = { err };
        JSValue r = JS_Call(ctx, fns[1], JS_UNDEFINED, 1, a);
        if (JS_IsException(r) && !JS_HasUncatchableException(ctx))
            dyn_exc_drop(ctx);
        JS_FreeValue(ctx, r);
        JS_FreeValue(ctx, err);
        JS_FreeValue(ctx, fns[0]);
        JS_FreeValue(ctx, fns[1]);
        return prom;
    }
    if (grpc_encode_msg_val(ctx, argv[0], st->codec_encode, &buf, &len) < 0)
        return JS_EXCEPTION;
    int rc = grpc_stream_send_message(st, buf, len);
    free(buf);

    prom = JS_NewPromiseCapability(ctx, fns);
    if (JS_IsException(prom))
        return JS_EXCEPTION;
    if (rc < 0) {
        JSValue err = grpc_make_error(ctx,
            rc == GRPCK_ERR_LIMIT ? GRPCK_STATUS_RESOURCE_EXHAUSTED : GRPCK_STATUS_INTERNAL,
            rc == GRPCK_ERR_LIMIT ? "Message exceeds maxMessageBytes" : "Failed to send message",
            JS_UNDEFINED);
        if (JS_IsException(err)) {
            JS_FreeValue(ctx, fns[0]);
            JS_FreeValue(ctx, fns[1]);
            JS_FreeValue(ctx, prom);
            return JS_EXCEPTION;
        }
        JSValueConst a[1] = { err };
        JSValue r = JS_Call(ctx, fns[1], JS_UNDEFINED, 1, a);
        if (JS_IsException(r) && !JS_HasUncatchableException(ctx))
            dyn_exc_drop(ctx);
        JS_FreeValue(ctx, r);
        JS_FreeValue(ctx, err);
    } else {
        JSValueConst a[1] = { JS_UNDEFINED };
        JSValue r = JS_Call(ctx, fns[0], JS_UNDEFINED, 1, a);
        if (JS_IsException(r) && !JS_HasUncatchableException(ctx))
            dyn_exc_drop(ctx);
        JS_FreeValue(ctx, r);
    }
    JS_FreeValue(ctx, fns[0]);
    JS_FreeValue(ctx, fns[1]);
    return prom;
}

static JSValue grpc_wcall_send(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    grpc_stream_t* st = grpc_stream_from_any(ctx, this_val, grpc_wcall_class_id);
    if (!st)
        return JS_EXCEPTION;
    return grpc_stream_send_common(ctx, st, argc, argv);
}

static JSValue grpc_wcall_end(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    grpc_stream_t* st = grpc_stream_from_any(ctx, this_val, grpc_wcall_class_id);
    (void)argc;
    (void)argv;
    if (!st)
        return JS_EXCEPTION;
    (void)grpc_stream_send_end(st);
    return JS_DupValue(ctx, st->hdr_prom);
}

static JSValue grpc_wcall_cancel(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    grpc_stream_t* st = grpc_stream_from_any(ctx, this_val, grpc_wcall_class_id);
    (void)argc;
    (void)argv;
    if (!st)
        return JS_EXCEPTION;
    grpc_stream_cancel(st, GRPCK_STATUS_CANCELLED, "Cancelled");
    return JS_UNDEFINED;
}

static JSValue grpc_bidi_next(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    grpc_stream_t* st = grpc_stream_from_any(ctx, this_val, grpc_bidi_class_id);
    (void)argc;
    (void)argv;
    if (!st)
        return JS_EXCEPTION;
    return grpc_stream_iter_next(ctx, st);
}

static JSValue grpc_bidi_return(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    grpc_stream_t* st = grpc_stream_from_any(ctx, this_val, grpc_bidi_class_id);
    (void)argc;
    (void)argv;
    if (!st)
        return JS_EXCEPTION;
    return grpc_stream_iter_return(ctx, st);
}

static JSValue grpc_bidi_send(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    grpc_stream_t* st = grpc_stream_from_any(ctx, this_val, grpc_bidi_class_id);
    if (!st)
        return JS_EXCEPTION;
    return grpc_stream_send_common(ctx, st, argc, argv);
}

static JSValue grpc_bidi_end(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    grpc_stream_t* st = grpc_stream_from_any(ctx, this_val, grpc_bidi_class_id);
    (void)argc;
    (void)argv;
    if (!st)
        return JS_EXCEPTION;
    (void)grpc_stream_send_end(st);
    return JS_UNDEFINED;
}

static JSValue grpc_bidi_cancel(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    grpc_stream_t* st = grpc_stream_from_any(ctx, this_val, grpc_bidi_class_id);
    (void)argc;
    (void)argv;
    if (!st)
        return JS_EXCEPTION;
    grpc_stream_cancel(st, GRPCK_STATUS_CANCELLED, "Cancelled");
    return JS_UNDEFINED;
}

static JSValue grpc_bidi_get_headers(JSContext* ctx, JSValueConst this_val)
{
    grpc_stream_t* st = grpc_stream_from_any(ctx, this_val, grpc_bidi_class_id);
    if (!st)
        return JS_EXCEPTION;
    return JS_DupValue(ctx, st->hdr_prom);
}

static JSValue grpc_bidi_get_trailers(JSContext* ctx, JSValueConst this_val)
{
    grpc_stream_t* st = grpc_stream_from_any(ctx, this_val, grpc_bidi_class_id);
    if (!st)
        return JS_EXCEPTION;
    return JS_DupValue(ctx, st->trl_prom);
}

/* Server Context & Server Stream Wrappers */

static JSValue grpc_sctx_get_path(JSContext* ctx, JSValueConst this_val)
{
    grpc_stream_t* st = grpc_stream_from_any(ctx, this_val, grpc_sctx_class_id);
    if (!st)
        return JS_EXCEPTION;
    return JS_NewStringLen(ctx, st->path ? st->path : "", st->path_len);
}

static JSValue grpc_sctx_get_metadata(JSContext* ctx, JSValueConst this_val)
{
    grpc_stream_t* st = grpc_stream_from_any(ctx, this_val, grpc_sctx_class_id);
    if (!st)
        return JS_EXCEPTION;
    return JS_DupValue(ctx, st->req_headers);
}

static JSValue grpc_sctx_get_deadline(JSContext* ctx, JSValueConst this_val)
{
    grpc_stream_t* st = grpc_stream_from_any(ctx, this_val, grpc_sctx_class_id);
    if (!st)
        return JS_EXCEPTION;
    return JS_NewFloat64(ctx, (double)st->deadline_ms);
}

static JSValue grpc_sctx_get_cancelled(JSContext* ctx, JSValueConst this_val)
{
    grpc_stream_t* st = grpc_stream_from_any(ctx, this_val, grpc_sctx_class_id);
    if (!st)
        return JS_EXCEPTION;
    return JS_NewBool(ctx, st->cancelled);
}

static JSValue grpc_sctx_send_headers(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    grpc_stream_t* st = grpc_stream_from_any(ctx, this_val, grpc_sctx_class_id);
    if (!st)
        return JS_EXCEPTION;
    if (st->headers_sent)
        return JS_ThrowTypeError(ctx, "GrpcServerContext.sendHeaders: headers already sent");
    if (argc > 0 && !JS_IsUndefined(argv[0])) {
        if (!grpc_meta_get(argv[0]))
            return JS_ThrowTypeError(ctx, "GrpcServerContext.sendHeaders: expected GrpcMetadata");
        JS_FreeValue(ctx, st->resp_headers);
        st->resp_headers = JS_DupValue(ctx, argv[0]);
    }
    if (grpc_server_send_headers(st) < 0)
        return JS_ThrowInternalError(ctx, "GrpcServerContext.sendHeaders: failed to send");
    return JS_UNDEFINED;
}

static JSValue grpc_sctx_set_trailers(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    grpc_stream_t* st = grpc_stream_from_any(ctx, this_val, grpc_sctx_class_id);
    if (!st)
        return JS_EXCEPTION;
    if (argc < 1 || !grpc_meta_get(argv[0]))
        return JS_ThrowTypeError(ctx, "GrpcServerContext.setTrailers: expected GrpcMetadata");
    JS_FreeValue(ctx, st->resp_trailers);
    st->resp_trailers = JS_DupValue(ctx, argv[0]);
    return JS_UNDEFINED;
}

JSValue grpc_server_make_ctx_obj(JSContext* ctx, grpc_stream_t* st)
{
    JSValue obj = JS_NewObjectClass(ctx, (int)grpc_sctx_class_id);
    if (JS_IsException(obj))
        return JS_EXCEPTION;
    grpc_stream_ref(st);
    JS_SetOpaque(obj, st);
    return obj;
}

static JSValue grpc_sstream_send(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    grpc_stream_t* st = grpc_stream_from_any(ctx, this_val, grpc_sstream_class_id);
    if (!st)
        return JS_EXCEPTION;
    return grpc_stream_send_common(ctx, st, argc, argv);
}

static JSValue grpc_sstream_next(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    grpc_stream_t* st = grpc_stream_from_any(ctx, this_val, grpc_sstream_class_id);
    (void)argc;
    (void)argv;
    if (!st)
        return JS_EXCEPTION;
    return grpc_stream_iter_next(ctx, st);
}

static JSValue grpc_sstream_return(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    grpc_stream_t* st = grpc_stream_from_any(ctx, this_val, grpc_sstream_class_id);
    (void)argc;
    (void)argv;
    if (!st)
        return JS_EXCEPTION;
    return grpc_stream_iter_return(ctx, st);
}

JSValue grpc_server_make_stream_obj(JSContext* ctx, grpc_stream_t* st)
{
    JSValue obj = JS_NewObjectClass(ctx, (int)grpc_sstream_class_id);
    if (JS_IsException(obj))
        return JS_EXCEPTION;
    grpc_stream_ref(st);
    JS_SetOpaque(obj, st);
    return obj;
}

/* GrpcClient */

static void grpc_client_sweep(JSContext* ctx, JSRuntime* rt, void* opaque)
{
    grpc_client_t* cl = (grpc_client_t*)opaque;
    (void)ctx;
    if (!cl)
        return;
    grpc_in_final++;
    if (cl->conn)
        grpc_conn_close(cl->conn, GRPCK_H2_NO_ERROR, GRPCK_STATUS_CANCELLED, "Shutdown");
    grpc_in_final--;
    if (!cl->self_held)
        return;
    JSValue s = cl->self;
    cl->self = JS_UNDEFINED;
    cl->self_held = 0;
    JS_FreeValueRT(rt, s);
}

static JSValue grpc_release_job(JSContext* ctx, int argc, JSValueConst* argv)
{
    (void)ctx;
    (void)argc;
    (void)argv;
    return JS_UNDEFINED;
}

void grpc_client_hold(JSContext* ctx, JSValueConst obj, grpc_client_t* cl)
{
    if (cl->self_held)
        return;
    cl->self = JS_DupValue(ctx, obj);
    cl->self_held = 1;
    JS_AddShutdownSweep(cl->rt, grpc_client_sweep, cl);
}

void grpc_client_release_if_idle(grpc_client_t* cl)
{
    if (!cl || !cl->self_held)
        return;
    if (cl->conn && cl->conn->nstreams > 0)
        return;
    JSValue s = cl->self;
    cl->self = JS_UNDEFINED;
    cl->self_held = 0;
    JS_RemoveShutdownSweep(cl->rt, grpc_client_sweep, cl);
    if (grpc_in_final) {
        JS_FreeValueRT(cl->rt, s);
        return;
    }
    if (JS_EnqueueJob(cl->ctx, grpc_release_job, 1, (JSValueConst*)&s) < 0) {
        cl->self = s;
        cl->self_held = 1;
        JS_AddShutdownSweep(cl->rt, grpc_client_sweep, cl);
        return;
    }
    JS_FreeValue(cl->ctx, s);
}

static void grpc_client_dispose(void* native)
{
    grpc_client_t* cl = (grpc_client_t*)native;
    if (!cl)
        return;
    cl->closing = 1;
    if (cl->hooked) {
        dyn_net_off_drain(cl);
        cl->hooked = 0;
    }
    if (cl->conn) {
        grpc_h2_conn_t* c = cl->conn;
        c->client = NULL;
        cl->conn = NULL;
        grpc_conn_destroy(c);
    }
    if (cl->aio && !cl->released) {
        cl->released = 1;
        dyn_net_reactor_release_rt(cl->rt);
    }
    if (cl->self_held) {
        JSValue s = cl->self;
        cl->self = JS_UNDEFINED;
        cl->self_held = 0;
        JS_RemoveShutdownSweep(cl->rt, grpc_client_sweep, cl);
        JS_FreeValueRT(cl->rt, s);
    }
    free(cl->host);
    free(cl->unix_path);
    free(cl->authority);
#ifdef CONFIG_TLS
    if (cl->tls_ctx)
        dyn_tls_ctx_free(cl->tls_ctx);
    free(cl->tls_ca);
    free(cl->tls_cert);
    free(cl->tls_key);
#endif
    free(cl);
}

static void grpc_client_finalizer(JSRuntime* rt, JSValue val)
{
    grpc_in_final++;
    dyn_res_finalizer(rt, val);
    grpc_in_final--;
}

static void grpc_client_gc_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark_func)
{
    DynResource* res = (DynResource*)JS_GetOpaque(val, grpc_client_class_id);
    if (!res || !res->native)
        return;
    grpc_client_t* cl = (grpc_client_t*)res->native;
    if (cl->conn)
        grpc_conn_mark(rt, cl->conn, mark_func);
}

static int grpc_parse_target(JSContext* ctx, const char* target, size_t tlen,
    char** out_host, uint16_t* out_port, char** out_unix, int* out_https)
{
    const char* p = target;
    size_t rem = tlen;
    *out_host = NULL;
    *out_port = 0;
    *out_unix = NULL;
    *out_https = 0;

    if (rem == 0) {
        JS_ThrowTypeError(ctx, "GrpcClient: target must be non-empty");
        return -1;
    }
    if (rem > 7 && memcmp(p, "unix://", 7) == 0) {
        p += 7;
        rem -= 7;
        if (rem == 0) {
            JS_ThrowTypeError(ctx, "GrpcClient: unix target path is empty");
            return -1;
        }
        *out_unix = (char*)malloc(rem + 1u);
        if (!*out_unix) {
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        memcpy(*out_unix, p, rem);
        (*out_unix)[rem] = '\0';
        return 0;
    }
    if (rem > 8 && memcmp(p, "https://", 8) == 0) {
        *out_https = 1;
        p += 8;
        rem -= 8;
    } else if (rem > 7 && memcmp(p, "http://", 7) == 0) {
        p += 7;
        rem -= 7;
    } else if (rem > 6 && memcmp(p, "dns:///", 7) == 0) {
        p += 7;
        rem -= 7;
    }
    while (rem > 0 && p[rem - 1u] == '/')
        rem--;
    if (rem == 0) {
        JS_ThrowTypeError(ctx, "GrpcClient: invalid target");
        return -1;
    }

    const char* host_s = p;
    size_t host_len = rem;
    const char* port_s = NULL;
    size_t port_len = 0;

    if (p[0] == '[') {
        const char* rb = (const char*)memchr(p, ']', rem);
        if (!rb) {
            JS_ThrowTypeError(ctx, "GrpcClient: invalid IPv6 target");
            return -1;
        }
        host_s = p + 1;
        host_len = (size_t)(rb - host_s);
        size_t after = (size_t)(rb - p) + 1u;
        if (after < rem) {
            if (p[after] != ':') {
                JS_ThrowTypeError(ctx, "GrpcClient: invalid target port");
                return -1;
            }
            port_s = p + after + 1u;
            port_len = rem - after - 1u;
        }
    } else {
        const char* colon = (const char*)memchr(p, ':', rem);
        if (colon) {
            host_len = (size_t)(colon - p);
            port_s = colon + 1;
            port_len = rem - host_len - 1u;
        }
    }
    if (host_len == 0) {
        JS_ThrowTypeError(ctx, "GrpcClient: missing host in target");
        return -1;
    }
    if (port_s) {
        if (port_len == 0 || port_len > 5) {
            JS_ThrowRangeError(ctx, "GrpcClient: invalid port in target");
            return -1;
        }
        unsigned pv = 0;
        for (size_t i = 0; i < port_len; i++) {
            if (port_s[i] < '0' || port_s[i] > '9') {
                JS_ThrowRangeError(ctx, "GrpcClient: invalid port in target");
                return -1;
            }
            pv = pv * 10u + (unsigned)(port_s[i] - '0');
        }
        if (pv < 1u || pv > 65535u) {
            JS_ThrowRangeError(ctx, "GrpcClient: port must be 1..65535");
            return -1;
        }
        *out_port = (uint16_t)pv;
    }
    *out_host = (char*)malloc(host_len + 1u);
    if (!*out_host) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    memcpy(*out_host, host_s, host_len);
    (*out_host)[host_len] = '\0';
    return 0;
}

static JSValue grpc_client_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    grpc_client_t* cl;
    int tls_seen = 0, mm = 0, mm_seen = 0, ct = 0, ct_seen = 0, dt = 0, dt_seen = 0;
    int enc_i = 0, enc_seen = 0, https_scheme = 0;
    size_t tlen = 0;
    const char* target;

    if (argc < 1 || !JS_IsString(argv[0]))
        return JS_ThrowTypeError(ctx, "GrpcClient: target string is required");
    if (argc > 1 && !JS_IsUndefined(argv[1]) && !JS_IsObject(argv[1]))
        return JS_ThrowTypeError(ctx, "GrpcClient: options must be an object");

    target = JS_ToCStringLen(ctx, &tlen, argv[0]);
    if (!target)
        return JS_EXCEPTION;
    if (memchr(target, 0, tlen)) {
        JS_FreeCString(ctx, target);
        return JS_ThrowTypeError(ctx, "GrpcClient: target contains a NUL byte");
    }

    cl = (grpc_client_t*)calloc(1, sizeof(*cl));
    if (!cl) {
        JS_FreeCString(ctx, target);
        return JS_ThrowOutOfMemory(ctx);
    }
    cl->ctx = ctx;
    cl->rt = JS_GetRuntime(ctx);
    cl->self = JS_UNDEFINED;
    cl->max_msg_bytes = GRPC_DEFAULT_MAX_MSG;
    cl->connect_timeout_ms = GRPC_DEFAULT_CONNECT_MS;

    if (grpc_parse_target(ctx, target, tlen, &cl->host, &cl->port, &cl->unix_path, &https_scheme) < 0) {
        JS_FreeCString(ctx, target);
        grpc_client_dispose(cl);
        return JS_EXCEPTION;
    }
    JS_FreeCString(ctx, target);

    if (argc > 1 && JS_IsObject(argv[1])) {
        JSValueConst opt = argv[1];
        if (dyn_opts_strict(ctx, opt, grpc_client_opts_keys, (int)countof(grpc_client_opts_keys))) {
            grpc_client_dispose(cl);
            return JS_EXCEPTION;
        }
        if (grpc_opt_bool(ctx, opt, "tls", &cl->use_tls, &tls_seen) < 0
            || grpc_opt_bool(ctx, opt, "insecure", &cl->insecure, NULL) < 0
            || grpc_opt_str(ctx, opt, "authority", &cl->authority) < 0
            || grpc_opt_int(ctx, opt, "maxMessageBytes", &mm, &mm_seen) < 0
            || grpc_opt_int(ctx, opt, "connectTimeoutMs", &ct, &ct_seen) < 0
            || grpc_opt_int(ctx, opt, "defaultTimeoutMs", &dt, &dt_seen) < 0
            || grpc_opt_enum(ctx, opt, "encoding", grpc_enc_names, 3,
                "GrpcClient: encoding must be 'identity', 'gzip', or 'deflate'",
                &enc_i, &enc_seen)
                < 0) {
            grpc_client_dispose(cl);
            return JS_EXCEPTION;
        }
#ifdef CONFIG_TLS
        if (grpc_opt_str(ctx, opt, "ca", &cl->tls_ca) < 0
            || grpc_opt_str(ctx, opt, "cert", &cl->tls_cert) < 0
            || grpc_opt_str(ctx, opt, "key", &cl->tls_key) < 0) {
            grpc_client_dispose(cl);
            return JS_EXCEPTION;
        }
#else
        {
            char* tmp = NULL;
            if (grpc_opt_str(ctx, opt, "ca", &tmp) < 0 || tmp
                || grpc_opt_str(ctx, opt, "cert", &tmp) < 0 || tmp
                || grpc_opt_str(ctx, opt, "key", &tmp) < 0 || tmp) {
                free(tmp);
                grpc_client_dispose(cl);
                return JS_HasException(ctx) ? JS_EXCEPTION : dyn_tls_missing(ctx, "GrpcClient", "tls");
            }
        }
#endif
    }

    if (https_scheme) {
        if (tls_seen && !cl->use_tls) {
            grpc_client_dispose(cl);
            return JS_ThrowTypeError(ctx, "GrpcClient: https:// target conflicts with tls: false");
        }
        cl->use_tls = 1;
    }
    if (!cl->unix_path && cl->port == 0)
        cl->port = cl->use_tls ? 443u : 80u;
    if (mm_seen) {
        if (mm < 1024 || (uint32_t)mm > GRPC_MAX_MSG_CAP) {
            grpc_client_dispose(cl);
            return JS_ThrowRangeError(ctx, "GrpcClient: maxMessageBytes out of range");
        }
        cl->max_msg_bytes = (uint32_t)mm;
    }
    if (ct_seen) {
        if (ct < 0) {
            grpc_client_dispose(cl);
            return JS_ThrowRangeError(ctx, "GrpcClient: connectTimeoutMs must be >= 0");
        }
        cl->connect_timeout_ms = (uint64_t)ct;
    }
    if (dt_seen) {
        if (dt < 0) {
            grpc_client_dispose(cl);
            return JS_ThrowRangeError(ctx, "GrpcClient: defaultTimeoutMs must be >= 0");
        }
        cl->default_timeout_ms = (uint64_t)dt;
    }
    if (enc_seen)
        cl->encoding = (grpck_enc_t)enc_i;

#ifndef CONFIG_TLS
    if (cl->use_tls) {
        grpc_client_dispose(cl);
        return dyn_tls_missing(ctx, "GrpcClient", "tls");
    }
#endif

    if (!cl->authority) {
        if (cl->unix_path) {
            cl->authority = strdup("localhost");
        } else {
            size_t alen = strlen(cl->host) + 18u;
            cl->authority = (char*)malloc(alen);
            if (cl->authority) {
                if (strchr(cl->host, ':') != NULL)
                    snprintf(cl->authority, alen, "[%s]:%u", cl->host, (unsigned)cl->port);
                else
                    snprintf(cl->authority, alen, "%s:%u", cl->host, (unsigned)cl->port);
            }
        }
        if (!cl->authority) {
            grpc_client_dispose(cl);
            return JS_ThrowOutOfMemory(ctx);
        }
    }

    cl->aio = dyn_net_reactor_acquire(ctx);
    if (!cl->aio) {
        grpc_client_dispose(cl);
        return dyn_net_throw_no_reactor(ctx, "GrpcClient");
    }
    cl->conn = grpc_conn_new(ctx, cl->aio, 0, cl->max_msg_bytes, GRPC_DEFAULT_MAX_STREAMS);
    if (!cl->conn) {
        grpc_client_dispose(cl);
        return JS_ThrowOutOfMemory(ctx);
    }
    cl->conn->client = cl;
    cl->conn->use_tls = cl->use_tls;

    if (cl->connect_timeout_ms > 0)
        cl->connect_deadline_ms = dyn_timer_now_ms() + cl->connect_timeout_ms;

    cl->conn->fd = cl->unix_path
        ? dyn_aio_unix_connect(cl->aio, cl->unix_path, grpc_client_on_connect, cl->conn)
        : dyn_aio_connect(cl->aio, cl->host, cl->port, grpc_client_on_connect, cl->conn);
    if (cl->conn->fd < 0) {
        JSValue e = JS_ThrowInternalError(ctx, "GrpcClient: connect: %s", dyn_errstr(errno));
        grpc_client_dispose(cl);
        return e;
    }
    if (dyn_net_on_drain(grpc_client_tick, cl) == 0)
        cl->hooked = 1;

    return dyn_res_wrap(ctx, new_target, grpc_client_class_id, cl, grpc_client_dispose);
}

static grpc_client_t* grpc_client_this(JSContext* ctx, JSValueConst this_val)
{
    return (grpc_client_t*)dyn_res_native(ctx, this_val, grpc_client_class_id);
}

static int grpc_parse_call_opts(JSContext* ctx, grpc_client_t* cl, JSValueConst opt,
    grpc_stream_t* st)
{
    int to = 0, to_seen = 0, enc_i = 0, enc_seen = 0;

    st->send_enc = cl->encoding;
    st->req_timeout_ms = cl->default_timeout_ms;

    if (JS_IsUndefined(opt))
        goto finalize;
    if (!JS_IsObject(opt)) {
        JS_ThrowTypeError(ctx, "GrpcClient: call options must be an object");
        return -1;
    }
    if (dyn_opts_strict(ctx, opt, grpc_call_opts_keys, (int)countof(grpc_call_opts_keys)))
        return -1;
    if (grpc_opt_int(ctx, opt, "timeoutMs", &to, &to_seen) < 0
        || grpc_opt_enum(ctx, opt, "encoding", grpc_enc_names, 3,
            "GrpcClient: encoding must be 'identity', 'gzip', or 'deflate'",
            &enc_i, &enc_seen)
            < 0)
        return -1;
    if (to_seen) {
        if (to < 0) {
            JS_ThrowRangeError(ctx, "GrpcClient: timeoutMs must be >= 0");
            return -1;
        }
        st->req_timeout_ms = (uint64_t)to;
    }
    if (enc_seen)
        st->send_enc = (grpck_enc_t)enc_i;

    {
        JSValue mv = JS_GetPropertyStr(ctx, opt, "metadata");
        if (JS_IsException(mv))
            return -1;
        if (!JS_IsUndefined(mv)) {
            grpc_meta_t* src = grpc_meta_get(mv);
            if (!src) {
                JS_FreeValue(ctx, mv);
                JS_ThrowTypeError(ctx, "GrpcClient: metadata must be a GrpcMetadata instance");
                return -1;
            }
            st->req_meta_copy = (grpc_meta_t*)calloc(1, sizeof(*st->req_meta_copy));
            if (!st->req_meta_copy || grpc_meta_copy(st->req_meta_copy, src) < 0) {
                JS_FreeValue(ctx, mv);
                JS_ThrowOutOfMemory(ctx);
                return -1;
            }
        }
        JS_FreeValue(ctx, mv);
    }
    {
        JSValue cv = JS_GetPropertyStr(ctx, opt, "codec");
        if (JS_IsException(cv))
            return -1;
        int crc = grpc_parse_codec_opt(ctx, cv, &st->codec_encode, &st->codec_decode);
        JS_FreeValue(ctx, cv);
        if (crc < 0)
            return -1;
    }

finalize:
    if (st->req_timeout_ms > 0)
        st->deadline_ms = dyn_timer_now_ms() + st->req_timeout_ms;
    return 0;
}

static grpc_stream_t* grpc_client_prepare_stream(JSContext* ctx, JSValueConst this_val,
    grpc_client_t* cl, JSValueConst path_val, int kind, JSValueConst opt_val)
{
    if (!JS_IsString(path_val)) {
        JS_ThrowTypeError(ctx, "GrpcClient: path must be a string");
        return NULL;
    }
    size_t plen = 0;
    const char* path = JS_ToCStringLen(ctx, &plen, path_val);
    if (!path)
        return NULL;
    if (memchr(path, 0, plen) || !grpck_path_valid(path, plen)) {
        JS_FreeCString(ctx, path);
        JS_ThrowTypeError(ctx, "GrpcClient: invalid method path (expected /Service/Method)");
        return NULL;
    }
    grpc_stream_t* st = grpc_stream_new(ctx, cl->conn, 0, kind, 0, cl->max_msg_bytes);
    if (!st) {
        JS_FreeCString(ctx, path);
        JS_ThrowOutOfMemory(ctx);
        return NULL;
    }
    st->path = (char*)malloc(plen + 1u);
    if (!st->path) {
        JS_FreeCString(ctx, path);
        grpc_stream_unref(st);
        JS_ThrowOutOfMemory(ctx);
        return NULL;
    }
    memcpy(st->path, path, plen + 1u);
    st->path_len = plen;
    JS_FreeCString(ctx, path);

    if (grpc_parse_call_opts(ctx, cl, opt_val, st) < 0) {
        grpc_stream_unref(st);
        return NULL;
    }
    st->owner_obj = JS_DupValue(ctx, this_val);
    return st;
}

static JSValue grpc_client_unary(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    grpc_client_t* cl = grpc_client_this(ctx, this_val);
    if (!cl)
        return JS_EXCEPTION;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "GrpcClient.unary: path and request are required");

    grpc_stream_t* st = grpc_client_prepare_stream(ctx, this_val, cl, argv[0],
        GRPC_KIND_UNARY, argc > 2 ? argv[2] : JS_UNDEFINED);
    if (!st)
        return JS_EXCEPTION;

    if (grpc_encode_msg_val(ctx, argv[1], st->codec_encode, &st->init_payload, &st->init_payload_len) < 0) {
        grpc_stream_unref(st);
        return JS_EXCEPTION;
    }
    st->has_init_payload = 1;

    JSValue fns[2];
    JSValue prom = JS_NewPromiseCapability(ctx, fns);
    if (JS_IsException(prom)) {
        grpc_stream_unref(st);
        return JS_EXCEPTION;
    }
    st->resolve = fns[0];
    st->reject = fns[1];

    if (st->init_payload_len > cl->max_msg_bytes) {
        JSValue err = grpc_make_error(ctx, GRPCK_STATUS_RESOURCE_EXHAUSTED,
            "Request message exceeds maxMessageBytes", JS_UNDEFINED);
        if (JS_IsException(err)) {
            grpc_stream_unref(st);
            JS_FreeValue(ctx, prom);
            return JS_EXCEPTION;
        }
        JSValueConst a[1] = { err };
        JSValue r = JS_Call(ctx, st->reject, JS_UNDEFINED, 1, a);
        if (JS_IsException(r) && !JS_HasUncatchableException(ctx))
            dyn_exc_drop(ctx);
        JS_FreeValue(ctx, r);
        JS_FreeValue(ctx, err);
        grpc_stream_unref(st);
        return prom;
    }

    if (!cl->conn || cl->conn->state == GRPC_CONN_CLOSED || cl->conn->state == GRPC_CONN_GOAWAY) {
        JSValue err = grpc_make_error(ctx, GRPCK_STATUS_UNAVAILABLE, "Client is closed", JS_UNDEFINED);
        if (JS_IsException(err)) {
            grpc_stream_unref(st);
            JS_FreeValue(ctx, prom);
            return JS_EXCEPTION;
        }
        JSValueConst a[1] = { err };
        JSValue r = JS_Call(ctx, st->reject, JS_UNDEFINED, 1, a);
        if (JS_IsException(r) && !JS_HasUncatchableException(ctx))
            dyn_exc_drop(ctx);
        JS_FreeValue(ctx, r);
        JS_FreeValue(ctx, err);
        grpc_stream_unref(st);
        return prom;
    }

    grpc_client_hold(ctx, this_val, cl);
    if (grpc_conn_start_client_stream(cl->conn, st) < 0)
        grpc_client_release_if_idle(cl);
    grpc_stream_unref(st);
    return prom;
}

static JSValue grpc_client_server_stream(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    grpc_client_t* cl = grpc_client_this(ctx, this_val);
    if (!cl)
        return JS_EXCEPTION;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "GrpcClient.serverStream: path and request are required");

    grpc_stream_t* st = grpc_client_prepare_stream(ctx, this_val, cl, argv[0],
        GRPC_KIND_SERVER_STREAM, argc > 2 ? argv[2] : JS_UNDEFINED);
    if (!st)
        return JS_EXCEPTION;

    if (grpc_encode_msg_val(ctx, argv[1], st->codec_encode, &st->init_payload, &st->init_payload_len) < 0) {
        grpc_stream_unref(st);
        return JS_EXCEPTION;
    }
    st->has_init_payload = 1;

    JSValue hfns[2], tfns[2];
    st->hdr_prom = grpc_new_quiet_promise(ctx, hfns);
    if (JS_IsException(st->hdr_prom)) {
        grpc_stream_unref(st);
        return JS_EXCEPTION;
    }
    st->hdr_resolve = hfns[0];
    st->hdr_reject = hfns[1];

    st->trl_prom = grpc_new_quiet_promise(ctx, tfns);
    if (JS_IsException(st->trl_prom)) {
        grpc_stream_unref(st);
        return JS_EXCEPTION;
    }
    st->trl_resolve = tfns[0];
    st->trl_reject = tfns[1];

    JSValue obj = JS_NewObjectClass(ctx, (int)grpc_rstream_class_id);
    if (JS_IsException(obj)) {
        grpc_stream_unref(st);
        return JS_EXCEPTION;
    }
    grpc_stream_ref(st);
    JS_SetOpaque(obj, st);

    if (!cl->conn || cl->conn->state == GRPC_CONN_CLOSED || cl->conn->state == GRPC_CONN_GOAWAY) {
        grpc_stream_cancel(st, GRPCK_STATUS_UNAVAILABLE, "Client is closed");
        grpc_stream_unref(st);
        return obj;
    }
    grpc_client_hold(ctx, this_val, cl);
    if (grpc_conn_start_client_stream(cl->conn, st) < 0)
        grpc_client_release_if_idle(cl);
    grpc_stream_unref(st);
    return obj;
}

static JSValue grpc_client_client_stream(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    grpc_client_t* cl = grpc_client_this(ctx, this_val);
    if (!cl)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "GrpcClient.clientStream: path is required");

    grpc_stream_t* st = grpc_client_prepare_stream(ctx, this_val, cl, argv[0],
        GRPC_KIND_CLIENT_STREAM, argc > 1 ? argv[1] : JS_UNDEFINED);
    if (!st)
        return JS_EXCEPTION;

    JSValue fns[2];
    st->hdr_prom = grpc_new_quiet_promise(ctx, fns);
    if (JS_IsException(st->hdr_prom)) {
        grpc_stream_unref(st);
        return JS_EXCEPTION;
    }
    st->resolve = fns[0];
    st->reject = fns[1];
    st->hdr_settled = 1;

    JSValue obj = JS_NewObjectClass(ctx, (int)grpc_wcall_class_id);
    if (JS_IsException(obj)) {
        grpc_stream_unref(st);
        return JS_EXCEPTION;
    }
    grpc_stream_ref(st);
    JS_SetOpaque(obj, st);

    if (!cl->conn || cl->conn->state == GRPC_CONN_CLOSED || cl->conn->state == GRPC_CONN_GOAWAY) {
        grpc_stream_cancel(st, GRPCK_STATUS_UNAVAILABLE, "Client is closed");
        grpc_stream_unref(st);
        return obj;
    }
    grpc_client_hold(ctx, this_val, cl);
    if (grpc_conn_start_client_stream(cl->conn, st) < 0)
        grpc_client_release_if_idle(cl);
    grpc_stream_unref(st);
    return obj;
}

static JSValue grpc_client_bidi_stream(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    grpc_client_t* cl = grpc_client_this(ctx, this_val);
    if (!cl)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "GrpcClient.bidiStream: path is required");

    grpc_stream_t* st = grpc_client_prepare_stream(ctx, this_val, cl, argv[0],
        GRPC_KIND_BIDI_STREAM, argc > 1 ? argv[1] : JS_UNDEFINED);
    if (!st)
        return JS_EXCEPTION;

    JSValue hfns[2], tfns[2];
    st->hdr_prom = grpc_new_quiet_promise(ctx, hfns);
    if (JS_IsException(st->hdr_prom)) {
        grpc_stream_unref(st);
        return JS_EXCEPTION;
    }
    st->hdr_resolve = hfns[0];
    st->hdr_reject = hfns[1];

    st->trl_prom = grpc_new_quiet_promise(ctx, tfns);
    if (JS_IsException(st->trl_prom)) {
        grpc_stream_unref(st);
        return JS_EXCEPTION;
    }
    st->trl_resolve = tfns[0];
    st->trl_reject = tfns[1];

    JSValue obj = JS_NewObjectClass(ctx, (int)grpc_bidi_class_id);
    if (JS_IsException(obj)) {
        grpc_stream_unref(st);
        return JS_EXCEPTION;
    }
    grpc_stream_ref(st);
    JS_SetOpaque(obj, st);

    if (!cl->conn || cl->conn->state == GRPC_CONN_CLOSED || cl->conn->state == GRPC_CONN_GOAWAY) {
        grpc_stream_cancel(st, GRPCK_STATUS_UNAVAILABLE, "Client is closed");
        grpc_stream_unref(st);
        return obj;
    }
    grpc_client_hold(ctx, this_val, cl);
    if (grpc_conn_start_client_stream(cl->conn, st) < 0)
        grpc_client_release_if_idle(cl);
    grpc_stream_unref(st);
    return obj;
}

static JSValue grpc_client_get_ready(JSContext* ctx, JSValueConst this_val)
{
    grpc_client_t* cl = grpc_client_this(ctx, this_val);
    if (!cl)
        return JS_EXCEPTION;
    return JS_NewBool(ctx, cl->conn && cl->conn->state == GRPC_CONN_OPEN);
}

/* GrpcServer */

grpc_route_t* grpc_server_find_route(grpc_server_t* sv, const char* path, size_t len)
{
    for (size_t i = 0; i < sv->nroutes; i++) {
        if (sv->routes[i].path_len == len && memcmp(sv->routes[i].path, path, len) == 0)
            return &sv->routes[i];
    }
    return NULL;
}

static void grpc_server_dispose(void* native)
{
    grpc_server_t* sv = (grpc_server_t*)native;
    if (!sv)
        return;
    sv->closing = 1;
    sv->listening = 0;
    if (sv->hooked) {
        dyn_net_off_drain(sv);
        sv->hooked = 0;
    }
    if (sv->listen_fd >= 0 && sv->aio) {
        dyn_aio_close(sv->aio, sv->listen_fd);
        sv->listen_fd = -1;
    }
    while (sv->conns) {
        grpc_h2_conn_t* c = sv->conns;
        sv->conns = c->next_sconn;
        if (sv->conns)
            sv->conns->prev_sconn = NULL;
        c->next_sconn = NULL;
        c->prev_sconn = NULL;
        c->server = NULL;
        grpc_conn_destroy(c);
    }
    sv->nconns = 0;
    for (size_t i = 0; i < sv->nroutes; i++) {
        free(sv->routes[i].path);
        JS_FreeValueRT(sv->rt, sv->routes[i].handler);
        JS_FreeValueRT(sv->rt, sv->routes[i].codec_encode);
        JS_FreeValueRT(sv->rt, sv->routes[i].codec_decode);
    }
    free(sv->routes);
    sv->routes = NULL;
    sv->nroutes = 0;

    if (sv->pinned) {
        sv->pinned = 0;
        dyn_res_unpin(sv->rt, sv->self, grpc_server_class_id);
    }
    if (sv->aio && !sv->released) {
        sv->released = 1;
        dyn_net_reactor_release_rt(sv->rt);
    }
    if (sv->unix_path) {
        (void)unlink(sv->unix_path);
        free(sv->unix_path);
    }
    free(sv->host);
#ifdef CONFIG_TLS
    if (sv->tls_ctx)
        dyn_tls_ctx_free(sv->tls_ctx);
    free(sv->tls_cert);
    free(sv->tls_key);
    free(sv->tls_ca);
#endif
    free(sv);
}

static void grpc_server_finalizer(JSRuntime* rt, JSValue val)
{
    grpc_in_final++;
    dyn_res_finalizer(rt, val);
    grpc_in_final--;
}

static void grpc_server_gc_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark_func)
{
    DynResource* res = (DynResource*)JS_GetOpaque(val, grpc_server_class_id);
    if (!res || !res->native)
        return;
    grpc_server_t* sv = (grpc_server_t*)res->native;
    for (size_t i = 0; i < sv->nroutes; i++) {
        JS_MarkValue(rt, sv->routes[i].handler, mark_func);
        JS_MarkValue(rt, sv->routes[i].codec_encode, mark_func);
        JS_MarkValue(rt, sv->routes[i].codec_decode, mark_func);
    }
    for (grpc_h2_conn_t* c = sv->conns; c; c = c->next_sconn)
        grpc_conn_mark(rt, c, mark_func);
}

static int grpc_server_parse_tls(JSContext* ctx, grpc_server_t* sv, JSValueConst tv)
{
    if (!JS_IsObject(tv)) {
        JS_ThrowTypeError(ctx, "GrpcServer: tls must be an object { cert, key }");
        return -1;
    }
    if (dyn_opts_strict(ctx, tv, grpc_server_tls_keys, (int)countof(grpc_server_tls_keys)))
        return -1;
#ifdef CONFIG_TLS
    if (grpc_opt_str(ctx, tv, "cert", &sv->tls_cert) < 0
        || grpc_opt_str(ctx, tv, "key", &sv->tls_key) < 0
        || grpc_opt_str(ctx, tv, "ca", &sv->tls_ca) < 0
        || grpc_opt_bool(ctx, tv, "requestCert", &sv->request_cert, NULL) < 0)
        return -1;
    if (!sv->tls_cert || !sv->tls_key) {
        JS_ThrowTypeError(ctx, "GrpcServer: tls requires cert and key");
        return -1;
    }
    sv->use_tls = 1;
    {
        dyn_tls_srv_opts_t so;
        char terr[192];
        memset(&so, 0, sizeof so);
        so.cert = sv->tls_cert;
        so.key = sv->tls_key;
        so.ca_file = sv->tls_ca;
        so.alpn = "h2";
        so.request_cert = sv->request_cert;
        sv->tls_ctx = dyn_tls_ctx_server(&so, terr, sizeof terr);
        if (!sv->tls_ctx) {
            JS_ThrowInternalError(ctx, "GrpcServer: TLS setup failed: %s", terr);
            return -1;
        }
    }
    return 0;
#else
    (void)sv;
    (void)dyn_tls_missing(ctx, "GrpcServer", "tls");
    return -1;
#endif
}

static JSValue grpc_server_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    grpc_server_t* sv;
    int mm = 0, mm_seen = 0, mc = 0, mc_seen = 0, enc_i = 0, enc_seen = 0;
    int mconn = 0, mconn_seen = 0, pt = 0, pt_seen = 0, it = 0, it_seen = 0;

    if (argc > 0 && !JS_IsUndefined(argv[0]) && !JS_IsObject(argv[0]))
        return JS_ThrowTypeError(ctx, "GrpcServer: options must be an object");

    sv = (grpc_server_t*)calloc(1, sizeof(*sv));
    if (!sv)
        return JS_ThrowOutOfMemory(ctx);
    sv->ctx = ctx;
    sv->rt = JS_GetRuntime(ctx);
    sv->listen_fd = -1;
    sv->self = JS_UNDEFINED;
    sv->max_msg_bytes = GRPC_DEFAULT_MAX_MSG;
    sv->max_concurrent_streams = GRPC_DEFAULT_MAX_STREAMS;
    sv->max_conns = GRPC_DEFAULT_MAX_CONNS;
    sv->preface_timeout_ms = GRPC_DEFAULT_PREFACE_MS;
    sv->idle_timeout_ms = GRPC_DEFAULT_IDLE_MS;

    if (argc > 0 && JS_IsObject(argv[0])) {
        JSValueConst opt = argv[0];
        if (dyn_opts_strict(ctx, opt, grpc_server_opts_keys, (int)countof(grpc_server_opts_keys))) {
            grpc_server_dispose(sv);
            return JS_EXCEPTION;
        }
        if (grpc_opt_int(ctx, opt, "maxMessageBytes", &mm, &mm_seen) < 0
            || grpc_opt_int(ctx, opt, "maxConcurrentStreams", &mc, &mc_seen) < 0
            || grpc_opt_int(ctx, opt, "maxConnections", &mconn, &mconn_seen) < 0
            || grpc_opt_int(ctx, opt, "prefaceTimeoutMs", &pt, &pt_seen) < 0
            || grpc_opt_int(ctx, opt, "idleTimeoutMs", &it, &it_seen) < 0
            || grpc_opt_enum(ctx, opt, "encoding", grpc_enc_names, 3,
                "GrpcServer: encoding must be 'identity', 'gzip', or 'deflate'",
                &enc_i, &enc_seen)
                < 0) {
            grpc_server_dispose(sv);
            return JS_EXCEPTION;
        }
        JSValue tv = JS_GetPropertyStr(ctx, opt, "tls");
        if (JS_IsException(tv)) {
            grpc_server_dispose(sv);
            return JS_EXCEPTION;
        }
        if (!JS_IsUndefined(tv)) {
            int trc = grpc_server_parse_tls(ctx, sv, tv);
            JS_FreeValue(ctx, tv);
            if (trc < 0) {
                grpc_server_dispose(sv);
                return JS_EXCEPTION;
            }
        }
    }

    if (mm_seen) {
        if (mm < 1024 || (uint32_t)mm > GRPC_MAX_MSG_CAP) {
            grpc_server_dispose(sv);
            return JS_ThrowRangeError(ctx, "GrpcServer: maxMessageBytes out of range");
        }
        sv->max_msg_bytes = (uint32_t)mm;
    }
    if (mc_seen) {
        if (mc < 1 || mc > 65535) {
            grpc_server_dispose(sv);
            return JS_ThrowRangeError(ctx, "GrpcServer: maxConcurrentStreams must be 1..65535");
        }
        sv->max_concurrent_streams = (uint32_t)mc;
    }
    if (mconn_seen) {
        if (mconn < 1 || (uint32_t)mconn > GRPC_MAX_CONNS_CAP) {
            grpc_server_dispose(sv);
            return JS_ThrowRangeError(ctx, "GrpcServer: maxConnections must be 1..65535");
        }
        sv->max_conns = (uint32_t)mconn;
    }
    if (pt_seen) {
        if (pt < 0) {
            grpc_server_dispose(sv);
            return JS_ThrowRangeError(ctx, "GrpcServer: prefaceTimeoutMs must be >= 0");
        }
        sv->preface_timeout_ms = (uint64_t)pt;
    }
    if (it_seen) {
        if (it < 0) {
            grpc_server_dispose(sv);
            return JS_ThrowRangeError(ctx, "GrpcServer: idleTimeoutMs must be >= 0");
        }
        sv->idle_timeout_ms = (uint64_t)it;
    }
    if (enc_seen)
        sv->encoding = (grpck_enc_t)enc_i;

    sv->aio = dyn_net_reactor_acquire(ctx);
    if (!sv->aio) {
        grpc_server_dispose(sv);
        return dyn_net_throw_no_reactor(ctx, "GrpcServer");
    }
    return dyn_res_wrap(ctx, new_target, grpc_server_class_id, sv, grpc_server_dispose);
}

static grpc_server_t* grpc_server_this(JSContext* ctx, JSValueConst this_val)
{
    return (grpc_server_t*)dyn_res_native(ctx, this_val, grpc_server_class_id);
}

static int grpc_server_add_route(JSContext* ctx, grpc_server_t* sv,
    const char* path, size_t plen, int kind, JSValueConst handler, JSValueConst opts)
{
    JSValue enc = JS_UNDEFINED, dec = JS_UNDEFINED;
    if (!grpck_path_valid(path, plen)) {
        JS_ThrowTypeError(ctx, "GrpcServer.register: invalid method path");
        return -1;
    }
    if (!JS_IsFunction(ctx, handler)) {
        JS_ThrowTypeError(ctx, "GrpcServer.register: handler must be a function");
        return -1;
    }
    if (!JS_IsUndefined(opts)) {
        if (!JS_IsObject(opts)) {
            JS_ThrowTypeError(ctx, "GrpcServer.register: options must be an object");
            return -1;
        }
        if (dyn_opts_strict(ctx, opts, grpc_register_opts_keys, (int)countof(grpc_register_opts_keys)))
            return -1;
        JSValue cv = JS_GetPropertyStr(ctx, opts, "codec");
        if (JS_IsException(cv))
            return -1;
        int crc = grpc_parse_codec_opt(ctx, cv, &enc, &dec);
        JS_FreeValue(ctx, cv);
        if (crc < 0)
            return -1;
    }

    grpc_route_t* ex = grpc_server_find_route(sv, path, plen);
    if (ex) {
        ex->kind = kind;
        JS_FreeValue(ctx, ex->handler);
        JS_FreeValue(ctx, ex->codec_encode);
        JS_FreeValue(ctx, ex->codec_decode);
        ex->handler = JS_DupValue(ctx, handler);
        ex->codec_encode = enc;
        ex->codec_decode = dec;
        return 0;
    }
    if (sv->nroutes == sv->cap_routes) {
        size_t ncap = sv->cap_routes ? sv->cap_routes * 2u : 16u;
        grpc_route_t* nr = (grpc_route_t*)realloc(sv->routes, ncap * sizeof(*nr));
        if (!nr) {
            JS_FreeValue(ctx, enc);
            JS_FreeValue(ctx, dec);
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        sv->routes = nr;
        sv->cap_routes = ncap;
    }
    char* pc = (char*)malloc(plen + 1u);
    if (!pc) {
        JS_FreeValue(ctx, enc);
        JS_FreeValue(ctx, dec);
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    memcpy(pc, path, plen);
    pc[plen] = '\0';
    grpc_route_t* r = &sv->routes[sv->nroutes++];
    r->path = pc;
    r->path_len = plen;
    r->kind = kind;
    r->handler = JS_DupValue(ctx, handler);
    r->codec_encode = enc;
    r->codec_decode = dec;
    return 0;
}

static JSValue grpc_server_register(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    grpc_server_t* sv = grpc_server_this(ctx, this_val);
    if (!sv)
        return JS_EXCEPTION;
    if (argc < 3)
        return JS_ThrowTypeError(ctx, "GrpcServer.register: path, kind, and handler are required");
    if (!JS_IsString(argv[0]) || !JS_IsString(argv[1]))
        return JS_ThrowTypeError(ctx, "GrpcServer.register: path and kind must be strings");

    size_t plen = 0, klen = 0;
    const char* path = JS_ToCStringLen(ctx, &plen, argv[0]);
    if (!path)
        return JS_EXCEPTION;
    if (memchr(path, 0, plen)) {
        JS_FreeCString(ctx, path);
        return JS_ThrowTypeError(ctx, "GrpcServer.register: path contains a NUL byte");
    }
    const char* ks = JS_ToCStringLen(ctx, &klen, argv[1]);
    if (!ks) {
        JS_FreeCString(ctx, path);
        return JS_EXCEPTION;
    }
    int kind = -1;
    for (int i = 0; i < 4; i++) {
        if (klen == strlen(grpc_kind_names[i]) && memcmp(ks, grpc_kind_names[i], klen) == 0) {
            kind = i;
            break;
        }
    }
    JS_FreeCString(ctx, ks);
    if (kind < 0) {
        JS_FreeCString(ctx, path);
        return JS_ThrowTypeError(ctx,
            "GrpcServer.register: kind must be 'unary', 'serverStream', 'clientStream', or 'bidiStream'");
    }

    int rc = grpc_server_add_route(ctx, sv, path, plen, kind, argv[2],
        argc > 3 ? argv[3] : JS_UNDEFINED);
    JS_FreeCString(ctx, path);
    if (rc < 0)
        return JS_EXCEPTION;
    return JS_DupValue(ctx, this_val);
}

static JSValue grpc_server_add_service(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    grpc_server_t* sv = grpc_server_this(ctx, this_val);
    if (!sv)
        return JS_EXCEPTION;
    if (argc < 2 || !JS_IsString(argv[0]) || !JS_IsObject(argv[1]))
        return JS_ThrowTypeError(ctx, "GrpcServer.addService: serviceName and methods object are required");

    size_t slen = 0;
    const char* sname = JS_ToCStringLen(ctx, &slen, argv[0]);
    if (!sname)
        return JS_EXCEPTION;
    if (slen == 0 || memchr(sname, 0, slen) || memchr(sname, '/', slen)) {
        JS_FreeCString(ctx, sname);
        return JS_ThrowTypeError(ctx, "GrpcServer.addService: invalid serviceName");
    }

    JSPropertyEnum* ptab = NULL;
    uint32_t plen = 0;
    if (JS_GetOwnPropertyNames(ctx, &ptab, &plen, argv[1], JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) < 0) {
        JS_FreeCString(ctx, sname);
        return JS_EXCEPTION;
    }
    for (uint32_t i = 0; i < plen; i++) {
        const char* mname = JS_AtomToCString(ctx, ptab[i].atom);
        if (!mname) {
            JS_FreePropertyEnum(ctx, ptab, plen);
            JS_FreeCString(ctx, sname);
            return JS_EXCEPTION;
        }
        size_t mlen = strlen(mname);
        size_t full_len = 1u + slen + 1u + mlen;
        char* full = (char*)malloc(full_len + 1u);
        if (!full) {
            JS_FreeCString(ctx, mname);
            JS_FreePropertyEnum(ctx, ptab, plen);
            JS_FreeCString(ctx, sname);
            return JS_ThrowOutOfMemory(ctx);
        }
        full[0] = '/';
        memcpy(full + 1u, sname, slen);
        full[1u + slen] = '/';
        memcpy(full + 2u + slen, mname, mlen);
        full[full_len] = '\0';
        JS_FreeCString(ctx, mname);

        JSValue def = JS_GetProperty(ctx, argv[1], ptab[i].atom);
        if (JS_IsException(def)) {
            free(full);
            JS_FreePropertyEnum(ctx, ptab, plen);
            JS_FreeCString(ctx, sname);
            return JS_EXCEPTION;
        }
        int kind = GRPC_KIND_UNARY;
        JSValue handler = JS_UNDEFINED;
        int own_handler = 0;
        JSValue opts = JS_UNDEFINED;
        if (JS_IsFunction(ctx, def)) {
            handler = def;
        } else if (JS_IsObject(def)) {
            if (grpc_opt_enum(ctx, def, "kind", grpc_kind_names, 4,
                    "GrpcServer.addService: kind must be 'unary', 'serverStream', 'clientStream', or 'bidiStream'",
                    &kind, NULL)
                < 0) {
                free(full);
                JS_FreeValue(ctx, def);
                JS_FreePropertyEnum(ctx, ptab, plen);
                JS_FreeCString(ctx, sname);
                return JS_EXCEPTION;
            }
            handler = JS_GetPropertyStr(ctx, def, "handler");
            if (JS_IsException(handler)) {
                free(full);
                JS_FreeValue(ctx, def);
                JS_FreePropertyEnum(ctx, ptab, plen);
                JS_FreeCString(ctx, sname);
                return JS_EXCEPTION;
            }
            own_handler = 1;
            JSValue cv = JS_GetPropertyStr(ctx, def, "codec");
            if (JS_IsException(cv)) {
                free(full);
                JS_FreeValue(ctx, handler);
                JS_FreeValue(ctx, def);
                JS_FreePropertyEnum(ctx, ptab, plen);
                JS_FreeCString(ctx, sname);
                return JS_EXCEPTION;
            }
            if (!JS_IsUndefined(cv)) {
                opts = JS_NewObject(ctx);
                if (JS_IsException(opts)) {
                    JS_FreeValue(ctx, cv);
                    free(full);
                    JS_FreeValue(ctx, handler);
                    JS_FreeValue(ctx, def);
                    JS_FreePropertyEnum(ctx, ptab, plen);
                    JS_FreeCString(ctx, sname);
                    return JS_EXCEPTION;
                }
                if (JS_SetPropertyStr(ctx, opts, "codec", cv) < 0) {
                    free(full);
                    JS_FreeValue(ctx, opts);
                    JS_FreeValue(ctx, handler);
                    JS_FreeValue(ctx, def);
                    JS_FreePropertyEnum(ctx, ptab, plen);
                    JS_FreeCString(ctx, sname);
                    return JS_EXCEPTION;
                }
            }
        } else {
            free(full);
            JS_FreeValue(ctx, def);
            JS_FreePropertyEnum(ctx, ptab, plen);
            JS_FreeCString(ctx, sname);
            return JS_ThrowTypeError(ctx, "GrpcServer.addService: method must be a function or descriptor");
        }
        int rc = grpc_server_add_route(ctx, sv, full, full_len, kind, handler, opts);
        free(full);
        if (own_handler)
            JS_FreeValue(ctx, handler);
        JS_FreeValue(ctx, def);
        JS_FreeValue(ctx, opts);
        if (rc < 0) {
            JS_FreePropertyEnum(ctx, ptab, plen);
            JS_FreeCString(ctx, sname);
            return JS_EXCEPTION;
        }
    }
    JS_FreePropertyEnum(ctx, ptab, plen);
    JS_FreeCString(ctx, sname);
    return JS_DupValue(ctx, this_val);
}

static JSValue grpc_server_listen(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    grpc_server_t* sv = grpc_server_this(ctx, this_val);
    char* host = NULL;
    char* upath = NULL;
    int port = 0, port_seen = 0;

    if (!sv)
        return JS_EXCEPTION;
    if (sv->listening || sv->closing)
        return JS_ThrowTypeError(ctx, "GrpcServer.listen: already listening or closed");

    if (argc > 0 && JS_IsObject(argv[0])) {
        if (dyn_opts_strict(ctx, argv[0], grpc_listen_opts_keys, (int)countof(grpc_listen_opts_keys)))
            return JS_EXCEPTION;
        if (grpc_opt_str(ctx, argv[0], "host", &host) < 0
            || grpc_opt_str(ctx, argv[0], "path", &upath) < 0
            || grpc_opt_int(ctx, argv[0], "port", &port, &port_seen) < 0) {
            free(host);
            free(upath);
            return JS_EXCEPTION;
        }
    } else {
        if (argc > 0 && !JS_IsUndefined(argv[0])) {
            double d = 0;
            if (!JS_IsNumber(argv[0]) || JS_ToFloat64(ctx, &d, argv[0]) < 0
                || !isfinite(d) || d < 0 || d > 65535 || trunc(d) != d)
                return JS_ThrowRangeError(ctx, "GrpcServer.listen: port must be 0..65535");
            port = (int)d;
            port_seen = 1;
        }
        if (argc > 1 && !JS_IsUndefined(argv[1])) {
            if (!JS_IsString(argv[1]))
                return JS_ThrowTypeError(ctx, "GrpcServer.listen: host must be a string");
            size_t hlen = 0;
            const char* hs = JS_ToCStringLen(ctx, &hlen, argv[1]);
            if (!hs)
                return JS_EXCEPTION;
            if (memchr(hs, 0, hlen)) {
                JS_FreeCString(ctx, hs);
                return JS_ThrowTypeError(ctx, "GrpcServer.listen: host contains a NUL byte");
            }
            host = (char*)malloc(hlen + 1u);
            if (!host) {
                JS_FreeCString(ctx, hs);
                return JS_ThrowOutOfMemory(ctx);
            }
            memcpy(host, hs, hlen + 1u);
            JS_FreeCString(ctx, hs);
        }
    }

    if (port_seen && (port < 0 || port > 65535)) {
        free(host);
        free(upath);
        return JS_ThrowRangeError(ctx, "GrpcServer.listen: port must be 0..65535");
    }

    if (upath) {
        if (dyn_unix_path_reclaim(upath) < 0) {
            free(host);
            free(upath);
            return JS_ThrowInternalError(ctx, "GrpcServer.listen: %s", dyn_errstr(errno));
        }
        sv->listen_fd = dyn_aio_unix_listen(sv->aio, upath, 128);
        if (sv->listen_fd < 0) {
            free(host);
            free(upath);
            return JS_ThrowInternalError(ctx, "GrpcServer.listen: %s", dyn_errstr(errno));
        }
        sv->unix_path = upath;
        free(host);
        sv->host = strdup("unix");
        sv->port = 0;
    } else {
        const char* bind_host = host ? host : "127.0.0.1";
        sv->listen_fd = dyn_aio_listen(sv->aio, bind_host, (uint16_t)port, 128);
        if (sv->listen_fd < 0) {
            JSValue e = JS_ThrowInternalError(ctx, "GrpcServer.listen: cannot listen on %s:%d", bind_host, port);
            free(host);
            return e;
        }
        struct sockaddr_storage ss;
        socklen_t sl = sizeof ss;
        if (getsockname(sv->listen_fd, (struct sockaddr*)&ss, &sl) == 0) {
            sv->port = ntohs(ss.ss_family == AF_INET6
                    ? ((struct sockaddr_in6*)&ss)->sin6_port
                    : ((struct sockaddr_in*)&ss)->sin_port);
        } else {
            sv->port = (uint16_t)port;
        }
        sv->host = host ? host : strdup("127.0.0.1");
    }

    if (dyn_aio_accept(sv->aio, sv->listen_fd, grpc_server_on_accept, sv) < 0
        || dyn_res_pin(ctx, this_val, grpc_server_class_id) < 0) {
        dyn_aio_close(sv->aio, sv->listen_fd);
        sv->listen_fd = -1;
        return JS_ThrowInternalError(ctx, "GrpcServer.listen: accept failed");
    }
    if (dyn_net_on_drain(grpc_server_tick, sv) == 0)
        sv->hooked = 1;
    sv->self = this_val;
    sv->pinned = 1;
    sv->listening = 1;

    JSValue fns[2];
    JSValue prom = JS_NewPromiseCapability(ctx, fns);
    if (JS_IsException(prom))
        return JS_EXCEPTION;
    JSValue info = JS_NewObject(ctx);
    if (JS_IsException(info)) {
        JS_FreeValue(ctx, fns[0]);
        JS_FreeValue(ctx, fns[1]);
        JS_FreeValue(ctx, prom);
        return JS_EXCEPTION;
    }
    JSValue hstr = JS_NewString(ctx, sv->host ? sv->host : "127.0.0.1");
    if (JS_IsException(hstr)
        || JS_DefinePropertyValueStr(ctx, info, "host", hstr, JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, info, "port",
               JS_NewInt32(ctx, sv->port), JS_PROP_C_W_E)
            < 0) {
        JS_FreeValue(ctx, info);
        JS_FreeValue(ctx, fns[0]);
        JS_FreeValue(ctx, fns[1]);
        JS_FreeValue(ctx, prom);
        return JS_EXCEPTION;
    }
    JSValueConst a[1] = { info };
    JSValue r = JS_Call(ctx, fns[0], JS_UNDEFINED, 1, a);
    if (JS_IsException(r) && !JS_HasUncatchableException(ctx))
        dyn_exc_drop(ctx);
    JS_FreeValue(ctx, r);
    JS_FreeValue(ctx, info);
    JS_FreeValue(ctx, fns[0]);
    JS_FreeValue(ctx, fns[1]);
    return prom;
}

static JSValue grpc_server_get_port(JSContext* ctx, JSValueConst this_val)
{
    grpc_server_t* sv = grpc_server_this(ctx, this_val);
    if (!sv)
        return JS_EXCEPTION;
    return JS_NewInt32(ctx, sv->port);
}

static JSValue grpc_server_get_address(JSContext* ctx, JSValueConst this_val)
{
    grpc_server_t* sv = grpc_server_this(ctx, this_val);
    if (!sv)
        return JS_EXCEPTION;
    if (!sv->listening)
        return JS_NULL;
    JSValue info = JS_NewObject(ctx);
    if (JS_IsException(info))
        return JS_EXCEPTION;
    JSValue hstr = JS_NewString(ctx, sv->host ? sv->host : "127.0.0.1");
    if (JS_IsException(hstr)
        || JS_DefinePropertyValueStr(ctx, info, "host", hstr, JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, info, "port",
               JS_NewInt32(ctx, sv->port), JS_PROP_C_W_E)
            < 0) {
        JS_FreeValue(ctx, info);
        return JS_EXCEPTION;
    }
    return info;
}

/* Class Definitions & Module Registration */

static const JSClassDef grpc_client_class = {
    "GrpcClient",
    .finalizer = grpc_client_finalizer,
    .gc_mark = grpc_client_gc_mark,
};

static const JSCFunctionListEntry grpc_client_proto[] = {
    JS_CFUNC_DEF("unary", 2, grpc_client_unary),
    JS_CFUNC_DEF("serverStream", 2, grpc_client_server_stream),
    JS_CFUNC_DEF("clientStream", 1, grpc_client_client_stream),
    JS_CFUNC_DEF("bidiStream", 1, grpc_client_bidi_stream),
    JS_CGETSET_DEF("ready", grpc_client_get_ready, NULL),
};

static const JSClassDef grpc_server_class = {
    "GrpcServer",
    .finalizer = grpc_server_finalizer,
    .gc_mark = grpc_server_gc_mark,
};

static const JSCFunctionListEntry grpc_server_proto[] = {
    JS_CFUNC_DEF("register", 3, grpc_server_register),
    JS_CFUNC_DEF("addService", 2, grpc_server_add_service),
    JS_CFUNC_DEF("listen", 0, grpc_server_listen),
    JS_CGETSET_DEF("port", grpc_server_get_port, NULL),
    JS_CGETSET_DEF("address", grpc_server_get_address, NULL),
};

static const JSClassDef grpc_rstream_class = {
    "GrpcReadableStream",
    .finalizer = grpc_stream_wrap_finalizer,
    .gc_mark = grpc_stream_wrap_mark,
};

static const JSCFunctionListEntry grpc_rstream_proto[] = {
    JS_CFUNC_DEF("next", 0, grpc_rstream_next),
    JS_CFUNC_DEF("return", 0, grpc_rstream_return),
    JS_CFUNC_DEF("[Symbol.asyncIterator]", 0, grpc_stream_async_iter_self),
    JS_CFUNC_DEF("cancel", 0, grpc_rstream_cancel),
    JS_CFUNC_DEF("close", 0, grpc_rstream_cancel),
    JS_CFUNC_DEF("dispose", 0, grpc_rstream_cancel),
    JS_CFUNC_DEF("[Symbol.dispose]", 0, grpc_rstream_cancel),
    JS_CFUNC_MAGIC_DEF("[Symbol.asyncDispose]", 0, grpc_stream_async_dispose, 0),
    JS_CGETSET_DEF("closed", grpc_stream_r_closed, NULL),
    JS_CGETSET_DEF("headers", grpc_rstream_get_headers, NULL),
    JS_CGETSET_DEF("trailers", grpc_rstream_get_trailers, NULL),
};

static const JSClassDef grpc_wcall_class = {
    "GrpcWritableCall",
    .finalizer = grpc_stream_wrap_finalizer,
    .gc_mark = grpc_stream_wrap_mark,
};

static const JSCFunctionListEntry grpc_wcall_proto[] = {
    JS_CFUNC_DEF("send", 1, grpc_wcall_send),
    JS_CFUNC_DEF("end", 0, grpc_wcall_end),
    JS_CFUNC_DEF("cancel", 0, grpc_wcall_cancel),
    JS_CFUNC_DEF("close", 0, grpc_wcall_cancel),
    JS_CFUNC_DEF("dispose", 0, grpc_wcall_cancel),
    JS_CFUNC_DEF("[Symbol.dispose]", 0, grpc_wcall_cancel),
    JS_CFUNC_MAGIC_DEF("[Symbol.asyncDispose]", 0, grpc_stream_async_dispose, 1),
    JS_CGETSET_DEF("closed", grpc_stream_w_closed, NULL),
};

static const JSClassDef grpc_bidi_class = {
    "GrpcBidiStream",
    .finalizer = grpc_stream_wrap_finalizer,
    .gc_mark = grpc_stream_wrap_mark,
};

static const JSCFunctionListEntry grpc_bidi_proto[] = {
    JS_CFUNC_DEF("next", 0, grpc_bidi_next),
    JS_CFUNC_DEF("return", 0, grpc_bidi_return),
    JS_CFUNC_DEF("[Symbol.asyncIterator]", 0, grpc_stream_async_iter_self),
    JS_CFUNC_DEF("send", 1, grpc_bidi_send),
    JS_CFUNC_DEF("end", 0, grpc_bidi_end),
    JS_CFUNC_DEF("cancel", 0, grpc_bidi_cancel),
    JS_CFUNC_DEF("close", 0, grpc_bidi_cancel),
    JS_CFUNC_DEF("dispose", 0, grpc_bidi_cancel),
    JS_CFUNC_DEF("[Symbol.dispose]", 0, grpc_bidi_cancel),
    JS_CFUNC_MAGIC_DEF("[Symbol.asyncDispose]", 0, grpc_stream_async_dispose, 2),
    JS_CGETSET_DEF("closed", grpc_stream_b_closed, NULL),
    JS_CGETSET_DEF("headers", grpc_bidi_get_headers, NULL),
    JS_CGETSET_DEF("trailers", grpc_bidi_get_trailers, NULL),
};

static const JSClassDef grpc_sctx_class = {
    "GrpcServerContext",
    .finalizer = grpc_stream_wrap_finalizer,
    .gc_mark = grpc_stream_wrap_mark,
};

static const JSCFunctionListEntry grpc_sctx_proto[] = {
    JS_CGETSET_DEF("path", grpc_sctx_get_path, NULL),
    JS_CGETSET_DEF("metadata", grpc_sctx_get_metadata, NULL),
    JS_CGETSET_DEF("deadlineMs", grpc_sctx_get_deadline, NULL),
    JS_CGETSET_DEF("cancelled", grpc_sctx_get_cancelled, NULL),
    JS_CFUNC_DEF("sendHeaders", 1, grpc_sctx_send_headers),
    JS_CFUNC_DEF("setTrailers", 1, grpc_sctx_set_trailers),
};

static const JSClassDef grpc_sstream_class = {
    "GrpcServerStream",
    .finalizer = grpc_stream_wrap_finalizer,
    .gc_mark = grpc_stream_wrap_mark,
};

static const JSCFunctionListEntry grpc_sstream_proto[] = {
    JS_CFUNC_DEF("send", 1, grpc_sstream_send),
    JS_CFUNC_DEF("next", 0, grpc_sstream_next),
    JS_CFUNC_DEF("return", 0, grpc_sstream_return),
    JS_CFUNC_DEF("[Symbol.asyncIterator]", 0, grpc_stream_async_iter_self),
};

static const JSClassDef grpc_settled_cb_class = {
    "GrpcSettledCb",
    .finalizer = grpc_stream_wrap_finalizer,
    .gc_mark = grpc_stream_wrap_mark,
};

static const JSClassDef grpc_flush_box_class = {
    "GrpcFlushBox",
};

static int grpc_register_simple_class(JSContext* ctx, JSModuleDef* m,
    JSClassID* cid, const JSClassDef* def,
    const JSCFunctionListEntry* proto_fns, size_t nproto,
    JSCFunction* ctor_fn, const char* name, int ctor_len)
{
    if (dyn_class_ensure(ctx, cid, def) < 0)
        return -1;
    JSValue proto = JS_NewObject(ctx);
    if (JS_IsException(proto))
        return -1;
    if (nproto > 0 && JS_SetPropertyFunctionList(ctx, proto, proto_fns, (int)nproto) < 0) {
        JS_FreeValue(ctx, proto);
        return -1;
    }
    JSValue ctor = JS_NewCFunction2(ctx, ctor_fn, name, ctor_len, JS_CFUNC_constructor, 0);
    if (JS_IsException(ctor)) {
        JS_FreeValue(ctx, proto);
        return -1;
    }
    if (JS_SetConstructor(ctx, ctor, proto) < 0) {
        JS_FreeValue(ctx, proto);
        JS_FreeValue(ctx, ctor);
        return -1;
    }
    JS_SetClassProto(ctx, *cid, proto);
    return JS_SetModuleExport(ctx, m, name, ctor);
}

static int grpc_register_internal_class(JSContext* ctx, JSClassID* cid,
    const JSClassDef* def, const JSCFunctionListEntry* proto_fns, size_t nproto)
{
    if (dyn_class_ensure(ctx, cid, def) < 0)
        return -1;
    JSValue proto = JS_NewObject(ctx);
    if (JS_IsException(proto))
        return -1;
    if (nproto > 0 && JS_SetPropertyFunctionList(ctx, proto, proto_fns, (int)nproto) < 0) {
        JS_FreeValue(ctx, proto);
        return -1;
    }
    JS_SetClassProto(ctx, *cid, proto);
    return 0;
}

static int dyn_grpc_register(JSContext* ctx, JSModuleDef* m)
{
    JSValue st = grpc_build_status_obj(ctx);
    if (JS_IsException(st) || JS_SetModuleExport(ctx, m, "GrpcStatus", st) < 0)
        return -1;
    if (grpc_register_error(ctx, m) < 0)
        return -1;
    if (grpc_register_simple_class(ctx, m, &grpc_meta_class_id, &grpc_meta_class,
            grpc_meta_proto, countof(grpc_meta_proto), grpc_meta_ctor, "GrpcMetadata", 1)
        < 0)
        return -1;
    if (dyn_register_class(ctx, m, &grpc_client_class_id, &grpc_client_class,
            grpc_client_proto, countof(grpc_client_proto), grpc_client_ctor, "GrpcClient")
        < 0)
        return -1;
    if (dyn_register_class(ctx, m, &grpc_server_class_id, &grpc_server_class,
            grpc_server_proto, countof(grpc_server_proto), grpc_server_ctor, "GrpcServer")
        < 0)
        return -1;
    if (grpc_register_simple_class(ctx, m, &grpc_rstream_class_id, &grpc_rstream_class,
            grpc_rstream_proto, countof(grpc_rstream_proto), grpc_no_direct_ctor, "GrpcReadableStream", 0)
        < 0)
        return -1;
    if (grpc_register_simple_class(ctx, m, &grpc_wcall_class_id, &grpc_wcall_class,
            grpc_wcall_proto, countof(grpc_wcall_proto), grpc_no_direct_ctor, "GrpcWritableCall", 0)
        < 0)
        return -1;
    if (grpc_register_simple_class(ctx, m, &grpc_bidi_class_id, &grpc_bidi_class,
            grpc_bidi_proto, countof(grpc_bidi_proto), grpc_no_direct_ctor, "GrpcBidiStream", 0)
        < 0)
        return -1;
    if (grpc_register_internal_class(ctx, &grpc_sctx_class_id, &grpc_sctx_class,
            grpc_sctx_proto, countof(grpc_sctx_proto))
        < 0)
        return -1;
    if (grpc_register_internal_class(ctx, &grpc_sstream_class_id, &grpc_sstream_class,
            grpc_sstream_proto, countof(grpc_sstream_proto))
        < 0)
        return -1;
    if (grpc_register_internal_class(ctx, &grpc_settled_cb_class_id, &grpc_settled_cb_class, NULL, 0) < 0)
        return -1;
    if (grpc_register_internal_class(ctx, &grpc_flush_box_class_id, &grpc_flush_box_class, NULL, 0) < 0)
        return -1;

    {
        JSValue fn = JS_NewCFunction(ctx, grpc_fn_encode_frame, "encodeFrame", 2);
        if (JS_IsException(fn) || JS_SetModuleExport(ctx, m, "encodeFrame", fn) < 0)
            return -1;
        fn = JS_NewCFunction(ctx, grpc_fn_decode_frame, "decodeFrame", 2);
        if (JS_IsException(fn) || JS_SetModuleExport(ctx, m, "decodeFrame", fn) < 0)
            return -1;
        fn = JS_NewCFunction(ctx, grpc_fn_encode_timeout, "encodeTimeout", 1);
        if (JS_IsException(fn) || JS_SetModuleExport(ctx, m, "encodeTimeout", fn) < 0)
            return -1;
        fn = JS_NewCFunction(ctx, grpc_fn_decode_timeout, "decodeTimeout", 1);
        if (JS_IsException(fn) || JS_SetModuleExport(ctx, m, "decodeTimeout", fn) < 0)
            return -1;
    }
    return 0;
}

int js_nat_init_grpc(JSContext* ctx)
{
    JSModuleDef* m = JS_NewCModule(ctx, "dyna:grpc", dyn_grpc_register);
    if (!m)
        return -1;
    JS_AddModuleExport(ctx, m, "GrpcStatus");
    JS_AddModuleExport(ctx, m, "GrpcError");
    JS_AddModuleExport(ctx, m, "GrpcMetadata");
    JS_AddModuleExport(ctx, m, "GrpcClient");
    JS_AddModuleExport(ctx, m, "GrpcServer");
    JS_AddModuleExport(ctx, m, "GrpcReadableStream");
    JS_AddModuleExport(ctx, m, "GrpcWritableCall");
    JS_AddModuleExport(ctx, m, "GrpcBidiStream");
    JS_AddModuleExport(ctx, m, "encodeFrame");
    JS_AddModuleExport(ctx, m, "decodeFrame");
    JS_AddModuleExport(ctx, m, "encodeTimeout");
    JS_AddModuleExport(ctx, m, "decodeTimeout");
    return 0;
}

#endif
