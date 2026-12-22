#include "fido-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_FIDO)

#include <stdatomic.h>
#include <stdio.h>
#include <time.h>

#include "libunicode.h"
#include "modules/libc/libc-internal.h"

#ifndef countof
#define countof(x) (sizeof(x) / sizeof((x)[0]))
#endif

#define FIDO_TIMEOUT_DEFAULT 30000
#define FIDO_TIMEOUT_MAX 600000
#define FIDO_HELD_MAX 192
#define FIDO_ALGS_MAX 16
#define FIDO_NAME_MAX 1024
#define FIDO_RPID_MAX 253
#define FIDO_PIN_RAW_MAX 256

const ctap_io_t* fido_test_io;

static JSClassID fido_class_id;

typedef struct {
    /* refs: the JS object holds one, every running operation one; path is freed with the last */
    int refs;
    atomic_int cancel;
    int busy;
    char* path;
    JSRuntime* rt;
    /* transport, rfn, wfn: owned by the JS object, dropped when it is closed or collected */
    JSValue transport;
    JSValue rfn;
    JSValue wfn;
} fido_dev_t;

enum {
    FIDO_JOB_INFO,
    FIDO_JOB_MAKE,
    FIDO_JOB_GET,
    FIDO_JOB_LIST,
    FIDO_JOB_PIN_RETRIES,
    FIDO_JOB_UV_RETRIES,
    FIDO_JOB_SET_PIN,
    FIDO_JOB_CHANGE_PIN,
    FIDO_JOB_CM_META,
    FIDO_JOB_CM_ENUM,
    FIDO_JOB_CM_DEL
};

typedef struct {
    int kind;
    JSContext* ctx;
    fido_dev_t* dev;
    int owns_busy;
    /* self keeps the Authenticator alive; transport, rfn, wfn are the job's own refs, safe across close() */
    JSValue self;
    JSValue transport;
    JSValue rfn;
    JSValue wfn;
    /* held: every option copy, freed with the job */
    void* held[FIDO_HELD_MAX];
    size_t nheld;
    ctap_mc_params_t mc;
    ctap_ga_params_t ga;
    ctap_bytes_t list[CTAP_LIST_MAX];
    int32_t algs[FIDO_ALGS_MAX];
    int has_pin;
    uint8_t pin[FIDO_PIN_RAW_MAX];
    int has_new_pin;
    uint8_t new_pin[FIDO_PIN_RAW_MAX];
    size_t new_pin_n;
    size_t new_pin_points;
    const uint8_t* del_id;
    size_t del_id_n;
    ctap_io_t io;
    ctap_io_t hid;
    ctap_op_t op;
    fido_hid_info_t* found;
    size_t nfound;
} fido_job_t;

/* Consumes v; -1 when v is an exception or the definition failed. */
static int put(JSContext* ctx, JSValueConst o, const char* key, JSValue v)
{
    if (JS_IsException(v))
        return -1;
    return JS_DefinePropertyValueStr(ctx, o, key, v, JS_PROP_C_W_E) < 0 ? -1 : 0;
}

static JSValue fido_error(JSContext* ctx, const char* code, int status)
{
    JSValue e;
    char msg[96];
    e = JS_NewError(ctx);
    if (JS_IsException(e))
        return e;
    if (status >= 0)
        snprintf(msg, sizeof msg, "fido: %s (status 0x%02x)", code, (unsigned)status);
    else
        snprintf(msg, sizeof msg, "fido: %s", code);
    if (put(ctx, e, "name", JS_NewString(ctx, "FidoError")) || put(ctx, e, "message", JS_NewString(ctx, msg))
        || put(ctx, e, "code", JS_NewString(ctx, code)) || (status >= 0 && put(ctx, e, "status", JS_NewInt32(ctx, status)))) {
        JS_FreeValue(ctx, e);
        return JS_EXCEPTION;
    }
    return JS_Throw(ctx, e);
}

static JSValue fido_throw(JSContext* ctx, int rc, int status)
{
    if (rc == CTAP_E_ABORT)
        return JS_EXCEPTION;
    if (rc == CTAP_E_NOMEM)
        return JS_ThrowOutOfMemory(ctx);
    if (rc == CTAP_E_STATUS)
        return fido_error(ctx, ctap_status_name(status), status);
    return fido_error(ctx, ctap_err_name(rc), rc == CTAP_E_HID ? status : -1);
}

static void dev_unref(fido_dev_t* d)
{
    if (--d->refs == 0) {
        free(d->path);
        free(d);
    }
}

static void fido_dispose(void* native)
{
    fido_dev_t* d = (fido_dev_t*)native;
    JSValue t = d->transport, r = d->rfn, w = d->wfn;
    d->transport = d->rfn = d->wfn = JS_UNDEFINED;
    atomic_store(&d->cancel, 1);
    JS_FreeValueRT(d->rt, t);
    JS_FreeValueRT(d->rt, r);
    JS_FreeValueRT(d->rt, w);
    dev_unref(d);
}

static void fido_gc_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark_func)
{
    fido_dev_t* d = (fido_dev_t*)dyn_res_peek(val, fido_class_id);
    if (!d)
        return;
    JS_MarkValue(rt, d->transport, mark_func);
    JS_MarkValue(rt, d->rfn, mark_func);
    JS_MarkValue(rt, d->wfn, mark_func);
}

static void job_free(fido_job_t* j)
{
    JSContext* ctx = j->ctx;
    size_t i;
    ctap_op_free(&j->op);
    ctap_wipe(j->pin, sizeof j->pin);
    ctap_wipe(j->new_pin, sizeof j->new_pin);
    for (i = 0; i < j->nheld; i++)
        free(j->held[i]);
    free(j->found);
    if (j->owns_busy)
        j->dev->busy = 0;
    JS_FreeValue(ctx, j->self);
    JS_FreeValue(ctx, j->transport);
    JS_FreeValue(ctx, j->rfn);
    JS_FreeValue(ctx, j->wfn);
    if (j->dev)
        dev_unref(j->dev);
    free(j);
}

static fido_job_t* job_new(JSContext* ctx, int kind)
{
    fido_job_t* j = (fido_job_t*)calloc(1, sizeof *j);
    if (!j) {
        JS_ThrowOutOfMemory(ctx);
        return NULL;
    }
    j->ctx = ctx;
    j->kind = kind;
    j->self = j->transport = j->rfn = j->wfn = JS_UNDEFINED;
    j->op.timeout_ms = FIDO_TIMEOUT_DEFAULT;
    return j;
}

static void* hold(JSContext* ctx, fido_job_t* j, size_t n)
{
    void* p;
    if (j->nheld >= FIDO_HELD_MAX) {
        JS_ThrowRangeError(ctx, "fido: too many option entries");
        return NULL;
    }
    p = calloc(1, n ? n : 1);
    if (!p) {
        JS_ThrowOutOfMemory(ctx);
        return NULL;
    }
    j->held[j->nheld++] = p;
    return p;
}

static int take_bytes(JSContext* ctx, fido_job_t* j, JSValueConst v, const char* fn, const char* name, size_t lo, size_t hi,
    const uint8_t** out, size_t* n)
{
    const uint8_t* d;
    const char* own = NULL;
    uint8_t* p;
    size_t len;
    if (dyn_arg_bytes(ctx, v, DYN_ARG_BYTEVIEW, fn, name, &d, &len, &own))
        return -1;
    if (len < lo || len > hi) {
        JS_ThrowRangeError(ctx, "%s: %s must be %zu..%zu bytes", fn, name, lo, hi);
        return -1;
    }
    p = (uint8_t*)hold(ctx, j, len);
    if (!p)
        return -1;
    if (len)
        memcpy(p, d, len);
    *out = p;
    if (n)
        *n = len;
    return 0;
}

static int take_string(JSContext* ctx, fido_job_t* j, JSValueConst v, const char* fn, const char* name, size_t lo, size_t hi, const char** out)
{
    const char* s;
    size_t n;
    char* p;
    if (!JS_IsString(v)) {
        JS_ThrowTypeError(ctx, "%s: %s must be a string", fn, name);
        return -1;
    }
    s = dyn_arg_cstr_nonul(ctx, v, fn, name);
    if (!s)
        return -1;
    n = strlen(s);
    if (n < lo || n > hi || !wak_utf8_valid((const uint8_t*)s, n)) {
        JS_FreeCString(ctx, s);
        JS_ThrowRangeError(ctx, "%s: %s must be %zu..%zu bytes of well-formed UTF-8", fn, name, lo, hi);
        return -1;
    }
    p = (char*)hold(ctx, j, n + 1);
    if (p)
        memcpy(p, s, n);
    JS_FreeCString(ctx, s);
    if (!p)
        return -1;
    *out = p;
    return 0;
}

/* 1 present (caller frees *v), 0 undefined, -1 threw. */
static int opt_prop(JSContext* ctx, JSValueConst o, const char* key, JSValue* v)
{
    *v = JS_GetPropertyStr(ctx, o, key);
    if (JS_IsException(*v))
        return -1;
    return !JS_IsUndefined(*v);
}

static int req_bytes(JSContext* ctx, fido_job_t* j, JSValueConst o, const char* key, const char* fn, size_t lo, size_t hi,
    const uint8_t** out, size_t* n)
{
    JSValue v;
    int r = opt_prop(ctx, o, key, &v);
    if (r < 0)
        return -1;
    r = take_bytes(ctx, j, v, fn, key, lo, hi, out, n);
    JS_FreeValue(ctx, v);
    return r;
}

static int str_prop(JSContext* ctx, fido_job_t* j, JSValueConst o, const char* key, const char* fn, size_t hi, int required,
    const char** out)
{
    JSValue v;
    int r = opt_prop(ctx, o, key, &v);
    if (r < 0)
        return -1;
    if (!r && !required)
        return 0;
    r = take_string(ctx, j, v, fn, key, required ? 1 : 0, hi, out);
    JS_FreeValue(ctx, v);
    return r;
}

static int bool_prop(JSContext* ctx, JSValueConst o, const char* key, const char* fn, int* out)
{
    JSValue v;
    int r = opt_prop(ctx, o, key, &v);
    if (r <= 0)
        return r;
    if (!JS_IsBool(v)) {
        JS_FreeValue(ctx, v);
        JS_ThrowTypeError(ctx, "%s: %s must be a boolean", fn, key);
        return -1;
    }
    *out = JS_ToBool(ctx, v);
    return 0;
}

static int array_len(JSContext* ctx, JSValueConst v, const char* fn, const char* name, int64_t lo, int64_t hi, int64_t* n)
{
    if (JS_IsArray(ctx, v) <= 0) {
        if (!JS_HasException(ctx))
            JS_ThrowTypeError(ctx, "%s: %s must be an array", fn, name);
        return -1;
    }
    if (dyn_js_len(ctx, v, n))
        return -1;
    if (*n < lo || *n > hi) {
        JS_ThrowRangeError(ctx, "%s: %s must have %d..%d entries", fn, name, (int)lo, (int)hi);
        return -1;
    }
    return 0;
}

static int id_list(JSContext* ctx, fido_job_t* j, JSValueConst o, const char* key, const char* fn, size_t* count)
{
    JSValue v;
    int64_t n = 0, i;
    int r = opt_prop(ctx, o, key, &v);
    if (r <= 0)
        return r;
    r = array_len(ctx, v, fn, key, 0, CTAP_LIST_MAX, &n);
    for (i = 0; !r && i < n; i++) {
        JSValue e = JS_GetPropertyUint32(ctx, v, (uint32_t)i);
        r = JS_IsException(e) ? -1 : take_bytes(ctx, j, e, fn, key, 1, WAK_CRED_ID_MAX, &j->list[i].id, &j->list[i].n);
        JS_FreeValue(ctx, e);
    }
    JS_FreeValue(ctx, v);
    *count = r ? 0 : (size_t)n;
    return r;
}

static int algorithms(JSContext* ctx, fido_job_t* j, JSValueConst o, const char* fn)
{
    static const int32_t def[] = { WAK_ALG_MLDSA65, WAK_ALG_MLDSA44, WAK_ALG_EDDSA, WAK_ALG_ES256 };
    JSValue v;
    int64_t n = 0, i, k;
    int r = opt_prop(ctx, o, "algorithms", &v);
    if (r < 0)
        return -1;
    j->mc.algs = j->algs;
    if (!r) {
        memcpy(j->algs, def, sizeof def);
        j->mc.nalgs = countof(def);
        return 0;
    }
    r = array_len(ctx, v, fn, "algorithms", 1, FIDO_ALGS_MAX, &n);
    for (i = 0; !r && i < n; i++) {
        JSValue e = JS_GetPropertyUint32(ctx, v, (uint32_t)i);
        double d = 0;
        r = -1;
        if (JS_IsException(e)) {
            break;
        }
        if (JS_IsNumber(e) && !JS_ToFloat64(ctx, &d, e) && d >= -65536.0 && d <= 65536.0 && d == (double)(int32_t)d
            && wak_alg_lookup((int32_t)d)) {
            j->algs[i] = (int32_t)d;
            r = 0;
            for (k = 0; k < i; k++) {
                if (j->algs[k] == j->algs[i])
                    r = -1;
            }
        }
        JS_FreeValue(ctx, e);
        if (r)
            JS_ThrowRangeError(ctx, "%s: algorithms must be distinct supported COSE algorithm numbers", fn);
    }
    JS_FreeValue(ctx, v);
    j->mc.nalgs = r ? 0 : (size_t)n;
    return r;
}

static int timeout_opt(JSContext* ctx, fido_job_t* j, JSValueConst o, const char* fn)
{
    JSValue v;
    int64_t t = 0;
    int r = opt_prop(ctx, o, "timeoutMs", &v);
    if (r <= 0)
        return r;
    if (!JS_IsNumber(v)) {
        JS_FreeValue(ctx, v);
        JS_ThrowTypeError(ctx, "%s: timeoutMs must be a number", fn);
        return -1;
    }
    r = dyn_arg_int(ctx, v, fn, "timeoutMs", 1, FIDO_TIMEOUT_MAX, &t);
    JS_FreeValue(ctx, v);
    if (r)
        return -1;
    j->op.timeout_ms = t;
    return 0;
}

/* Every block is wiped before it is released: normalization buffers hold the PIN. */
static void* wipe_realloc(void* opaque, void* ptr, size_t size)
{
    size_t* old = ptr ? (size_t*)ptr - 2 : NULL;
    size_t* mem = NULL;
    (void)opaque;
    if (size) {
        if (size > 65536)
            return NULL;
        mem = (size_t*)calloc(1, size + 2 * sizeof *mem);
        if (!mem)
            return NULL;
        mem[0] = size;
        if (old)
            memcpy(mem + 2, ptr, old[0] < size ? old[0] : size);
    }
    if (old) {
        ctap_wipe(old, old[0] + 2 * sizeof *old);
        free(old);
    }
    return mem ? mem + 2 : NULL;
}

static int pin_nfc(const uint8_t* p, size_t n, uint8_t* out, size_t cap, size_t* points)
{
    uint32_t cps[CTAP_PIN_MAX * 4];
    uint32_t* norm = NULL;
    size_t i = 0, ncp = 0, o = 0;
    int m, k, ascii = 1, rc = 0;
    while (i < n && ncp < countof(cps)) {
        uint32_t c = p[i];
        size_t need = c < 0x80 ? 0 : (c < 0xE0 ? 1 : (c < 0xF0 ? 2 : 3)), q;
        if (need) {
            ascii = 0;
            c &= 0x3Fu >> need;
        }
        for (q = 1; q <= need; q++)
            c = (c << 6) | (uint32_t)(p[i + q] & 0x3Fu);
        cps[ncp++] = c;
        i += need + 1;
    }
    if (i < n)
        goto done;
    if (ascii) {
        if (n <= cap) {
            memcpy(out, p, n);
            *points = n;
            rc = (int)n;
        }
        goto done;
    }
    m = unicode_normalize(&norm, cps, (int)ncp, UNICODE_NFC, NULL, wipe_realloc);
    if (m < 0) {
        rc = -1;
        goto done;
    }
    for (k = 0; k < m; k++) {
        uint8_t u[UTF8_CHAR_LEN_MAX];
        int len = unicode_to_utf8(u, norm[k]);
        if (o + (size_t)len > cap)
            break;
        memcpy(out + o, u, (size_t)len);
        o += (size_t)len;
        ctap_wipe(u, sizeof u);
    }
    if (k == m) {
        *points = (size_t)m;
        rc = (int)o;
    }
done:
    wipe_realloc(NULL, norm, 0);
    ctap_wipe(cps, sizeof cps);
    return rc;
}

static int take_pin(JSContext* ctx, JSValueConst v, const char* fn, const char* name, uint8_t out[CTAP_PIN_MAX], size_t* out_n, size_t* out_points)
{
    const uint8_t* p = NULL;
    const char* s = NULL;
    const char* own = NULL;
    size_t n = 0, points = 0;
    int m, r = -1;
    if (JS_IsString(v)) {
        s = JS_ToCStringLen(ctx, &n, v);
        if (!s)
            return -1;
        p = (const uint8_t*)s;
    } else if (dyn_arg_bytes(ctx, v, DYN_ARG_BYTEVIEW, fn, name, &p, &n, &own)) {
        return -1;
    }
    if (!n || n > FIDO_PIN_RAW_MAX - 1 || !wak_utf8_valid(p, n) || memchr(p, 0, n)) {
        JS_ThrowRangeError(ctx, "%s: %s must be 1..%d bytes of UTF-8 without NUL", fn, name, CTAP_PIN_MAX);
        goto done;
    }
    m = pin_nfc(p, n, out, CTAP_PIN_MAX, &points);
    if (m < 0) {
        JS_ThrowOutOfMemory(ctx);
    } else if (m == 0) {
        JS_ThrowRangeError(ctx, "%s: %s must be 1..%d bytes of UTF-8 without NUL", fn, name, CTAP_PIN_MAX);
    } else {
        *out_n = (size_t)m;
        *out_points = points;
        r = 0;
    }
done:
    if (s)
        JS_FreeCString(ctx, s);
    return r;
}

static int pin_opt(JSContext* ctx, fido_job_t* j, JSValueConst o, const char* fn)
{
    JSValue v;
    int r = opt_prop(ctx, o, "pin", &v);
    if (r <= 0)
        return r;
    r = take_pin(ctx, v, fn, "pin", j->pin, &j->op.pin_n, &j->op.pin_points);
    JS_FreeValue(ctx, v);
    if (r)
        return -1;
    j->has_pin = 1;
    j->op.pin = j->pin;
    return 0;
}

static int auth_opts(JSContext* ctx, fido_job_t* j, JSValueConst o, const char* fn)
{
    if (timeout_opt(ctx, j, o, fn) || pin_opt(ctx, j, o, fn) || bool_prop(ctx, o, "uv", fn, &j->op.uv))
        return -1;
    if (j->op.uv && j->has_pin) {
        JS_ThrowTypeError(ctx, "%s: pass pin or uv, not both", fn);
        return -1;
    }
    return 0;
}

static int sub_object(JSContext* ctx, JSValueConst o, const char* key, const char* fn, const char* const* keys, int nkeys, JSValue* out)
{
    int r = opt_prop(ctx, o, key, out);
    if (r < 0)
        return -1;
    if (!r || !JS_IsObject(*out)) {
        JS_ThrowTypeError(ctx, "%s: %s must be an object", fn, key);
        return -1;
    }
    return dyn_opts_strict(ctx, *out, keys, nkeys);
}

static int parse_make_exts(JSContext* ctx, fido_job_t* j, JSValueConst o, const char* fn)
{
    static const char* const ext_keys[] = { "credProtect", "hmacSecret", "minPinLength" };
    JSValue sub = JS_UNDEFINED, v = JS_UNDEFINED;
    int r = opt_prop(ctx, o, "extensions", &sub);
    int64_t cp = 0;
    if (r <= 0)
        return r;
    if (!JS_IsObject(sub)) {
        JS_ThrowTypeError(ctx, "%s: extensions must be an object", fn);
        goto fail;
    }
    if (dyn_opts_strict(ctx, sub, ext_keys, (int)countof(ext_keys))
        || bool_prop(ctx, sub, "hmacSecret", fn, &j->mc.ext_hmac_secret)
        || bool_prop(ctx, sub, "minPinLength", fn, &j->mc.ext_min_pin_len))
        goto fail;
    r = opt_prop(ctx, sub, "credProtect", &v);
    if (r < 0)
        goto fail;
    if (r > 0) {
        if (!JS_IsNumber(v)) {
            JS_FreeValue(ctx, v);
            JS_ThrowTypeError(ctx, "%s: credProtect must be a number", fn);
            goto fail;
        }
        r = dyn_arg_int(ctx, v, fn, "credProtect", 1, 3, &cp);
        JS_FreeValue(ctx, v);
        if (r)
            goto fail;
        j->mc.ext_cred_protect = (int)cp;
    }
    JS_FreeValue(ctx, sub);
    return 0;
fail:
    JS_FreeValue(ctx, sub);
    return -1;
}

static int parse_make(JSContext* ctx, fido_job_t* j, JSValueConst o)
{
    static const char FN[] = "makeCredential";
    static const char* const keys[] = { "clientDataHash", "rp", "user", "algorithms", "excludeList", "residentKey", "extensions", "pin", "uv", "timeoutMs" };
    static const char* const rp_keys[] = { "id", "name" };
    static const char* const user_keys[] = { "id", "name", "displayName" };
    ctap_mc_params_t* p = &j->mc;
    JSValue sub = JS_UNDEFINED;
    int rc = -1;
    if (!JS_IsObject(o)) {
        JS_ThrowTypeError(ctx, "makeCredential(options)");
        return -1;
    }
    if (dyn_opts_strict(ctx, o, keys, (int)countof(keys)) || req_bytes(ctx, j, o, "clientDataHash", FN, 32, 32, &p->cdh, NULL))
        return -1;
    if (sub_object(ctx, o, "rp", FN, rp_keys, 2, &sub) || str_prop(ctx, j, sub, "id", FN, FIDO_RPID_MAX, 1, &p->rp_id)
        || str_prop(ctx, j, sub, "name", FN, FIDO_NAME_MAX, 0, &p->rp_name))
        goto done;
    JS_FreeValue(ctx, sub);
    sub = JS_UNDEFINED;
    if (sub_object(ctx, o, "user", FN, user_keys, 3, &sub) || req_bytes(ctx, j, sub, "id", FN, 1, 64, &p->user_id, &p->user_id_n)
        || str_prop(ctx, j, sub, "name", FN, FIDO_NAME_MAX, 0, &p->user_name)
        || str_prop(ctx, j, sub, "displayName", FN, FIDO_NAME_MAX, 0, &p->user_display))
        goto done;
    p->exclude = j->list;
    if (algorithms(ctx, j, o, FN) || id_list(ctx, j, o, "excludeList", FN, &p->nexclude)
        || bool_prop(ctx, o, "residentKey", FN, &p->rk) || parse_make_exts(ctx, j, o, FN)
        || auth_opts(ctx, j, o, FN))
        goto done;
    rc = 0;
done:
    JS_FreeValue(ctx, sub);
    return rc;
}

static int parse_get_exts(JSContext* ctx, fido_job_t* j, JSValueConst o, const char* fn)
{
    static const char* const ext_keys[] = { "hmacSecret" };
    static const char* const hs_keys[] = { "salt1", "salt2" };
    JSValue sub = JS_UNDEFINED, hs = JS_UNDEFINED, v = JS_UNDEFINED;
    const uint8_t *s1 = NULL, *s2 = NULL;
    int r = opt_prop(ctx, o, "extensions", &sub);
    if (r <= 0)
        return r;
    if (!JS_IsObject(sub)) {
        JS_ThrowTypeError(ctx, "%s: extensions must be an object", fn);
        goto fail;
    }
    if (dyn_opts_strict(ctx, sub, ext_keys, 1))
        goto fail;
    r = opt_prop(ctx, sub, "hmacSecret", &hs);
    if (r < 0)
        goto fail;
    if (r > 0) {
        if (!JS_IsObject(hs)) {
            JS_ThrowTypeError(ctx, "%s: extensions.hmacSecret must be an object", fn);
            goto fail;
        }
        if (dyn_opts_strict(ctx, hs, hs_keys, 2) || req_bytes(ctx, j, hs, "salt1", fn, 32, 32, &s1, NULL))
            goto fail;
        memcpy(j->ga.hmac_salt1, s1, 32);
        j->ga.ext_hmac_secret = 1;
        r = opt_prop(ctx, hs, "salt2", &v);
        if (r < 0)
            goto fail;
        if (r > 0) {
            r = take_bytes(ctx, j, v, fn, "salt2", 32, 32, &s2, NULL);
            JS_FreeValue(ctx, v);
            if (r)
                goto fail;
            memcpy(j->ga.hmac_salt2, s2, 32);
            j->ga.has_salt2 = 1;
        }
    }
    JS_FreeValue(ctx, hs);
    JS_FreeValue(ctx, sub);
    return 0;
fail:
    JS_FreeValue(ctx, hs);
    JS_FreeValue(ctx, sub);
    return -1;
}

static int parse_get(JSContext* ctx, fido_job_t* j, JSValueConst o)
{
    static const char FN[] = "getAssertion";
    static const char* const keys[] = { "rpId", "clientDataHash", "allowList", "userPresence", "extensions", "pin", "uv", "timeoutMs" };
    ctap_ga_params_t* p = &j->ga;
    if (!JS_IsObject(o)) {
        JS_ThrowTypeError(ctx, "getAssertion(options)");
        return -1;
    }
    p->up = 1;
    p->allow = j->list;
    if (dyn_opts_strict(ctx, o, keys, (int)countof(keys)) || str_prop(ctx, j, o, "rpId", FN, FIDO_RPID_MAX, 1, &p->rp_id)
        || req_bytes(ctx, j, o, "clientDataHash", FN, 32, 32, &p->cdh, NULL) || id_list(ctx, j, o, "allowList", FN, &p->nallow)
        || bool_prop(ctx, o, "userPresence", FN, &p->up) || parse_get_exts(ctx, j, o, FN)
        || auth_opts(ctx, j, o, FN))
        return -1;
    return 0;
}

static int64_t mono_ms(void* u)
{
    struct timespec t;
    (void)u;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

static int io_cancelled(void* u)
{
    fido_job_t* j = (fido_job_t*)u;
    return atomic_load(&j->dev->cancel) || dyn_fiber_cancel_state() == 1;
}

static int jt_send(void* u, const uint8_t pkt[CTAP_PKT])
{
    fido_job_t* j = (fido_job_t*)u;
    JSContext* ctx = j->ctx;
    JSValue a = dyn_nat_u8_copy(ctx, pkt, CTAP_PKT), r;
    if (JS_IsException(a))
        return -CTAP_E_ABORT;
    r = JS_Call(ctx, j->wfn, j->transport, 1, (JSValueConst*)&a);
    JS_FreeValue(ctx, a);
    r = dyn_fiber_await(ctx, r);
    if (JS_IsException(r))
        return -CTAP_E_ABORT;
    JS_FreeValue(ctx, r);
    return 0;
}

static int jt_recv(void* u, uint8_t pkt[CTAP_PKT], int timeout_ms)
{
    fido_job_t* j = (fido_job_t*)u;
    JSContext* ctx = j->ctx;
    JSValue a = JS_NewInt32(ctx, timeout_ms), r;
    const uint8_t* d = NULL;
    const char* own = NULL;
    size_t n = 0;
    int rc = 0;
    r = JS_Call(ctx, j->rfn, j->transport, 1, (JSValueConst*)&a);
    r = dyn_fiber_await(ctx, r);
    if (JS_IsException(r))
        return -CTAP_E_ABORT;
    if (!JS_IsNull(r) && !JS_IsUndefined(r)) {
        rc = 1;
        if (dyn_arg_bytes(ctx, r, DYN_ARG_BYTEVIEW, "transport.read", "result", &d, &n, &own)) {
            rc = -CTAP_E_ABORT;
        } else if (n != CTAP_PKT) {
            JS_ThrowRangeError(ctx, "transport.read: a packet is exactly 64 bytes");
            rc = -CTAP_E_ABORT;
        } else {
            memcpy(pkt, d, CTAP_PKT);
        }
    }
    if (!rc) {
        JSValue ms = JS_NewInt32(ctx, 1), nap;
        nap = dyn_fiber_await(ctx, js_os_sleepAsync(ctx, JS_UNDEFINED, 1, (JSValueConst*)&ms));
        if (JS_IsException(nap))
            rc = -CTAP_E_ABORT;
        JS_FreeValue(ctx, nap);
    }
    JS_FreeValue(ctx, r);
    return rc;
}

static int native_send(void* u, const uint8_t pkt[CTAP_PKT])
{
    fido_job_t* j = (fido_job_t*)u;
    return j->hid.send(j->hid.u, pkt);
}

static int native_recv(void* u, uint8_t pkt[CTAP_PKT], int timeout_ms)
{
    fido_job_t* j = (fido_job_t*)u;
    return j->hid.recv(j->hid.u, pkt, timeout_ms);
}

static int run_op(fido_job_t* j)
{
    switch (j->kind) {
    case FIDO_JOB_MAKE:
        return ctap_op_make_credential(&j->op, &j->mc);
    case FIDO_JOB_GET:
        return ctap_op_get_assertion(&j->op, &j->ga);
    case FIDO_JOB_PIN_RETRIES:
        return ctap_op_get_pin_retries(&j->op);
    case FIDO_JOB_UV_RETRIES:
        return ctap_op_get_uv_retries(&j->op);
    case FIDO_JOB_SET_PIN:
        return ctap_op_set_pin(&j->op, j->new_pin, j->new_pin_n, j->new_pin_points);
    case FIDO_JOB_CHANGE_PIN:
        return ctap_op_change_pin(&j->op, j->new_pin, j->new_pin_n, j->new_pin_points);
    case FIDO_JOB_CM_META:
        return ctap_op_cred_meta(&j->op);
    case FIDO_JOB_CM_ENUM:
        return ctap_op_cred_enum(&j->op);
    case FIDO_JOB_CM_DEL:
        return ctap_op_cred_delete(&j->op, j->del_id, j->del_id_n);
    default:
        return ctap_op_get_info(&j->op);
    }
}

/* Blocking; runs on the fiber's worker thread and touches no JS state. */
static int run_native(fido_job_t* j)
{
    fido_hid_t* h = NULL;
    int rc;
    if (fido_test_io) {
        j->hid = *fido_test_io;
    } else {
        rc = fido_hid_open(j->dev->path, &h);
        if (rc)
            return rc;
        fido_hid_bind(h, &j->hid);
    }
    j->io.send = native_send;
    j->io.recv = native_recv;
    rc = run_op(j);
    fido_hid_close(h);
    return rc;
}

static JSValue u8(JSContext* ctx, const uint8_t* p, size_t n) { return dyn_nat_u8_copy(ctx, p, n); }

static JSValue str(JSContext* ctx, const uint8_t* p, size_t n) { return JS_NewStringLen(ctx, (const char*)p, n); }

static JSValue bad_info(JSContext* ctx) { return fido_throw(ctx, CTAP_E_PROTOCOL, -1); }

static JSValue info_text(JSContext* ctx, const uint8_t* p, size_t n)
{
    const uint8_t* t;
    size_t tn;
    if (wak_cbor_get_text(p, n, &t, &tn))
        return bad_info(ctx);
    return str(ctx, t, tn);
}

static JSValue info_uint(JSContext* ctx, const uint8_t* p, size_t n)
{
    int64_t v;
    if (wak_cbor_get_int(p, n, &v) || v < 0)
        return bad_info(ctx);
    return JS_NewInt64(ctx, v);
}

static JSValue info_bool(JSContext* ctx, const uint8_t* p, size_t n)
{
    int b;
    if (wak_cbor_get_bool(p, n, &b))
        return bad_info(ctx);
    return JS_NewBool(ctx, b);
}

static JSValue info_algorithm(JSContext* ctx, const uint8_t* p, size_t n)
{
    const uint8_t *v, *t;
    size_t vn, tn;
    int64_t alg;
    JSValue o;
    if (!wak_cbor_is_map(p, n) || wak_cbor_map_find_text(p, n, "alg", &v, &vn) != 1 || wak_cbor_get_int(v, vn, &alg)
        || wak_cbor_map_find_text(p, n, "type", &v, &vn) != 1 || wak_cbor_get_text(v, vn, &t, &tn))
        return bad_info(ctx);
    o = JS_NewObject(ctx);
    if (JS_IsException(o) || put(ctx, o, "type", str(ctx, t, tn)) || put(ctx, o, "alg", JS_NewInt64(ctx, alg))) {
        JS_FreeValue(ctx, o);
        return JS_EXCEPTION;
    }
    return o;
}

static JSValue info_array(JSContext* ctx, const uint8_t* p, size_t n, JSValue (*item)(JSContext*, const uint8_t*, size_t))
{
    ctap_iter_t it;
    const uint8_t *k, *v;
    size_t kn, vn;
    uint32_t i = 0;
    JSValue a;
    int r;
    if (ctap_iter_init(&it, p, n, 4))
        return bad_info(ctx);
    a = JS_NewArray(ctx);
    if (JS_IsException(a))
        return a;
    while ((r = ctap_iter_next(&it, &k, &kn, &v, &vn)) == 1) {
        JSValue e = item(ctx, v, vn);
        if (JS_IsException(e) || JS_DefinePropertyValueUint32(ctx, a, i++, e, JS_PROP_C_W_E) < 0)
            goto fail;
    }
    if (r)
        goto bad;
    return a;
bad:
    JS_FreeValue(ctx, a);
    return bad_info(ctx);
fail:
    JS_FreeValue(ctx, a);
    return JS_EXCEPTION;
}

static JSValue info_texts(JSContext* ctx, const uint8_t* p, size_t n) { return info_array(ctx, p, n, info_text); }

static JSValue info_uints(JSContext* ctx, const uint8_t* p, size_t n) { return info_array(ctx, p, n, info_uint); }

static JSValue info_algorithms(JSContext* ctx, const uint8_t* p, size_t n) { return info_array(ctx, p, n, info_algorithm); }

static JSValue info_options(JSContext* ctx, const uint8_t* p, size_t n)
{
    ctap_iter_t it;
    const uint8_t *k, *v, *t;
    size_t kn, vn, tn;
    JSValue o;
    int r, b;
    if (ctap_iter_init(&it, p, n, 5))
        return bad_info(ctx);
    o = JS_NewObject(ctx);
    if (JS_IsException(o))
        return o;
    while ((r = ctap_iter_next(&it, &k, &kn, &v, &vn)) == 1) {
        JSAtom atom;
        int rc;
        if (wak_cbor_get_text(k, kn, &t, &tn) || wak_cbor_get_bool(v, vn, &b))
            goto bad;
        atom = JS_NewAtomLen(ctx, (const char*)t, tn);
        if (atom == JS_ATOM_NULL)
            goto fail;
        rc = JS_DefinePropertyValue(ctx, o, atom, JS_NewBool(ctx, b), JS_PROP_C_W_E);
        JS_FreeAtom(ctx, atom);
        if (rc < 0)
            goto fail;
    }
    if (r)
        goto bad;
    return o;
bad:
    JS_FreeValue(ctx, o);
    return bad_info(ctx);
fail:
    JS_FreeValue(ctx, o);
    return JS_EXCEPTION;
}

static void uuid_text(const uint8_t* p, char out[37])
{
    static const char hex[] = "0123456789abcdef";
    size_t i, o = 0;
    for (i = 0; i < 16; i++) {
        if (i == 4 || i == 6 || i == 8 || i == 10)
            out[o++] = '-';
        out[o++] = hex[p[i] >> 4];
        out[o++] = hex[p[i] & 15];
    }
    out[o] = 0;
}

static JSValue info_result(JSContext* ctx, fido_job_t* j)
{
    static const struct {
        int key;
        const char* name;
        JSValue (*make)(JSContext*, const uint8_t*, size_t);
    } fields[] = {
        { 1, "versions", info_texts }, { 2, "extensions", info_texts }, { 4, "options", info_options },
        { 5, "maxMsgSize", info_uint }, { 6, "pinUvAuthProtocols", info_uints }, { 7, "maxCredentialCountInList", info_uint },
        { 8, "maxCredentialIdLength", info_uint }, { 9, "transports", info_texts }, { 10, "algorithms", info_algorithms },
        { 12, "forcePINChange", info_bool }, { 13, "minPINLength", info_uint }, { 14, "firmwareVersion", info_uint },
        { 20, "remainingDiscoverableCredentials", info_uint }
    };
    const uint8_t* m = j->op.info_raw.p;
    size_t n = j->op.info_raw.n, i;
    char id[37];
    JSValue o = JS_NewObject(ctx);
    if (JS_IsException(o))
        return o;
    uuid_text(j->op.info.aaguid, id);
    if (put(ctx, o, "aaguid", JS_NewString(ctx, id)))
        goto fail;
    for (i = 0; i < countof(fields); i++) {
        const uint8_t* v;
        size_t vn;
        int r = wak_cbor_map_find_int(m, n, fields[i].key, &v, &vn);
        if (r < 0) {
            bad_info(ctx);
            goto fail;
        }
        if (r && put(ctx, o, fields[i].name, fields[i].make(ctx, v, vn)))
            goto fail;
    }
    return o;
fail:
    JS_FreeValue(ctx, o);
    return JS_EXCEPTION;
}

static int put_flags(JSContext* ctx, JSValueConst o, const wak_authdata_t* ad)
{
    return put(ctx, o, "signCount", JS_NewUint32(ctx, ad->sign_count))
        || put(ctx, o, "userPresent", JS_NewBool(ctx, (ad->flags & WAK_FLAG_UP) != 0))
        || put(ctx, o, "userVerified", JS_NewBool(ctx, (ad->flags & WAK_FLAG_UV) != 0))
        || put(ctx, o, "backupEligible", JS_NewBool(ctx, (ad->flags & WAK_FLAG_BE) != 0))
        || put(ctx, o, "backupState", JS_NewBool(ctx, (ad->flags & WAK_FLAG_BS) != 0));
}

static JSValue att_object(JSContext* ctx, const ctap_att_t* a)
{
    static const uint8_t empty[] = { 0xA0 };
    dyn_sb_t b;
    JSValue r;
    dyn_sb_init(&b);
    wak_w_head(&b, 5, 3);
    wak_w_text(&b, "fmt", 3);
    wak_w_text(&b, (const char*)a->fmt, a->fmt_n);
    wak_w_text(&b, "attStmt", 7);
    dyn_sb_put(&b, (const char*)(a->att_stmt ? a->att_stmt : empty), a->att_stmt ? a->att_stmt_n : sizeof empty);
    wak_w_text(&b, "authData", 8);
    wak_w_bytes(&b, a->auth_data, a->auth_data_n);
    r = b.oom ? JS_ThrowOutOfMemory(ctx) : u8(ctx, (const uint8_t*)b.p, b.n);
    dyn_sb_free(&b);
    return r;
}

static JSValue make_ext_result(JSContext* ctx, const wak_authdata_t* ad)
{
    const uint8_t* v;
    size_t vn;
    JSValue ex = JS_NewObject(ctx);
    int b = 0, any = 0;
    int64_t n = 0;
    if (JS_IsException(ex))
        return ex;
    if (wak_cbor_map_find_text(ad->ext, ad->ext_n, "hmac-secret", &v, &vn) == 1 && !wak_cbor_get_bool(v, vn, &b)) {
        any = 1;
        if (put(ctx, ex, "hmacSecret", JS_NewBool(ctx, b)))
            goto fail;
    }
    if (wak_cbor_map_find_text(ad->ext, ad->ext_n, "credProtect", &v, &vn) == 1 && !wak_cbor_get_int(v, vn, &n)) {
        any = 1;
        if (put(ctx, ex, "credProtect", JS_NewInt64(ctx, n)))
            goto fail;
    }
    if (wak_cbor_map_find_text(ad->ext, ad->ext_n, "minPinLength", &v, &vn) == 1 && !wak_cbor_get_int(v, vn, &n)) {
        any = 1;
        if (put(ctx, ex, "minPinLength", JS_NewInt64(ctx, n)))
            goto fail;
    }
    if (!any) {
        JS_FreeValue(ctx, ex);
        return JS_UNDEFINED;
    }
    return ex;
fail:
    JS_FreeValue(ctx, ex);
    return JS_EXCEPTION;
}

static JSValue make_result(JSContext* ctx, fido_job_t* j)
{
    static const uint8_t empty[] = { 0xA0 };
    ctap_att_t a;
    char id[37];
    JSValue o, ex = JS_UNDEFINED;
    if (ctap_att_parse(j->op.resp[0].p, j->op.resp[0].n, &a))
        return bad_info(ctx);
    o = JS_NewObject(ctx);
    if (JS_IsException(o))
        return o;
    uuid_text(a.ad.aaguid, id);
    if (a.ad.ext && a.ad.ext_n) {
        ex = make_ext_result(ctx, &a.ad);
        if (JS_IsException(ex)) {
            JS_FreeValue(ctx, o);
            return JS_EXCEPTION;
        }
        if (!JS_IsUndefined(ex) && put(ctx, o, "extensions", ex)) {
            JS_FreeValue(ctx, o);
            return JS_EXCEPTION;
        }
    }
    if (put(ctx, o, "fmt", str(ctx, a.fmt, a.fmt_n)) || put(ctx, o, "authData", u8(ctx, a.auth_data, a.auth_data_n))
        || put(ctx, o, "attStmt", a.att_stmt ? u8(ctx, a.att_stmt, a.att_stmt_n) : u8(ctx, empty, sizeof empty))
        || put(ctx, o, "attestationObject", att_object(ctx, &a))
        || put(ctx, o, "credentialId", u8(ctx, a.ad.cred_id, a.ad.cred_id_n))
        || put(ctx, o, "publicKey", u8(ctx, a.ad.cose, a.ad.cose_n)) || put(ctx, o, "algorithm", JS_NewInt32(ctx, a.key.alg))
        || put(ctx, o, "aaguid", JS_NewString(ctx, id)) || put_flags(ctx, o, &a.ad)) {
        JS_FreeValue(ctx, o);
        return JS_EXCEPTION;
    }
    return o;
}

static JSValue user_result(JSContext* ctx, const ctap_assert_t* a)
{
    JSValue o = JS_NewObject(ctx);
    if (JS_IsException(o))
        return o;
    if (put(ctx, o, "id", u8(ctx, a->user_id, a->user_id_n)) || (a->user_name && put(ctx, o, "name", str(ctx, a->user_name, a->user_name_n)))
        || (a->display && put(ctx, o, "displayName", str(ctx, a->display, a->display_n)))) {
        JS_FreeValue(ctx, o);
        return JS_EXCEPTION;
    }
    return o;
}

static JSValue assert_result(JSContext* ctx, fido_job_t* j, size_t i)
{
    ctap_assert_t a;
    const uint8_t* id;
    size_t idn;
    JSValue o, ex = JS_UNDEFINED;
    if (ctap_assert_parse(j->op.resp[i].p, j->op.resp[i].n, &a) || (!a.cred_id && !j->op.only))
        return bad_info(ctx);
    id = a.cred_id ? a.cred_id : j->op.only->id;
    idn = a.cred_id ? a.cred_id_n : j->op.only->n;
    o = JS_NewObject(ctx);
    if (JS_IsException(o))
        return o;
    if (i == 0 && j->ga.ext_hmac_secret && j->op.hmac_out_len) {
        ex = JS_NewObject(ctx);
        if (JS_IsException(ex) || put(ctx, ex, "hmacSecret", u8(ctx, j->op.hmac_out, j->op.hmac_out_len))) {
            JS_FreeValue(ctx, ex);
            JS_FreeValue(ctx, o);
            return JS_EXCEPTION;
        }
        if (put(ctx, o, "extensions", ex)) {
            JS_FreeValue(ctx, o);
            return JS_EXCEPTION;
        }
    }
    if (put(ctx, o, "credentialId", u8(ctx, id, idn)) || put(ctx, o, "authData", u8(ctx, a.auth_data, a.auth_data_n))
        || put(ctx, o, "signature", u8(ctx, a.sig, a.sig_n)) || (a.user_id && put(ctx, o, "user", user_result(ctx, &a)))
        || (a.selected >= 0 && put(ctx, o, "userSelected", JS_NewBool(ctx, a.selected))) || put_flags(ctx, o, &a.ad)) {
        JS_FreeValue(ctx, o);
        return JS_EXCEPTION;
    }
    return o;
}

static JSValue device_result(JSContext* ctx, const fido_hid_info_t* d)
{
    JSValue o = JS_NewObject(ctx);
    if (JS_IsException(o))
        return o;
    if (put(ctx, o, "path", JS_NewString(ctx, d->path)) || put(ctx, o, "vendorId", JS_NewUint32(ctx, d->vendor_id))
        || put(ctx, o, "productId", JS_NewUint32(ctx, d->product_id))
        || put(ctx, o, "product", dyn_utf8_lossy_string(ctx, (const uint8_t*)d->product, strnlen(d->product, sizeof d->product)))
        || put(ctx, o, "manufacturer",
            dyn_utf8_lossy_string(ctx, (const uint8_t*)d->manufacturer, strnlen(d->manufacturer, sizeof d->manufacturer)))) {
        JS_FreeValue(ctx, o);
        return JS_EXCEPTION;
    }
    return o;
}

static JSValue cm_cred_result(JSContext* ctx, const ctap_cm_cred_t* c)
{
    JSValue o = JS_NewObject(ctx), u = JS_NewObject(ctx);
    if (JS_IsException(o) || JS_IsException(u)) {
        JS_FreeValue(ctx, o);
        JS_FreeValue(ctx, u);
        return JS_EXCEPTION;
    }
    if (put(ctx, u, "id", u8(ctx, c->user_id, c->user_id_n))
        || (c->user_name && put(ctx, u, "name", JS_NewString(ctx, c->user_name)))
        || (c->user_display && put(ctx, u, "displayName", JS_NewString(ctx, c->user_display)))) {
        JS_FreeValue(ctx, u);
        JS_FreeValue(ctx, o);
        return JS_EXCEPTION;
    }
    if (put(ctx, o, "user", u)) {
        JS_FreeValue(ctx, o);
        return JS_EXCEPTION;
    }
    if (put(ctx, o, "rpIdHash", u8(ctx, c->rp_id_hash, 32))
        || (c->rp_id && put(ctx, o, "rpId", JS_NewString(ctx, c->rp_id)))
        || (c->rp_name && put(ctx, o, "rpName", JS_NewString(ctx, c->rp_name)))
        || put(ctx, o, "credentialId", u8(ctx, c->cred_id, c->cred_id_n))
        || put(ctx, o, "publicKey", u8(ctx, c->cose_pub, c->cose_pub_n))
        || put(ctx, o, "algorithm", JS_NewInt32(ctx, c->alg))
        || (c->cred_protect && put(ctx, o, "credProtect", JS_NewInt32(ctx, c->cred_protect)))) {
        JS_FreeValue(ctx, o);
        return JS_EXCEPTION;
    }
    return o;
}

static JSValue retries_result(JSContext* ctx, int retries, int power_cycle)
{
    JSValue o = JS_NewObject(ctx);
    if (JS_IsException(o))
        return o;
    if (put(ctx, o, "retries", JS_NewInt32(ctx, retries))
        || (power_cycle >= 0 && put(ctx, o, "powerCycleRequired", JS_NewBool(ctx, power_cycle)))) {
        JS_FreeValue(ctx, o);
        return JS_EXCEPTION;
    }
    return o;
}

static JSValue cm_meta_result(JSContext* ctx, const ctap_op_t* op)
{
    JSValue o = JS_NewObject(ctx);
    if (JS_IsException(o))
        return o;
    if (put(ctx, o, "existing", JS_NewInt64(ctx, (int64_t)op->cm_existing))
        || put(ctx, o, "remaining", JS_NewInt64(ctx, (int64_t)op->cm_remaining))) {
        JS_FreeValue(ctx, o);
        return JS_EXCEPTION;
    }
    return o;
}

static JSValue job_result(JSContext* ctx, fido_job_t* j)
{
    JSValue a;
    size_t i, n;
    if (j->kind == FIDO_JOB_INFO)
        return info_result(ctx, j);
    if (j->kind == FIDO_JOB_MAKE)
        return make_result(ctx, j);
    if (j->kind == FIDO_JOB_PIN_RETRIES)
        return retries_result(ctx, j->op.pin_retries, j->op.pin_power_cycle);
    if (j->kind == FIDO_JOB_UV_RETRIES)
        return retries_result(ctx, j->op.uv_retries, -1);
    if (j->kind == FIDO_JOB_SET_PIN || j->kind == FIDO_JOB_CHANGE_PIN || j->kind == FIDO_JOB_CM_DEL)
        return JS_UNDEFINED;
    if (j->kind == FIDO_JOB_CM_META)
        return cm_meta_result(ctx, &j->op);
    a = JS_NewArray(ctx);
    if (JS_IsException(a))
        return a;
    if (j->kind == FIDO_JOB_LIST)
        n = j->nfound;
    else if (j->kind == FIDO_JOB_CM_ENUM)
        n = j->op.cm_ncreds;
    else
        n = j->op.nresp;
    for (i = 0; i < n; i++) {
        JSValue e = j->kind == FIDO_JOB_LIST ? device_result(ctx, &j->found[i])
            : j->kind == FIDO_JOB_CM_ENUM    ? cm_cred_result(ctx, &j->op.cm_creds[i])
                                             : assert_result(ctx, j, i);
        if (JS_IsException(e) || JS_DefinePropertyValueUint32(ctx, a, (uint32_t)i, e, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, a);
            return JS_EXCEPTION;
        }
    }
    return a;
}

static JSValue fido_entry(JSContext* ctx, void* arg)
{
    fido_job_t* j = (fido_job_t*)arg;
    fido_dev_t* d = j->dev;
    int rc;
    JSValue r;
    j->ctx = ctx;
    j->op.io = &j->io;
    j->op.crypto = &fido_ossl;
    j->io.u = j;
    j->io.cancelled = io_cancelled;
    j->io.now_ms = mono_ms;
    if (!d) {
        dyn_fiber_offload();
        rc = fido_hid_list(j->found, FIDO_DEVICES_MAX, &j->nfound);
        dyn_fiber_onjs();
    } else if (d->busy) {
        r = fido_error(ctx, "BUSY", -1);
        job_free(j);
        return r;
    } else {
        d->busy = 1;
        j->owns_busy = 1;
        atomic_store(&d->cancel, 0);
        if (!d->path) {
            j->io.send = jt_send;
            j->io.recv = jt_recv;
            rc = run_op(j);
        } else {
            dyn_fiber_offload();
            rc = run_native(j);
            dyn_fiber_onjs();
        }
    }
    r = rc ? fido_throw(ctx, rc, j->op.status) : job_result(ctx, j);
    job_free(j);
    return r;
}

/* Takes j: the fiber entry frees it, or this does when the fiber never starts. */
static JSValue job_start(JSContext* ctx, fido_job_t* j)
{
    JSValue p = dyn_fiber_start(ctx, fido_entry, j);
    if (JS_IsException(p))
        job_free(j);
    return p;
}

static int parse_timeout_only(JSContext* ctx, fido_job_t* j, JSValueConst o, const char* fn)
{
    static const char* const keys[] = { "timeoutMs" };
    if (JS_IsUndefined(o))
        return 0;
    if (!JS_IsObject(o)) {
        JS_ThrowTypeError(ctx, "%s: options must be an object", fn);
        return -1;
    }
    return dyn_opts_strict(ctx, o, keys, 1) || timeout_opt(ctx, j, o, fn);
}

static int parse_auth_only(JSContext* ctx, fido_job_t* j, JSValueConst o, const char* fn)
{
    static const char* const keys[] = { "pin", "uv", "timeoutMs" };
    if (JS_IsUndefined(o))
        return 0;
    if (!JS_IsObject(o)) {
        JS_ThrowTypeError(ctx, "%s: options must be an object", fn);
        return -1;
    }
    return dyn_opts_strict(ctx, o, keys, 3) || auth_opts(ctx, j, o, fn);
}

static JSValue fido_method(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    JSValueConst o = argc > 0 ? argv[0] : JS_UNDEFINED;
    DynResource* res;
    fido_dev_t* d;
    fido_job_t* j;
    int rc = 0;
    j = job_new(ctx, magic);
    if (!j)
        return JS_EXCEPTION;
    if (magic == FIDO_JOB_MAKE) {
        rc = parse_make(ctx, j, o);
    } else if (magic == FIDO_JOB_GET) {
        rc = parse_get(ctx, j, o);
    } else if (magic == FIDO_JOB_SET_PIN) {
        JSValueConst np = argc > 0 ? argv[0] : JS_UNDEFINED;
        JSValueConst opts = argc > 1 ? argv[1] : JS_UNDEFINED;
        rc = take_pin(ctx, np, "setPIN", "newPin", j->new_pin, &j->new_pin_n, &j->new_pin_points)
            || parse_timeout_only(ctx, j, opts, "setPIN");
        if (!rc)
            j->has_new_pin = 1;
    } else if (magic == FIDO_JOB_CHANGE_PIN) {
        JSValueConst cp = argc > 0 ? argv[0] : JS_UNDEFINED;
        JSValueConst np = argc > 1 ? argv[1] : JS_UNDEFINED;
        JSValueConst opts = argc > 2 ? argv[2] : JS_UNDEFINED;
        rc = take_pin(ctx, cp, "changePIN", "currentPin", j->pin, &j->op.pin_n, &j->op.pin_points);
        if (!rc) {
            j->has_pin = 1;
            j->op.pin = j->pin;
            rc = take_pin(ctx, np, "changePIN", "newPin", j->new_pin, &j->new_pin_n, &j->new_pin_points)
                || parse_timeout_only(ctx, j, opts, "changePIN");
            if (!rc)
                j->has_new_pin = 1;
        }
    } else if (magic == FIDO_JOB_CM_META || magic == FIDO_JOB_CM_ENUM) {
        rc = parse_auth_only(ctx, j, o, magic == FIDO_JOB_CM_META ? "getCredentialMetadata" : "enumerateCredentials");
    } else if (magic == FIDO_JOB_CM_DEL) {
        JSValueConst id = argc > 0 ? argv[0] : JS_UNDEFINED;
        JSValueConst opts = argc > 1 ? argv[1] : JS_UNDEFINED;
        rc = take_bytes(ctx, j, id, "deleteCredential", "credentialId", 1, WAK_CRED_ID_MAX, &j->del_id, &j->del_id_n)
            || parse_auth_only(ctx, j, opts, "deleteCredential");
    } else {
        const char* fn = magic == FIDO_JOB_PIN_RETRIES ? "getPinRetries"
            : magic == FIDO_JOB_UV_RETRIES             ? "getUvRetries"
                                                       : "getInfo";
        rc = parse_timeout_only(ctx, j, o, fn);
    }
    /* The receiver is read after the options: a getter may have closed it. */
    res = rc ? NULL : dyn_res_get(ctx, this_val, fido_class_id);
    if (!res) {
        job_free(j);
        return JS_EXCEPTION;
    }
    d = (fido_dev_t*)res->native;
    d->refs++;
    j->dev = d;
    j->self = JS_DupValue(ctx, this_val);
    j->transport = JS_DupValue(ctx, d->transport);
    j->rfn = JS_DupValue(ctx, d->rfn);
    j->wfn = JS_DupValue(ctx, d->wfn);
    return job_start(ctx, j);
}

static JSValue fido_cancel(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    DynResource* res = dyn_res_get(ctx, this_val, fido_class_id);
    (void)argc;
    (void)argv;
    if (!res)
        return JS_EXCEPTION;
    atomic_store(&((fido_dev_t*)res->native)->cancel, 1);
    return JS_UNDEFINED;
}

static JSValue fido_list_devices(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    fido_job_t* j = job_new(ctx, FIDO_JOB_LIST);
    (void)this_val;
    (void)argc;
    (void)argv;
    if (!j)
        return JS_EXCEPTION;
    j->found = (fido_hid_info_t*)calloc(FIDO_DEVICES_MAX, sizeof *j->found);
    if (!j->found) {
        job_free(j);
        return JS_ThrowOutOfMemory(ctx);
    }
    return job_start(ctx, j);
}

static JSValue fido_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    JSValueConst o = argc > 0 ? argv[0] : JS_UNDEFINED;
    JSValue rfn = JS_UNDEFINED, wfn = JS_UNDEFINED;
    fido_dev_t* d = NULL;
    char* path = NULL;
    if (JS_IsString(o)) {
        const char* s = dyn_arg_cstr_nonul(ctx, o, "Authenticator", "path");
        size_t n;
        if (!s)
            return JS_EXCEPTION;
        n = strlen(s);
        if (!n || n >= FIDO_PATH_MAX) {
            JS_FreeCString(ctx, s);
            return JS_ThrowRangeError(ctx, "Authenticator: path must be 1..%d bytes", FIDO_PATH_MAX - 1);
        }
        path = strdup(s);
        JS_FreeCString(ctx, s);
        if (!path)
            return JS_ThrowOutOfMemory(ctx);
    } else if (JS_IsObject(o)) {
        rfn = JS_GetPropertyStr(ctx, o, "read");
        if (JS_IsException(rfn))
            return JS_EXCEPTION;
        wfn = JS_GetPropertyStr(ctx, o, "write");
        if (JS_IsException(wfn))
            goto fail;
        if (!JS_IsFunction(ctx, rfn) || !JS_IsFunction(ctx, wfn)) {
            JS_ThrowTypeError(ctx, "Authenticator: a transport has read and write functions");
            goto fail;
        }
    } else {
        return JS_ThrowTypeError(ctx, "Authenticator(path | transport)");
    }
    d = (fido_dev_t*)calloc(1, sizeof *d);
    if (!d) {
        JS_ThrowOutOfMemory(ctx);
        goto fail;
    }
    d->refs = 1;
    atomic_init(&d->cancel, 0);
    d->path = path;
    d->rt = JS_GetRuntime(ctx);
    d->transport = path ? JS_UNDEFINED : JS_DupValue(ctx, o);
    d->rfn = rfn;
    d->wfn = wfn;
    /* dyn_res_wrap disposes d itself when it fails */
    return dyn_res_wrap(ctx, new_target, fido_class_id, d, fido_dispose);
fail:
    free(path);
    JS_FreeValue(ctx, rfn);
    JS_FreeValue(ctx, wfn);
    return JS_EXCEPTION;
}

static const JSClassDef fido_class = {
    "Authenticator",
    .finalizer = dyn_res_finalizer,
    .gc_mark = fido_gc_mark,
};

static const JSCFunctionListEntry fido_proto[] = {
    JS_CFUNC_MAGIC_DEF("getInfo", 0, fido_method, FIDO_JOB_INFO),
    JS_CFUNC_MAGIC_DEF("makeCredential", 1, fido_method, FIDO_JOB_MAKE),
    JS_CFUNC_MAGIC_DEF("getAssertion", 1, fido_method, FIDO_JOB_GET),
    JS_CFUNC_MAGIC_DEF("getPinRetries", 0, fido_method, FIDO_JOB_PIN_RETRIES),
    JS_CFUNC_MAGIC_DEF("getUvRetries", 0, fido_method, FIDO_JOB_UV_RETRIES),
    JS_CFUNC_MAGIC_DEF("setPIN", 1, fido_method, FIDO_JOB_SET_PIN),
    JS_CFUNC_MAGIC_DEF("changePIN", 2, fido_method, FIDO_JOB_CHANGE_PIN),
    JS_CFUNC_MAGIC_DEF("getCredentialMetadata", 0, fido_method, FIDO_JOB_CM_META),
    JS_CFUNC_MAGIC_DEF("enumerateCredentials", 0, fido_method, FIDO_JOB_CM_ENUM),
    JS_CFUNC_MAGIC_DEF("deleteCredential", 1, fido_method, FIDO_JOB_CM_DEL),
    JS_CFUNC_DEF("cancel", 0, fido_cancel),
};

static const JSCFunctionListEntry fido_funcs[] = {
    JS_CFUNC_DEF("listDevices", 0, fido_list_devices),
};

DYN_MUST_USE static int fido_init_module(JSContext* ctx, JSModuleDef* m)
{
    if (JS_SetModuleExportList(ctx, m, fido_funcs, countof(fido_funcs)))
        return -1;
    return dyn_register_class(ctx, m, &fido_class_id, &fido_class, fido_proto, countof(fido_proto), fido_ctor, "Authenticator") < 0 ? -1 : 0;
}

int js_nat_init_fido(JSContext* ctx)
{
    JSModuleDef* m = JS_NewCModule(ctx, "dyna:fido", fido_init_module);
    if (!m || JS_AddModuleExportList(ctx, m, fido_funcs, countof(fido_funcs)))
        return -1;
    return JS_AddModuleExport(ctx, m, "Authenticator");
}

#endif
