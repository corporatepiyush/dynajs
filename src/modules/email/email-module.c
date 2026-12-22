#include "dyna-nat.h"
#include "dyna-arg.h"
#include "dyna-class.h"
#include "email-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_EMAIL)

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#ifndef countof
#define countof(x) (sizeof(x) / sizeof((x)[0]))
#endif

static JSClassID email_error_class_id;

static const char* const email_codes[] = { "EMAIL_SYNTAX", "EMAIL_LIMIT", "EMAIL_ENCODING", "EMAIL_HEADER", "EMAIL_ANOMALY" };

// Defines a string property; a failed string allocation is an error, never a stored exception tag.
static int def_cstr(JSContext* ctx, JSValueConst o, const char* key, const char* s, int flags)
{
    JSValue v = JS_NewString(ctx, s);
    if (JS_IsException(v))
        return -1;
    return JS_DefinePropertyValueStr(ctx, o, key, v, flags) < 0 ? -1 : 0;
}

static JSValue email_throw_code(JSContext* ctx, const char* code, const char* msg, size_t offset, int has_offset)
{
    JSValue err = JS_NewError(ctx), proto;
    if (JS_IsException(err))
        return err;
    proto = JS_GetClassProto(ctx, email_error_class_id);
    if (JS_IsException(proto) || !JS_IsObject(proto) || JS_SetPrototype(ctx, err, proto) < 0
        || def_cstr(ctx, err, "message", msg, JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE) < 0
        || def_cstr(ctx, err, "code", code, JS_PROP_C_W_E) < 0
        || (has_offset && JS_DefinePropertyValueStr(ctx, err, "offset", JS_NewFloat64(ctx, (double)offset), JS_PROP_C_W_E) < 0)) {
        JS_FreeValue(ctx, proto);
        JS_FreeValue(ctx, err);
        return JS_EXCEPTION;
    }
    JS_FreeValue(ctx, proto);
    return JS_Throw(ctx, err);
}

static JSValue email_throw(JSContext* ctx, const EmailErr* e)
{
    static const char* const map[] = { NULL, "EMAIL_SYNTAX", "EMAIL_LIMIT", "EMAIL_ENCODING", "EMAIL_HEADER", "EMAIL_ANOMALY", NULL };
    if (e->rc == ER_NOMEM || !map[e->rc])
        return JS_ThrowOutOfMemory(ctx);
    return email_throw_code(ctx, map[e->rc], e->msg, e->offset, e->rc == ER_SYNTAX || e->rc == ER_LIMIT || e->rc == ER_HEADER);
}

static JSValue email_error_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    const char* code = NULL;
    const char* msg = NULL;
    JSValue err, proto;
    size_t i;
    if (argc < 1 || dyn_arg_str(ctx, argv[0], "EmailError", "code", &code, NULL))
        return argc < 1 ? JS_ThrowTypeError(ctx, "EmailError: code must be a string") : JS_EXCEPTION;
    for (i = 0; i < countof(email_codes) && strcmp(code, email_codes[i]) != 0; i++) { }
    if (i == countof(email_codes)) {
        JS_FreeCString(ctx, code);
        return JS_ThrowRangeError(ctx, "EmailError: unknown code");
    }
    if (argc > 1 && !JS_IsUndefined(argv[1]) && dyn_arg_str(ctx, argv[1], "EmailError", "message", &msg, NULL)) {
        JS_FreeCString(ctx, code);
        return JS_EXCEPTION;
    }
    err = JS_NewError(ctx);
    proto = JS_IsObject(new_target) ? JS_GetPropertyStr(ctx, new_target, "prototype") : JS_UNDEFINED;
    if (JS_IsException(err) || JS_IsException(proto) || (JS_IsObject(proto) && JS_SetPrototype(ctx, err, proto) < 0)
        || def_cstr(ctx, err, "message", msg ? msg : "", JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE) < 0
        || def_cstr(ctx, err, "code", code, JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, err);
        err = JS_EXCEPTION;
    }
    JS_FreeValue(ctx, proto);
    JS_FreeCString(ctx, code);
    if (msg)
        JS_FreeCString(ctx, msg);
    return err;
}

// ---- argument helpers ----

typedef struct {
    const uint8_t* p;
    size_t n;
    uint8_t* owned;
    const char* cstr;
    JSBufferLock lock;
} EmailIn;

static int email_is_sab(JSContext* ctx, JSValueConst v)
{
    int kind = JS_GetBufferKind(v);
    if (kind == JS_BUFFER_KIND_BUFFER)
        return JS_IsSharedArrayBuffer(v);
    if (kind == JS_BUFFER_KIND_VIEW) {
        JSValue b = JS_GetArrayBufferView(ctx, v, NULL, NULL, NULL);
        int s = !JS_IsException(b) && JS_IsSharedArrayBuffer(b);
        JS_FreeValue(ctx, b);
        return s;
    }
    return 0;
}

static void email_in_free(JSContext* ctx, EmailIn* in)
{
    JS_UnlockArrayBuffer(ctx, &in->lock);
    free(in->owned);
    if (in->cstr)
        JS_FreeCString(ctx, in->cstr);
    memset(in, 0, sizeof *in);
    in->lock.buf = JS_UNDEFINED;
}

// Borrows bytes directly (read-locks ArrayBuffers when offloading); copies only SABs or offloaded strings.
static int email_in_view(JSContext* ctx, JSValueConst v, const char* fn, const char* what, int need_copy, EmailIn* out)
{
    memset(out, 0, sizeof *out);
    out->lock.buf = JS_UNDEFINED;
    if (JS_IsString(v)) {
        size_t len;
        const char* s = JS_ToCStringLen(ctx, &len, v);
        if (!s)
            return -1;
        if (!need_copy) {
            out->p = (const uint8_t*)s;
            out->n = len;
            out->cstr = s;
            return 0;
        }
        out->owned = malloc(len ? len : 1);
        if (out->owned && len)
            memcpy(out->owned, s, len);
        JS_FreeCString(ctx, s);
        if (!out->owned) {
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        out->p = out->owned;
        out->n = len;
        return 0;
    }
    {
        size_t len = 0;
        const uint8_t* p = dyn_arg_raw(ctx, v, fn, what, &len);
        if (!p) {
            if (!JS_HasException(ctx))
                JS_ThrowTypeError(ctx, "%s: %s must be a string or a byte source", fn, what);
            return -1;
        }
        if (!email_is_sab(ctx, v)) {
            if (need_copy && JS_LockArrayBuffer(ctx, v, 0, &out->lock) < 0)
                return -1;
            out->p = p;
            out->n = len;
            return 0;
        }
        out->owned = malloc(len ? len : 1);
        if (!out->owned) {
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        if (len)
            memcpy(out->owned, p, len);
        out->p = out->owned;
        out->n = len;
        return 0;
    }
}

// Takes ownership of an EBuf's malloc'd buffer into a Uint8Array without copying its bytes.
static JSValue email_u8_take(JSContext* ctx, EBuf* b)
{
    uint8_t* p = b->p;
    size_t n = b->n, cap = b->cap;
    JSValue ab, u8;
    JSValueConst args[3];
    b->p = NULL;
    b->n = b->cap = 0;
    if (!p || n == 0) {
        free(p);
        return dyn_nat_u8_copy(ctx, (const uint8_t*)"", 0);
    }
    if (cap > n + (n >> 2) + 4096) {
        uint8_t* shrunk = realloc(p, n);
        if (shrunk)
            p = shrunk;
    }
    ab = dyn_nat_ab_take(ctx, p, n);
    if (JS_IsException(ab))
        return ab;
    args[0] = ab;
    args[1] = JS_UNDEFINED;
    args[2] = JS_UNDEFINED;
    u8 = JS_NewTypedArray(ctx, 3, args, JS_TYPED_ARRAY_UINT8);
    JS_FreeValue(ctx, ab);
    return u8;
}

// Input bytes from a string (UTF-8) or any byte source, copied into a caller-owned malloc buffer.
static int email_in(JSContext* ctx, JSValueConst v, const char* fn, const char* what, uint8_t** out, size_t* n)
{
    EmailIn in;
    uint8_t* cp;
    if (email_in_view(ctx, v, fn, what, 0, &in))
        return -1;
    if (in.owned) {
        *out = in.owned;
        *n = in.n;
        return 0;
    }
    cp = malloc(in.n ? in.n : 1);
    if (!cp) {
        email_in_free(ctx, &in);
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    if (in.n)
        memcpy(cp, in.p, in.n);
    *out = cp;
    *n = in.n;
    email_in_free(ctx, &in);
    return 0;
}

static int eo_num(JSContext* ctx, JSValueConst opts, const char* key, double lo, double hi, double def, double* out)
{
    JSValue v = JS_GetPropertyStr(ctx, opts, key);
    double d;
    *out = def;
    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v))
        return 0;
    if (!JS_IsNumber(v) || JS_ToFloat64(ctx, &d, v)) {
        JS_FreeValue(ctx, v);
        if (!JS_HasException(ctx))
            JS_ThrowTypeError(ctx, "dyna:email: %s must be a number", key);
        return -1;
    }
    JS_FreeValue(ctx, v);
    if (!(d >= lo && d <= hi) || d != floor(d)) {
        JS_ThrowRangeError(ctx, "dyna:email: %s must be an integer between %.0f and %.0f", key, lo, hi);
        return -1;
    }
    *out = d;
    return 0;
}

static int eo_bool(JSContext* ctx, JSValueConst opts, const char* key, int def, int* out)
{
    JSValue v = JS_GetPropertyStr(ctx, opts, key);
    *out = def;
    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v))
        return 0;
    if (!JS_IsBool(v)) {
        JS_FreeValue(ctx, v);
        JS_ThrowTypeError(ctx, "dyna:email: %s must be a boolean", key);
        return -1;
    }
    *out = JS_ToBool(ctx, v);
    JS_FreeValue(ctx, v);
    return 0;
}

static int opts_obj(JSContext* ctx, JSValueConst v, const char* const* keys, int nkeys, const char* fn)
{
    if (!JS_IsObject(v) || dyn_opts_strict(ctx, v, keys, nkeys)) {
        if (!JS_HasException(ctx))
            JS_ThrowTypeError(ctx, "%s: options must be an object", fn);
        return -1;
    }
    return 0;
}

static JSValue u8s(JSContext* ctx, const uint8_t* p, size_t n)
{
    return dyn_utf8_lossy_string(ctx, p ? p : (const uint8_t*)"", n);
}

static int set_prop(JSContext* ctx, JSValueConst o, const char* k, JSValue v)
{
    if (JS_IsException(v))
        return -1;
    return JS_DefinePropertyValueStr(ctx, o, k, v, JS_PROP_C_W_E) < 0 ? -1 : 0;
}

// ---- parse options ----

static int parse_opts(JSContext* ctx, JSValueConst opts, EParseOpts* o)
{
    static const char* const keys[] = { "decodeBodies", "strict", "dyna" };
    static const char* const meta[] = { "maxMessageBytes", "maxDecodedBytes", "maxDepth", "maxParts", "maxHeaders", "maxEncodedWords" };
    double d;
    o->decode_bodies = 1;
    o->strict = 0;
    o->max_message = (size_t)64 << 20;
    o->max_decoded = (size_t)128 << 20;
    o->max_depth = 16;
    o->max_parts = 1024;
    o->max_headers = 1024;
    o->max_words = 4096;
    if (JS_IsUndefined(opts))
        return 0;
    if (opts_obj(ctx, opts, keys, countof(keys), "dyna:email") || eo_bool(ctx, opts, "decodeBodies", 1, &o->decode_bodies)
        || eo_bool(ctx, opts, "strict", 0, &o->strict))
        return -1;
    {
        JSValue m = JS_GetPropertyStr(ctx, opts, "dyna");
        int bad = 0;
        if (JS_IsException(m))
            return -1;
        if (!JS_IsUndefined(m)) {
            bad = opts_obj(ctx, m, meta, countof(meta), "dyna:email") || eo_num(ctx, m, "maxMessageBytes", 1024, 1073741824.0, (double)o->max_message, &d);
            if (!bad) {
                o->max_message = (size_t)d;
                bad = eo_num(ctx, m, "maxDecodedBytes", 1024, 1073741824.0, (double)o->max_decoded, &d);
                o->max_decoded = (size_t)d;
            }
            if (!bad) {
                bad = eo_num(ctx, m, "maxDepth", 1, 64, (double)o->max_depth, &d);
                o->max_depth = (size_t)d;
            }
            if (!bad) {
                bad = eo_num(ctx, m, "maxParts", 1, 65536, (double)o->max_parts, &d);
                o->max_parts = (size_t)d;
            }
            if (!bad) {
                bad = eo_num(ctx, m, "maxHeaders", 1, 65536, (double)o->max_headers, &d);
                o->max_headers = (size_t)d;
            }
            if (!bad) {
                bad = eo_num(ctx, m, "maxEncodedWords", 1, 65536, (double)o->max_words, &d);
                o->max_words = (size_t)d;
            }
        }
        JS_FreeValue(ctx, m);
        if (bad)
            return -1;
    }
    return 0;
}

// ---- building JS values from a parse ----

// Stores o at arr[i]; when the build already failed (bad) it frees o instead, so no half-built object leaks.
static int arr_push(JSContext* ctx, JSValueConst arr, uint32_t i, JSValue o, int bad)
{
    if (bad) {
        JS_FreeValue(ctx, o);
        return -1;
    }
    return JS_SetPropertyUint32(ctx, arr, i, o) < 0 ? -1 : 0;
}

static JSValue hdr_array(JSContext* ctx, const EHdr* h, size_t n)
{
    JSValue arr = JS_NewArray(ctx);
    size_t i;
    for (i = 0; !JS_IsException(arr) && i < n; i++) {
        JSValue o = JS_NewObject(ctx);
        if (arr_push(ctx, arr, (uint32_t)i, o,
                JS_IsException(o) || set_prop(ctx, o, "name", u8s(ctx, h[i].name, h[i].name_len)) || set_prop(ctx, o, "value", u8s(ctx, h[i].value, h[i].value_len)))) {
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
    }
    return arr;
}

static JSValue kv_object(JSContext* ctx, const EKV* kv, size_t n)
{
    JSValue o = JS_NewObjectProto(ctx, JS_NULL);
    size_t i;
    if (JS_IsException(o))
        return o;
    for (i = 0; i < n; i++) {
        char kbuf[128];
        char* k = kv[i].klen < sizeof kbuf ? kbuf : malloc(kv[i].klen + 1);
        int bad;
        if (!k) {
            JS_FreeValue(ctx, o);
            return JS_ThrowOutOfMemory(ctx);
        }
        memcpy(k, kv[i].k, kv[i].klen);
        k[kv[i].klen] = 0;
        bad = set_prop(ctx, o, k, u8s(ctx, kv[i].v, kv[i].vlen));
        if (k != kbuf)
            free(k);
        if (bad) {
            JS_FreeValue(ctx, o);
            return JS_EXCEPTION;
        }
    }
    return o;
}

static JSValue addr_obj(JSContext* ctx, const EAddr* a)
{
    JSValue o = JS_NewObject(ctx);
    if (JS_IsException(o))
        return o;
    if ((a->has_name && set_prop(ctx, o, "name", u8s(ctx, a->name, a->name_len))) || set_prop(ctx, o, "address", u8s(ctx, a->addr, a->addr_len))
        || set_prop(ctx, o, "local", u8s(ctx, a->addr, a->local_len))
        || set_prop(ctx, o, "domain", u8s(ctx, a->addr + a->local_len + 1, a->addr_len - a->local_len - 1))
        || set_prop(ctx, o, "nameLooksLikeAddress", JS_NewBool(ctx, a->has_name && name_looks_like_address(a->name, a->name_len)))) {
        JS_FreeValue(ctx, o);
        return JS_EXCEPTION;
    }
    return o;
}

static JSValue addr_array(JSContext* ctx, const EAddrList* l)
{
    JSValue arr = JS_NewArray(ctx);
    size_t i;
    for (i = 0; !JS_IsException(arr) && i < l->n; i++) {
        JSValue o = addr_obj(ctx, &l->v[i]);
        if (JS_IsException(o) || JS_SetPropertyUint32(ctx, arr, (uint32_t)i, o) < 0) {
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
    }
    return arr;
}

static JSValue part_obj(JSContext* ctx, const EPart* p)
{
    JSValue o = JS_NewObject(ctx), kids;
    const char* disp = p->disp == 1 ? "inline" : p->disp == 2 ? "attachment" : NULL;
    size_t i;
    if (JS_IsException(o))
        return o;
    kids = JS_NewArray(ctx);
    for (i = 0; !JS_IsException(kids) && i < p->nkids; i++) {
        JSValue k = part_obj(ctx, p->kids[i]);
        if (JS_IsException(k) || JS_SetPropertyUint32(ctx, kids, (uint32_t)i, k) < 0) {
            JS_FreeValue(ctx, kids);
            kids = JS_EXCEPTION;
        }
    }
    if (JS_IsException(kids)) {
        JS_FreeValue(ctx, o);
        return JS_EXCEPTION;
    }
    if (set_prop(ctx, o, "children", kids) || set_prop(ctx, o, "partPath", JS_NewString(ctx, p->path)) || set_prop(ctx, o, "contentType", JS_NewString(ctx, p->ctype))
        || set_prop(ctx, o, "params", kv_object(ctx, p->params, p->nparams)) || set_prop(ctx, o, "disposition", disp ? JS_NewString(ctx, disp) : JS_NULL)
        || set_prop(ctx, o, "dispositionParams", kv_object(ctx, p->dparams, p->ndparams))
        || set_prop(ctx, o, "rawFilename", p->raw_fn ? u8s(ctx, p->raw_fn, p->raw_fn_len) : JS_NULL)
        || set_prop(ctx, o, "safeFilename", p->safe_fn ? u8s(ctx, p->safe_fn, p->safe_fn_len) : JS_NULL)
        || set_prop(ctx, o, "contentId", p->cid ? u8s(ctx, p->cid, p->cid_len) : JS_NULL) || set_prop(ctx, o, "encoding", JS_NewString(ctx, p->encoding))
        || set_prop(ctx, o, "headers", hdr_array(ctx, p->hdrs, p->nhdrs)) || set_prop(ctx, o, "body", dyn_nat_u8_copy(ctx, p->body ? p->body : (const uint8_t*)"", p->blen))
        || set_prop(ctx, o, "text", p->text ? u8s(ctx, p->text, p->text_len) : JS_NULL)) {
        JS_FreeValue(ctx, o);
        return JS_EXCEPTION;
    }
    return o;
}

static JSValue anom_array(JSContext* ctx, const EAnom* a, size_t n)
{
    JSValue arr = JS_NewArray(ctx);
    size_t i;
    for (i = 0; !JS_IsException(arr) && i < n; i++) {
        JSValue o = JS_NewObject(ctx);
        if (arr_push(ctx, arr, (uint32_t)i, o,
                JS_IsException(o) || set_prop(ctx, o, "code", JS_NewString(ctx, anom_code_name(a[i].code)))
                    || (a[i].header[0] && set_prop(ctx, o, "header", JS_NewString(ctx, a[i].header)))
                    || (a[i].part[0] && set_prop(ctx, o, "partPath", JS_NewString(ctx, a[i].part))) || set_prop(ctx, o, "message", JS_NewString(ctx, a[i].msg)))) {
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
    }
    return arr;
}

// Message ids ("<...>" tokens) found in a header value.
static JSValue id_array(JSContext* ctx, const uint8_t* v, size_t n)
{
    JSValue arr = JS_NewArray(ctx);
    size_t i = 0, k = 0;
    while (!JS_IsException(arr) && i < n && k < 1000) {
        if (v[i] == '<') {
            size_t j = i + 1;
            while (j < n && v[j] != '>' && v[j] != '<')
                j++;
            if (j < n && v[j] == '>') {
                if (JS_SetPropertyUint32(ctx, arr, (uint32_t)k++, u8s(ctx, v + i, j - i + 1)) < 0) {
                    JS_FreeValue(ctx, arr);
                    return JS_EXCEPTION;
                }
                i = j + 1;
                continue;
            }
        }
        i++;
    }
    return arr;
}

// An address header as a JS array; a malformed item is skipped (an anomaly) or, in strict mode, an error.
static int hdr_addrs(JSContext* ctx, const EPart* root, const char* lname, size_t* words, int* flags, const EParseOpts* o, EParse* P, JSValue* out, EmailErr* err)
{
    EAddrList all = { 0 };
    size_t i, nlen = strlen(lname);
    for (i = 0; i < root->nhdrs; i++) {
        EAddrList l;
        int bad = 0;
        EmailErr le = { ER_OK, 0, "" };
        size_t k;
        if (root->hdrs[i].name_len != nlen || memcmp(root->hdrs[i].lname, lname, nlen) != 0)
            continue;
        if (parse_address_list(root->hdrs[i].value, root->hdrs[i].value_len, words, flags, &l, &bad, &le)) {
            ee_set(err, ER_NOMEM, 0, "out of memory");
            eal_free(&all);
            return -1;
        }
        if (bad && o->strict) {
            *err = le;
            eal_free(&l);
            eal_free(&all);
            return -1;
        }
        if (bad && P->nanoms < 256) {
            if (ec_grow((void**)&P->anoms, P->nanoms, sizeof *P->anoms) == 0) {
                EAnom* na = P->anoms;
                memset(&na[P->nanoms], 0, sizeof *na);
                na[P->nanoms].code = AN_MALFORMED_HEADER;
                snprintf(na[P->nanoms].header, sizeof na[P->nanoms].header, "%s", lname);
                snprintf(na[P->nanoms].msg, sizeof na[P->nanoms].msg, "an address in this header could not be parsed");
                P->nanoms++;
            }
        }
        for (k = 0; k < l.n; k++) {
            if (all.n == all.cap) {
                size_t nc = all.cap ? all.cap * 2 : 8;
                EAddr* nv = realloc(all.v, nc * sizeof *nv);
                if (!nv) {
                    eal_free(&l);
                    eal_free(&all);
                    ee_set(err, ER_NOMEM, 0, "out of memory");
                    return -1;
                }
                all.v = nv;
                all.cap = nc;
            }
            all.v[all.n++] = l.v[k];
        }
        free(l.v);
    }
    *out = addr_array(ctx, &all);
    eal_free(&all);
    return JS_IsException(*out) ? -2 : 0;
}

static const EHdr* first_hdr(const EPart* p, const char* lname)
{
    return part_header(p, lname);
}

static JSValue js_parse(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    EParseOpts o;
    EParse P;
    EmailErr err = { ER_OK, 0, "" };
    EmailIn raw = { 0 };
    size_t words;
    JSValue res = JS_EXCEPTION;
    const EPart* root;
    const EHdr* h;
    int flags = 0, i, rc, live;
    (void)this_val;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "parse: raw is required");
    if (parse_opts(ctx, argc > 1 ? argv[1] : JS_UNDEFINED, &o))
        return JS_EXCEPTION;
    live = dyn_fiber_can_offload();
    if (email_in_view(ctx, argv[0], "parse", "raw", live, &raw))
        return JS_EXCEPTION;
    rc = DYN_OFFLOAD_CPU_IF(live, email_parse(raw.p, raw.n, &o, &P, &err));
    email_in_free(ctx, &raw);
    if (rc)
        return email_throw(ctx, &err);
    words = P.words_left;
    root = P.root;
    res = JS_NewObject(ctx);
    if (JS_IsException(res))
        goto done;
    {
        double ms = 0;
        const char *names[] = { "from", "sender", "replyTo", "to", "cc" }, *ln[] = { "from", "sender", "reply-to", "to", "cc" };
        JSValue lists[5];
        for (i = 0; i < 5; i++) {
            lists[i] = JS_UNDEFINED;
            rc = hdr_addrs(ctx, root, ln[i], &words, &flags, &o, &P, &lists[i], &err);
            if (rc == -1) {
                JS_FreeValue(ctx, res);
                res = email_throw(ctx, &err);
                goto done_lists;
            }
            if (rc == -2) {
                JS_FreeValue(ctx, res);
                res = JS_EXCEPTION;
                goto done_lists;
            }
        }
        if (set_prop(ctx, res, "headers", hdr_array(ctx, root->hdrs, root->nhdrs)))
            goto fail_lists;
        {
            JSValue map = JS_NewObjectProto(ctx, JS_NULL);
            size_t k, j;
            if (JS_IsException(map))
                goto fail_lists;
            for (k = 0; k < root->nhdrs; k++) {
                char kbuf[128];
                char* key = root->hdrs[k].name_len < sizeof kbuf ? kbuf : malloc(root->hdrs[k].name_len + 1);
                JSValue arr;
                if (!key) {
                    JS_FreeValue(ctx, map);
                    JS_ThrowOutOfMemory(ctx);
                    goto fail_lists;
                }
                memcpy(key, root->hdrs[k].lname, root->hdrs[k].name_len);
                key[root->hdrs[k].name_len] = 0;
                arr = JS_GetPropertyStr(ctx, map, key);
                if (JS_IsUndefined(arr)) {
                    arr = JS_NewArray(ctx);
                    if (JS_IsException(arr) || JS_SetPropertyStr(ctx, map, key, JS_DupValue(ctx, arr)) < 0) {
                        if (key != kbuf)
                            free(key);
                        JS_FreeValue(ctx, arr);
                        JS_FreeValue(ctx, map);
                        goto fail_lists;
                    }
                }
                if (key != kbuf)
                    free(key);
                if (JS_IsException(arr)) {
                    JS_FreeValue(ctx, map);
                    goto fail_lists;
                }
                {
                    JSValue lenv = JS_GetPropertyStr(ctx, arr, "length");
                    uint32_t len = 0;
                    int lrc = JS_IsException(lenv) ? -1 : JS_ToUint32(ctx, &len, lenv);
                    JS_FreeValue(ctx, lenv);
                    if (lrc) {
                        JS_FreeValue(ctx, arr);
                        JS_FreeValue(ctx, map);
                        goto fail_lists;
                    }
                    j = len;
                }
                if (JS_SetPropertyUint32(ctx, arr, (uint32_t)j, u8s(ctx, root->hdrs[k].value, root->hdrs[k].value_len)) < 0) {
                    JS_FreeValue(ctx, arr);
                    JS_FreeValue(ctx, map);
                    goto fail_lists;
                }
                JS_FreeValue(ctx, arr);
            }
            if (set_prop(ctx, res, "headerMap", map))
                goto fail_lists;
        }
        if (set_prop(ctx, res, "headerEndOffset", JS_NewFloat64(ctx, (double)P.header_end)))
            goto fail_lists;
        {
            const EHdr* mid = first_hdr(root, "message-id");
            JSValue v = JS_NULL;
            if (mid) {
                size_t a = 0, b = mid->value_len, lt = (size_t)-1, gt = (size_t)-1, k;
                for (k = 0; k < mid->value_len; k++) {
                    if (mid->value[k] == '<' && lt == (size_t)-1)
                        lt = k;
                    if (mid->value[k] == '>' && lt != (size_t)-1 && gt == (size_t)-1)
                        gt = k;
                }
                if (lt != (size_t)-1 && gt != (size_t)-1) {
                    a = lt;
                    b = gt + 1;
                }
                v = u8s(ctx, mid->value + a, b - a);
            }
            if (set_prop(ctx, res, "messageId", v))
                goto fail_lists;
        }
        h = first_hdr(root, "date");
        if (set_prop(ctx, res, "date", h && parse_date(h->value, h->value_len, &ms) == 0 ? JS_NewFloat64(ctx, ms) : JS_NULL))
            goto fail_lists;
        {
            EBuf sub;
            eb_init(&sub, 1 << 24);
            h = first_hdr(root, "subject");
            if (h && decode_words(h->value, h->value_len, &sub, &words, &flags)) {
                eb_free(&sub);
                email_throw(ctx, &(EmailErr){ ER_LIMIT, 0, "the subject is too large" });
                goto fail_lists;
            }
            if (set_prop(ctx, res, "subject", u8s(ctx, sub.p, sub.n))) {
                eb_free(&sub);
                goto fail_lists;
            }
            eb_free(&sub);
        }
        for (i = 0; i < 5; i++) {
            if (i == 1) {
                JSValue first = JS_UNDEFINED, len = JS_GetPropertyStr(ctx, lists[1], "length");
                int32_t ln32 = 0;
                int lrc = JS_IsException(len) ? -1 : JS_ToInt32(ctx, &ln32, len);
                JS_FreeValue(ctx, len);
                if (lrc)
                    goto fail_lists;
                first = ln32 > 0 ? JS_GetPropertyUint32(ctx, lists[1], 0) : JS_NULL;
                JS_FreeValue(ctx, lists[1]);
                lists[1] = first;
            }
            if (set_prop(ctx, res, names[i], lists[i])) {
                lists[i] = JS_UNDEFINED;
                goto fail_lists;
            }
            lists[i] = JS_UNDEFINED;
        }
        h = first_hdr(root, "in-reply-to");
        if (set_prop(ctx, res, "inReplyTo", h ? id_array(ctx, h->value, h->value_len) : JS_NewArray(ctx)))
            goto fail_lists;
        h = first_hdr(root, "references");
        if (set_prop(ctx, res, "references", h ? id_array(ctx, h->value, h->value_len) : JS_NewArray(ctx)))
            goto fail_lists;
        {
            const EPart* tp = P.text_part;
            const EPart* hp = P.html_part;
            size_t k;
            JSValue atts;
            if (set_prop(ctx, res, "text", tp && tp->text ? u8s(ctx, tp->text, tp->text_len) : JS_NULL)
                || set_prop(ctx, res, "html", hp && hp->text ? u8s(ctx, hp->text, hp->text_len) : JS_NULL))
                goto fail_lists;
            atts = JS_NewArray(ctx);
            for (k = 0; !JS_IsException(atts) && k < P.nattach; k++) {
                const EPart* a = P.attachments[k];
                JSValue ao = JS_NewObject(ctx);
                if (arr_push(ctx, atts, (uint32_t)k, ao,
                    JS_IsException(ao) || set_prop(ctx, ao, "partPath", JS_NewString(ctx, a->path)) || set_prop(ctx, ao, "rawFilename", a->raw_fn ? u8s(ctx, a->raw_fn, a->raw_fn_len) : JS_NULL)
                    || set_prop(ctx, ao, "safeFilename", a->safe_fn ? u8s(ctx, a->safe_fn, a->safe_fn_len) : JS_NULL)
                    || set_prop(ctx, ao, "contentType", JS_NewString(ctx, a->ctype))
                    || set_prop(ctx, ao, "disposition", JS_NewString(ctx, a->disp == 1 ? "inline" : "attachment"))
                    || set_prop(ctx, ao, "contentId", a->cid ? u8s(ctx, a->cid, a->cid_len) : JS_NULL) || set_prop(ctx, ao, "size", JS_NewFloat64(ctx, (double)a->blen))
                    || set_prop(ctx, ao, "content", dyn_nat_u8_copy(ctx, a->body ? a->body : (const uint8_t*)"", a->blen)))) {
                    JS_FreeValue(ctx, atts);
                    atts = JS_EXCEPTION;
                }
            }
            if (set_prop(ctx, res, "attachments", atts) || set_prop(ctx, res, "root", part_obj(ctx, root)))
                goto fail_lists;
        }
        if (flags & EC_ANOM_CHARSET) {
            if (P.nanoms < 256 && ec_grow((void**)&P.anoms, P.nanoms, sizeof *P.anoms) == 0) {
                EAnom* na = P.anoms;
                memset(&na[P.nanoms], 0, sizeof *na);
                na[P.nanoms].code = AN_UNKNOWN_CHARSET;
                snprintf(na[P.nanoms].msg, sizeof na[P.nanoms].msg, "an unknown charset in an encoded word");
                P.nanoms++;
            }
        }
        if (o.strict && P.nanoms) {
            JS_FreeValue(ctx, res);
            res = email_throw_code(ctx, "EMAIL_ANOMALY", P.anoms[0].msg, 0, 0);
            goto done_lists;
        }
        if (set_prop(ctx, res, "anomalies", anom_array(ctx, P.anoms, P.nanoms)))
            goto fail_lists;
        goto done_lists;
    fail_lists:
        JS_FreeValue(ctx, res);
        res = JS_EXCEPTION;
    done_lists:
        for (i = 0; i < 5; i++)
            JS_FreeValue(ctx, lists[i]);
    }
done:
    email_parse_free(&P);
    return res;
}

static JSValue js_parse_headers(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "maxHeaderBytes", "maxHeaders", "strict" };
    double mb = 1048576, mh = 1024;
    int strict = 0, live, rc;
    EmailIn raw = { 0 };
    size_t nh = 0, na = 0;
    EHdr* hdrs = NULL;
    EAnom* an = NULL;
    void* arena = NULL;
    EmailErr err = { ER_OK, 0, "" };
    JSValue res;
    (void)this_val;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "parseHeaders: raw is required");
    if (argc > 1 && !JS_IsUndefined(argv[1])) {
        if (opts_obj(ctx, argv[1], keys, countof(keys), "parseHeaders") || eo_num(ctx, argv[1], "maxHeaderBytes", 64, 1073741824.0, mb, &mb)
            || eo_num(ctx, argv[1], "maxHeaders", 1, 65536, mh, &mh) || eo_bool(ctx, argv[1], "strict", 0, &strict))
            return JS_EXCEPTION;
    }
    live = dyn_fiber_can_offload();
    if (email_in_view(ctx, argv[0], "parseHeaders", "raw", live, &raw))
        return JS_EXCEPTION;
    rc = DYN_OFFLOAD_CPU_IF(live, email_parse_headers_only(raw.p, raw.n, (size_t)mb, (size_t)mh, strict, &hdrs, &nh, &arena, &an, &na, &err));
    email_in_free(ctx, &raw);
    if (rc)
        return email_throw(ctx, &err);
    res = hdr_array(ctx, hdrs, nh);
    free(an);
    email_arena_free(arena);
    return res;
}

// ---- addresses ----

static JSValue js_parse_address_list(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    uint8_t* raw = NULL;
    size_t n = 0, words = 4096;
    EAddrList l;
    int bad = 0, flags = 0;
    EmailErr err = { ER_OK, 0, "" };
    JSValue res;
    (void)this_val;
    if (argc < 1 || !JS_IsString(argv[0]))
        return JS_ThrowTypeError(ctx, "parseAddressList: header must be a string");
    if (email_in(ctx, argv[0], "parseAddressList", "header", &raw, &n))
        return JS_EXCEPTION;
    if (parse_address_list(raw, n, &words, &flags, &l, &bad, &err)) {
        free(raw);
        return JS_ThrowOutOfMemory(ctx);
    }
    free(raw);
    if (bad) {
        eal_free(&l);
        return email_throw(ctx, &err);
    }
    res = addr_array(ctx, &l);
    eal_free(&l);
    return res;
}

static void free_addr(EAddr* a)
{
    free(a->name);
    free(a->addr);
    memset(a, 0, sizeof *a);
}

// An EmailAddress object or a string ("Name <a@b>") as an EAddr; the caller frees it.
static int addr_from_js(JSContext* ctx, JSValueConst v, EAddr* a, const char* what)
{
    memset(a, 0, sizeof *a);
    if (JS_IsString(v)) {
        size_t n, words = 4096;
        const char* s = JS_ToCStringLen(ctx, &n, v);
        EAddrList l;
        int bad = 0, flags = 0;
        EmailErr err = { ER_OK, 0, "" };
        if (!s)
            return -1;
        if (memchr(s, '\r', n) || memchr(s, '\n', n) || memchr(s, 0, n)) {
            JS_FreeCString(ctx, s);
            JS_ThrowTypeError(ctx, "%s: an address must not contain CR, LF or NUL", what);
            return -1;
        }
        if (parse_address_list((const uint8_t*)s, n, &words, &flags, &l, &bad, &err) || bad || l.n != 1) {
            JS_FreeCString(ctx, s);
            if (!bad && l.n == 0 && err.rc == ER_OK)
                JS_ThrowTypeError(ctx, "%s: expected one address", what);
            else if (bad)
                JS_ThrowTypeError(ctx, "%s: %s", what, err.msg);
            else
                JS_ThrowTypeError(ctx, "%s: expected exactly one address", what);
            eal_free(&l);
            return -1;
        }
        JS_FreeCString(ctx, s);
        *a = l.v[0];
        free(l.v);
        return 0;
    }
    if (JS_IsObject(v)) {
        JSValue nm = JS_GetPropertyStr(ctx, v, "name"), ad = JS_GetPropertyStr(ctx, v, "address");
        const char *ns = NULL, *as = NULL;
        size_t nl = 0, al = 0;
        EBuf norm;
        EmailErr err = { ER_OK, 0, "" };
        int rc = -1;
        eb_init(&norm, 400);
        if (JS_IsException(nm) || JS_IsException(ad))
            goto o_out;
        if (!JS_IsString(ad) || (!JS_IsUndefined(nm) && !JS_IsNull(nm) && !JS_IsString(nm))) {
            JS_ThrowTypeError(ctx, "%s: an address needs a string address and an optional string name", what);
            goto o_out;
        }
        as = JS_ToCStringLen(ctx, &al, ad);
        if (!as)
            goto o_out;
        if (JS_IsString(nm)) {
            ns = JS_ToCStringLen(ctx, &nl, nm);
            if (!ns)
                goto o_out;
        }
        if (normalize_addr_spec((const uint8_t*)as, al, &norm, &err)) {
            JS_ThrowTypeError(ctx, "%s: %s", what, err.msg);
            goto o_out;
        }
        a->addr = eb_take(&norm, &a->addr_len);
        {
            size_t q = a->addr_len;
            while (q > 0 && a->addr[q - 1] != '@')
                q--;
            a->local_len = q ? q - 1 : 0;
        }
        if (ns && nl) {
            a->name = malloc(nl + 1);
            if (!a->name) {
                JS_ThrowOutOfMemory(ctx);
                goto o_out;
            }
            memcpy(a->name, ns, nl);
            a->name[nl] = 0;
            a->name_len = nl;
            a->has_name = 1;
        }
        rc = 0;
    o_out:
        if (as)
            JS_FreeCString(ctx, as);
        if (ns)
            JS_FreeCString(ctx, ns);
        JS_FreeValue(ctx, nm);
        JS_FreeValue(ctx, ad);
        eb_free(&norm);
        if (rc)
            free_addr(a);
        return rc;
    }
    JS_ThrowTypeError(ctx, "%s: an address must be a string or an EmailAddress", what);
    return -1;
}

static int addrlist_push(EAddrList* l, EAddr* a)
{
    if (l->n == l->cap) {
        size_t nc = l->cap ? l->cap * 2 : 4;
        EAddr* nv = realloc(l->v, nc * sizeof *nv);
        if (!nv)
            return -1;
        l->v = nv;
        l->cap = nc;
    }
    l->v[l->n++] = *a;
    return 0;
}

// One address or an array of them (absent = none).
static int addrs_from_js(JSContext* ctx, JSValueConst v, EAddrList* l, const char* what)
{
    memset(l, 0, sizeof *l);
    if (JS_IsUndefined(v) || JS_IsNull(v))
        return 0;
    if (JS_IsArray(ctx, v)) {
        JSValue* fvals = NULL;
        uint32_t flen = 0, n = 0, i;
        if (JS_GetFastArray(ctx, v, &fvals, &flen)) {
            n = flen;
        } else {
            JSValue lenv = JS_GetPropertyStr(ctx, v, "length");
            if (JS_IsException(lenv) || JS_ToUint32(ctx, &n, lenv)) {
                JS_FreeValue(ctx, lenv);
                return -1;
            }
            JS_FreeValue(ctx, lenv);
        }
        if (n > 1000) {
            JS_ThrowRangeError(ctx, "%s: at most 1000 addresses", what);
            return -1;
        }
        for (i = 0; i < n; i++) {
            JSValue* cur_f = NULL;
            uint32_t cur_n = 0;
            EAddr a;
            int rc;
            if (fvals && JS_GetFastArray(ctx, v, &cur_f, &cur_n) && i < cur_n && JS_IsString(cur_f[i])) {
                rc = addr_from_js(ctx, cur_f[i], &a, what);
            } else {
                JSValue e = JS_GetPropertyUint32(ctx, v, i);
                if (JS_IsException(e)) {
                    eal_free(l);
                    return -1;
                }
                rc = addr_from_js(ctx, e, &a, what);
                JS_FreeValue(ctx, e);
            }
            if (rc || addrlist_push(l, &a)) {
                if (!rc) {
                    free_addr(&a);
                    JS_ThrowOutOfMemory(ctx);
                }
                eal_free(l);
                return -1;
            }
        }
        return 0;
    }
    {
        EAddr a;
        if (addr_from_js(ctx, v, &a, what))
            return -1;
        if (addrlist_push(l, &a)) {
            free_addr(&a);
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
    }
    return 0;
}

static JSValue js_format_address(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "utf8" };
    EAddr a;
    EBuf out;
    EmailErr err = { ER_OK, 0, "" };
    int utf8 = 0;
    JSValue res;
    (void)this_val;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "formatAddress: addr is required");
    if (argc > 1 && !JS_IsUndefined(argv[1]) && (opts_obj(ctx, argv[1], keys, 1, "formatAddress") || eo_bool(ctx, argv[1], "utf8", 0, &utf8)))
        return JS_EXCEPTION;
    if (addr_from_js(ctx, argv[0], &a, "formatAddress"))
        return JS_EXCEPTION;
    eb_init(&out, 1 << 20);
    if (format_mailbox(&a, utf8, &out, &err)) {
        free_addr(&a);
        eb_free(&out);
        return err.rc == ER_OK ? JS_ThrowOutOfMemory(ctx) : email_throw(ctx, &err);
    }
    res = u8s(ctx, out.p, out.n);
    free_addr(&a);
    eb_free(&out);
    return res;
}

static JSValue js_format_address_list(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "utf8" };
    EAddrList l;
    EBuf out;
    EmailErr err = { ER_OK, 0, "" };
    int utf8 = 0;
    size_t i;
    JSValue res;
    (void)this_val;
    if (argc < 1 || !JS_IsArray(ctx, argv[0]))
        return JS_ThrowTypeError(ctx, "formatAddressList: addrs must be an array");
    if (argc > 1 && !JS_IsUndefined(argv[1]) && (opts_obj(ctx, argv[1], keys, 1, "formatAddressList") || eo_bool(ctx, argv[1], "utf8", 0, &utf8)))
        return JS_EXCEPTION;
    if (addrs_from_js(ctx, argv[0], &l, "formatAddressList"))
        return JS_EXCEPTION;
    eb_init(&out, 1 << 24);
    for (i = 0; i < l.n; i++) {
        if ((i && eb_puts(&out, ", ")) || format_mailbox(&l.v[i], utf8, &out, &err)) {
            eal_free(&l);
            eb_free(&out);
            return err.rc == ER_OK ? JS_ThrowOutOfMemory(ctx) : email_throw(ctx, &err);
        }
    }
    res = u8s(ctx, out.p, out.n);
    eal_free(&l);
    eb_free(&out);
    return res;
}

// ---- encoded words and quoted-printable ----

static JSValue js_decode_word(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    uint8_t* raw = NULL;
    size_t n = 0, words = 4096;
    int flags = 0;
    EBuf out;
    JSValue res;
    (void)this_val;
    if (argc < 1 || !JS_IsString(argv[0]))
        return JS_ThrowTypeError(ctx, "decodeWord: header must be a string");
    if (email_in(ctx, argv[0], "decodeWord", "header", &raw, &n))
        return JS_EXCEPTION;
    eb_init(&out, 1 << 24);
    if (decode_words(raw, n, &out, &words, &flags)) {
        free(raw);
        eb_free(&out);
        return email_throw_code(ctx, "EMAIL_LIMIT", "the decoded text is too large", 0, 0);
    }
    res = u8s(ctx, out.p, out.n);
    free(raw);
    eb_free(&out);
    return res;
}

static JSValue js_encode_word(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "encoding" };
    uint8_t* raw = NULL;
    size_t n = 0;
    int use_b = -1;
    EBuf out;
    JSValue res;
    (void)this_val;
    if (argc < 1 || !JS_IsString(argv[0]))
        return JS_ThrowTypeError(ctx, "encodeWord: text must be a string");
    if (argc > 1 && !JS_IsUndefined(argv[1])) {
        JSValue e;
        const char* s;
        if (opts_obj(ctx, argv[1], keys, 1, "encodeWord"))
            return JS_EXCEPTION;
        e = JS_GetPropertyStr(ctx, argv[1], "encoding");
        if (JS_IsException(e))
            return e;
        if (!JS_IsUndefined(e)) {
            s = JS_IsString(e) ? JS_ToCString(ctx, e) : NULL;
            if (!s || (strcmp(s, "Q") != 0 && strcmp(s, "B") != 0)) {
                if (s)
                    JS_FreeCString(ctx, s);
                JS_FreeValue(ctx, e);
                return JS_HasException(ctx) ? JS_EXCEPTION : JS_ThrowTypeError(ctx, "encodeWord: encoding must be \"Q\" or \"B\"");
            }
            use_b = s[0] == 'B';
            JS_FreeCString(ctx, s);
        }
        JS_FreeValue(ctx, e);
    }
    if (email_in(ctx, argv[0], "encodeWord", "text", &raw, &n))
        return JS_EXCEPTION;
    if (use_b < 0)
        use_b = words_prefer_b(raw, n);
    {
        size_t i;
        for (i = 0; i < n; i++) {
            if (raw[i] == 0 || raw[i] == '\r' || raw[i] == '\n') {
                free(raw);
                return JS_ThrowTypeError(ctx, "encodeWord: text contains a CR, LF or NUL");
            }
        }
    }
    eb_init(&out, n * 8 + 64);
    if (encode_words(raw, n, use_b, &out)) {
        free(raw);
        eb_free(&out);
        return email_throw_code(ctx, "EMAIL_LIMIT", "the encoded text is too large", 0, 0);
    }
    res = u8s(ctx, out.p, out.n);
    free(raw);
    eb_free(&out);
    return res;
}

// magic: bit 0 = decode, bit 1 = write into a caller buffer.
static JSValue js_qp(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    static const char* const enc_keys[] = { "header", "maxLineLength" };
    static const char* const dec_keys[] = { "header", "maxOutputBytes" };
    int decode = magic & 1, into = (magic & 2) != 0, header = 0, live, rc;
    double mx = decode ? 1073741824.0 : 76;
    EmailIn raw = { 0 };
    size_t oi = into ? 2 : 1;
    EBuf out;
    JSValue res;
    uint8_t* dst = NULL;
    size_t dlen = 0;
    const char* fn = decode ? (into ? "quotedPrintableDecodeInto" : "quotedPrintableDecode") : (into ? "quotedPrintableEncodeInto" : "quotedPrintableEncode");
    (void)this_val;
    if (argc < 1 || (into && argc < 2))
        return JS_ThrowTypeError(ctx, "%s: %s", fn, into ? "(data, out) are required" : "data is required");
    if (argc > (int)oi && !JS_IsUndefined(argv[oi])) {
        if (opts_obj(ctx, argv[oi], decode ? dec_keys : enc_keys, 2, fn) || eo_bool(ctx, argv[oi], "header", 0, &header)
            || eo_num(ctx, argv[oi], decode ? "maxOutputBytes" : "maxLineLength", decode ? 1 : 4, decode ? 1073741824.0 : 998, mx, &mx))
            return JS_EXCEPTION;
    }
    live = dyn_fiber_can_offload();
    if (into) {
        if (live ? dyn_arg_bytes_w_len(ctx, argv[1], fn, "out", &dlen) : dyn_arg_bytes_w(ctx, argv[1], fn, "out", &dst, &dlen))
            return JS_EXCEPTION;
    }
    if (email_in_view(ctx, argv[0], fn, "data", live, &raw))
        return JS_EXCEPTION;
    {
        size_t max_out;
        if (decode) {
            max_out = (size_t)mx;
        } else {
            size_t lim = (size_t)mx > 1 ? (size_t)mx - 1 : 1;
            size_t enc_max = raw.n > (SIZE_MAX - 64) / 3 ? SIZE_MAX - 64 : raw.n * 3;
            size_t breaks = enc_max / lim + 2;
            max_out = breaks > (SIZE_MAX - enc_max - 16) / 3 ? SIZE_MAX - 1 : enc_max + breaks * 3 + 16;
        }
        eb_init(&out, max_out);
    }
    rc = DYN_OFFLOAD_CPU_IF(live, decode ? qp_decode(raw.p, raw.n, header, &out) : qp_encode(raw.p, raw.n, header, (size_t)mx, &out));
    email_in_free(ctx, &raw);
    if (rc) {
        eb_free(&out);
        return out.bad == EB_NOMEM ? JS_ThrowOutOfMemory(ctx) : email_throw_code(ctx, "EMAIL_LIMIT", "the output is larger than maxOutputBytes", 0, 0);
    }
    if (into) {
        if (live && dyn_arg_bytes_w(ctx, argv[1], fn, "out", &dst, &dlen)) {
            eb_free(&out);
            return JS_EXCEPTION;
        }
        if (out.n > dlen) {
            eb_free(&out);
            return JS_ThrowRangeError(ctx, "%s: the output needs %zu bytes but out holds %zu", fn, out.n, dlen);
        }
        if (out.n)
            memcpy(dst, out.p, out.n);
        res = JS_NewFloat64(ctx, (double)out.n);
        eb_free(&out);
    } else
        res = email_u8_take(ctx, &out);
    return res;
}

static JSValue js_generate_message_id(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    uint8_t* d = NULL;
    size_t n = 0, i;
    EBuf out;
    JSValue res;
    (void)this_val;
    if (argc < 1 || !JS_IsString(argv[0]))
        return JS_ThrowTypeError(ctx, "generateMessageId: domain must be a string");
    if (email_in(ctx, argv[0], "generateMessageId", "domain", &d, &n))
        return JS_EXCEPTION;
    if (n == 0 || n > 255) {
        free(d);
        return JS_ThrowRangeError(ctx, "generateMessageId: domain must be 1..255 bytes");
    }
    for (i = 0; i < n; i++) {
        if (d[i] <= ' ' || d[i] == '<' || d[i] == '>' || d[i] == '@' || d[i] == 0x7f) {
            free(d);
            return JS_ThrowTypeError(ctx, "generateMessageId: domain has an invalid character");
        }
    }
    eb_init(&out, 512);
    if (email_message_id(d, n, &out)) {
        free(d);
        eb_free(&out);
        return JS_ThrowInternalError(ctx, "generateMessageId: no random bytes");
    }
    res = u8s(ctx, out.p, out.n);
    free(d);
    eb_free(&out);
    return res;
}

// ---- Authentication-Results ----

static JSValue js_parse_auth_results(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    uint8_t* raw = NULL;
    size_t n = 0, i, j;
    AuthRes a;
    EmailErr err = { ER_OK, 0, "" };
    JSValue res = JS_EXCEPTION, arr;
    (void)this_val;
    if (argc < 1 || !JS_IsString(argv[0]))
        return JS_ThrowTypeError(ctx, "parseAuthResults: header must be a string");
    if (email_in(ctx, argv[0], "parseAuthResults", "header", &raw, &n))
        return JS_EXCEPTION;
    if (parse_auth_results(raw, n, &a, &err)) {
        free(raw);
        return err.rc == ER_OK || err.rc == ER_NOMEM ? JS_ThrowOutOfMemory(ctx) : email_throw(ctx, &err);
    }
    free(raw);
    res = JS_NewObject(ctx);
    arr = JS_NewArray(ctx);
    if (JS_IsException(res) || JS_IsException(arr) || set_prop(ctx, res, "authservId", JS_NewString(ctx, a.authserv)) || (a.version && set_prop(ctx, res, "version", JS_NewInt32(ctx, a.version)))) {
        JS_FreeValue(ctx, arr);
        JS_FreeValue(ctx, res);
        auth_res_free(&a);
        return JS_EXCEPTION;
    }
    for (i = 0; i < a.nres; i++) {
        JSValue e = JS_NewObject(ctx), props = JS_NewObjectProto(ctx, JS_NULL);
        AResult* r = &a.res[i];
        int bad = JS_IsException(e) || JS_IsException(props) || set_prop(ctx, e, "method", JS_NewString(ctx, r->method)) || set_prop(ctx, e, "result", JS_NewString(ctx, r->result))
            || (r->reason && set_prop(ctx, e, "reason", u8s(ctx, (const uint8_t*)r->reason, strlen(r->reason))));
        for (j = 0; !bad && j < r->nprops; j++)
            bad = set_prop(ctx, props, r->props[j].k, u8s(ctx, (const uint8_t*)r->props[j].v, strlen(r->props[j].v)));
        if (bad)
            JS_FreeValue(ctx, props);
        else {
            bad = set_prop(ctx, e, "props", props);
        }
        if (arr_push(ctx, arr, (uint32_t)i, e, bad)) {
            JS_FreeValue(ctx, arr);
            JS_FreeValue(ctx, res);
            auth_res_free(&a);
            return JS_EXCEPTION;
        }
    }
    auth_res_free(&a);
    if (set_prop(ctx, res, "results", arr)) {
        JS_FreeValue(ctx, res);
        return JS_EXCEPTION;
    }
    return res;
}

#include "email-compose-glue.inc.c"

static JSValue js_parse_stream(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);

static JSValue js_parse_async(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) { return dyn_fiber_call(ctx, js_parse, this_val, argc, argv); }
static JSValue js_parse_headers_async(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) { return dyn_fiber_call(ctx, js_parse_headers, this_val, argc, argv); }
static JSValue js_compose_async(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) { return dyn_fiber_call(ctx, js_compose, this_val, argc, argv); }
static JSValue js_compose_envelope_async(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv) { return dyn_fiber_call(ctx, js_compose_envelope, this_val, argc, argv); }
static JSValue js_qp_async(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic) { return dyn_fiber_call_magic(ctx, js_qp, this_val, argc, argv, magic); }

static const JSCFunctionListEntry email_funcs[] = {
    JS_CFUNC_DEF("parse", 1, js_parse_async),
    JS_CFUNC_DEF("parseHeaders", 1, js_parse_headers_async),
    JS_CFUNC_DEF("compose", 1, js_compose_async),
    JS_CFUNC_DEF("composeEnvelope", 1, js_compose_envelope_async),
    JS_CFUNC_DEF("replyHeaders", 1, js_reply_headers),
    JS_CFUNC_DEF("parseAuthResults", 1, js_parse_auth_results),
    JS_CFUNC_DEF("parseAddressList", 1, js_parse_address_list),
    JS_CFUNC_DEF("formatAddress", 1, js_format_address),
    JS_CFUNC_DEF("formatAddressList", 1, js_format_address_list),
    JS_CFUNC_DEF("decodeWord", 1, js_decode_word),
    JS_CFUNC_DEF("encodeWord", 1, js_encode_word),
    JS_CFUNC_MAGIC_DEF("quotedPrintableEncode", 1, js_qp_async, 0),
    JS_CFUNC_MAGIC_DEF("quotedPrintableDecode", 1, js_qp_async, 1),
    JS_CFUNC_MAGIC_DEF("quotedPrintableEncodeInto", 2, js_qp_async, 2),
    JS_CFUNC_MAGIC_DEF("quotedPrintableDecodeInto", 2, js_qp_async, 3),
    JS_CFUNC_DEF("generateMessageId", 1, js_generate_message_id),
    JS_CFUNC_DEF("parseStream", 1, js_parse_stream),
};

// parseStream(): an async iterator that reads the stream (bounded by maxMessageBytes) and yields each leaf part.

typedef struct {
    JSValue src, opts, leaves;
    uint32_t idx;
    int loaded, busy, done;
} EStream;

static JSClassID email_stream_class_id;

static void email_stream_fin(JSRuntime* rt, JSValue val)
{
    EStream* st = JS_GetOpaque(val, email_stream_class_id);
    if (!st)
        return;
    JS_FreeValueRT(rt, st->src);
    JS_FreeValueRT(rt, st->opts);
    JS_FreeValueRT(rt, st->leaves);
    free(st);
}

static void email_stream_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark_func)
{
    EStream* st = JS_GetOpaque(val, email_stream_class_id);
    if (st) {
        JS_MarkValue(rt, st->src, mark_func);
        JS_MarkValue(rt, st->opts, mark_func);
        JS_MarkValue(rt, st->leaves, mark_func);
    }
}

static const JSClassDef email_stream_def = { "EmailPartIterator", .finalizer = email_stream_fin, .gc_mark = email_stream_mark };

static JSValue promise_of(JSContext* ctx, JSValue v)
{
    JSValue fns[2], pr = JS_NewPromiseCapability(ctx, fns), r;
    if (JS_IsException(pr)) {
        JS_FreeValue(ctx, v);
        return pr;
    }
    r = JS_Call(ctx, fns[0], JS_UNDEFINED, 1, (JSValueConst*)&v);
    JS_FreeValue(ctx, v);
    JS_FreeValue(ctx, fns[0]);
    JS_FreeValue(ctx, fns[1]);
    if (JS_IsException(r)) {
        JS_FreeValue(ctx, pr);
        return JS_EXCEPTION;
    }
    JS_FreeValue(ctx, r);
    return pr;
}

// start(controller) for a part's body stream: one chunk, then close.
static JSValue part_body_start(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic, JSValue* data)
{
    JSValue enq, r, lv;
    uint32_t len = 0;
    (void)this_val;
    (void)magic;
    if (argc < 1)
        return JS_UNDEFINED;
    lv = JS_GetPropertyStr(ctx, data[0], "byteLength");
    if (JS_IsException(lv) || JS_ToUint32(ctx, &len, lv)) {
        JS_FreeValue(ctx, lv);
        return JS_EXCEPTION;
    }
    JS_FreeValue(ctx, lv);
    if (len) {
        enq = JS_GetPropertyStr(ctx, argv[0], "enqueue");
        if (JS_IsException(enq))
            return enq;
        r = JS_Call(ctx, enq, argv[0], 1, (JSValueConst*)&data[0]);
        JS_FreeValue(ctx, enq);
        if (JS_IsException(r))
            return r;
        JS_FreeValue(ctx, r);
    }
    enq = JS_GetPropertyStr(ctx, argv[0], "close");
    if (JS_IsException(enq))
        return enq;
    r = JS_Call(ctx, enq, argv[0], 0, NULL);
    JS_FreeValue(ctx, enq);
    if (JS_IsException(r))
        return r;
    JS_FreeValue(ctx, r);
    return JS_UNDEFINED;
}

// magic 0: bytes() -> Uint8Array, 1: text() -> string, 2: drain() -> undefined; data = [body, text or null].
static JSValue part_reader(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic, JSValue* data)
{
    (void)this_val;
    (void)argc;
    (void)argv;
    if (magic == 0)
        return promise_of(ctx, JS_DupValue(ctx, data[0]));
    if (magic == 2)
        return promise_of(ctx, JS_UNDEFINED);
    if (JS_IsString(data[1]))
        return promise_of(ctx, JS_DupValue(ctx, data[1]));
    {
        size_t n;
        const uint8_t* p = dyn_arg_raw(ctx, data[0], "text", "body", &n);
        return p || !JS_HasException(ctx) ? promise_of(ctx, u8s(ctx, p, p ? n : 0)) : JS_EXCEPTION;
    }
}

static int copy_field(JSContext* ctx, JSValueConst from, JSValueConst to, const char* key)
{
    JSValue v = JS_GetPropertyStr(ctx, from, key);
    if (JS_IsException(v))
        return -1;
    return set_prop(ctx, to, key, v);
}

// A streaming view of one parsed leaf: its metadata, a ReadableStream of its decoded bytes, and bytes()/text()/drain().
static JSValue stream_part(JSContext* ctx, JSValueConst leaf)
{
    static const char* const copy[] = { "partPath", "contentType", "params", "disposition", "rawFilename", "safeFilename", "contentId", "encoding", "headers" };
    JSValue o = JS_NewObject(ctx), body, text, data[2], g, rs, srcobj, stream, f;
    size_t i;
    if (JS_IsException(o))
        return o;
    for (i = 0; i < countof(copy); i++) {
        if (copy_field(ctx, leaf, o, copy[i])) {
            JS_FreeValue(ctx, o);
            return JS_EXCEPTION;
        }
    }
    body = JS_GetPropertyStr(ctx, leaf, "body");
    text = JS_GetPropertyStr(ctx, leaf, "text");
    if (JS_IsException(body) || JS_IsException(text)) {
        JS_FreeValue(ctx, body);
        JS_FreeValue(ctx, text);
        JS_FreeValue(ctx, o);
        return JS_EXCEPTION;
    }
    data[0] = body;
    data[1] = text;
    g = JS_GetGlobalObject(ctx);
    rs = JS_GetPropertyStr(ctx, g, "ReadableStream");
    JS_FreeValue(ctx, g);
    if (JS_IsException(rs) || !JS_IsFunction(ctx, rs)) {
        if (!JS_IsException(rs))
            JS_ThrowTypeError(ctx, "parseStream: this runtime has no ReadableStream");
        JS_FreeValue(ctx, rs);
        goto fail;
    }
    srcobj = JS_NewObject(ctx);
    f = JS_NewCFunctionData(ctx, part_body_start, 1, 0, 1, (JSValueConst*)data);
    if (JS_IsException(srcobj) || JS_IsException(f)) {
        JS_FreeValue(ctx, srcobj);
        JS_FreeValue(ctx, f);
        JS_FreeValue(ctx, rs);
        goto fail;
    }
    if (set_prop(ctx, srcobj, "start", f)) {
        JS_FreeValue(ctx, srcobj);
        JS_FreeValue(ctx, rs);
        goto fail;
    }
    stream = JS_CallConstructor(ctx, rs, 1, (JSValueConst*)&srcobj);
    JS_FreeValue(ctx, srcobj);
    JS_FreeValue(ctx, rs);
    if (set_prop(ctx, o, "body", stream))
        goto fail;
    if (set_prop(ctx, o, "bytes", JS_NewCFunctionData(ctx, part_reader, 0, 0, 2, (JSValueConst*)data))
        || set_prop(ctx, o, "text", JS_NewCFunctionData(ctx, part_reader, 0, 1, 2, (JSValueConst*)data))
        || set_prop(ctx, o, "drain", JS_NewCFunctionData(ctx, part_reader, 0, 2, 2, (JSValueConst*)data)))
        goto fail;
    JS_FreeValue(ctx, body);
    JS_FreeValue(ctx, text);
    return o;
fail:
    JS_FreeValue(ctx, body);
    JS_FreeValue(ctx, text);
    JS_FreeValue(ctx, o);
    return JS_EXCEPTION;
}

static int collect_leaves(JSContext* ctx, JSValueConst part, JSValueConst out, uint32_t* n)
{
    JSValue kids = JS_GetPropertyStr(ctx, part, "children");
    JSValue* fvals = NULL;
    uint32_t len = 0, i;
    int rc = 0;
    if (JS_IsException(kids))
        return -1;
    if (!JS_GetFastArray(ctx, kids, &fvals, &len)) {
        JSValue lv = JS_GetPropertyStr(ctx, kids, "length");
        if (JS_IsException(lv) || JS_ToUint32(ctx, &len, lv)) {
            JS_FreeValue(ctx, lv);
            JS_FreeValue(ctx, kids);
            return -1;
        }
        JS_FreeValue(ctx, lv);
    }
    if (len == 0) {
        rc = JS_SetPropertyUint32(ctx, out, (*n)++, JS_DupValue(ctx, part)) < 0 ? -1 : 0;
    } else {
        for (i = 0; !rc && i < len; i++) {
            JSValue* cur_f = NULL;
            uint32_t cur_n = 0;
            if (fvals && JS_GetFastArray(ctx, kids, &cur_f, &cur_n) && i < cur_n) {
                rc = collect_leaves(ctx, cur_f[i], out, n);
            } else {
                JSValue k = JS_GetPropertyUint32(ctx, kids, i);
                rc = JS_IsException(k) ? -1 : collect_leaves(ctx, k, out, n);
                JS_FreeValue(ctx, k);
            }
        }
    }
    JS_FreeValue(ctx, kids);
    return rc;
}

// Reads the whole stream into one buffer, up to `cap` bytes.
static JSValue read_stream(JSContext* ctx, JSValueConst src, size_t cap)
{
    JSValue gr = JS_GetPropertyStr(ctx, src, "getReader"), reader, out = JS_EXCEPTION;
    EBuf all;
    if (JS_IsException(gr))
        return gr;
    if (!JS_IsFunction(ctx, gr)) {
        JS_FreeValue(ctx, gr);
        return JS_ThrowTypeError(ctx, "parseStream: src must be a ReadableStream");
    }
    reader = JS_Call(ctx, gr, src, 0, NULL);
    JS_FreeValue(ctx, gr);
    if (JS_IsException(reader))
        return reader;
    eb_init(&all, cap);
    for (;;) {
        JSValue rd = JS_GetPropertyStr(ctx, reader, "read"), pr, res, done, value;
        const uint8_t* p;
        size_t n;
        int is_done;
        if (JS_IsException(rd))
            goto out;
        pr = JS_Call(ctx, rd, reader, 0, NULL);
        JS_FreeValue(ctx, rd);
        if (JS_IsException(pr))
            goto out;
        res = dyn_fiber_await(ctx, pr);
        if (JS_IsException(res))
            goto out;
        done = JS_GetPropertyStr(ctx, res, "done");
        value = JS_GetPropertyStr(ctx, res, "value");
        JS_FreeValue(ctx, res);
        if (JS_IsException(done) || JS_IsException(value)) {
            JS_FreeValue(ctx, done);
            JS_FreeValue(ctx, value);
            goto out;
        }
        is_done = JS_ToBool(ctx, done);
        JS_FreeValue(ctx, done);
        if (is_done) {
            JS_FreeValue(ctx, value);
            break;
        }
        p = dyn_arg_raw(ctx, value, "parseStream", "chunk", &n);
        if (!p || !JS_IsObject(value)) {
            if (!JS_HasException(ctx))
                JS_ThrowTypeError(ctx, "parseStream: chunks must be Uint8Array");
            JS_FreeValue(ctx, value);
            goto out;
        }
        if (eb_put(&all, p, n)) {
            JS_FreeValue(ctx, value);
            if (all.bad == EB_LIMIT)
                email_throw_code(ctx, "EMAIL_LIMIT", "the message is larger than maxMessageBytes", 0, 0);
            else
                JS_ThrowOutOfMemory(ctx);
            goto out;
        }
        JS_FreeValue(ctx, value);
    }
    out = dyn_nat_u8_copy(ctx, all.p ? all.p : (const uint8_t*)"", all.n);
out:
    {
        // The failure waits aside: releasing the reader calls into JS, which would replace a pending exception.
        JSValue exc = JS_UNDEFINED, rl;
        int failed = JS_IsException(out), keep = 0;
        if (failed && JS_HasUncatchableException(ctx)) {
            JS_FreeValue(ctx, reader);
            eb_free(&all);
            return out;
        }
        if (failed) {
            exc = JS_GetException(ctx);
            keep = 1;
        }
        rl = JS_GetPropertyStr(ctx, reader, "releaseLock");
        if (!JS_IsException(rl) && JS_IsFunction(ctx, rl)) {
            JSValue r = JS_Call(ctx, rl, reader, 0, NULL);
            if (JS_IsException(r)) {
                if (!failed) {
                    JS_FreeValue(ctx, out);
                    out = r;
                } else if (!JS_HasUncatchableException(ctx))
                    dyn_exc_drop(ctx);
            } else
                JS_FreeValue(ctx, r);
        } else if (JS_IsException(rl) && !failed) {
            JS_FreeValue(ctx, out);
            out = JS_EXCEPTION;
        } else if (JS_IsException(rl) && !JS_HasUncatchableException(ctx))
            dyn_exc_drop(ctx);
        JS_FreeValue(ctx, rl);
        if (keep && JS_HasUncatchableException(ctx))
            JS_FreeValue(ctx, exc);
        else if (keep)
            JS_Throw(ctx, exc);
    }
    JS_FreeValue(ctx, reader);
    eb_free(&all);
    return out;
}

// The iterator's parse options: the caller's strict and dyna caps, with bodies always decoded.
static JSValue stream_parse_opts(JSContext* ctx, JSValueConst opts)
{
    JSValue o = JS_NewObject(ctx), v;
    size_t i;
    static const char* const keep[] = { "strict", "dyna" };
    if (JS_IsException(o))
        return o;
    if (!JS_IsUndefined(opts)) {
        for (i = 0; i < countof(keep); i++) {
            v = JS_GetPropertyStr(ctx, opts, keep[i]);
            if (JS_IsException(v)) {
                JS_FreeValue(ctx, o);
                return JS_EXCEPTION;
            }
            if (JS_IsUndefined(v))
                continue;
            if (JS_SetPropertyStr(ctx, o, keep[i], v) < 0) {
                JS_FreeValue(ctx, o);
                return JS_EXCEPTION;
            }
        }
    }
    if (JS_SetPropertyStr(ctx, o, "decodeBodies", JS_TRUE) < 0) {
        JS_FreeValue(ctx, o);
        return JS_EXCEPTION;
    }
    return o;
}

typedef struct {
    JSValue self;
} StreamJob;

static JSValue email_stream_entry(JSContext* ctx, void* arg)
{
    StreamJob* j = arg;
    EStream* st = JS_GetOpaque(j->self, email_stream_class_id);
    JSValue res = JS_EXCEPTION, o = JS_UNDEFINED;
    JS_SwapStackFrame(JS_GetRuntime(ctx), NULL);
    if (!st->loaded) {
        EParseOpts po;
        JSValue raw, popts, msg, root, args[2];
        uint32_t n = 0;
        if (parse_opts(ctx, st->opts, &po))
            goto fail;
        raw = read_stream(ctx, st->src, po.max_message);
        if (JS_IsException(raw))
            goto fail;
        popts = stream_parse_opts(ctx, st->opts);
        if (JS_IsException(popts)) {
            JS_FreeValue(ctx, raw);
            goto fail;
        }
        args[0] = raw;
        args[1] = popts;
        msg = js_parse(ctx, JS_UNDEFINED, 2, (JSValueConst*)args);
        JS_FreeValue(ctx, raw);
        JS_FreeValue(ctx, popts);
        if (JS_IsException(msg))
            goto fail;
        root = JS_GetPropertyStr(ctx, msg, "root");
        JS_FreeValue(ctx, msg);
        if (JS_IsException(root))
            goto fail;
        st->leaves = JS_NewArray(ctx);
        if (JS_IsException(st->leaves) || collect_leaves(ctx, root, st->leaves, &n)) {
            JS_FreeValue(ctx, root);
            goto fail;
        }
        JS_FreeValue(ctx, root);
        st->loaded = 1;
    }
    o = JS_NewObject(ctx);
    if (JS_IsException(o))
        goto fail;
    {
        JSValue leaf = st->done ? JS_UNDEFINED : JS_GetPropertyUint32(ctx, st->leaves, st->idx), part = JS_UNDEFINED;
        int finished = st->done || JS_IsUndefined(leaf);
        if (JS_IsException(leaf))
            goto fail;
        if (!finished) {
            part = stream_part(ctx, leaf);
            JS_FreeValue(ctx, leaf);
            if (JS_IsException(part))
                goto fail;
            st->idx++;
        } else {
            JS_FreeValue(ctx, leaf);
            st->done = 1;
        }
        if (set_prop(ctx, o, "value", part) || set_prop(ctx, o, "done", JS_NewBool(ctx, finished)))
            goto fail;
    }
    res = o;
    o = JS_UNDEFINED;
    st->busy = 0;
    goto out;
fail:
    st->done = 1;
    st->busy = 0;
out:
    JS_FreeValue(ctx, o);
    JS_FreeValue(ctx, j->self);
    free(j);
    return res;
}

static JSValue email_stream_next(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    EStream* st = JS_GetOpaque2(ctx, this_val, email_stream_class_id);
    StreamJob* j;
    JSValue p, o;
    (void)argc;
    (void)argv;
    if (!st)
        return JS_EXCEPTION;
    if (st->busy)
        return JS_ThrowTypeError(ctx, "parseStream: a next() is already pending");
    if (st->done) {
        o = JS_NewObject(ctx);
        if (JS_IsException(o) || set_prop(ctx, o, "value", JS_UNDEFINED) || set_prop(ctx, o, "done", JS_TRUE)) {
            JS_FreeValue(ctx, o);
            return JS_EXCEPTION;
        }
        return promise_of(ctx, o);
    }
    j = malloc(sizeof *j);
    if (!j)
        return JS_ThrowOutOfMemory(ctx);
    j->self = JS_DupValue(ctx, this_val);
    st->busy = 1;
    p = dyn_fiber_start(ctx, email_stream_entry, j);
    if (JS_IsException(p)) {
        st->busy = 0;
        JS_FreeValue(ctx, j->self);
        free(j);
    }
    return p;
}

static JSValue email_stream_return(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    EStream* st = JS_GetOpaque2(ctx, this_val, email_stream_class_id);
    JSValue o;
    (void)argc;
    (void)argv;
    if (!st)
        return JS_EXCEPTION;
    st->done = 1;
    JS_FreeValue(ctx, st->leaves);
    st->leaves = JS_UNDEFINED;
    o = JS_NewObject(ctx);
    if (JS_IsException(o) || set_prop(ctx, o, "value", JS_UNDEFINED) || set_prop(ctx, o, "done", JS_TRUE)) {
        JS_FreeValue(ctx, o);
        return JS_EXCEPTION;
    }
    return promise_of(ctx, o);
}

static JSValue email_stream_self(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return JS_DupValue(ctx, this_val);
}

static JSValue js_parse_stream(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    JSValue proto, o;
    EStream* st;
    (void)this_val;
    if (argc < 1 || !JS_IsObject(argv[0]))
        return JS_ThrowTypeError(ctx, "parseStream: src must be a ReadableStream");
    st = calloc(1, sizeof *st);
    if (!st)
        return JS_ThrowOutOfMemory(ctx);
    proto = JS_GetClassProto(ctx, email_stream_class_id);
    o = JS_IsException(proto) ? proto : JS_NewObjectProtoClass(ctx, proto, email_stream_class_id);
    JS_FreeValue(ctx, proto);
    if (JS_IsException(o)) {
        free(st);
        return o;
    }
    st->src = JS_DupValue(ctx, argv[0]);
    st->opts = argc > 1 ? JS_DupValue(ctx, argv[1]) : JS_UNDEFINED;
    st->leaves = JS_UNDEFINED;
    JS_SetOpaque(o, st);
    return o;
}

static int email_stream_register(JSContext* ctx)
{
    JSValue proto, g, sym, ai, fn;
    JSAtom atom;
    int rc;
    if (dyn_class_ensure(ctx, &email_stream_class_id, &email_stream_def) < 0)
        return -1;
    proto = JS_NewObject(ctx);
    if (JS_IsException(proto))
        return -1;
    g = JS_GetGlobalObject(ctx);
    sym = JS_GetPropertyStr(ctx, g, "Symbol");
    JS_FreeValue(ctx, g);
    ai = JS_IsException(sym) ? sym : JS_GetPropertyStr(ctx, sym, "asyncIterator");
    JS_FreeValue(ctx, sym);
    if (JS_IsException(ai)) {
        JS_FreeValue(ctx, proto);
        return -1;
    }
    atom = JS_ValueToAtom(ctx, ai);
    JS_FreeValue(ctx, ai);
    fn = JS_NewCFunction(ctx, email_stream_self, "[Symbol.asyncIterator]", 0);
    rc = atom == JS_ATOM_NULL || JS_IsException(fn);
    if (rc)
        JS_FreeValue(ctx, fn);
    else
        rc = JS_DefinePropertyValue(ctx, proto, atom, fn, JS_PROP_C_W_E) < 0
            || JS_DefinePropertyValueStr(ctx, proto, "next", JS_NewCFunction(ctx, email_stream_next, "next", 0), JS_PROP_C_W_E) < 0
            || JS_DefinePropertyValueStr(ctx, proto, "return", JS_NewCFunction(ctx, email_stream_return, "return", 0), JS_PROP_C_W_E) < 0;
    if (atom != JS_ATOM_NULL)
        JS_FreeAtom(ctx, atom);
    if (rc) {
        JS_FreeValue(ctx, proto);
        return -1;
    }
    JS_SetClassProto(ctx, email_stream_class_id, proto);
    return 0;
}

static int email_init_module(JSContext* ctx, JSModuleDef* m)
{
    JSValue global, errctor, errproto, proto, ctor;
    JSClassDef def = { "EmailError" };
    if (dyn_class_ensure(ctx, &email_error_class_id, &def) < 0)
        return -1;
    global = JS_GetGlobalObject(ctx);
    errctor = JS_GetPropertyStr(ctx, global, "Error");
    JS_FreeValue(ctx, global);
    if (JS_IsException(errctor))
        return -1;
    errproto = JS_GetPropertyStr(ctx, errctor, "prototype");
    JS_FreeValue(ctx, errctor);
    if (JS_IsException(errproto) || !JS_IsObject(errproto)) {
        JS_FreeValue(ctx, errproto);
        return -1;
    }
    proto = JS_NewObjectProto(ctx, errproto);
    JS_FreeValue(ctx, errproto);
    if (JS_IsException(proto))
        return -1;
    if (def_cstr(ctx, proto, "name", "EmailError", JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE) < 0) {
        JS_FreeValue(ctx, proto);
        return -1;
    }
    ctor = JS_NewCFunction2(ctx, (JSCFunction*)email_error_ctor, "EmailError", 2, JS_CFUNC_constructor, 0);
    if (JS_IsException(ctor) || JS_SetConstructor(ctx, ctor, proto) < 0) {
        JS_FreeValue(ctx, ctor);
        JS_FreeValue(ctx, proto);
        return -1;
    }
    JS_SetClassProto(ctx, email_error_class_id, proto);
    if (JS_SetModuleExportList(ctx, m, email_funcs, countof(email_funcs)) < 0 || email_stream_register(ctx) < 0) {
        JS_FreeValue(ctx, ctor);
        return -1;
    }
    return JS_SetModuleExport(ctx, m, "EmailError", ctor);
}

int js_nat_init_email(JSContext* ctx)
{
    JSModuleDef* m = JS_NewCModule(ctx, "dyna:email", email_init_module);
    if (!m)
        return -1;
    if (JS_AddModuleExportList(ctx, m, email_funcs, countof(email_funcs)) < 0 || JS_AddModuleExport(ctx, m, "EmailError") < 0)
        return -1;
    return 0;
}

#endif
