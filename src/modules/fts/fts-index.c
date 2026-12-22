#include "fts-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_FTS)

#include "core/dyn-ftsk.h"
#include "cutils.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define FTS_IDX_LIMIT_MAX (1u << 24)
#define FTS_IDX_INLINE_BYTES 16384u
#define FTS_IDX_INLINE_DOCS 64u

static JSClassID fts_idx_class_id;

typedef struct {
    /* owned: freed when refs reaches 0 in fts_idx_unref */
    ftsk_index_t* idx;
    size_t tracked;
    int refs;
    int closed;
    int in_flight;
} fts_idx;

typedef struct {
    fts_idx* owner;
    uint8_t* open_buf;
    size_t open_len;
    size_t open_tracked;
    ftsk_index_t* opened;
    int is_merge;
    int rc;
} fts_idx_job;

static void fts_idx_unref(fts_idx* d)
{
    if (!d)
        return;
    d->refs--;
    if (d->refs <= 0) {
        if (d->tracked)
            dyn_nat_untrack(d->tracked);
        ftsk_index_free(d->idx);
        free(d);
    }
}

static void fts_idx_dispose(void* native)
{
    fts_idx* d = native;
    if (!d)
        return;
    d->closed = 1;
    fts_idx_unref(d);
}

static const JSClassDef fts_idx_class = {
    "Index",
    .finalizer = dyn_res_finalizer,
};

static int fts_idx_sync_track(fts_idx* d)
{
    size_t now = ftsk_index_memory_bytes(d->idx);
    if (now > d->tracked) {
        size_t delta = now - d->tracked;
        if (dyn_nat_track(delta))
            return -1;
        d->tracked = now;
    } else if (now < d->tracked) {
        dyn_nat_untrack(d->tracked - now);
        d->tracked = now;
    }
    return 0;
}

static fts_idx* fts_idx_this(JSContext* ctx, JSValueConst this_val)
{
    return dyn_res_native(ctx, this_val, fts_idx_class_id);
}

static JSValue fts_idx_rejected(JSContext* ctx)
{
    JSValue funcs[2], p, e, r;
    if (JS_HasUncatchableException(ctx))
        return JS_EXCEPTION;
    e = JS_GetException(ctx);
    p = JS_NewPromiseCapability(ctx, funcs);
    if (!JS_IsException(p)) {
        r = JS_Call(ctx, funcs[1], JS_UNDEFINED, 1, (JSValueConst*)&e);
        if (JS_IsException(r)) {
            JS_FreeValue(ctx, p);
            p = JS_EXCEPTION;
        }
        JS_FreeValue(ctx, r);
        JS_FreeValue(ctx, funcs[0]);
        JS_FreeValue(ctx, funcs[1]);
    }
    JS_FreeValue(ctx, e);
    return p;
}

static JSValue fts_idx_throw(JSContext* ctx, int rc, const char* who)
{
    if (rc == FTSK_E_NOMEM)
        return JS_ThrowOutOfMemory(ctx);
    if (rc == FTSK_E_INTERRUPT)
        return JS_EXCEPTION;
    if (rc == FTSK_E_LIMIT)
        return JS_ThrowRangeError(ctx, "Index.%s: limit exceeded", who);
    if (rc == FTSK_E_QUERY)
        return JS_ThrowSyntaxError(ctx, "Index.%s: invalid query syntax or unknown field", who);
    if (rc == FTSK_E_FORMAT)
        return JS_ThrowSyntaxError(ctx, "Index.%s: not a valid index image", who);
    if (rc == FTSK_E_UTF8)
        return JS_ThrowTypeError(ctx, "Index.%s: invalid UTF-8 or NUL byte", who);
    if (rc == FTSK_E_DUP)
        return JS_ThrowTypeError(ctx, "Index.%s: duplicate name or id", who);
    return JS_ThrowTypeError(ctx, "Index.%s: invalid argument", who);
}

static int fts_idx_known_keys(JSContext* ctx, JSValueConst opts, const char* const* keys, const char* who)
{
    JSPropertyEnum* tab;
    uint32_t n, i;
    int rc = 0;
    if (JS_IsUndefined(opts))
        return 0;
    if (!JS_IsObject(opts)) {
        JS_ThrowTypeError(ctx, "Index.%s: options must be an object", who);
        return -1;
    }
    if (JS_GetOwnPropertyNames(ctx, &tab, &n, opts, JS_GPN_STRING_MASK | JS_GPN_SYMBOL_MASK | JS_GPN_ENUM_ONLY))
        return -1;
    for (i = 0; i < n && !rc; i++) {
        JSValue av = JS_AtomToValue(ctx, tab[i].atom);
        const char* k;
        size_t klen = 0;
        const char* const* want = keys;
        if (JS_IsException(av)) {
            rc = -1;
            break;
        }
        if (JS_IsSymbol(av)) {
            JS_FreeValue(ctx, av);
            JS_ThrowTypeError(ctx, "Index.%s: unknown symbol option", who);
            rc = -1;
            break;
        }
        k = JS_ToCStringLen(ctx, &klen, av);
        JS_FreeValue(ctx, av);
        if (!k) {
            rc = -1;
            break;
        }
        for (; *want; want++) {
            size_t wl = strlen(*want);
            if (wl == klen && memcmp(*want, k, klen) == 0)
                break;
        }
        if (!*want) {
            JS_ThrowTypeError(ctx, "Index.%s: unknown option \"%.40s\"", who, k);
            rc = -1;
        }
        JS_FreeCString(ctx, k);
    }
    JS_FreePropertyEnum(ctx, tab, n);
    return rc;
}

static int fts_idx_opt_num(JSContext* ctx, JSValueConst opts, const char* name, double lo, double hi,
    int strict_lo, double* out, const char* who)
{
    JSValue v;
    double d;
    int rc = 0;
    if (JS_IsUndefined(opts))
        return 0;
    v = JS_GetPropertyStr(ctx, opts, name);
    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v))
        return 0;
    if (!JS_IsNumber(v)) {
        JS_ThrowTypeError(ctx, "Index.%s: %s must be a number", who, name);
        rc = -1;
    } else if (JS_ToFloat64(ctx, &d, v)) {
        rc = -1;
    } else if (!isfinite(d) || (strict_lo ? !(d > lo) : !(d >= lo)) || !(d <= hi)) {
        JS_ThrowRangeError(ctx, "Index.%s: %s is out of range", who, name);
        rc = -1;
    } else {
        *out = d;
    }
    JS_FreeValue(ctx, v);
    return rc;
}

static int fts_idx_opt_int(JSContext* ctx, JSValueConst opts, const char* name, uint32_t lo, uint32_t hi,
    uint32_t* out, const char* who)
{
    JSValue v;
    double d;
    int rc = 0;
    if (JS_IsUndefined(opts))
        return 0;
    v = JS_GetPropertyStr(ctx, opts, name);
    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v))
        return 0;
    if (!JS_IsNumber(v)) {
        JS_ThrowTypeError(ctx, "Index.%s: %s must be a number", who, name);
        rc = -1;
    } else if (JS_ToFloat64(ctx, &d, v)) {
        rc = -1;
    } else if (!(d >= (double)lo && d <= (double)hi) || d != floor(d)) {
        JS_ThrowRangeError(ctx, "Index.%s: %s must be an integer in %u..%u", who, name, lo, hi);
        rc = -1;
    } else {
        *out = (uint32_t)d;
    }
    JS_FreeValue(ctx, v);
    return rc;
}

static int fts_idx_is_bytes(JSContext* ctx, JSValueConst v)
{
    JSValue ab = JS_UNDEFINED;
    double off, len;
    int type = -1;
    if (JS_GetBufferKind(v) != JS_BUFFER_KIND_VIEW)
        return JS_GetBufferKind(v) == JS_BUFFER_KIND_BUFFER;
    if (JS_GetViewInfo(ctx, v, &ab, &off, &len, &type) < 0)
        return -1;
    JS_FreeValue(ctx, ab);
    return type == JS_TYPED_ARRAY_UINT8;
}

/* Copies bytes on the JS thread so a SharedArrayBuffer writer cannot mutate them during validation. */
static int fts_idx_copy_bytes(JSContext* ctx, fts_idx_job* j, JSValueConst v)
{
    size_t off = 0, len = 0, total = 0, bpe = 1;
    int ok = fts_idx_is_bytes(ctx, v);
    JSValue ab = JS_UNDEFINED;
    const uint8_t* base;
    if (ok <= 0) {
        if (!ok)
            JS_ThrowTypeError(ctx, "Index.open: bytes must be a Uint8Array or an ArrayBuffer");
        return -1;
    }
    if (JS_GetBufferKind(v) == JS_BUFFER_KIND_VIEW) {
        ab = JS_GetArrayBufferView(ctx, v, &off, &len, &bpe);
        if (JS_IsException(ab))
            return -1;
        base = JS_GetArrayBuffer(ctx, &total, ab);
        JS_FreeValue(ctx, ab);
    } else {
        base = JS_GetArrayBuffer(ctx, &total, v);
        len = total;
    }
    if (!base) {
        if (JS_HasException(ctx))
            return -1;
        total = 0;
    }
    if (off > total || len > total - off) {
        JS_ThrowRangeError(ctx, "Index.open: the view is out of bounds");
        return -1;
    }
    if (len > FTSK_MAX_IMAGE) {
        JS_ThrowRangeError(ctx, "Index.open: the image is too large");
        return -1;
    }
    if (len && dyn_nat_track(len)) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    j->open_buf = malloc(len ? len : 1u);
    if (!j->open_buf) {
        if (len)
            dyn_nat_untrack(len);
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    j->open_tracked = len;
    if (base && len)
        memcpy(j->open_buf, base + off, len);
    j->open_len = len;
    return 0;
}

static void fts_idx_job_free(fts_idx_job* j)
{
    if (!j)
        return;
    if (j->open_tracked)
        dyn_nat_untrack(j->open_tracked);
    free(j->open_buf);
    ftsk_index_free(j->opened);
    if (j->owner)
        fts_idx_unref(j->owner);
    free(j);
}

static JSValue fts_idx_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    static const char* const opt_keys[] = { "k1", "b", NULL };
    static const char* const fld_keys[] = { "weight", NULL };
    JSValueConst schema = argc > 0 ? argv[0] : JS_UNDEFINED;
    JSValueConst opts = argc > 1 ? argv[1] : JS_UNDEFINED;
    JSPropertyEnum* tab = NULL;
    uint32_t n = 0, i;
    double k1 = FTSK_DEFAULT_K1, b = FTSK_DEFAULT_B;
    ftsk_field_spec_t specs[FTSK_MAX_FIELDS];
    char* names[FTSK_MAX_FIELDS];
    uint32_t n_names = 0;
    fts_idx* d = NULL;
    int rc = 0;

    if (JS_IsUndefined(new_target))
        return JS_ThrowTypeError(ctx, "Index: constructor requires 'new'");
    if (!JS_IsObject(schema) || JS_IsArray(ctx, schema) > 0)
        return JS_ThrowTypeError(ctx, "Index: schema must be a plain object");
    if (fts_idx_known_keys(ctx, opts, opt_keys, "constructor")
        || fts_idx_opt_num(ctx, opts, "k1", 0.0, 100.0, 0, &k1, "constructor")
        || fts_idx_opt_num(ctx, opts, "b", 0.0, 1.0, 0, &b, "constructor"))
        return JS_EXCEPTION;
    if (JS_GetOwnPropertyNames(ctx, &tab, &n, schema, JS_GPN_STRING_MASK | JS_GPN_SYMBOL_MASK | JS_GPN_ENUM_ONLY))
        return JS_EXCEPTION;
    if (n == 0 || n > FTSK_MAX_FIELDS) {
        JS_FreePropertyEnum(ctx, tab, n);
        return JS_ThrowRangeError(ctx, "Index: schema must declare 1..%u fields", FTSK_MAX_FIELDS);
    }

    memset(names, 0, sizeof names);
    for (i = 0; i < n; i++) {
        JSValue av = JS_AtomToValue(ctx, tab[i].atom);
        JSValue fdef = JS_UNDEFINED;
        const char* ks = NULL;
        size_t klen = 0;
        double weight = 1.0;

        if (JS_IsException(av)) {
            rc = -1;
            break;
        }
        if (JS_IsSymbol(av)) {
            JS_FreeValue(ctx, av);
            JS_ThrowTypeError(ctx, "Index: schema cannot contain symbol keys");
            rc = -1;
            break;
        }
        ks = JS_ToCStringLen(ctx, &klen, av);
        JS_FreeValue(ctx, av);
        if (!ks) {
            rc = -1;
            break;
        }
        if (klen == 0 || klen > FTSK_MAX_FIELD_NAME || memchr(ks, 0, klen) || dyn_wtf8_has_surrogate(ks, klen)
            || (klen == 2u && ks[0] == 'i' && ks[1] == 'd')) {
            JS_FreeCString(ctx, ks);
            JS_ThrowTypeError(ctx, "Index: invalid field name");
            rc = -1;
            break;
        }
        names[n_names] = malloc(klen + 1u);
        if (!names[n_names]) {
            JS_FreeCString(ctx, ks);
            JS_ThrowOutOfMemory(ctx);
            rc = -1;
            break;
        }
        memcpy(names[n_names], ks, klen);
        names[n_names][klen] = '\0';
        JS_FreeCString(ctx, ks);

        fdef = JS_GetProperty(ctx, schema, tab[i].atom);
        if (JS_IsException(fdef)) {
            n_names++;
            rc = -1;
            break;
        }
        if (!JS_IsObject(fdef) || JS_IsArray(ctx, fdef) > 0) {
            JS_FreeValue(ctx, fdef);
            JS_ThrowTypeError(ctx, "Index: field definition must be an object");
            n_names++;
            rc = -1;
            break;
        }
        if (fts_idx_known_keys(ctx, fdef, fld_keys, "constructor")
            || fts_idx_opt_num(ctx, fdef, "weight", 0.0, 1e9, 1, &weight, "constructor")) {
            JS_FreeValue(ctx, fdef);
            n_names++;
            rc = -1;
            break;
        }
        JS_FreeValue(ctx, fdef);
        specs[n_names].name = names[n_names];
        specs[n_names].name_len = klen;
        specs[n_names].weight = weight;
        n_names++;
    }
    JS_FreePropertyEnum(ctx, tab, n);
    if (rc)
        goto fail;

    d = calloc(1, sizeof *d);
    if (!d) {
        JS_ThrowOutOfMemory(ctx);
        goto fail;
    }
    d->refs = 1;
    rc = ftsk_index_new(specs, n_names, k1, b, &d->idx);
    if (rc) {
        fts_idx_unref(d);
        fts_idx_throw(ctx, rc, "constructor");
        goto fail;
    }
    for (i = 0; i < n_names; i++)
        free(names[i]);
    return dyn_res_wrap(ctx, new_target, fts_idx_class_id, d, fts_idx_dispose);

fail:
    for (i = 0; i < n_names; i++)
        free(names[i]);
    return JS_EXCEPTION;
}

static JSValue fts_idx_open_entry(JSContext* ctx, void* arg)
{
    fts_idx_job* j = arg;
    JSValue res;
    j->rc = DYN_OFFLOAD_CPU_IF(j->open_len > FTS_IDX_INLINE_BYTES,
        ftsk_index_open(j->open_buf, j->open_len, &j->opened));
    if (j->open_tracked) {
        dyn_nat_untrack(j->open_tracked);
        j->open_tracked = 0;
    }
    free(j->open_buf);
    j->open_buf = NULL;

    if (j->rc) {
        res = fts_idx_throw(ctx, j->rc, "open");
    } else {
        fts_idx* d = calloc(1, sizeof *d);
        if (!d) {
            res = JS_ThrowOutOfMemory(ctx);
        } else {
            d->idx = j->opened;
            j->opened = NULL;
            d->refs = 1;
            if (fts_idx_sync_track(d)) {
                fts_idx_unref(d);
                res = JS_ThrowOutOfMemory(ctx);
            } else {
                res = dyn_res_wrap(ctx, JS_UNDEFINED, fts_idx_class_id, d, fts_idx_dispose);
            }
        }
    }
    fts_idx_job_free(j);
    return res;
}

static JSValue fts_idx_open(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    fts_idx_job* j = calloc(1, sizeof *j);
    JSValue p;
    (void)this_val;
    if (!j) {
        JS_ThrowOutOfMemory(ctx);
        return fts_idx_rejected(ctx);
    }
    if (fts_idx_copy_bytes(ctx, j, argc > 0 ? argv[0] : JS_UNDEFINED)) {
        fts_idx_job_free(j);
        return fts_idx_rejected(ctx);
    }
    p = dyn_fiber_start(ctx, fts_idx_open_entry, j);
    if (JS_IsException(p))
        fts_idx_job_free(j);
    return p;
}

static JSValue fts_idx_add(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    fts_idx* d = fts_idx_this(ctx, this_val);
    JSValueConst doc = argc > 0 ? argv[0] : JS_UNDEFINED;
    JSPropertyEnum* tab = NULL;
    uint32_t n = 0, i, nf;
    char* id_copy = NULL;
    size_t id_len = 0;
    char* texts[FTSK_MAX_FIELDS];
    size_t text_lens[FTSK_MAX_FIELDS];
    int rc = 0;

    if (!d)
        return JS_EXCEPTION;
    if (d->in_flight)
        return JS_ThrowTypeError(ctx, "Index.add: operation in progress");
    if (!JS_IsObject(doc) || JS_IsArray(ctx, doc) > 0)
        return JS_ThrowTypeError(ctx, "Index.add: doc must be a plain object");

    d->refs++;
    nf = ftsk_index_field_count(d->idx);
    memset(texts, 0, sizeof texts);
    memset(text_lens, 0, sizeof text_lens);

    if (JS_GetOwnPropertyNames(ctx, &tab, &n, doc, JS_GPN_STRING_MASK | JS_GPN_SYMBOL_MASK | JS_GPN_ENUM_ONLY)) {
        rc = -1;
        goto done;
    }
    for (i = 0; i < n; i++) {
        JSValue av = JS_AtomToValue(ctx, tab[i].atom);
        const char* ks;
        size_t klen = 0;
        uint32_t f;
        int matched = 0;
        if (JS_IsException(av)) {
            rc = -1;
            break;
        }
        if (JS_IsSymbol(av)) {
            JS_FreeValue(ctx, av);
            JS_ThrowTypeError(ctx, "Index.add: doc cannot contain symbol keys");
            rc = -1;
            break;
        }
        ks = JS_ToCStringLen(ctx, &klen, av);
        JS_FreeValue(ctx, av);
        if (!ks) {
            rc = -1;
            break;
        }
        if (klen == 2u && ks[0] == 'i' && ks[1] == 'd') {
            matched = 1;
        } else {
            for (f = 0; f < nf; f++) {
                size_t fl = 0;
                const char* fn = ftsk_index_field_name(d->idx, f, &fl);
                if (fl == klen && memcmp(fn, ks, klen) == 0) {
                    matched = 1;
                    break;
                }
            }
        }
        if (!matched) {
            JS_ThrowTypeError(ctx, "Index.add: unknown field \"%.40s\"", ks);
            JS_FreeCString(ctx, ks);
            rc = -1;
            break;
        }
        JS_FreeCString(ctx, ks);
    }
    JS_FreePropertyEnum(ctx, tab, n);
    if (rc)
        goto done;

    {
        JSValue idv = JS_GetPropertyStr(ctx, doc, "id");
        const char* s;
        if (JS_IsException(idv)) {
            rc = -1;
            goto done;
        }
        if (!JS_IsString(idv)) {
            JS_FreeValue(ctx, idv);
            JS_ThrowTypeError(ctx, "Index.add: doc.id must be a string");
            rc = -1;
            goto done;
        }
        s = JS_ToCStringLen(ctx, &id_len, idv);
        JS_FreeValue(ctx, idv);
        if (!s) {
            rc = -1;
            goto done;
        }
        if (id_len == 0 || id_len > FTSK_MAX_DOC_ID || memchr(s, 0, id_len) || dyn_wtf8_has_surrogate(s, id_len)) {
            JS_FreeCString(ctx, s);
            JS_ThrowTypeError(ctx, "Index.add: invalid doc.id");
            rc = -1;
            goto done;
        }
        id_copy = malloc(id_len + 1u);
        if (!id_copy) {
            JS_FreeCString(ctx, s);
            JS_ThrowOutOfMemory(ctx);
            rc = -1;
            goto done;
        }
        memcpy(id_copy, s, id_len);
        id_copy[id_len] = '\0';
        JS_FreeCString(ctx, s);
    }

    for (i = 0; i < nf; i++) {
        size_t fl = 0;
        const char* fn = ftsk_index_field_name(d->idx, i, &fl);
        JSValue fv = JS_GetPropertyStr(ctx, doc, fn);
        const char* s;
        size_t sl = 0;
        if (JS_IsException(fv)) {
            rc = -1;
            goto done;
        }
        if (JS_IsUndefined(fv))
            continue;
        if (!JS_IsString(fv)) {
            JS_FreeValue(ctx, fv);
            JS_ThrowTypeError(ctx, "Index.add: field value must be a string or undefined");
            rc = -1;
            goto done;
        }
        s = JS_ToCStringLen(ctx, &sl, fv);
        JS_FreeValue(ctx, fv);
        if (!s) {
            rc = -1;
            goto done;
        }
        if (dyn_wtf8_has_surrogate(s, sl)) {
            JS_FreeCString(ctx, s);
            JS_ThrowTypeError(ctx, "Index.add: field text must be a well-formed string");
            rc = -1;
            goto done;
        }
        if (sl) {
            texts[i] = malloc(sl);
            if (!texts[i]) {
                JS_FreeCString(ctx, s);
                JS_ThrowOutOfMemory(ctx);
                rc = -1;
                goto done;
            }
            memcpy(texts[i], s, sl);
            text_lens[i] = sl;
        }
        JS_FreeCString(ctx, s);
    }

    if (d->closed) {
        JS_ThrowTypeError(ctx, "Index.add: index is closed");
        rc = -1;
        goto done;
    }
    if (d->in_flight) {
        JS_ThrowTypeError(ctx, "Index.add: operation in progress");
        rc = -1;
        goto done;
    }
    {
        ftsk_doc_input_t input;
        int krc;
        input.id = id_copy;
        input.id_len = id_len;
        input.texts = (const char* const*)texts;
        input.text_lens = text_lens;
        input.n_fields = nf;
        krc = ftsk_index_add(d->idx, &input);
        if (krc) {
            fts_idx_throw(ctx, krc, "add");
            rc = -1;
        } else if (fts_idx_sync_track(d)) {
            ftsk_index_remove(d->idx, id_copy, id_len);
            fts_idx_sync_track(d);
            JS_ThrowOutOfMemory(ctx);
            rc = -1;
        }
    }

done:
    free(id_copy);
    for (i = 0; i < nf; i++)
        free(texts[i]);
    fts_idx_unref(d);
    return rc ? JS_EXCEPTION : JS_UNDEFINED;
}

static JSValue fts_idx_remove(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    fts_idx* d = fts_idx_this(ctx, this_val);
    const char* s;
    size_t sl = 0;
    int krc;

    if (!d)
        return JS_EXCEPTION;
    if (d->in_flight)
        return JS_ThrowTypeError(ctx, "Index.remove: operation in progress");
    if (argc < 1 || !JS_IsString(argv[0]))
        return JS_ThrowTypeError(ctx, "Index.remove: id must be a string");
    s = JS_ToCStringLen(ctx, &sl, argv[0]);
    if (!s)
        return JS_EXCEPTION;
    if (sl == 0 || sl > FTSK_MAX_DOC_ID || memchr(s, 0, sl) || dyn_wtf8_has_surrogate(s, sl)) {
        JS_FreeCString(ctx, s);
        return JS_ThrowTypeError(ctx, "Index.remove: invalid id");
    }
    krc = ftsk_index_remove(d->idx, s, sl);
    JS_FreeCString(ctx, s);
    if (krc)
        return fts_idx_throw(ctx, krc, "remove");
    (void)fts_idx_sync_track(d);
    return JS_UNDEFINED;
}

static JSValue fts_idx_bg_entry(JSContext* ctx, void* arg)
{
    fts_idx_job* j = arg;
    fts_idx* d = j->owner;
    int offload;
    if (j->is_merge) {
        offload = ftsk_index_memory_bytes(d->idx) > FTS_IDX_INLINE_BYTES
            || ftsk_index_doc_count(d->idx) > FTS_IDX_INLINE_DOCS;
        j->rc = DYN_OFFLOAD_CPU_IF(offload, ftsk_index_merge(d->idx));
    } else {
        offload = ftsk_index_pending_count(d->idx) > FTS_IDX_INLINE_DOCS
            || ftsk_index_memory_bytes(d->idx) > FTS_IDX_INLINE_BYTES;
        j->rc = DYN_OFFLOAD_CPU_IF(offload, ftsk_index_commit(d->idx));
    }
    d->in_flight = 0;
    if (!d->closed && !j->rc && fts_idx_sync_track(d))
        j->rc = FTSK_E_NOMEM;
    {
        int rc = j->rc;
        const char* who = j->is_merge ? "merge" : "commit";
        fts_idx_job_free(j);
        if (rc)
            return fts_idx_throw(ctx, rc, who);
        return JS_UNDEFINED;
    }
}

static JSValue fts_idx_bg_start(JSContext* ctx, JSValueConst this_val, int is_merge)
{
    fts_idx* d = fts_idx_this(ctx, this_val);
    fts_idx_job* j;
    JSValue p;

    if (!d)
        return fts_idx_rejected(ctx);
    if (d->in_flight) {
        JS_ThrowTypeError(ctx, "Index.%s: operation in progress", is_merge ? "merge" : "commit");
        return fts_idx_rejected(ctx);
    }
    j = calloc(1, sizeof *j);
    if (!j) {
        JS_ThrowOutOfMemory(ctx);
        return fts_idx_rejected(ctx);
    }
    d->in_flight = 1;
    d->refs++;
    j->owner = d;
    j->is_merge = is_merge;
    p = dyn_fiber_start(ctx, fts_idx_bg_entry, j);
    if (JS_IsException(p)) {
        d->in_flight = 0;
        fts_idx_job_free(j);
    }
    return p;
}

static JSValue fts_idx_commit(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return fts_idx_bg_start(ctx, this_val, 0);
}

static JSValue fts_idx_merge(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return fts_idx_bg_start(ctx, this_val, 1);
}

static int fts_idx_check_int(void* ud)
{
    return JS_CheckInterrupt((JSContext*)ud);
}

static JSValue fts_idx_search(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "limit", "fields", "operator", "k1", "b", "maxExpansions", NULL };
    fts_idx* d = fts_idx_this(ctx, this_val);
    JSValueConst qv = argc > 0 ? argv[0] : JS_UNDEFINED;
    JSValueConst opts = argc > 1 ? argv[1] : JS_UNDEFINED;
    uint32_t limit = 10u, max_exp = 64u, n_ff = 0, i;
    uint32_t ff[FTSK_MAX_FIELDS];
    double k1 = -1.0, b = -1.0;
    int default_and = 0;
    const char* qs = NULL;
    size_t qlen = 0;
    ftsk_search_opts_t sopts;
    ftsk_search_result_t res;
    JSValue arr = JS_EXCEPTION;
    int krc;

    if (!d)
        return JS_EXCEPTION;
    if (d->in_flight)
        return JS_ThrowTypeError(ctx, "Index.search: operation in progress");
    d->refs++;

    if (!JS_IsString(qv)) {
        JS_ThrowTypeError(ctx, "Index.search: query must be a string");
        goto done;
    }
    if (fts_idx_known_keys(ctx, opts, keys, "search")
        || fts_idx_opt_int(ctx, opts, "limit", 0, FTS_IDX_LIMIT_MAX, &limit, "search")
        || fts_idx_opt_int(ctx, opts, "maxExpansions", 1, FTSK_MAX_EXPANSIONS, &max_exp, "search")
        || fts_idx_opt_num(ctx, opts, "k1", 0.0, 100.0, 0, &k1, "search")
        || fts_idx_opt_num(ctx, opts, "b", 0.0, 1.0, 0, &b, "search"))
        goto done;

    if (!JS_IsUndefined(opts)) {
        JSValue opv = JS_GetPropertyStr(ctx, opts, "operator");
        if (JS_IsException(opv))
            goto done;
        if (!JS_IsUndefined(opv)) {
            const char* ops;
            size_t opl = 0;
            if (!JS_IsString(opv)) {
                JS_FreeValue(ctx, opv);
                JS_ThrowTypeError(ctx, "Index.search: operator must be \"or\" or \"and\"");
                goto done;
            }
            ops = JS_ToCStringLen(ctx, &opl, opv);
            JS_FreeValue(ctx, opv);
            if (!ops)
                goto done;
            if (opl == 2u && memcmp(ops, "or", 2u) == 0) {
                default_and = 0;
            } else if (opl == 3u && memcmp(ops, "and", 3u) == 0) {
                default_and = 1;
            } else {
                JS_FreeCString(ctx, ops);
                JS_ThrowRangeError(ctx, "Index.search: operator must be \"or\" or \"and\"");
                goto done;
            }
            JS_FreeCString(ctx, ops);
        }

        {
            JSValue flv = JS_GetPropertyStr(ctx, opts, "fields");
            if (JS_IsException(flv))
                goto done;
            if (!JS_IsUndefined(flv)) {
                int64_t flen = 0;
                int is_arr = JS_IsArray(ctx, flv);
                if (is_arr <= 0) {
                    JS_FreeValue(ctx, flv);
                    if (!is_arr)
                        JS_ThrowTypeError(ctx, "Index.search: fields must be an array of field names");
                    goto done;
                }
                if (dyn_js_len(ctx, flv, &flen)) {
                    JS_FreeValue(ctx, flv);
                    goto done;
                }
                if (flen <= 0 || flen > FTSK_MAX_FIELDS) {
                    JS_FreeValue(ctx, flv);
                    JS_ThrowRangeError(ctx, "Index.search: fields must have 1..%u entries", FTSK_MAX_FIELDS);
                    goto done;
                }
                for (i = 0; i < (uint32_t)flen; i++) {
                    JSValue item = JS_GetPropertyUint32(ctx, flv, i);
                    const char* s;
                    size_t sl = 0;
                    uint32_t f, nf = ftsk_index_field_count(d->idx);
                    int found = 0;
                    if (JS_IsException(item)) {
                        JS_FreeValue(ctx, flv);
                        goto done;
                    }
                    if (!JS_IsString(item)) {
                        JS_FreeValue(ctx, item);
                        JS_FreeValue(ctx, flv);
                        JS_ThrowTypeError(ctx, "Index.search: field name must be a string");
                        goto done;
                    }
                    s = JS_ToCStringLen(ctx, &sl, item);
                    JS_FreeValue(ctx, item);
                    if (!s) {
                        JS_FreeValue(ctx, flv);
                        goto done;
                    }
                    for (f = 0; f < nf; f++) {
                        size_t nl = 0;
                        const char* nm = ftsk_index_field_name(d->idx, f, &nl);
                        if (nl == sl && memcmp(nm, s, sl) == 0) {
                            ff[n_ff++] = f;
                            found = 1;
                            break;
                        }
                    }
                    if (!found) {
                        JS_ThrowTypeError(ctx, "Index.search: unknown field \"%.40s\"", s);
                        JS_FreeCString(ctx, s);
                        JS_FreeValue(ctx, flv);
                        goto done;
                    }
                    JS_FreeCString(ctx, s);
                }
                JS_FreeValue(ctx, flv);
            }
        }
    }

    qs = JS_ToCStringLen(ctx, &qlen, qv);
    if (!qs)
        goto done;
    if (dyn_wtf8_has_surrogate(qs, qlen) || memchr(qs, 0, qlen)) {
        JS_FreeCString(ctx, qs);
        JS_ThrowTypeError(ctx, "Index.search: query must be a well-formed string without NUL");
        goto done;
    }

    if (d->closed) {
        JS_FreeCString(ctx, qs);
        JS_ThrowTypeError(ctx, "Index.search: index is closed");
        goto done;
    }
    if (d->in_flight) {
        JS_FreeCString(ctx, qs);
        JS_ThrowTypeError(ctx, "Index.search: operation in progress");
        goto done;
    }

    memset(&sopts, 0, sizeof sopts);
    sopts.limit = limit;
    sopts.field_mask_idx = n_ff ? ff : NULL;
    sopts.n_field_filter = n_ff;
    sopts.default_and = default_and;
    sopts.k1 = k1;
    sopts.b = b;
    sopts.max_expansions = max_exp;
    sopts.check_interrupt = fts_idx_check_int;
    sopts.interrupt_ud = ctx;

    memset(&res, 0, sizeof res);
    krc = ftsk_index_search(d->idx, qs, qlen, &sopts, &res);
    JS_FreeCString(ctx, qs);
    if (krc) {
        fts_idx_throw(ctx, krc, "search");
        goto done;
    }

    arr = JS_NewArray(ctx);
    if (!JS_IsException(arr)) {
        for (i = 0; i < res.n_hits; i++) {
            JSValue obj = JS_NewObject(ctx);
            JSValue idv, scv;
            if (JS_IsException(obj)) {
                JS_FreeValue(ctx, arr);
                arr = JS_EXCEPTION;
                break;
            }
            idv = JS_NewStringLen(ctx, res.hits[i].id, res.hits[i].id_len);
            if (JS_IsException(idv)) {
                JS_FreeValue(ctx, obj);
                JS_FreeValue(ctx, arr);
                arr = JS_EXCEPTION;
                break;
            }
            if (JS_DefinePropertyValueStr(ctx, obj, "id", idv, JS_PROP_C_W_E) < 0) {
                JS_FreeValue(ctx, obj);
                JS_FreeValue(ctx, arr);
                arr = JS_EXCEPTION;
                break;
            }
            scv = JS_NewFloat64(ctx, res.hits[i].score);
            if (JS_DefinePropertyValueStr(ctx, obj, "score", scv, JS_PROP_C_W_E) < 0) {
                JS_FreeValue(ctx, obj);
                JS_FreeValue(ctx, arr);
                arr = JS_EXCEPTION;
                break;
            }
            if (JS_DefinePropertyValueUint32(ctx, arr, i, obj, JS_PROP_C_W_E) < 0) {
                JS_FreeValue(ctx, arr);
                arr = JS_EXCEPTION;
                break;
            }
        }
    }
    ftsk_search_result_free(&res);

done:
    fts_idx_unref(d);
    return arr;
}

static JSValue fts_idx_serialize(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    fts_idx* d = fts_idx_this(ctx, this_val);
    uint8_t* img = NULL;
    size_t len = 0;
    int krc;
    JSValue out;
    (void)argc;
    (void)argv;
    if (!d)
        return JS_EXCEPTION;
    if (d->in_flight)
        return JS_ThrowTypeError(ctx, "Index.serialize: operation in progress");
    krc = ftsk_index_serialize(d->idx, &img, &len);
    if (krc)
        return fts_idx_throw(ctx, krc, "serialize");
    out = dyn_nat_u8_copy(ctx, img, len);
    free(img);
    return out;
}

static JSValue fts_idx_doc_count(JSContext* ctx, JSValueConst this_val)
{
    fts_idx* d = fts_idx_this(ctx, this_val);
    return d ? JS_NewInt64(ctx, (int64_t)ftsk_index_doc_count(d->idx)) : JS_EXCEPTION;
}

static JSValue fts_idx_seg_count(JSContext* ctx, JSValueConst this_val)
{
    fts_idx* d = fts_idx_this(ctx, this_val);
    return d ? JS_NewInt64(ctx, (int64_t)ftsk_index_segment_count(d->idx)) : JS_EXCEPTION;
}

static JSValue fts_idx_pending_count(JSContext* ctx, JSValueConst this_val)
{
    fts_idx* d = fts_idx_this(ctx, this_val);
    return d ? JS_NewInt64(ctx, (int64_t)ftsk_index_pending_count(d->idx)) : JS_EXCEPTION;
}

static JSValue fts_idx_fields(JSContext* ctx, JSValueConst this_val)
{
    fts_idx* d = fts_idx_this(ctx, this_val);
    JSValue arr;
    uint32_t i, nf;
    if (!d)
        return JS_EXCEPTION;
    arr = JS_NewArray(ctx);
    if (JS_IsException(arr))
        return arr;
    nf = ftsk_index_field_count(d->idx);
    for (i = 0; i < nf; i++) {
        size_t fl = 0;
        const char* fn = ftsk_index_field_name(d->idx, i, &fl);
        JSValue s = JS_NewStringLen(ctx, fn, fl);
        if (JS_IsException(s) || JS_DefinePropertyValueUint32(ctx, arr, i, s, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
    }
    return arr;
}

static const JSCFunctionListEntry fts_idx_proto[] = {
    JS_CFUNC_DEF("add", 1, fts_idx_add),
    JS_CFUNC_DEF("remove", 1, fts_idx_remove),
    JS_CFUNC_DEF("commit", 0, fts_idx_commit),
    JS_CFUNC_DEF("merge", 0, fts_idx_merge),
    JS_CFUNC_DEF("search", 2, fts_idx_search),
    JS_CFUNC_DEF("serialize", 0, fts_idx_serialize),
    JS_CGETSET_DEF("docCount", fts_idx_doc_count, NULL),
    JS_CGETSET_DEF("segmentCount", fts_idx_seg_count, NULL),
    JS_CGETSET_DEF("pendingCount", fts_idx_pending_count, NULL),
    JS_CGETSET_DEF("fields", fts_idx_fields, NULL),
};

static const JSCFunctionListEntry fts_idx_static[] = {
    JS_CFUNC_DEF("open", 1, fts_idx_open),
};

int fts_register_index(JSContext* ctx, JSModuleDef* m)
{
    return dyn_register_class_static(ctx, m, &fts_idx_class_id, &fts_idx_class,
        fts_idx_proto, countof(fts_idx_proto), fts_idx_static, countof(fts_idx_static),
        fts_idx_ctor, "Index");
}

#endif
