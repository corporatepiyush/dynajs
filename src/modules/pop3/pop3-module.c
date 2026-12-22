#include "pop3-internal.h"
#include "dyna-class.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_POP3)
#include <math.h>
#include <stdio.h>

_Thread_local int pop3_in_final;

static const char* const pop3_ctor_keys[] = { "host", "port", "tls", "ca", "servername", "user", "pass", "token", "authzid", "mechanisms",
    "insecureAuth", "connectTimeoutMs", "commandTimeoutMs", "scramMaxIterations", "limits", "dyna" };
static const char* const pop3_limit_keys[] = { "lineBytes", "messageBytes" };
static const char* const pop3_meta_keys[] = { "pipelining", "utf8" };

static JSClassID pop3_class_id;
static JSClassID rs_class_id;

typedef struct {
    JSValue client, ctrl, signal, listener;
    void* self_ptr;
    pop3_cmd_t* cmd;
    dyn_sb_t buf;
    int want, done;
} pop3_rs_t;

void pop3_strong(pop3_t* s, int on)
{
    if (!s->aio || s->released || on == s->strong)
        return;
    s->strong = on;
    if (on)
        dyn_net_reactor_hold();
    else
        dyn_net_reactor_release_rt(s->rt);
}

static void wipe_free(char* p)
{
    if (p) {
        volatile char* v = p;
        while (*v)
            *v++ = 0;
        free(p);
    }
}

static void pop3_free(pop3_t* s)
{
    if (s->hooked)
        dyn_net_off_drain(s);
    if (s->aio && !s->released) {
        pop3_strong(s, 0);
        dyn_net_reactor_weak_drop(s->rt);
    }
#ifdef CONFIG_TLS
    if (s->tls_ctx)
        dyn_tls_ctx_free(s->tls_ctx);
#endif
    pop3_eng_free(&s->eng);
    wipe_free(s->eng.pass);
    wipe_free(s->eng.token);
    free(s->eng.user);
    free(s->eng.authzid);
    free(s->host);
    free(s->ca);
    free(s->servername);
    JS_FreeValueRT(s->rt, s->caps_v);
    dyn_sb_free(&s->inq[0]);
    dyn_sb_free(&s->inq[1]);
    free(s);
}

void pop3_enter(pop3_t* s)
{
    s->cb_depth++;
}

void pop3_leave(pop3_t* s)
{
    if (s->cb_depth == 1)
        pop3_run_parked(s);
    if (--s->cb_depth == 0 && s->refs == 0)
        pop3_free(s);
}

static void pop3_sweep(JSContext* ctx, JSRuntime* rt, void* opaque)
{
    pop3_t* s = (pop3_t*)opaque;
    JSValue v;
    (void)ctx;
    if (!s->self_held)
        return;
    v = s->self;
    s->self = JS_UNDEFINED;
    s->self_held = 0;
    pop3_strong(s, 0);
    JS_FreeValueRT(rt, v);
}

static void pop3_hold(JSContext* ctx, JSValueConst obj, pop3_t* s)
{
    if (s->self_held || s->st == ST_DEAD)
        return;
    s->self = JS_DupValue(ctx, obj);
    s->self_held = 1;
    pop3_strong(s, 1);
    JS_AddShutdownSweep(s->rt, pop3_sweep, s);
}

void pop3_release_if_idle(pop3_t* s)
{
    JSValue v;
    if (!s->self_held || pop3_in_final || s->busy || s->fh || s->qh || s->st == ST_CONNECTING || s->st == ST_SETUP || s->st == ST_QUIT)
        return;
    v = s->self;
    s->self = JS_UNDEFINED;
    s->self_held = 0;
    pop3_strong(s, 0);
    JS_RemoveShutdownSweep(s->rt, pop3_sweep, s);
    JS_FreeValueRT(s->rt, v);
}

static void pop3_dispose(void* native)
{
    pop3_t* s = (pop3_t*)native;
    if (!s)
        return;
    pop3_enter(s);
    pop3_kill(s, "POP3_CLOSED", "POP3: client closed");
    JS_FreeValueRT(s->rt, s->conn_p);
    JS_FreeValueRT(s->rt, s->close_p);
    JS_FreeValueRT(s->rt, s->close_res);
    JS_FreeValueRT(s->rt, s->close_rej);
    JS_FreeValueRT(s->rt, s->caps_v);
    s->conn_p = s->close_p = s->close_res = s->close_rej = s->caps_v = JS_UNDEFINED;
    if (s->self_held) {
        JSValue v = s->self;
        s->self = JS_UNDEFINED;
        s->self_held = 0;
        pop3_strong(s, 0);
        JS_RemoveShutdownSweep(s->rt, pop3_sweep, s);
        JS_FreeValueRT(s->rt, v);
    }
    if (s->hooked) {
        dyn_net_off_drain(s);
        s->hooked = 0;
    }
    s->refs--;
    pop3_leave(s);
}

static void pop3_finalizer(JSRuntime* rt, JSValue val)
{
    pop3_in_final++;
    dyn_res_finalizer(rt, val);
    pop3_in_final--;
}

static void pop3_gc_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark_func)
{
    DynResource* res = (DynResource*)JS_GetOpaque(val, pop3_class_id);
    pop3_t* s;
    pop3_cmd_t* c;
    int pass;
    if (!res || res->closed || !res->native)
        return;
    s = (pop3_t*)res->native;
    JS_MarkValue(rt, s->conn_p, mark_func);
    JS_MarkValue(rt, s->conn_res, mark_func);
    JS_MarkValue(rt, s->conn_rej, mark_func);
    JS_MarkValue(rt, s->close_p, mark_func);
    JS_MarkValue(rt, s->close_res, mark_func);
    JS_MarkValue(rt, s->close_rej, mark_func);
    JS_MarkValue(rt, s->caps_v, mark_func);
    for (pass = 0; pass < 2; pass++)
        for (c = pass ? s->qh : s->fh; c; c = c->next) {
            JS_MarkValue(rt, c->resolve, mark_func);
            JS_MarkValue(rt, c->reject, mark_func);
            JS_MarkValue(rt, c->rs_pin, mark_func);
        }
}

JSValue pop3_error(JSContext* ctx, const char* code, const char* msg, const pop3_frame_t* f, int with_code)
{
    JSValue err = JS_NewError(ctx);
    if (JS_IsException(err))
        return err;
    if (JS_DefinePropertyValueStr(ctx, err, "message", JS_NewString(ctx, msg), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, err, "code", JS_NewString(ctx, code), JS_PROP_C_W_E) < 0
        || (f && with_code && f->rc_len && JS_DefinePropertyValueStr(ctx, err, "responseCode", JS_NewStringLen(ctx, f->text + f->rc_off, f->rc_len), JS_PROP_C_W_E) < 0)
        || (f && JS_DefinePropertyValueStr(ctx, err, "text", JS_NewStringLen(ctx, f->text, f->textn), JS_PROP_C_W_E) < 0)) {
        JS_FreeValue(ctx, err);
        return JS_EXCEPTION;
    }
    return err;
}

static void call_settle(JSContext* ctx, JSValueConst f, int argc, JSValueConst* argv)
{
    JSValue r = JS_Call(ctx, f, JS_UNDEFINED, argc, argv);
    if (JS_IsException(r))
        dyn_exc_drop(ctx);
    else
        JS_FreeValue(ctx, r);
}

static JSValue take_exc(JSContext* ctx, JSValue v)
{
    if (!JS_IsException(v))
        return v;
    {
        int unc = JS_HasUncatchableException(ctx);
        v = JS_GetException(ctx);
        if (unc)
            js_std_set_job_error_rt(JS_GetRuntime(ctx), JS_DupValue(ctx, v));
    }
    return JS_IsNull(v) || JS_IsUndefined(v) ? JS_NewString(ctx, "out of memory") : v;
}

void pop3_caps_clear(pop3_t* s)
{
    s->capfl = s->authfl = 0;
    s->caps_known = 0;
    JS_FreeValueRT(s->rt, s->caps_v);
    s->caps_v = JS_UNDEFINED;
}

void pop3_caps_set(pop3_t* s, pop3_frame_t* f)
{
    JSContext* ctx = s->ctx;
    JSValue o = JS_NewObjectProto(ctx, JS_NULL), arr = JS_UNDEFINED;
    uint32_t i, k = 0;
    const char* b = f->body.p ? f->body.p : "";
    s->capfl = f->capfl;
    s->authfl = f->mechs;
    s->caps_known = 1;
    for (i = 0; i + 2 < f->ntok + 1 && !JS_IsException(o); i += 3) {
        JSValue v = JS_NewStringLen(ctx, b + f->tok[i], f->tok[i + 1]);
        if (JS_IsException(v)) {
            JS_FreeValue(ctx, o);
            o = JS_EXCEPTION;
            break;
        }
        if (f->tok[i + 2]) {
            JSAtom a = JS_ValueToAtom(ctx, v);
            JS_FreeValue(ctx, v);
            arr = JS_NewArray(ctx);
            k = 0;
            if (a == JS_ATOM_NULL || JS_IsException(arr) || JS_DefinePropertyValue(ctx, o, a, JS_DupValue(ctx, arr), JS_PROP_C_W_E) < 0) {
                JS_FreeValue(ctx, o);
                o = JS_EXCEPTION;
            }
            if (a != JS_ATOM_NULL)
                JS_FreeAtom(ctx, a);
            JS_FreeValue(ctx, arr);
        } else if (JS_DefinePropertyValueUint32(ctx, arr, k++, v, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, o);
            o = JS_EXCEPTION;
        }
    }
    JS_FreeValue(ctx, s->caps_v);
    s->caps_v = JS_UNDEFINED;
    if (JS_IsException(o)) {
        dyn_exc_drop(ctx);
        pop3_kill(s, "POP3_LOCAL", "POP3: out of memory");
        return;
    }
    s->caps_v = o;
}

static JSValue entry(JSContext* ctx, uint32_t msg, const char* k, JSValue v)
{
    JSValue o = JS_NewObject(ctx);
    if (JS_IsException(o) || JS_IsException(v)) {
        JS_FreeValue(ctx, o);
        JS_FreeValue(ctx, v);
        return JS_EXCEPTION;
    }
    if (JS_DefinePropertyValueStr(ctx, o, "msg", JS_NewUint32(ctx, msg), JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, v);
        JS_FreeValue(ctx, o);
        return JS_EXCEPTION;
    }
    if (JS_DefinePropertyValueStr(ctx, o, k, v, JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, o);
        return JS_EXCEPTION;
    }
    return o;
}

static JSValue pair(JSContext* ctx, const char* k1, const char* p1, size_t n1, const char* k2, const char* p2, size_t n2)
{
    JSValue o = JS_NewObject(ctx);
    if (JS_IsException(o))
        return o;
    if (JS_DefinePropertyValueStr(ctx, o, k1, JS_NewStringLen(ctx, p1, n1), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, o, k2, JS_NewStringLen(ctx, p2, n2), JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, o);
        return JS_EXCEPTION;
    }
    return o;
}

static JSValue result(pop3_t* s, pop3_cmd_t* c, pop3_frame_t* f)
{
    JSContext* ctx = s->ctx;
    JSValue v;
    uint32_t i;
    switch (c->kind) {
    case K_STAT:
        v = JS_NewObject(ctx);
        if (!JS_IsException(v) && (JS_DefinePropertyValueStr(ctx, v, "count", JS_NewFloat64(ctx, (double)f->a), JS_PROP_C_W_E) < 0 || JS_DefinePropertyValueStr(ctx, v, "size", JS_NewFloat64(ctx, (double)f->b), JS_PROP_C_W_E) < 0)) {
            JS_FreeValue(ctx, v);
            v = JS_EXCEPTION;
        }
        return v;
    case K_LISTN:
        return entry(ctx, (uint32_t)f->a, "size", JS_NewFloat64(ctx, (double)f->b));
    case K_UIDLN:
        return entry(ctx, (uint32_t)f->a, "uid", JS_NewStringLen(ctx, f->text + (f->b >> 32), (size_t)(f->b & 0xFFFFFFFFu)));
    case K_LIST:
    case K_UIDL:
        v = JS_NewArray(ctx);
        for (i = 0; i < f->n && !JS_IsException(v); i++) {
            JSValue e = c->kind == K_LIST ? entry(ctx, f->msg[i], "size", JS_NewFloat64(ctx, (double)f->size[i]))
                                          : entry(ctx, f->msg[i], "uid", JS_NewStringLen(ctx, f->body.p + f->uoff[2 * i], f->uoff[2 * i + 1]));
            if (JS_IsException(e) || JS_DefinePropertyValueUint32(ctx, v, i, e, JS_PROP_C_W_E) < 0) {
                JS_FreeValue(ctx, v);
                v = JS_EXCEPTION;
            }
        }
        return v;
    case K_LANGN:
        return pair(ctx, "tag", f->text, (size_t)f->a, "text", f->text + f->b, f->textn - (size_t)f->b);
    case K_LANG:
        v = JS_NewArray(ctx);
        for (i = 0; i < f->n && !JS_IsException(v); i++) {
            const uint32_t* u = f->uoff + 4 * (size_t)i;
            JSValue e = pair(ctx, "tag", f->body.p + u[0], u[1], "description", f->body.p + u[2], u[3]);
            if (JS_IsException(e) || JS_DefinePropertyValueUint32(ctx, v, i, e, JS_PROP_C_W_E) < 0) {
                JS_FreeValue(ctx, v);
                v = JS_EXCEPTION;
            }
        }
        return v;
    case K_RETR:
    case K_TOP: {
        JSValue ab = JS_NewArrayBufferCopy(ctx, f->body.n ? (const uint8_t*)f->body.p : (const uint8_t*)"", f->body.n), args[3];
        if (JS_IsException(ab))
            return ab;
        args[0] = ab;
        args[1] = JS_NewInt32(ctx, 0);
        args[2] = JS_NewFloat64(ctx, (double)f->body.n);
        v = JS_NewTypedArray(ctx, 3, args, JS_TYPED_ARRAY_UINT8);
        JS_FreeValue(ctx, ab);
        return v;
    }
    default:
        return JS_UNDEFINED;
    }
}

static const char* verb_of(int k)
{
    static const char* const v[] = { "", "greeting", "CAPA", "STLS", "UTF8", "USER", "PASS", "APOP", "AUTH", "STAT", "LIST", "LIST", "UIDL", "UIDL", "RETR", "TOP", "DELE", "NOOP", "RSET", "QUIT", "LANG", "LANG", "RETR" };
    return k > 0 && k < (int)countof(v) ? v[k] : "?";
}

void pop3_complete(pop3_t* s, pop3_cmd_t* c, pop3_frame_t* f)
{
    JSContext* ctx = s->ctx;
    char m[320];
    JSValue v;
    if (c->fl & CF_INTERNAL) {
        pop3_setup_done(s, c, f);
        pop3_cmd_dispose(s, c);
        return;
    }
    if (c->kind == K_QUIT) {
        JSValue res = s->close_res, rej = s->close_rej;
        s->close_res = s->close_rej = JS_UNDEFINED;
        s->quit_wait = 0;
        pop3_cmd_dispose(s, c);
        if (f->rk == RK_OK) {
            if (JS_IsFunction(ctx, res))
                call_settle(ctx, res, 0, NULL);
        } else {
            snprintf(m, sizeof m, "POP3: QUIT failed, some deletions may not have been applied: %.*s", (int)(f->textn > 200 ? 200 : f->textn), f->text);
            v = take_exc(ctx, pop3_error(ctx, "POP3_ERR", m, f, (s->capfl & CAP_RESPCODES) != 0));
            if (JS_IsFunction(ctx, rej))
                call_settle(ctx, rej, 1, (JSValueConst*)&v);
            JS_FreeValue(ctx, v);
        }
        JS_FreeValue(ctx, res);
        JS_FreeValue(ctx, rej);
        pop3_kill(s, "POP3_CLOSED", "POP3: closed");
        return;
    }
    if (f->rk != RK_OK) {
        snprintf(m, sizeof m, "POP3: %s failed: %.*s", verb_of(c->kind), (int)(f->textn > 200 ? 200 : f->textn), f->text);
        pop3_settle(s, c, 1, take_exc(ctx, pop3_error(ctx, "POP3_ERR", m, f, (s->capfl & CAP_RESPCODES) != 0)));
        return;
    }
    if (f->bad || ((c->kind == K_LISTN || c->kind == K_UIDLN) && f->a != c->a)) {
        snprintf(m, sizeof m, "POP3: malformed %s response", verb_of(c->kind));
        pop3_settle(s, c, 1, take_exc(ctx, pop3_error(ctx, "POP3_PROTOCOL", m, f, 0)));
        pop3_kill(s, "POP3_PROTOCOL", m);
        return;
    }
    v = result(s, c, f);
    if (JS_IsException(v))
        pop3_settle(s, c, 1, take_exc(ctx, v));
    else
        pop3_settle(s, c, 0, v);
}

static char* opt_str(JSContext* ctx, JSValueConst o, const char* k, int* bad)
{
    JSValue v;
    const char* s;
    size_t n;
    char* out = NULL;
    if (*bad)
        return NULL;
    v = JS_GetPropertyStr(ctx, o, k);
    if (JS_IsException(v)) {
        *bad = 1;
        return NULL;
    }
    if (JS_IsUndefined(v) || JS_IsNull(v)) {
        JS_FreeValue(ctx, v);
        return NULL;
    }
    if (!JS_IsString(v)) {
        JS_FreeValue(ctx, v);
        JS_ThrowTypeError(ctx, "POP3: option '%s' must be a string", k);
        *bad = 1;
        return NULL;
    }
    s = JS_ToCStringLen(ctx, &n, v);
    JS_FreeValue(ctx, v);
    if (!s) {
        *bad = 1;
        return NULL;
    }
    if (memchr(s, 0, n) || memchr(s, '\r', n) || memchr(s, '\n', n) || mailk_utf8_len((const uint8_t*)s, n) < 0) {
        JS_ThrowTypeError(ctx, "POP3: option '%s' contains NUL, CR, LF or invalid UTF-16", k);
        *bad = 1;
    } else {
        size_t i;
        for (i = 0; i + 1 < n; i++)
            if ((uint8_t)s[i] == 0xED && (uint8_t)s[i + 1] >= 0xA0)
                break;
        if (i + 1 < n) {
            JS_ThrowTypeError(ctx, "POP3: option '%s' contains NUL, CR, LF or invalid UTF-16", k);
            *bad = 1;
        } else if (!(out = strdup(s))) {
            JS_ThrowOutOfMemory(ctx);
            *bad = 1;
        }
    }
    JS_FreeCString(ctx, s);
    return out;
}

static int64_t opt_num(JSContext* ctx, JSValueConst o, const char* k, int64_t dflt, int64_t lo, int64_t hi, int* bad)
{
    JSValue v;
    double d;
    if (*bad)
        return dflt;
    v = JS_GetPropertyStr(ctx, o, k);
    if (JS_IsException(v)) {
        *bad = 1;
        return dflt;
    }
    if (JS_IsUndefined(v)) {
        JS_FreeValue(ctx, v);
        return dflt;
    }
    if (JS_ToFloat64(ctx, &d, v) < 0 || !(d >= (double)lo && d <= (double)hi) || d != floor(d)) {
        JS_FreeValue(ctx, v);
        if (!JS_HasException(ctx))
            JS_ThrowRangeError(ctx, "POP3: option '%s' must be an integer in %lld..%lld", k, (long long)lo, (long long)hi);
        *bad = 1;
        return dflt;
    }
    JS_FreeValue(ctx, v);
    return (int64_t)d;
}

static int opt_bool(JSContext* ctx, JSValueConst o, const char* k, int dflt, int* bad)
{
    JSValue v;
    int r;
    if (*bad)
        return dflt;
    v = JS_GetPropertyStr(ctx, o, k);
    if (JS_IsException(v)) {
        *bad = 1;
        return dflt;
    }
    if (JS_IsUndefined(v))
        return dflt;
    r = JS_ToBool(ctx, v);
    JS_FreeValue(ctx, v);
    if (r < 0)
        *bad = 1;
    return r < 0 ? dflt : r;
}

static int mechanisms(JSContext* ctx, pop3_t* s, JSValueConst o)
{
    static const struct {
        const char* n;
        unsigned b;
    } t[] = { { "PLAIN", MAILK_MECH_PLAIN }, { "LOGIN", MAILK_MECH_LOGIN }, { "XOAUTH2", MAILK_MECH_XOAUTH2 }, { "OAUTHBEARER", MAILK_MECH_OAUTHBEARER },
        { "SCRAM-SHA-1", MAILK_MECH_SCRAM_SHA1 }, { "SCRAM-SHA-256", MAILK_MECH_SCRAM_SHA256 }, { "SCRAM-SHA-512", MAILK_MECH_SCRAM_SHA512 },
        { "USER", M_USER }, { "APOP", M_APOP } };
    JSValue v = JS_GetPropertyStr(ctx, o, "mechanisms");
    uint32_t n = 0, i;
    int rc = 0;
    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v)) {
        s->mechs = MAILK_MECH_PLAIN | MAILK_MECH_LOGIN | MAILK_MECH_XOAUTH2 | MAILK_MECH_OAUTHBEARER | MAILK_MECH_SCRAM_SHA1 | MAILK_MECH_SCRAM_SHA256 | MAILK_MECH_SCRAM_SHA512 | M_USER;
        return 0;
    }
    if (!JS_IsArray(ctx, v)) {
        JS_FreeValue(ctx, v);
        JS_ThrowTypeError(ctx, "POP3: option 'mechanisms' must be an array of strings");
        return -1;
    }
    if (dyn_js_len_u32(ctx, v, &n)) {
        JS_FreeValue(ctx, v);
        return -1;
    }
    for (i = 0; i < n && !rc; i++) {
        JSValue e = JS_GetPropertyUint32(ctx, v, i);
        const char* es;
        size_t k;
        if (JS_IsException(e)) {
            rc = -1;
            break;
        }
        if (!JS_IsString(e)) {
            JS_FreeValue(ctx, e);
            JS_ThrowTypeError(ctx, "POP3: option 'mechanisms' must be an array of strings");
            rc = -1;
            break;
        }
        es = dyn_nat_cstring_nonul(ctx, e, "pop3 option value");
        JS_FreeValue(ctx, e);
        if (!es) {
            rc = -1;
            break;
        }
        for (k = 0; k < countof(t); k++)
            if (!strcmp(es, t[k].n)) {
                s->mechs |= t[k].b;
                break;
            }
        if (k == countof(t)) {
            JS_ThrowRangeError(ctx, "POP3: unknown authentication mechanism '%s'", es);
            rc = -1;
        }
        JS_FreeCString(ctx, es);
    }
    JS_FreeValue(ctx, v);
    if (!rc && !s->mechs) {
        JS_ThrowRangeError(ctx, "POP3: mechanisms is empty");
        rc = -1;
    }
    return rc;
}

static int sub_bag(JSContext* ctx, JSValueConst o, const char* k, const char* const* keys, int nk, JSValue* out)
{
    JSValue v = JS_GetPropertyStr(ctx, o, k);
    *out = JS_UNDEFINED;
    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v))
        return 0;
    if (!JS_IsObject(v)) {
        JS_FreeValue(ctx, v);
        JS_ThrowTypeError(ctx, "POP3: option '%s' must be an object", k);
        return -1;
    }
    if (dyn_opts_strict(ctx, v, keys, nk)) {
        JS_FreeValue(ctx, v);
        return -1;
    }
    *out = v;
    return 0;
}

static JSValue pop3_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    JSValueConst o = argc > 0 ? argv[0] : JS_UNDEFINED;
    pop3_t* s;
    pop3_cfg_t cfg;
    char* tls = NULL;
    JSValue lim = JS_UNDEFINED, meta = JS_UNDEFINED;
    int bad = 0;
    if (!JS_IsObject(o))
        return JS_ThrowTypeError(ctx, "Pop3Client: expects an options object with host, user and pass or token");
    if (dyn_opts_strict(ctx, o, pop3_ctor_keys, (int)countof(pop3_ctor_keys)))
        return JS_EXCEPTION;
    s = (pop3_t*)calloc(1, sizeof *s);
    if (!s)
        return JS_ThrowOutOfMemory(ctx);
    s->ctx = ctx;
    s->rt = JS_GetRuntime(ctx);
    s->refs = 1;
    s->fd = -1;
    s->self = s->conn_p = s->conn_res = s->conn_rej = s->close_p = s->close_res = s->close_rej = s->caps_v = JS_UNDEFINED;
    s->pipelining = s->utf8opt = 1;
    dyn_sb_init(&s->inq[0]);
    dyn_sb_init(&s->inq[1]);
    cfg.line_max = 8192;
    cfg.body_max = 64u << 20;
    s->host = opt_str(ctx, o, "host", &bad);
    tls = opt_str(ctx, o, "tls", &bad);
    s->ca = opt_str(ctx, o, "ca", &bad);
    s->servername = opt_str(ctx, o, "servername", &bad);
    s->eng.user = opt_str(ctx, o, "user", &bad);
    s->eng.pass = opt_str(ctx, o, "pass", &bad);
    s->eng.token = opt_str(ctx, o, "token", &bad);
    s->eng.authzid = opt_str(ctx, o, "authzid", &bad);
    if (!bad && mechanisms(ctx, s, o))
        bad = 1;
    s->insecure_auth = opt_bool(ctx, o, "insecureAuth", 0, &bad);
    s->tls = POP3_TLS_STARTTLS;
    if (!bad && tls) {
        if (!strcmp(tls, "starttls"))
            s->tls = POP3_TLS_STARTTLS;
        else if (!strcmp(tls, "implicit"))
            s->tls = POP3_TLS_IMPLICIT;
        else if (!strcmp(tls, "none"))
            s->tls = POP3_TLS_NONE;
        else {
            JS_ThrowRangeError(ctx, "POP3: tls must be 'starttls', 'implicit' or 'none'");
            bad = 1;
        }
    }
    free(tls);
    if (!bad) {
        s->port = (uint16_t)opt_num(ctx, o, "port", s->tls == POP3_TLS_IMPLICIT ? 995 : 110, 1, 65535, &bad);
        s->connect_ms = (uint64_t)opt_num(ctx, o, "connectTimeoutMs", 10000, 1, 3600000, &bad);
        s->command_ms = (uint64_t)opt_num(ctx, o, "commandTimeoutMs", 120000, 1, 3600000, &bad);
        s->eng.scram_max = (uint32_t)opt_num(ctx, o, "scramMaxIterations", MAILK_SCRAM_ITER_MAX, MAILK_SCRAM_ITER_MIN, MAILK_SCRAM_ITER_MAX, &bad);
    }
    if (!bad && sub_bag(ctx, o, "limits", pop3_limit_keys, (int)countof(pop3_limit_keys), &lim))
        bad = 1;
    if (!bad && JS_IsObject(lim)) {
        cfg.line_max = (size_t)opt_num(ctx, lim, "lineBytes", (int64_t)cfg.line_max, 512, 16777216, &bad);
        cfg.body_max = (uint64_t)opt_num(ctx, lim, "messageBytes", (int64_t)cfg.body_max, 1024, 2147483647, &bad);
    }
    JS_FreeValue(ctx, lim);
    if (!bad && sub_bag(ctx, o, "dyna", pop3_meta_keys, (int)countof(pop3_meta_keys), &meta))
        bad = 1;
    if (!bad && JS_IsObject(meta)) {
        s->pipelining = opt_bool(ctx, meta, "pipelining", 1, &bad);
        s->utf8opt = opt_bool(ctx, meta, "utf8", 1, &bad);
    }
    JS_FreeValue(ctx, meta);
#ifndef CONFIG_TLS
    if (!bad && s->tls != POP3_TLS_NONE) {
        pop3_free(s);
        return dyn_tls_missing(ctx, "Pop3Client", "tls");
    }
#endif
    if (!bad && !s->host) {
        JS_ThrowTypeError(ctx, "Pop3Client: host is required");
        bad = 1;
    }
    if (!bad && (!s->eng.user || (!s->eng.pass && !s->eng.token))) {
        JS_ThrowTypeError(ctx, "Pop3Client: authentication needs user with pass or token (RFC 1939 has no anonymous session)");
        bad = 1;
    }
    if (bad) {
        s->rt = JS_GetRuntime(ctx);
        pop3_eng_init(&s->eng, &cfg);
        pop3_free(s);
        return JS_EXCEPTION;
    }
    s->eng.host = s->host;
    s->eng.port = s->port;
    pop3_eng_init(&s->eng, &cfg);
    s->aio = dyn_net_reactor_acquire(ctx);
    if (!s->aio) {
        s->released = 1;
        pop3_free(s);
        return dyn_net_throw_no_reactor(ctx, "Pop3Client");
    }
    dyn_net_reactor_weak_hold();
    dyn_net_reactor_release_rt(s->rt);
    if (dyn_net_on_drain(pop3_tick, s) == 0)
        s->hooked = 1;
    return dyn_res_wrap(ctx, new_target, pop3_class_id, s, pop3_dispose);
}

static pop3_t* pop3_this(JSContext* ctx, JSValueConst this_val)
{
    return (pop3_t*)dyn_res_native(ctx, this_val, pop3_class_id);
}

static JSValue settled(JSContext* ctx, int reject, JSValue v)
{
    JSValue p;
    if (JS_IsException(v))
        v = take_exc(ctx, v);
    p = JS_NewPromisePending(ctx);
    if (JS_IsException(p)) {
        JS_FreeValue(ctx, v);
        return p;
    }
    if (dyn_settle(ctx, p, v, reject) < 0) {
        JS_FreeValue(ctx, v);
        JS_FreeValue(ctx, p);
        return JS_EXCEPTION;
    }
    JS_FreeValue(ctx, v);
    return p;
}

static JSValue run(JSContext* ctx, JSValueConst this_val, pop3_t* s, pop3_cmd_t* c)
{
    JSValue f[2], p;
    if (s->st == ST_DEAD || s->st == ST_IDLE || s->st == ST_QUIT || s->closing) {
        pop3_cmd_free(s->rt, c);
        return settled(ctx, 1, pop3_error(ctx, "POP3_CLOSED", s->st == ST_IDLE ? "POP3: not connected (call connect() first)" : "POP3: the client is closed", NULL, 0));
    }
    p = JS_NewPromiseCapability(ctx, f);
    if (JS_IsException(p)) {
        pop3_cmd_free(s->rt, c);
        return p;
    }
    c->resolve = f[0];
    c->reject = f[1];
    pop3_enqueue(s, c, 0);
    pop3_hold(ctx, this_val, s);
    pop3_enter(s);
    pop3_pump(s);
    pop3_leave(s);
    return p;
}

static int msg_arg(JSContext* ctx, JSValueConst v, const char* what, uint32_t lo, uint32_t* out)
{
    double d;
    if (!JS_IsNumber(v)) {
        JS_ThrowTypeError(ctx, "POP3: %s must be a number", what);
        return -1;
    }
    if (JS_ToFloat64(ctx, &d, v) < 0)
        return -1;
    if (!(d >= (double)lo && d <= 4294967295.0) || d != floor(d)) {
        JS_ThrowRangeError(ctx, "POP3: %s must be an integer in %u..4294967295", what, (unsigned)lo);
        return -1;
    }
    *out = (uint32_t)d;
    return 0;
}

#define THIS(s)                           \
    pop3_t* s = pop3_this(ctx, this_val); \
    if (!s)                               \
    return JS_EXCEPTION

static JSValue cmd(JSContext* ctx, JSValueConst this_val, pop3_t* s, int kind, uint32_t a, uint32_t b)
{
    pop3_cmd_t* c = pop3_cmd_new(kind, kind == K_QUIT ? CF_BARRIER : 0);
    if (!c)
        return JS_ThrowOutOfMemory(ctx);
    c->a = a;
    c->b = b;
    return run(ctx, this_val, s, c);
}

static JSValue m_connect(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    JSValue f[2], ret;
    THIS(s);
    (void)argc;
    (void)argv;
    if (s->st == ST_READY)
        return settled(ctx, 0, JS_UNDEFINED);
    if (s->st == ST_DEAD || s->closing || s->st == ST_QUIT)
        return settled(ctx, 1, pop3_error(ctx, "POP3_CLOSED", "POP3: the client is closed", NULL, 0));
    if (JS_IsObject(s->conn_p))
        return JS_DupValue(ctx, s->conn_p);
    s->conn_p = JS_NewPromiseCapability(ctx, f);
    if (JS_IsException(s->conn_p)) {
        s->conn_p = JS_UNDEFINED;
        return JS_EXCEPTION;
    }
    s->conn_res = f[0];
    s->conn_rej = f[1];
    pop3_hold(ctx, this_val, s);
    ret = JS_DupValue(ctx, s->conn_p);
    pop3_enter(s);
    pop3_open(s);
    pop3_leave(s);
    return ret;
}

static JSValue m_stat(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    THIS(s);
    (void)argc;
    (void)argv;
    return cmd(ctx, this_val, s, K_STAT, 0, 0);
}

static JSValue list_like(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int all, int one)
{
    uint32_t n = 0;
    THIS(s);
    if (argc < 1 || JS_IsUndefined(argv[0]))
        return cmd(ctx, this_val, s, all, 0, 0);
    if (msg_arg(ctx, argv[0], "msg", 1, &n))
        return JS_EXCEPTION;
    return cmd(ctx, this_val, s, one, n, 0);
}

static JSValue m_list(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    return list_like(ctx, this_val, argc, argv, K_LIST, K_LISTN);
}

static JSValue m_uidl(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    return list_like(ctx, this_val, argc, argv, K_UIDL, K_UIDLN);
}

static JSValue one_msg(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int kind)
{
    uint32_t n = 0;
    THIS(s);
    if (msg_arg(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, "msg", 1, &n))
        return JS_EXCEPTION;
    return cmd(ctx, this_val, s, kind, n, 0);
}

static JSValue m_retr(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    return one_msg(ctx, this_val, argc, argv, K_RETR);
}

static JSValue m_dele(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    return one_msg(ctx, this_val, argc, argv, K_DELE);
}

static int rs_call(JSContext* ctx, JSValueConst target, const char* name, int argc, JSValueConst* argv)
{
    JSValue t, fn, r;
    int bad;
    if (!JS_IsObject(target) || js_std_job_error_pending_rt(JS_GetRuntime(ctx)))
        return 0;
    t = JS_DupValue(ctx, target);
    fn = JS_GetPropertyStr(ctx, t, name);
    r = JS_IsException(fn) ? JS_EXCEPTION : JS_Call(ctx, fn, t, argc, argv);
    bad = JS_IsException(r);
    JS_FreeValue(ctx, r);
    JS_FreeValue(ctx, fn);
    JS_FreeValue(ctx, t);
    return bad ? -1 : 0;
}

static void rs_try(JSContext* ctx, JSValueConst target, const char* name, int argc, JSValueConst* argv)
{
    if (rs_call(ctx, target, name, argc, argv))
        dyn_exc_drop(ctx);
}

static void rs_set_pin(JSContext* ctx, pop3_rs_t* d, int on)
{
    pop3_cmd_t* c = d ? d->cmd : NULL;
    if (!c)
        return;
    if (on) {
        if (JS_IsUndefined(c->rs_pin))
            c->rs_pin = JS_DupValue(ctx, JS_MKPTR(JS_TAG_OBJECT, d->self_ptr));
    } else if (!JS_IsUndefined(c->rs_pin)) {
        JSValue old = c->rs_pin;
        c->rs_pin = JS_UNDEFINED;
        JS_FreeValue(ctx, old);
    }
}

static void rs_end(JSContext* ctx, pop3_rs_t* d)
{
    d->done = 1;
    d->want = 0;
    rs_set_pin(ctx, d, 0);
    dyn_sb_free(&d->buf);
    dyn_sb_init(&d->buf);
    if (JS_IsObject(d->signal)) {
        JSValue sig = d->signal, fn = d->listener;
        JSValueConst a[2];
        JSValue ev = JS_NewString(ctx, "abort");
        d->signal = d->listener = JS_UNDEFINED;
        a[0] = ev;
        a[1] = fn;
        if (JS_IsException(ev))
            dyn_exc_drop(ctx);
        else
            rs_try(ctx, sig, "removeEventListener", 2, a);
        JS_FreeValue(ctx, ev);
        JS_FreeValue(ctx, sig);
        JS_FreeValue(ctx, fn);
    }
}

static void rs_error(JSContext* ctx, pop3_rs_t* d, JSValueConst reason)
{
    if (d->done)
        return;
    d->done = 1;
    rs_try(ctx, d->ctrl, "error", 1, &reason);
    rs_end(ctx, d);
}

static void rs_flush(JSContext* ctx, pop3_rs_t* d)
{
    JSValue ab, v, args[3];
    size_t n = d->buf.n;
    if (!n)
        return;
    ab = JS_NewArrayBufferCopy(ctx, (const uint8_t*)d->buf.p, n);
    d->buf.n = 0;
    d->want = 0;
    rs_set_pin(ctx, d, 0);
    v = JS_EXCEPTION;
    if (!JS_IsException(ab)) {
        args[0] = ab;
        args[1] = JS_NewInt32(ctx, 0);
        args[2] = JS_NewFloat64(ctx, (double)n);
        v = JS_NewTypedArray(ctx, 3, args, JS_TYPED_ARRAY_UINT8);
        JS_FreeValue(ctx, ab);
    }
    if (JS_IsException(v) || rs_call(ctx, d->ctrl, "enqueue", 1, (JSValueConst*)&v)) {
        JSValue e = take_exc(ctx, JS_EXCEPTION);
        rs_error(ctx, d, e);
        JS_FreeValue(ctx, e);
    }
    JS_FreeValue(ctx, v);
}

static void rs_wake(JSContext* ctx, pop3_rs_t* d)
{
    DynResource* res = (DynResource*)JS_GetOpaque(d->client, pop3_class_id);
    pop3_t* s;
    (void)ctx;
    if (!res || res->closed || !res->native)
        return;
    s = (pop3_t*)res->native;
    pop3_enter(s);
    pop3_rx_resume(s);
    pop3_leave(s);
}

size_t pop3_stream_held(const pop3_t* s)
{
    const pop3_rs_t* d;
    if (!s->fh || s->fh->kind != K_RETRS)
        return 0;
    d = (const pop3_rs_t*)s->fh->rs;
    return d && !d->done && !d->want ? d->buf.n + 1 : 0;
}

void pop3_stream_detach(pop3_cmd_t* c)
{
    pop3_rs_t* d = (pop3_rs_t*)c->rs;
    if (d) {
        d->cmd = NULL;
        c->rs = NULL;
    }
}

void pop3_stream_data(pop3_t* s, pop3_cmd_t* c, const pop3_frame_t* f)
{
    JSContext* ctx = s->ctx;
    pop3_rs_t* d = (pop3_rs_t*)c->rs;
    int partial = f->partial;
    if (!d || d->done || !f->body.n)
        return;
    {
        JSValue pin = JS_DupValue(ctx, JS_MKPTR(JS_TAG_OBJECT, d->self_ptr));
        dyn_sb_put(&d->buf, f->body.p, f->body.n);
        if (d->buf.oom)
            pop3_kill(s, "POP3_LOCAL", "POP3: out of memory");
        else if (d->want)
            rs_flush(ctx, d);
        else if (partial && pop3_stream_held(s) > POP3_STREAM_HIGH)
            pop3_rx_pause(s);
        JS_FreeValue(ctx, pin);
    }
}

void pop3_stream_settle(pop3_t* s, pop3_cmd_t* c, int reject, JSValueConst v)
{
    JSContext* ctx = s->ctx;
    pop3_rs_t* d = (pop3_rs_t*)c->rs;
    if (!d)
        return;
    d->cmd = NULL;
    c->rs = NULL;
    if (d->done)
        return;
    {
        JSValue pin = JS_DupValue(ctx, JS_MKPTR(JS_TAG_OBJECT, d->self_ptr));
        if (reject)
            rs_error(ctx, d, v);
        else {
            rs_flush(ctx, d);
            if (!d->done) {
                d->done = 1;
                if (rs_call(ctx, d->ctrl, "close", 0, NULL)) {
                    JSValue e = take_exc(ctx, JS_EXCEPTION);
                    rs_try(ctx, d->ctrl, "error", 1, (JSValueConst*)&e);
                    JS_FreeValue(ctx, e);
                }
                rs_end(ctx, d);
            }
        }
        rs_wake(ctx, d);
        JS_FreeValue(ctx, pin);
    }
}

static JSValue rs_source(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic, JSValue* data)
{
    pop3_rs_t* d = (pop3_rs_t*)JS_GetOpaque(data[0], rs_class_id);
    (void)this_val;
    if (!d)
        return JS_UNDEFINED;
    if (magic == 0) {
        JS_FreeValue(ctx, d->ctrl);
        d->ctrl = argc > 0 ? JS_DupValue(ctx, argv[0]) : JS_UNDEFINED;
        return JS_UNDEFINED;
    }
    if (magic == 2)
        rs_end(ctx, d);
    else if (d->done)
        return JS_UNDEFINED;
    else if (d->buf.n)
        rs_flush(ctx, d);
    else {
        d->want = 1;
        rs_set_pin(ctx, d, 1);
    }
    rs_wake(ctx, d);
    return JS_UNDEFINED;
}

static JSValue rs_abort(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic, JSValue* data)
{
    pop3_rs_t* d = (pop3_rs_t*)JS_GetOpaque(data[0], rs_class_id);
    JSValue why;
    (void)this_val;
    (void)argc;
    (void)argv;
    (void)magic;
    if (!d || d->done || !JS_IsObject(d->signal))
        return JS_UNDEFINED;
    why = JS_GetPropertyStr(ctx, d->signal, "reason");
    if (JS_IsException(why))
        why = take_exc(ctx, why);
    rs_error(ctx, d, why);
    JS_FreeValue(ctx, why);
    rs_wake(ctx, d);
    return JS_UNDEFINED;
}

static void rs_finalizer(JSRuntime* rt, JSValue val)
{
    pop3_rs_t* d = (pop3_rs_t*)JS_GetOpaque(val, rs_class_id);
    if (!d)
        return;
    if (d->cmd) {
        d->cmd->rs = NULL;
        d->cmd = NULL;
    }
    JS_FreeValueRT(rt, d->client);
    JS_FreeValueRT(rt, d->ctrl);
    JS_FreeValueRT(rt, d->signal);
    JS_FreeValueRT(rt, d->listener);
    dyn_sb_free(&d->buf);
    free(d);
}

static void rs_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark_func)
{
    pop3_rs_t* d = (pop3_rs_t*)JS_GetOpaque(val, rs_class_id);
    if (!d)
        return;
    JS_MarkValue(rt, d->client, mark_func);
    JS_MarkValue(rt, d->ctrl, mark_func);
    JS_MarkValue(rt, d->signal, mark_func);
    JS_MarkValue(rt, d->listener, mark_func);
}

static const JSClassDef rs_class = {
    "Pop3RetrStream",
    .finalizer = rs_finalizer,
    .gc_mark = rs_mark,
};

static JSValue rs_new_stream(JSContext* ctx, JSValueConst obj)
{
    static const char* const names[] = { "start", "pull", "cancel" };
    JSValue g = JS_GetGlobalObject(ctx), ctor = JS_GetPropertyStr(ctx, g, "ReadableStream"), src = JS_UNDEFINED, strat = JS_UNDEFINED, rs = JS_EXCEPTION;
    int i;
    JS_FreeValue(ctx, g);
    if (JS_IsException(ctor))
        goto out;
    if (!JS_IsConstructor(ctx, ctor)) {
        JS_ThrowTypeError(ctx, "Pop3Client.retrStream: ReadableStream is not available");
        goto out;
    }
    src = JS_NewObject(ctx);
    strat = JS_NewObject(ctx);
    if (JS_IsException(src) || JS_IsException(strat) || JS_SetPropertyStr(ctx, strat, "highWaterMark", JS_NewInt32(ctx, 0)) < 0)
        goto out;
    for (i = 0; i < 3; i++) {
        JSValue obj_data = obj;
        JSValue fn = JS_NewCFunctionData(ctx, rs_source, 1, i, 1, &obj_data);
        if (JS_IsException(fn) || JS_SetPropertyStr(ctx, src, names[i], fn) < 0)
            goto out;
    }
    {
        JSValueConst a[2] = { src, strat };
        rs = JS_CallConstructor(ctx, ctor, 2, a);
    }
out:
    JS_FreeValue(ctx, ctor);
    JS_FreeValue(ctx, src);
    JS_FreeValue(ctx, strat);
    return rs;
}

static int rs_signal(JSContext* ctx, JSValueConst opts, JSValue* signal, int* aborted)
{
    static const char* const keys[] = { "signal" };
    JSValue sig, ab;
    *signal = JS_UNDEFINED;
    *aborted = 0;
    if (JS_IsUndefined(opts))
        return 0;
    if (!JS_IsObject(opts)) {
        JS_ThrowTypeError(ctx, "Pop3Client.retrStream: options must be an object");
        return -1;
    }
    if (dyn_opts_strict(ctx, opts, keys, 1))
        return -1;
    sig = JS_GetPropertyStr(ctx, opts, "signal");
    if (JS_IsException(sig))
        return -1;
    if (JS_IsUndefined(sig))
        return 0;
    ab = JS_IsObject(sig) ? JS_GetPropertyStr(ctx, sig, "aborted") : JS_UNDEFINED;
    if (JS_IsException(ab)) {
        JS_FreeValue(ctx, sig);
        return -1;
    }
    if (!JS_IsBool(ab)) {
        JS_FreeValue(ctx, ab);
        JS_FreeValue(ctx, sig);
        JS_ThrowTypeError(ctx, "Pop3Client.retrStream: signal must be an AbortSignal");
        return -1;
    }
    *aborted = JS_ToBool(ctx, ab);
    *signal = sig;
    return 0;
}

static int rs_listen(JSContext* ctx, pop3_rs_t* d, JSValueConst obj, JSValueConst signal)
{
    JSValue data = obj, fn = JS_NewCFunctionData(ctx, rs_abort, 1, 0, 1, &data), add, ev, r;
    JSValueConst a[2];
    if (JS_IsException(fn))
        return -1;
    add = JS_GetPropertyStr(ctx, signal, "addEventListener");
    ev = JS_NewString(ctx, "abort");
    a[0] = ev;
    a[1] = fn;
    r = JS_IsException(add) || JS_IsException(ev) ? JS_EXCEPTION : JS_Call(ctx, add, signal, 2, a);
    JS_FreeValue(ctx, add);
    JS_FreeValue(ctx, ev);
    if (JS_IsException(r)) {
        JS_FreeValue(ctx, fn);
        return -1;
    }
    JS_FreeValue(ctx, r);
    d->signal = JS_DupValue(ctx, signal);
    d->listener = fn;
    return 0;
}

static JSValue m_retr_stream(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    JSValue signal, obj = JS_UNDEFINED, rs = JS_EXCEPTION, why;
    pop3_rs_t* d;
    pop3_cmd_t* c;
    uint32_t n = 0;
    int aborted = 0;
    THIS(s);
    if (msg_arg(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, "msg", 1, &n) || rs_signal(ctx, argc > 1 ? argv[1] : JS_UNDEFINED, &signal, &aborted))
        return JS_EXCEPTION;
    s = pop3_this(ctx, this_val);
    if (!s || !(d = (pop3_rs_t*)calloc(1, sizeof *d))) {
        JS_FreeValue(ctx, signal);
        return s ? JS_ThrowOutOfMemory(ctx) : JS_EXCEPTION;
    }
    d->client = JS_UNDEFINED;
    d->ctrl = d->signal = d->listener = JS_UNDEFINED;
    dyn_sb_init(&d->buf);
    obj = JS_NewObjectClass(ctx, (int)rs_class_id);
    if (JS_IsException(obj)) {
        free(d);
        goto out;
    }
    JS_SetOpaque(obj, d);
    d->self_ptr = JS_VALUE_GET_PTR(obj);
    d->client = JS_DupValue(ctx, this_val);
    rs = rs_new_stream(ctx, obj);
    if (JS_IsException(rs))
        goto out;
    if (aborted) {
        why = JS_GetPropertyStr(ctx, signal, "reason");
        if (JS_IsException(why))
            goto fail;
        rs_error(ctx, d, why);
        JS_FreeValue(ctx, why);
        goto out;
    }
    if (!JS_IsUndefined(signal) && rs_listen(ctx, d, obj, signal))
        goto fail;
    s = pop3_this(ctx, this_val);
    if (!s)
        goto fail;
    if (s->st == ST_DEAD || s->st == ST_IDLE || s->st == ST_QUIT || s->closing) {
        why = pop3_error(ctx, "POP3_CLOSED", s->st == ST_IDLE ? "POP3: not connected (call connect() first)" : "POP3: the client is closed", NULL, 0);
        if (JS_IsException(why))
            goto fail;
        rs_error(ctx, d, why);
        JS_FreeValue(ctx, why);
        goto out;
    }
    c = pop3_cmd_new(K_RETRS, 0);
    if (!c) {
        JS_ThrowOutOfMemory(ctx);
        goto fail;
    }
    c->a = n;
    c->rs = d;
    d->cmd = c;
    pop3_enqueue(s, c, 0);
    pop3_hold(ctx, this_val, s);
    pop3_enter(s);
    pop3_pump(s);
    pop3_leave(s);
    goto out;
fail:
    JS_FreeValue(ctx, rs);
    rs = JS_EXCEPTION;
    if (!JS_HasUncatchableException(ctx)) {
        why = JS_GetException(ctx);
        d->done = 1;
        rs_end(ctx, d);
        JS_Throw(ctx, why);
    }
out:
    JS_FreeValue(ctx, signal);
    JS_FreeValue(ctx, obj);
    return rs;
}

static JSValue m_top(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    uint32_t n = 0, l = 0;
    THIS(s);
    if (msg_arg(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, "msg", 1, &n) || msg_arg(ctx, argc > 1 ? argv[1] : JS_UNDEFINED, "lines", 0, &l))
        return JS_EXCEPTION;
    return cmd(ctx, this_val, s, K_TOP, n, l);
}

static JSValue m_lang(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    const char* range;
    pop3_cmd_t* c;
    size_t n;
    THIS(s);
    if (argc < 1 || JS_IsUndefined(argv[0]))
        return cmd(ctx, this_val, s, K_LANG, 0, 0);
    if (!JS_IsString(argv[0]))
        return JS_ThrowTypeError(ctx, "POP3: range must be a string");
    range = JS_ToCStringLen(ctx, &n, argv[0]);
    if (!range)
        return JS_EXCEPTION;
    if (!pop3_lang_range(range, n)) {
        JS_FreeCString(ctx, range);
        return JS_ThrowRangeError(ctx, "POP3: range must be \"*\" or an RFC 4647 basic language range of at most %u octets", POP3_LANG_MAX);
    }
    c = pop3_cmd_new(K_LANGN, 0);
    if (c)
        c->arg = strdup(range);
    JS_FreeCString(ctx, range);
    if (!c || !c->arg) {
        if (c)
            pop3_cmd_free(s->rt, c);
        return JS_ThrowOutOfMemory(ctx);
    }
    return run(ctx, this_val, s, c);
}

static JSValue m_noop(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    THIS(s);
    (void)argc;
    (void)argv;
    return cmd(ctx, this_val, s, K_NOOP, 0, 0);
}

static JSValue m_rset(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    THIS(s);
    (void)argc;
    (void)argv;
    return cmd(ctx, this_val, s, K_RSET, 0, 0);
}

static JSValue m_close(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    JSValue f[2], p;
    pop3_cmd_t *c, *keep = NULL, **tail = &keep;
    DynResource* res = (DynResource*)JS_GetOpaque(this_val, pop3_class_id);
    if (res && (res->closed || !res->native))
        return settled(ctx, 0, JS_UNDEFINED);
    THIS(s);
    (void)argc;
    (void)argv;
    if (JS_IsObject(s->close_p))
        return JS_DupValue(ctx, s->close_p);
    if (s->st == ST_DEAD || s->st == ST_IDLE) {
        s->st = ST_DEAD;
        return settled(ctx, 0, JS_UNDEFINED);
    }
    p = JS_NewPromiseCapability(ctx, f);
    if (JS_IsException(p))
        return p;
    s->close_p = JS_DupValue(ctx, p);
    s->close_res = f[0];
    s->close_rej = f[1];
    s->closing = 1;
    pop3_hold(ctx, this_val, s);
    if (s->rx_paused) {
        pop3_strong(s, 1);
        s->deadline_ms = dyn_timer_now_ms() + s->command_ms;
    }
    pop3_enter(s);
    while ((c = s->qh) != NULL) {
        s->qh = c->next;
        c->next = NULL;
        if (c->fl & CF_INTERNAL) {
            *tail = c;
            tail = &c->next;
            continue;
        }
        pop3_settle(s, c, 1, take_exc(ctx, pop3_error(ctx, "POP3_CLOSED", "POP3: closed before the command was sent", NULL, 0)));
    }
    s->qh = keep;
    for (s->qt = keep; s->qt && s->qt->next; s->qt = s->qt->next)
        ;
    if (s->st != ST_READY)
        pop3_kill(s, "POP3_CLOSED", "POP3: closed");
    else if ((c = pop3_cmd_new(K_QUIT, CF_BARRIER)) == NULL)
        pop3_kill(s, "POP3_CLOSED", "POP3: closed");
    else {
        pop3_enqueue(s, c, 0);
        s->st = ST_QUIT;
        s->quit_wait = 1;
        pop3_pump(s);
    }
    pop3_leave(s);
    return p;
}

static JSValue m_dispose(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    DynResource* r = (DynResource*)JS_GetOpaque(this_val, pop3_class_id);
    void* native;
    (void)argc;
    (void)argv;
    if (!r)
        return JS_ThrowTypeError(ctx, "not a Pop3Client");
    if (r->closed || !r->native)
        return JS_UNDEFINED;
    native = r->native;
    dyn_res_mark_closed(JS_GetRuntime(ctx), this_val, pop3_class_id);
    r->dispose = NULL;
    pop3_dispose(native);
    return JS_UNDEFINED;
}

static JSValue g_closed(JSContext* ctx, JSValueConst this_val)
{
    DynResource* r = (DynResource*)JS_GetOpaque(this_val, pop3_class_id);
    if (!r)
        return JS_ThrowTypeError(ctx, "not a Pop3Client");
    return JS_NewBool(ctx, r->closed || !r->native || ((pop3_t*)r->native)->st == ST_DEAD);
}

static JSValue g_caps(JSContext* ctx, JSValueConst this_val)
{
    THIS(s);
    return JS_IsObject(s->caps_v) ? JS_DupValue(ctx, s->caps_v) : JS_NULL;
}

static JSValue m_stats(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    JSValue o;
    THIS(s);
    (void)argc;
    (void)argv;
    o = JS_NewObject(ctx);
    if (JS_IsException(o))
        return o;
    if (JS_DefinePropertyValueStr(ctx, o, "commands", JS_NewFloat64(ctx, (double)s->commands), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, o, "bytesIn", JS_NewFloat64(ctx, (double)s->bytes_in), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, o, "bytesOut", JS_NewFloat64(ctx, (double)s->bytes_out), JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, o);
        return JS_EXCEPTION;
    }
    return o;
}

static const JSCFunctionListEntry pop3_proto[] = {
    JS_CFUNC_DEF("connect", 0, m_connect),
    JS_CFUNC_DEF("stat", 0, m_stat),
    JS_CFUNC_DEF("list", 1, m_list),
    JS_CFUNC_DEF("uidl", 1, m_uidl),
    JS_CFUNC_DEF("retr", 1, m_retr),
    JS_CFUNC_DEF("retrStream", 1, m_retr_stream),
    JS_CFUNC_DEF("top", 2, m_top),
    JS_CFUNC_DEF("dele", 1, m_dele),
    JS_CFUNC_DEF("lang", 1, m_lang),
    JS_CFUNC_DEF("noop", 0, m_noop),
    JS_CFUNC_DEF("rset", 0, m_rset),
    JS_CFUNC_DEF("stats", 0, m_stats),
    JS_CFUNC_DEF("close", 0, m_close),
    JS_CFUNC_DEF("[Symbol.asyncDispose]", 0, m_close),
    JS_CFUNC_DEF("dispose", 0, m_dispose),
    JS_CFUNC_DEF("[Symbol.dispose]", 0, m_dispose),
    JS_CGETSET_DEF("closed", g_closed, NULL),
    JS_CGETSET_DEF("capabilities", g_caps, NULL),
};

static const JSClassDef pop3_class = {
    "Pop3Client",
    .finalizer = pop3_finalizer,
    .gc_mark = pop3_gc_mark,
};

static int pop3_register(JSContext* ctx, JSModuleDef* m)
{
    if (dyn_class_ensure(ctx, &rs_class_id, &rs_class) < 0)
        return -1;
    return dyn_register_class(ctx, m, &pop3_class_id, &pop3_class, pop3_proto, countof(pop3_proto), pop3_ctor, "Pop3Client") < 0 ? -1 : 0;
}

int js_nat_init_pop3(JSContext* ctx)
{
    JSModuleDef* m = JS_NewCModule(ctx, "dyna:pop3", pop3_register);
    if (!m)
        return -1;
    return JS_AddModuleExport(ctx, m, "Pop3Client");
}
#endif
