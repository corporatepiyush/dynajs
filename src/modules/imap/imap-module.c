#include "imap-internal.h"
#include "dyna-class.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_IMAP)
#include <math.h>
#include <stdio.h>

_Thread_local int imap_in_final;

static const char* const imap_ctor_keys[] = { "host", "port", "tls", "ca", "servername", "user", "pass", "token", "authzid", "mechanisms",
    "insecureAuth", "enable", "clientId", "connectTimeoutMs", "commandTimeoutMs", "idleRefreshMs", "scramMaxIterations", "limits", "meta" };
static const char* const imap_limit_keys[] = { "lineBytes", "literalBytes", "responseBytes", "depth", "items" };
static const char* const imap_meta_keys[] = { "pipelining", "condstore", "literalPlus", "binary", "nulInLiterals" };

static JSClassID imap_class_id, iter_class_id, idle_class_id, dl_class_id;
static int no_surrogate(const char* s, size_t n);

static void imap_strong(imap_t* s, int on)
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

static void imap_free(imap_t* s)
{
    uint32_t i;
    if (s->hooked)
        dyn_net_off_drain(s);
    if (s->aio && !s->released) {
        imap_strong(s, 0);
        dyn_net_reactor_weak_drop(s->rt);
    }
#ifdef CONFIG_TLS
    if (s->tls_ctx)
        dyn_tls_ctx_free(s->tls_ctx);
#endif
    imap_eng_free(&s->eng);
    wipe_free(s->eng.pass);
    wipe_free(s->eng.token);
    free(s->eng.user);
    free(s->eng.authzid);
    free(s->host);
    free(s->ca);
    free(s->servername);
    free(s->byetext);
    for (i = 0; i < s->nid * 2; i++)
        free(s->id_kv[i]);
    free(s->id_kv);
    imap_caps_clear(s);
    dyn_sb_free(&s->inq[0]);
    dyn_sb_free(&s->inq[1]);
    free(s);
}

void imap_enter(imap_t* s)
{
    s->cb_depth++;
}

void imap_leave(imap_t* s)
{
    if (s->cb_depth == 1)
        imap_run_parked(s);
    if (--s->cb_depth == 0 && s->refs == 0)
        imap_free(s);
}

static void imap_sweep(JSContext* ctx, JSRuntime* rt, void* opaque)
{
    imap_t* s = (imap_t*)opaque;
    JSValue v;
    (void)ctx;
    if (!s->self_held)
        return;
    v = s->self;
    s->self = JS_UNDEFINED;
    s->self_held = 0;
    imap_strong(s, 0);
    JS_FreeValueRT(rt, v);
}

static void imap_hold(JSContext* ctx, JSValueConst obj, imap_t* s)
{
    if (s->self_held || s->st == ST_DEAD)
        return;
    s->self = JS_DupValue(ctx, obj);
    s->self_held = 1;
    imap_strong(s, 1);
    JS_AddShutdownSweep(s->rt, imap_sweep, s);
}

void imap_release_if_idle(imap_t* s)
{
    JSValue v;
    if (!s->self_held || imap_in_final || s->busy || s->fh || s->qh || s->idle_want || s->st == ST_CONNECTING || s->st == ST_SETUP || s->st == ST_LOGOUT)
        return;
    v = s->self;
    s->self = JS_UNDEFINED;
    s->self_held = 0;
    imap_strong(s, 0);
    JS_RemoveShutdownSweep(s->rt, imap_sweep, s);
    JS_FreeValueRT(s->rt, v);
}

static void imap_dispose(void* native)
{
    imap_t* s = (imap_t*)native;
    if (!s)
        return;
    imap_enter(s);
    imap_kill(s, "IMAP_CLOSED", "IMAP: client closed");
    imap_idle_silent(s);
    JS_FreeValueRT(s->rt, s->onevent);
    JS_FreeValueRT(s->rt, s->selv);
    JS_FreeValueRT(s->rt, s->conn_p);
    JS_FreeValueRT(s->rt, s->close_res);
    JS_FreeValueRT(s->rt, s->close_p);
    s->onevent = s->selv = s->conn_p = s->close_res = s->close_p = JS_UNDEFINED;
    if (s->self_held) {
        JSValue v = s->self;
        s->self = JS_UNDEFINED;
        s->self_held = 0;
        imap_strong(s, 0);
        JS_RemoveShutdownSweep(s->rt, imap_sweep, s);
        JS_FreeValueRT(s->rt, v);
    }
    if (s->hooked) {
        dyn_net_off_drain(s);
        s->hooked = 0;
    }
    s->refs--;
    imap_leave(s);
}

static void imap_finalizer(JSRuntime* rt, JSValue val)
{
    imap_in_final++;
    dyn_res_finalizer(rt, val);
    imap_in_final--;
}

static void imap_gc_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark_func)
{
    DynResource* res = (DynResource*)JS_GetOpaque(val, imap_class_id);
    imap_t* s;
    imap_cmd_t* c;
    int pass;
    if (!res || res->closed || !res->native)
        return;
    s = (imap_t*)res->native;
    JS_MarkValue(rt, s->onevent, mark_func);
    JS_MarkValue(rt, s->selv, mark_func);
    JS_MarkValue(rt, s->conn_p, mark_func);
    JS_MarkValue(rt, s->conn_res, mark_func);
    JS_MarkValue(rt, s->conn_rej, mark_func);
    JS_MarkValue(rt, s->close_res, mark_func);
    JS_MarkValue(rt, s->close_p, mark_func);
    JS_MarkValue(rt, s->idle_h, mark_func);
    JS_MarkValue(rt, s->idle_p0, mark_func);
    JS_MarkValue(rt, s->idle_res, mark_func);
    JS_MarkValue(rt, s->idle_rej, mark_func);
    for (pass = 0; pass < 2; pass++)
        for (c = pass ? s->qh : s->fh; c; c = c->next) {
            JS_MarkValue(rt, c->resolve, mark_func);
            JS_MarkValue(rt, c->reject, mark_func);
            JS_MarkValue(rt, c->acc, mark_func);
            JS_MarkValue(rt, c->iter, mark_func);
            JS_MarkValue(rt, c->res, mark_func);
        }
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
        JS_ThrowTypeError(ctx, "IMAP: option '%s' must be a string", k);
        *bad = 1;
        return NULL;
    }
    s = JS_ToCStringLen(ctx, &n, v);
    JS_FreeValue(ctx, v);
    if (!s) {
        *bad = 1;
        return NULL;
    }
    if (memchr(s, 0, n) || memchr(s, '\r', n) || memchr(s, '\n', n) || mailk_utf8_len((const uint8_t*)s, n) < 0 || !no_surrogate(s, n)) {
        JS_ThrowTypeError(ctx, "IMAP: option '%s' contains NUL, CR, LF or invalid UTF-16", k);
        *bad = 1;
    } else if (!(out = strdup(s))) {
        JS_ThrowOutOfMemory(ctx);
        *bad = 1;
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
    if (!JS_IsNumber(v)) {
        JS_FreeValue(ctx, v);
        JS_ThrowTypeError(ctx, "IMAP: option '%s' must be a number", k);
        *bad = 1;
        return dflt;
    }
    if (JS_ToFloat64(ctx, &d, v) < 0 || !(d >= (double)lo && d <= (double)hi) || d != floor(d)) {
        JS_FreeValue(ctx, v);
        if (!JS_HasException(ctx))
            JS_ThrowRangeError(ctx, "IMAP: option '%s' must be an integer in %lld..%lld", k, (long long)lo, (long long)hi);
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

static int for_each_str(JSContext* ctx, JSValueConst o, const char* k, int (*fn)(JSContext*, imap_t*, const char*), imap_t* s, int* present)
{
    JSValue v = JS_GetPropertyStr(ctx, o, k);
    uint32_t n = 0, i;
    int rc = 0;
    *present = 0;
    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v))
        return 0;
    *present = 1;
    if (!JS_IsArray(ctx, v)) {
        JS_FreeValue(ctx, v);
        JS_ThrowTypeError(ctx, "IMAP: option '%s' must be an array of strings", k);
        return -1;
    }
    if (dyn_js_len_u32(ctx, v, &n)) {
        JS_FreeValue(ctx, v);
        return -1;
    }
    for (i = 0; i < n && !rc; i++) {
        JSValue e = JS_GetPropertyUint32(ctx, v, i);
        const char* es;
        if (JS_IsException(e)) {
            rc = -1;
            break;
        }
        if (!JS_IsString(e)) {
            JS_FreeValue(ctx, e);
            JS_ThrowTypeError(ctx, "IMAP: option '%s' must be an array of strings", k);
            rc = -1;
            break;
        }
        es = JS_ToCString(ctx, e);
        JS_FreeValue(ctx, e);
        if (!es) {
            rc = -1;
            break;
        }
        rc = fn(ctx, s, es);
        JS_FreeCString(ctx, es);
    }
    JS_FreeValue(ctx, v);
    return rc;
}

static int mech_one(JSContext* ctx, imap_t* s, const char* m)
{
    static const struct {
        const char* n;
        unsigned b;
    } t[] = { { "PLAIN", MAILK_MECH_PLAIN }, { "LOGIN", MAILK_MECH_LOGIN }, { "XOAUTH2", MAILK_MECH_XOAUTH2 }, { "OAUTHBEARER", MAILK_MECH_OAUTHBEARER },
        { "SCRAM-SHA-1", MAILK_MECH_SCRAM_SHA1 }, { "SCRAM-SHA-256", MAILK_MECH_SCRAM_SHA256 }, { "SCRAM-SHA-512", MAILK_MECH_SCRAM_SHA512 } };
    size_t k;
    for (k = 0; k < countof(t); k++)
        if (!strcmp(m, t[k].n)) {
            s->mechs |= t[k].b;
            return 0;
        }
    JS_ThrowRangeError(ctx, "IMAP: unknown SASL mechanism '%s'", m);
    return -1;
}

static int enable_one(JSContext* ctx, imap_t* s, const char* m)
{
    if (!strcmp(m, "CONDSTORE"))
        s->want_enable |= EN_CONDSTORE;
    else if (!strcmp(m, "UTF8=ACCEPT"))
        s->want_enable |= EN_UTF8;
    else if (!strcmp(m, "QRESYNC"))
        s->want_enable |= EN_QRESYNC;
    else {
        JS_ThrowRangeError(ctx, "IMAP: enable accepts 'CONDSTORE', 'QRESYNC' and 'UTF8=ACCEPT' (got '%s')", m);
        return -1;
    }
    return 0;
}

static int no_surrogate(const char* s, size_t n)
{
    size_t i;
    for (i = 0; i + 1 < n; i++)
        if ((uint8_t)s[i] == 0xED && (uint8_t)s[i + 1] >= 0xA0)
            return 0;
    return 1;
}

static int str_ok(const char* s, size_t n)
{
    return no_surrogate(s, n) && !memchr(s, 0, n) && mailk_utf8_len((const uint8_t*)s, n) >= 0;
}

static int client_id(JSContext* ctx, imap_t* s, JSValueConst o)
{
    JSValue v = JS_GetPropertyStr(ctx, o, "clientId");
    JSPropertyEnum* tab = NULL;
    uint32_t n = 0, i;
    int rc = 0;
    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v))
        return 0;
    if (!JS_IsObject(v) || JS_IsArray(ctx, v)) {
        JS_FreeValue(ctx, v);
        JS_ThrowTypeError(ctx, "IMAP: clientId must be an object of string fields");
        return -1;
    }
    if (JS_GetOwnPropertyNames(ctx, &tab, &n, v, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) < 0) {
        JS_FreeValue(ctx, v);
        return -1;
    }
    if (n > IMAP_ID_MAX) {
        JS_ThrowRangeError(ctx, "IMAP: clientId has at most 30 fields (RFC 2971)");
        rc = -1;
    } else if (n && !(s->id_kv = (char**)calloc(n, 2 * sizeof(char*)))) {
        JS_ThrowOutOfMemory(ctx);
        rc = -1;
    }
    for (i = 0; !rc && i < n; i++) {
        JSValue kv = JS_AtomToString(ctx, tab[i].atom), vv;
        const char *ks = NULL, *vs = NULL;
        size_t kn = 0, vn = 0;
        if (JS_IsException(kv)) {
            rc = -1;
            break;
        }
        ks = JS_ToCStringLen(ctx, &kn, kv);
        JS_FreeValue(ctx, kv);
        vv = ks ? JS_GetProperty(ctx, v, tab[i].atom) : JS_EXCEPTION;
        if (!ks || JS_IsException(vv))
            rc = -1;
        else if (!JS_IsString(vv)) {
            JS_ThrowTypeError(ctx, "IMAP: clientId values must be strings");
            rc = -1;
        } else if (!(vs = JS_ToCStringLen(ctx, &vn, vv)))
            rc = -1;
        else if (!kn || kn > 30 || vn > 1024 || !str_ok(ks, kn) || !str_ok(vs, vn) || memchr(ks, '\r', kn) || memchr(ks, '\n', kn) || memchr(vs, 13, vn) || memchr(vs, 10, vn)) {
            JS_ThrowRangeError(ctx, "IMAP: clientId fields are 1..30 octets, values at most 1024, no NUL, CR or LF (RFC 2971)");
            rc = -1;
        } else if (!(s->id_kv[2 * i] = strdup(ks)) || !(s->id_kv[2 * i + 1] = strdup(vs))) {
            free(s->id_kv[2 * i]);
            s->id_kv[2 * i] = NULL;
            JS_ThrowOutOfMemory(ctx);
            rc = -1;
        } else
            s->nid = i + 1;
        if (ks)
            JS_FreeCString(ctx, ks);
        if (vs)
            JS_FreeCString(ctx, vs);
        JS_FreeValue(ctx, vv);
    }
    JS_FreePropertyEnum(ctx, tab, n);
    JS_FreeValue(ctx, v);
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
        JS_ThrowTypeError(ctx, "IMAP: option '%s' must be an object", k);
        return -1;
    }
    if (dyn_opts_strict(ctx, v, keys, nk)) {
        JS_FreeValue(ctx, v);
        return -1;
    }
    *out = v;
    return 0;
}

static JSValue imap_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    JSValueConst o = argc > 0 ? argv[0] : JS_UNDEFINED;
    imap_t* s;
    imapk_cfg_t cfg;
    char* tls = NULL;
    JSValue lim = JS_UNDEFINED, meta = JS_UNDEFINED;
    int bad = 0, present = 0;
    if (!JS_IsObject(o))
        return JS_ThrowTypeError(ctx, "ImapClient: expects an options object with at least host");
    if (dyn_opts_strict(ctx, o, imap_ctor_keys, (int)countof(imap_ctor_keys)))
        return JS_EXCEPTION;
    s = (imap_t*)calloc(1, sizeof *s);
    if (!s)
        return JS_ThrowOutOfMemory(ctx);
    s->ctx = ctx;
    s->rt = JS_GetRuntime(ctx);
    s->refs = 1;
    s->fd = -1;
    s->self = s->onevent = s->conn_p = s->conn_res = s->conn_rej = s->close_res = s->close_p = JS_UNDEFINED;
    s->idle_h = s->idle_p0 = s->idle_res = s->idle_rej = JS_UNDEFINED;
    s->selv = JS_NULL;
    s->pipelining = s->condstore = s->litplus = s->binary = 1;
    s->want_enable = EN_CONDSTORE | EN_UTF8;
    dyn_sb_init(&s->inq[0]);
    dyn_sb_init(&s->inq[1]);
    imapk_cfg_default(&cfg);
    s->host = opt_str(ctx, o, "host", &bad);
    tls = opt_str(ctx, o, "tls", &bad);
    s->ca = opt_str(ctx, o, "ca", &bad);
    s->servername = opt_str(ctx, o, "servername", &bad);
    s->eng.user = opt_str(ctx, o, "user", &bad);
    s->eng.pass = opt_str(ctx, o, "pass", &bad);
    s->eng.token = opt_str(ctx, o, "token", &bad);
    s->eng.authzid = opt_str(ctx, o, "authzid", &bad);
    if (!bad && for_each_str(ctx, o, "mechanisms", mech_one, s, &present))
        bad = 1;
    if (!bad && present && !s->mechs) {
        JS_ThrowRangeError(ctx, "IMAP: mechanisms is empty");
        bad = 1;
    }
    if (!bad && !present)
        s->mechs = MAILK_MECH_PLAIN | MAILK_MECH_LOGIN | MAILK_MECH_XOAUTH2 | MAILK_MECH_OAUTHBEARER | MAILK_MECH_SCRAM_SHA1 | MAILK_MECH_SCRAM_SHA256 | MAILK_MECH_SCRAM_SHA512;
    s->insecure_auth = opt_bool(ctx, o, "insecureAuth", 0, &bad);
    if (!bad) {
        unsigned keep = s->want_enable;
        s->want_enable = 0;
        if (for_each_str(ctx, o, "enable", enable_one, s, &present))
            bad = 1;
        else if (!present)
            s->want_enable = keep;
    }
    if (!bad && client_id(ctx, s, o))
        bad = 1;
    s->tls = IMAP_TLS_STARTTLS;
    if (!bad && tls) {
        if (!strcmp(tls, "starttls"))
            s->tls = IMAP_TLS_STARTTLS;
        else if (!strcmp(tls, "implicit"))
            s->tls = IMAP_TLS_IMPLICIT;
        else if (!strcmp(tls, "none"))
            s->tls = IMAP_TLS_NONE;
        else {
            JS_ThrowRangeError(ctx, "IMAP: tls must be 'starttls', 'implicit' or 'none'");
            bad = 1;
        }
    }
    free(tls);
    if (!bad) {
        s->port = (uint16_t)opt_num(ctx, o, "port", s->tls == IMAP_TLS_IMPLICIT ? 993 : 143, 1, 65535, &bad);
        s->connect_ms = (uint64_t)opt_num(ctx, o, "connectTimeoutMs", 10000, 1, 3600000, &bad);
        s->command_ms = (uint64_t)opt_num(ctx, o, "commandTimeoutMs", 120000, 1, 3600000, &bad);
        s->idle_ms = (uint64_t)opt_num(ctx, o, "idleRefreshMs", 1680000, 1000, 1740000, &bad);
        s->eng.scram_max = (uint32_t)opt_num(ctx, o, "scramMaxIterations", MAILK_SCRAM_ITER_MAX, MAILK_SCRAM_ITER_MIN, MAILK_SCRAM_ITER_MAX, &bad);
    }
    if (!bad && sub_bag(ctx, o, "limits", imap_limit_keys, (int)countof(imap_limit_keys), &lim))
        bad = 1;
    if (!bad && JS_IsObject(lim)) {
        cfg.line_max = (size_t)opt_num(ctx, lim, "lineBytes", (int64_t)cfg.line_max, 1024, 16777216, &bad);
        cfg.literal_max = (uint64_t)opt_num(ctx, lim, "literalBytes", (int64_t)cfg.literal_max, 0, 4294967296LL, &bad);
        cfg.resp_max = (uint64_t)opt_num(ctx, lim, "responseBytes", (int64_t)cfg.resp_max, 4096, 8589934592LL, &bad);
        cfg.depth_max = (uint32_t)opt_num(ctx, lim, "depth", cfg.depth_max, 1, 1024, &bad);
        cfg.items_max = (uint32_t)opt_num(ctx, lim, "items", cfg.items_max, 16, 100000000, &bad);
    }
    JS_FreeValue(ctx, lim);
    if (!bad && sub_bag(ctx, o, "meta", imap_meta_keys, (int)countof(imap_meta_keys), &meta))
        bad = 1;
    if (!bad && JS_IsObject(meta)) {
        s->pipelining = opt_bool(ctx, meta, "pipelining", 1, &bad);
        s->condstore = opt_bool(ctx, meta, "condstore", 1, &bad);
        s->litplus = opt_bool(ctx, meta, "literalPlus", 1, &bad);
        s->binary = opt_bool(ctx, meta, "binary", 1, &bad);
        s->litnul = opt_bool(ctx, meta, "nulInLiterals", 0, &bad);
    }
    JS_FreeValue(ctx, meta);
#ifndef CONFIG_TLS
    if (!bad && s->tls != IMAP_TLS_NONE) {
        imap_free(s);
        return dyn_tls_missing(ctx, "ImapClient", "tls");
    }
#endif
    if (!bad && !s->host) {
        JS_ThrowTypeError(ctx, "ImapClient: host is required");
        bad = 1;
    }
    if (!bad && ((s->eng.user && !s->eng.pass && !s->eng.token) || ((s->eng.pass || s->eng.token) && !s->eng.user))) {
        JS_ThrowTypeError(ctx, "ImapClient: authentication needs user with pass or token");
        bad = 1;
    }
    if (bad) {
        imap_free(s);
        return JS_EXCEPTION;
    }
    if (!s->condstore)
        s->want_enable &= ~(EN_CONDSTORE | EN_QRESYNC);
    s->eng.host = s->host;
    s->eng.port = s->port;
    imap_eng_init(&s->eng, &cfg);
    s->aio = dyn_net_reactor_acquire(ctx);
    if (!s->aio) {
        s->released = 1;
        s->eng.host = NULL;
        imap_free(s);
        return dyn_net_throw_no_reactor(ctx, "ImapClient");
    }
    dyn_net_reactor_weak_hold();
    dyn_net_reactor_release_rt(s->rt);
    if (dyn_net_on_drain(imap_tick, s) == 0)
        s->hooked = 1;
    return dyn_res_wrap(ctx, new_target, imap_class_id, s, imap_dispose);
}

static imap_t* imap_this(JSContext* ctx, JSValueConst this_val)
{
    return (imap_t*)dyn_res_native(ctx, this_val, imap_class_id);
}

static imap_t* imap_held(JSContext* ctx, JSValueConst this_val)
{
    DynResource* r = dyn_res_get(ctx, this_val, imap_class_id);
    if (!r)
        return NULL;
    dyn_res_hold(ctx, r);
    return (imap_t*)r->native;
}

static JSValue settled(JSContext* ctx, int reject, JSValue v)
{
    JSValue f[2], p = JS_NewPromiseCapability(ctx, f), r;
    if (JS_IsException(p)) {
        JS_FreeValue(ctx, v);
        return p;
    }
    r = JS_Call(ctx, f[reject ? 1 : 0], JS_UNDEFINED, 1, (JSValueConst*)&v);
    JS_FreeValue(ctx, r);
    JS_FreeValue(ctx, v);
    JS_FreeValue(ctx, f[0]);
    JS_FreeValue(ctx, f[1]);
    return p;
}

static JSValue closed_err(JSContext* ctx, imap_t* s)
{
    return imap_error(ctx, "IMAP_CLOSED", s->st == ST_IDLE ? "IMAP: not connected (call connect() first)" : "IMAP: the client is closed", NULL);
}

static JSValue run(JSContext* ctx, JSValueConst this_val, imap_t* s, imap_cmd_t* c)
{
    JSValue f[2], p;
    if (s->st == ST_DEAD || s->st == ST_IDLE || s->st == ST_LOGOUT || s->closing) {
        imap_cmd_free(s->rt, c);
        return settled(ctx, 1, closed_err(ctx, s));
    }
    p = JS_NewPromiseCapability(ctx, f);
    if (JS_IsException(p)) {
        imap_cmd_free(s->rt, c);
        return p;
    }
    c->resolve = f[0];
    c->reject = f[1];
    imap_enqueue(s, c, 0);
    imap_hold(ctx, this_val, s);
    imap_enter(s);
    imap_pump(s);
    imap_leave(s);
    return p;
}

static imap_cmd_t* new_cmd(JSContext* ctx, const char* verb, int kind, unsigned fl, unsigned want)
{
    imap_cmd_t* c = imap_cmd_new(verb, kind, fl, want);
    if (!c)
        JS_ThrowOutOfMemory(ctx);
    return c;
}

static int A(JSContext* ctx, imap_cmd_t* c, int k, const char* s, size_t n)
{
    if (imap_arg(c, k, s, n)) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    return 0;
}

static int AN0(JSContext* ctx, imap_cmd_t* c, int k, uint64_t v)
{
    if (imap_arg_num(c, k, v)) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    return 0;
}

static int AS(JSContext* ctx, imap_cmd_t* c, int k, const char* s)
{
    return A(ctx, c, IA_SP, NULL, 0) || A(ctx, c, k, s, strlen(s));
}

static int AN(JSContext* ctx, imap_cmd_t* c, uint64_t v)
{
    if (imap_arg(c, IA_SP, NULL, 0) || imap_arg_num(c, IA_NUM, v)) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    return 0;
}

static int arg_str(JSContext* ctx, imap_cmd_t* c, int k, JSValueConst v, const char* what, int sp)
{
    const char* s;
    size_t n;
    int rc;
    if (!JS_IsString(v)) {
        JS_ThrowTypeError(ctx, "IMAP: %s must be a string", what);
        return -1;
    }
    s = JS_ToCStringLen(ctx, &n, v);
    if (!s)
        return -1;
    if (!str_ok(s, n) || (k == IA_MBOX && n > 65535)) {
        JS_FreeCString(ctx, s);
        JS_ThrowTypeError(ctx, "IMAP: %s contains NUL or invalid UTF-16 (or is over 65535 octets)", what);
        return -1;
    }
    rc = (sp && A(ctx, c, IA_SP, NULL, 0)) || A(ctx, c, k, s, n) ? -1 : 0;
    JS_FreeCString(ctx, s);
    return rc;
}

static int atom_ok(const char* s, size_t n, int flag)
{
    size_t i = 0;
    if (flag && n >= 2 && s[0] == '\\')
        i = 1;
    if (i == n)
        return 0;
    for (; i < n; i++)
        if (!imapk_atom_char((uint8_t)s[i]))
            return 0;
    return 1;
}

static int arg_flag(JSContext* ctx, imap_cmd_t* c, JSValueConst v, int sp)
{
    const char* s;
    size_t n;
    int rc;
    if (!JS_IsString(v)) {
        JS_ThrowTypeError(ctx, "IMAP: a flag must be a string");
        return -1;
    }
    s = JS_ToCStringLen(ctx, &n, v);
    if (!s)
        return -1;
    if (!atom_ok(s, n, 1)) {
        JS_FreeCString(ctx, s);
        JS_ThrowTypeError(ctx, "IMAP: a flag is an atom or \\atom (no SP, NUL, CR, LF, ( ) { %% * \" \\ ])");
        return -1;
    }
    rc = (sp && A(ctx, c, IA_SP, NULL, 0)) || A(ctx, c, IA_FLAG, s, n) ? -1 : 0;
    JS_FreeCString(ctx, s);
    return rc;
}

static int arg_flags(JSContext* ctx, imap_cmd_t* c, JSValueConst v)
{
    uint32_t n = 0, i;
    if (!JS_IsArray(ctx, v)) {
        JS_ThrowTypeError(ctx, "IMAP: flags must be an array of strings");
        return -1;
    }
    if (dyn_js_len_u32(ctx, v, &n))
        return -1;
    if (n > 1024) {
        JS_ThrowRangeError(ctx, "IMAP: at most 1024 flags");
        return -1;
    }
    if (A(ctx, c, IA_OPEN, NULL, 0))
        return -1;
    for (i = 0; i < n; i++) {
        JSValue e = JS_GetPropertyUint32(ctx, v, i);
        int rc;
        if (JS_IsException(e))
            return -1;
        rc = arg_flag(ctx, c, e, i > 0);
        JS_FreeValue(ctx, e);
        if (rc)
            return -1;
    }
    return A(ctx, c, IA_CLOSE, NULL, 0);
}

static int u32cmp(const void* a, const void* b)
{
    uint32_t x = *(const uint32_t*)a, y = *(const uint32_t*)b;
    return x < y ? -1 : x > y;
}

static int set_ranges(imap_cmd_t* c, const uint32_t* u, size_t n)
{
    size_t i, k = 0;
    c->set = (imapk_range_t*)malloc((n ? n : 1) * sizeof *c->set);
    if (!c->set)
        return -1;
    for (i = 0; i < n; i++) {
        if (k && c->set[k - 1].hi + 1u == u[i] && u[i] != 0)
            c->set[k - 1].hi = u[i];
        else {
            c->set[k].lo = c->set[k].hi = u[i];
            k++;
        }
    }
    c->nset = k;
    return 0;
}

static char* seq_fmt(const uint32_t* u, size_t n)
{
    dyn_sb_t b;
    size_t i = 0;
    char t[32];
    dyn_sb_init(&b);
    while (i < n) {
        size_t j = i;
        while (j + 1 < n && u[j + 1] == u[j] + 1u)
            j++;
        if (j > i)
            snprintf(t, sizeof t, "%s%u:%u", i ? "," : "", (unsigned)u[i], (unsigned)u[j]);
        else
            snprintf(t, sizeof t, "%s%u", i ? "," : "", (unsigned)u[i]);
        dyn_sb_puts(&b, t);
        i = j + 1;
    }
    dyn_sb_putc(&b, 0);
    if (b.oom) {
        dyn_sb_free(&b);
        return NULL;
    }
    return b.p;
}

static int imap_number(JSContext* ctx, JSValueConst v, const char* what, double* out)
{
    if (!JS_IsNumber(v) && !JS_IsUndefined(v)) {
        JS_ThrowTypeError(ctx, "IMAP: %s must be a number", what);
        return -1;
    }
    return JS_ToFloat64(ctx, out, v);
}

static int arg_seq(JSContext* ctx, imap_t* s, imap_cmd_t* c, JSValueConst v, int fl, int keep)
{
    imap_arg_t* a;
    if (JS_IsString(v)) {
        size_t n, nr = 0;
        const char* str = JS_ToCStringLen(ctx, &n, v);
        imapk_range_t one;
        int rc;
        if (!str)
            return -1;
        rc = n <= 65536 ? imapk_seqset_parse(str, n, (fl & 2 ? 0u : IMAPK_SEQ_STAR) | (fl & 1 ? IMAPK_SEQ_DOLLAR : 0u), &one, 1, &nr) : IMAPK_EBAD;
        if (rc != IMAPK_OK && rc != IMAPK_SEQ_LAST) {
            JS_FreeCString(ctx, str);
            JS_ThrowTypeError(ctx, "IMAP: not a sequence set (RFC 9051 sequence-set, e.g. '1:5,7,9:*')");
            return -1;
        }
        if (rc == IMAPK_SEQ_LAST || memchr(str, '*', n))
            c->anyset = 1;
        else {
            c->set = (imapk_range_t*)malloc(nr * sizeof *c->set);
            if (!c->set) {
                JS_FreeCString(ctx, str);
                JS_ThrowOutOfMemory(ctx);
                return -1;
            }
            imapk_seqset_parse(str, n, IMAPK_SEQ_STAR, c->set, nr, &c->nset);
            if (fl & 4) {
                size_t q;
                for (q = 0; q < c->nset; q++)
                    if (c->set[q].lo > c->set[q].hi || (q && c->set[q].lo <= c->set[q - 1].hi)) {
                        JS_FreeCString(ctx, str);
                        JS_ThrowRangeError(ctx, "IMAP: QRESYNC sequence-match sets are in ascending order (RFC 7162 3.2.5.2)");
                        return -1;
                    }
            }
        }
        if (keep && !(c->name = strdup(str))) {
            JS_FreeCString(ctx, str);
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        rc = A(ctx, c, IA_SP, NULL, 0) || A(ctx, c, IA_SEQ, str, n);
        JS_FreeCString(ctx, str);
        return rc ? -1 : 0;
    }
    {
        uint32_t* u = NULL;
        uint32_t n = 0, i, k;
        int ta = JS_GetBufferKind(v) == JS_BUFFER_KIND_VIEW;
        if (JS_IsNumber(v))
            n = 1;
        else if ((ta || JS_IsArray(ctx, v)) && dyn_js_len_u32(ctx, v, &n))
            return -1;
        else if (!ta && !JS_IsArray(ctx, v)) {
            JS_ThrowTypeError(ctx, "IMAP: a sequence set is a number, a string, a Uint32Array or an array of numbers");
            return -1;
        }
        if (!n || n > s->eng.cfg.items_max) {
            JS_ThrowRangeError(ctx, "IMAP: a sequence set needs 1..limits.items numbers");
            return -1;
        }
        if (!(u = (uint32_t*)malloc(n * sizeof *u))) {
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        for (i = 0; i < n; i++) {
            JSValue e = JS_IsNumber(v) ? JS_DupValue(ctx, v) : JS_GetPropertyUint32(ctx, v, i);
            double d;
            if (JS_IsException(e) || imap_number(ctx, e, "a sequence number or UID", &d) < 0) {
                JS_FreeValue(ctx, e);
                free(u);
                return -1;
            }
            JS_FreeValue(ctx, e);
            if (!(d >= 1 && d <= 4294967295.0 && d == floor(d))) {
                free(u);
                JS_ThrowRangeError(ctx, "IMAP: sequence numbers and UIDs are integers in 1..4294967295");
                return -1;
            }
            u[i] = (uint32_t)d;
        }
        qsort(u, n, sizeof *u, u32cmp);
        for (i = 1, k = 1; i < n; i++)
            if (u[i] != u[k - 1])
                u[k++] = u[i];
        if (set_ranges(c, u, k) || (keep && !(c->name = seq_fmt(u, k))) || imap_arg(c, IA_SP, NULL, 0) || imap_arg(c, IA_SEQ, NULL, 0)) {
            free(u);
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        a = &c->args[c->nargs - 1];
        a->u = u;
        a->n = k;
        return 0;
    }
}

static JSValue get_opts(JSContext* ctx, int argc, JSValueConst* argv, int i, const char* const* keys, int nk, const char* fn)
{
    JSValueConst o = argc > i ? argv[i] : JS_UNDEFINED;
    if (JS_IsUndefined(o) || JS_IsNull(o))
        return JS_NewObject(ctx);
    if (!JS_IsObject(o)) {
        JS_ThrowTypeError(ctx, "%s: options must be an object", fn);
        return JS_EXCEPTION;
    }
    if (dyn_opts_strict(ctx, o, keys, nk))
        return JS_EXCEPTION;
    return JS_DupValue(ctx, o);
}

#define THIS(s)                          \
    imap_t* s = imap_this(ctx, this_val); \
    if (!s)                              \
    return JS_EXCEPTION

#define THIS_HELD(s)                     \
    imap_t* s = imap_held(ctx, this_val); \
    if (!s)                              \
    return JS_EXCEPTION

static JSValue m_connect(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    JSValue f[2];
    THIS(s);
    (void)argc;
    (void)argv;
    if (s->st == ST_READY)
        return settled(ctx, 0, JS_UNDEFINED);
    if (s->st == ST_DEAD || s->closing || s->st == ST_LOGOUT)
        return settled(ctx, 1, imap_error(ctx, "IMAP_CLOSED", "IMAP: the client is closed", NULL));
    if (JS_IsObject(s->conn_p))
        return JS_DupValue(ctx, s->conn_p);
    s->conn_p = JS_NewPromiseCapability(ctx, f);
    if (JS_IsException(s->conn_p)) {
        s->conn_p = JS_UNDEFINED;
        return JS_EXCEPTION;
    }
    s->conn_res = f[0];
    s->conn_rej = f[1];
    imap_hold(ctx, this_val, s);
    imap_enter(s);
    imap_open(s);
    imap_leave(s);
    return JS_DupValue(ctx, s->conn_p);
}

static const char oom_msg[] = "IMAP: out of memory";

static JSValue simple(JSContext* ctx, JSValueConst this_val, imap_t* s, const char* verb, int kind, unsigned fl, unsigned want, const char* (*shape)(imap_t*, imap_cmd_t*))
{
    imap_cmd_t* c = new_cmd(ctx, verb, kind, fl, want);
    if (!c)
        return JS_EXCEPTION;
    c->shape = shape;
    return run(ctx, this_val, s, c);
}

static const char* shape_ns(imap_t* s, imap_cmd_t* c)
{
    (void)c;
    return s->capfl & CAP_NAMESPACE ? NULL : "IMAP: namespaces needs NAMESPACE or IMAP4rev2";
}

static const char* shape_unselect(imap_t* s, imap_cmd_t* c)
{
    (void)c;
    return s->capfl & CAP_UNSELECT ? NULL : "IMAP: the server offers neither IMAP4rev2 nor UNSELECT (CLOSE would expunge)";
}

static JSValue m_noop(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    THIS(s);
    (void)argc;
    (void)argv;
    return simple(ctx, this_val, s, "NOOP", K_NOOP, 0, 0, NULL);
}

static JSValue m_namespaces(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    THIS(s);
    (void)argc;
    (void)argv;
    return simple(ctx, this_val, s, "NAMESPACE", K_NS, 0, W_NS, shape_ns);
}

static JSValue mbox_cmd(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, const char* verb, int nmb)
{
    imap_cmd_t* c;
    int i;
    THIS(s);
    if (!(c = new_cmd(ctx, verb, K_SIMPLE, 0, 0)))
        return JS_EXCEPTION;
    for (i = 0; i < nmb; i++)
        if (arg_str(ctx, c, IA_MBOX, argc > i ? argv[i] : JS_UNDEFINED, nmb < 2 ? "mailbox" : i ? "rename(to): mailbox" : "rename(from): mailbox", 1)) {
            imap_cmd_free(s->rt, c);
            return JS_EXCEPTION;
        }
    return run(ctx, this_val, s, c);
}

static JSValue m_delete(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    return mbox_cmd(ctx, this_val, argc, argv, "DELETE", 1);
}

static JSValue m_rename(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    return mbox_cmd(ctx, this_val, argc, argv, "RENAME", 2);
}

static JSValue m_subscribe(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    return mbox_cmd(ctx, this_val, argc, argv, "SUBSCRIBE", 1);
}

static JSValue m_unsubscribe(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    return mbox_cmd(ctx, this_val, argc, argv, "UNSUBSCRIBE", 1);
}

static const char* const special_use[] = { "\\All", "\\Archive", "\\Drafts", "\\Flagged", "\\Junk", "\\Sent", "\\Trash" };

static const char* shape_create(imap_t* s, imap_cmd_t* c)
{
    const char* f;
    if (!c->opt)
        return NULL;
    if (!(s->capfl & CAP_CREATESU))
        return "IMAP: specialUse needs CREATE-SPECIAL-USE (RFC 6154)";
    f = special_use[c->opt - 1];
    return imap_arg(c, IA_SP, NULL, 0) || imap_arg(c, IA_RAW, "(USE (", 6) || imap_arg(c, IA_FLAG, f, strlen(f)) || imap_arg(c, IA_RAW, "))", 2) ? oom_msg : NULL;
}

static JSValue m_create(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "specialUse" };
    imap_cmd_t* c;
    JSValue o, su;
    THIS_HELD(s);
    if (!(c = new_cmd(ctx, "CREATE", K_SIMPLE, 0, 0)))
        return JS_EXCEPTION;
    if (arg_str(ctx, c, IA_MBOX, argc > 0 ? argv[0] : JS_UNDEFINED, "mailbox", 1) || JS_IsException(o = get_opts(ctx, argc, argv, 1, keys, 1, "ImapClient.create"))) {
        imap_cmd_free(s->rt, c);
        return JS_EXCEPTION;
    }
    su = JS_GetPropertyStr(ctx, o, "specialUse");
    JS_FreeValue(ctx, o);
    if (JS_IsException(su)) {
        imap_cmd_free(s->rt, c);
        return JS_EXCEPTION;
    }
    if (!JS_IsUndefined(su)) {
        const char* u = JS_IsString(su) ? dyn_nat_cstring_nonul(ctx, su, "ImapClient.create: specialUse") : NULL;
        size_t k, hit = countof(special_use);
        for (k = 0; u && k < countof(special_use); k++)
            if (!strcmp(u, special_use[k]))
                hit = k;
        if (u)
            JS_FreeCString(ctx, u);
        JS_FreeValue(ctx, su);
        if (hit == countof(special_use)) {
            imap_cmd_free(s->rt, c);
            if (!JS_HasException(ctx))
                JS_ThrowRangeError(ctx, "IMAP: specialUse is one of \\All \\Archive \\Drafts \\Flagged \\Junk \\Sent \\Trash");
            return JS_EXCEPTION;
        }
        c->opt = (unsigned)hit + 1u;
    }
    c->shape = shape_create;
    return run(ctx, this_val, s, c);
}

static const struct {
    const char* key;
    const char* wire;
} status_items[] = { { "messages", "MESSAGES" }, { "unseen", "UNSEEN" }, { "uidNext", "UIDNEXT" }, { "uidValidity", "UIDVALIDITY" },
    { "deleted", "DELETED" }, { "size", "SIZE" }, { "highestModseq", "HIGHESTMODSEQ" } };

static int status_pick(JSContext* ctx, JSValueConst v, uint8_t* xi, uint8_t* nx)
{
    static const uint8_t dflt[] = { 0, 2, 3, 1 };
    uint32_t n = 0, i;
    size_t k;
    if (JS_IsUndefined(v)) {
        memcpy(xi, dflt, sizeof dflt);
        *nx = (uint8_t)sizeof dflt;
        return 0;
    }
    if (!JS_IsArray(ctx, v)) {
        JS_ThrowTypeError(ctx, "IMAP: status items must be an array");
        return -1;
    }
    if (dyn_js_len_u32(ctx, v, &n))
        return -1;
    if (!n || n > 16) {
        JS_ThrowRangeError(ctx, "IMAP: 1..16 status items");
        return -1;
    }
    for (i = 0; i < n; i++) {
        JSValue e = JS_GetPropertyUint32(ctx, v, i);
        const char* es = JS_IsException(e) ? NULL : JS_IsString(e) ? dyn_nat_cstring_nonul(ctx, e, "ImapClient.status: item") : NULL;
        size_t hit = countof(status_items);
        JS_FreeValue(ctx, e);
        for (k = 0; es && k < countof(status_items); k++)
            if (!strcmp(es, status_items[k].key))
                hit = k;
        if (es)
            JS_FreeCString(ctx, es);
        if (hit == countof(status_items)) {
            if (!JS_HasException(ctx))
                JS_ThrowRangeError(ctx, "IMAP: status items are messages, unseen, uidNext, uidValidity, deleted, size, highestModseq");
            return -1;
        }
        xi[i] = (uint8_t)hit;
    }
    *nx = (uint8_t)n;
    return 0;
}

static int status_emit(imap_cmd_t* c, const uint8_t* xi, uint8_t nx)
{
    uint8_t i;
    if (imap_arg(c, IA_OPEN, NULL, 0))
        return -1;
    for (i = 0; i < nx; i++)
        if ((i && imap_arg(c, IA_SP, NULL, 0)) || imap_arg(c, IA_ATOM, status_items[xi[i]].wire, strlen(status_items[xi[i]].wire)))
            return -1;
    return imap_arg(c, IA_CLOSE, NULL, 0);
}

static const char* status_gate(const imap_t* s, const uint8_t* xi, uint8_t nx)
{
    uint8_t i;
    for (i = 0; i < nx; i++) {
        if (xi[i] == 5 && !(s->capfl & CAP_STATUSSIZE))
            return "IMAP: status item size needs STATUS=SIZE or IMAP4rev2";
        if (xi[i] == 6 && !(s->capfl & CAP_CONDSTORE))
            return "IMAP: status item highestModseq needs CONDSTORE";
    }
    return NULL;
}

static const char* shape_status(imap_t* s, imap_cmd_t* c)
{
    return status_gate(s, c->xi, c->nx);
}

static JSValue m_status(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    imap_cmd_t* c;
    THIS_HELD(s);
    if (!(c = new_cmd(ctx, "STATUS", K_STATUS, 0, W_STATUS)))
        return JS_EXCEPTION;
    if (arg_str(ctx, c, IA_MBOX, argc > 0 ? argv[0] : JS_UNDEFINED, "mailbox", 1) || status_pick(ctx, argc > 1 ? argv[1] : JS_UNDEFINED, c->xi, &c->nx)) {
        imap_cmd_free(s->rt, c);
        return JS_EXCEPTION;
    }
    if (imap_arg(c, IA_SP, NULL, 0) || status_emit(c, c->xi, c->nx)) {
        imap_cmd_free(s->rt, c);
        return JS_ThrowOutOfMemory(ctx);
    }
    c->acc = JS_NewObject(ctx);
    c->shape = shape_status;
    return run(ctx, this_val, s, c);
}

#define LO_SUB 1u
#define LO_SPU 2u
#define LO_ST 4u

static const char* shape_list(imap_t* s, imap_cmd_t* c)
{
    int ext = (s->capfl & CAP_LISTEXT) != 0, sub = (c->opt & LO_SUB) != 0;
    int su = ext && (c->opt & LO_SPU) && (s->capfl & CAP_SPECIALUSE), ls = ext && (c->opt & LO_ST) && (s->capfl & CAP_LISTSTATUS);
    const char* why = ls ? status_gate(s, c->xi, c->nx) : NULL;
    if (why)
        return why;
    snprintf(c->verb, sizeof c->verb, "%s", sub && !ext ? "LSUB" : "LIST");
    if (sub && ext && (imap_arg_at(c, 0, IA_SP, NULL) || imap_arg_at(c, 1, IA_RAW, "(SUBSCRIBED)")))
        return oom_msg;
    if (!su && !ls)
        return NULL;
    if (imap_arg(c, IA_SP, NULL, 0) || imap_arg(c, IA_RAW, "RETURN", 6) || imap_arg(c, IA_SP, NULL, 0) || imap_arg(c, IA_OPEN, NULL, 0))
        return oom_msg;
    if (su && imap_arg(c, IA_ATOM, "SPECIAL-USE", 11))
        return oom_msg;
    if (ls && ((su && imap_arg(c, IA_SP, NULL, 0)) || imap_arg(c, IA_ATOM, "STATUS", 6) || imap_arg(c, IA_SP, NULL, 0) || status_emit(c, c->xi, c->nx)))
        return oom_msg;
    return imap_arg(c, IA_CLOSE, NULL, 0) ? oom_msg : NULL;
}

static JSValue m_list(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "subscribed", "status", "specialUse" };
    imap_cmd_t* c = NULL;
    JSValue o, st = JS_UNDEFINED, ref, pat;
    int sub, spu, bad = 0;
    THIS_HELD(s);
    ref = argc > 0 && !JS_IsUndefined(argv[0]) ? JS_DupValue(ctx, argv[0]) : JS_NewString(ctx, "");
    pat = argc > 1 && !JS_IsUndefined(argv[1]) ? JS_DupValue(ctx, argv[1]) : JS_NewString(ctx, "*");
    o = get_opts(ctx, argc, argv, 2, keys, 3, "ImapClient.list");
    if (JS_IsException(o)) {
        JS_FreeValue(ctx, ref);
        JS_FreeValue(ctx, pat);
        return o;
    }
    sub = opt_bool(ctx, o, "subscribed", 0, &bad);
    spu = opt_bool(ctx, o, "specialUse", 1, &bad);
    if (!bad) {
        st = JS_GetPropertyStr(ctx, o, "status");
        if (JS_IsException(st))
            bad = 1;
    }
    JS_FreeValue(ctx, o);
    c = bad ? NULL : new_cmd(ctx, "LIST", K_LIST, 0, W_LIST | (JS_IsUndefined(st) ? 0 : W_STATUS));
    if (!c || arg_str(ctx, c, IA_MBOX, ref, "reference", 1) || arg_str(ctx, c, IA_MBOX, pat, "pattern", 1)
        || (!JS_IsUndefined(st) && status_pick(ctx, st, c->xi, &c->nx)))
        bad = 1;
    if (!bad)
        c->opt = (sub ? LO_SUB : 0u) | (spu ? LO_SPU : 0u) | (JS_IsUndefined(st) ? 0u : LO_ST);
    JS_FreeValue(ctx, st);
    JS_FreeValue(ctx, ref);
    JS_FreeValue(ctx, pat);
    if (bad) {
        if (c)
            imap_cmd_free(s->rt, c);
        return JS_EXCEPTION;
    }
    c->acc = JS_NewArray(ctx);
    c->shape = shape_list;
    return run(ctx, this_val, s, c);
}

static const char* shape_select(imap_t* s, imap_cmd_t* c)
{
    if (c->qr)
        return s->enabled & EN_QRESYNC ? NULL : "IMAP: select qresync needs QRESYNC enabled (enable: ['QRESYNC'], RFC 7162 3.2.3)";
    if (!c->opt)
        return NULL;
    if (!s->condstore || !(s->capfl & CAP_CONDSTORE))
        return "IMAP: select condstore needs CONDSTORE (and meta.condstore)";
    if (!(s->enabled & EN_CONDSTORE))
        return imap_arg(c, IA_SP, NULL, 0) || imap_arg(c, IA_RAW, "(CONDSTORE)", 11) ? oom_msg : NULL;
    return NULL;
}

static int bigint_arg(JSContext* ctx, JSValueConst v, uint64_t* out, const char* what);

static int seq_plain(JSContext* ctx, imap_t* s, imap_cmd_t* c, JSValueConst v, int fl)
{
    imapk_range_t* keep = c->set;
    size_t keepn = c->nset;
    int keepany = c->anyset, rc;
    c->set = NULL;
    rc = arg_seq(ctx, s, c, v, fl, 0);
    free(c->set);
    c->set = keep;
    c->nset = keepn;
    c->anyset = keepany;
    return rc;
}

static int qresync_args(JSContext* ctx, imap_t* s, imap_cmd_t* c, JSValueConst q)
{
    static const char* const keys[] = { "uidValidity", "modseq", "knownUids", "seqMatch" };
    static const char* const mkeys[] = { "seqs", "uids" };
    JSValue uv = JS_UNDEFINED, ms = JS_UNDEFINED, ku = JS_UNDEFINED, sm = JS_UNDEFINED, sq = JS_UNDEFINED, su = JS_UNDEFINED;
    uint64_t mod = 0;
    double d = 0;
    int rc = -1;
    if (!JS_IsObject(q)) {
        JS_ThrowTypeError(ctx, "IMAP: qresync is { uidValidity, modseq, knownUids?, seqMatch? }");
        return -1;
    }
    if (dyn_opts_strict(ctx, q, keys, 4))
        return -1;
    uv = JS_GetPropertyStr(ctx, q, "uidValidity");
    if (JS_IsException(uv) || imap_number(ctx, uv, "qresync uidValidity", &d) < 0)
        goto out;
    if (!(d >= 1 && d <= 4294967295.0 && d == floor(d))) {
        JS_ThrowRangeError(ctx, "IMAP: qresync uidValidity is an integer in 1..4294967295");
        goto out;
    }
    ms = JS_GetPropertyStr(ctx, q, "modseq");
    if (JS_IsException(ms) || bigint_arg(ctx, ms, &mod, "qresync modseq"))
        goto out;
    if (!mod) {
        JS_ThrowRangeError(ctx, "IMAP: qresync modseq is 1..2^63-1 (RFC 7162 mod-sequence-value)");
        goto out;
    }
    ku = JS_GetPropertyStr(ctx, q, "knownUids");
    if (JS_IsException(ku))
        goto out;
    sm = JS_GetPropertyStr(ctx, q, "seqMatch");
    if (JS_IsException(sm))
        goto out;
    if (!JS_IsUndefined(sm)) {
        if (!JS_IsObject(sm)) {
            JS_ThrowTypeError(ctx, "IMAP: qresync seqMatch is { seqs, uids }");
            goto out;
        }
        if (dyn_opts_strict(ctx, sm, mkeys, 2))
            goto out;
        sq = JS_GetPropertyStr(ctx, sm, "seqs");
        if (JS_IsException(sq))
            goto out;
        su = JS_GetPropertyStr(ctx, sm, "uids");
        if (JS_IsException(su))
            goto out;
    }
    if (A(ctx, c, IA_SP, NULL, 0) || A(ctx, c, IA_RAW, "(QRESYNC (", 10) || AN0(ctx, c, IA_NUM, (uint64_t)d))
        goto out;
    if (AN(ctx, c, mod))
        goto out;
    if (!JS_IsUndefined(ku) && seq_plain(ctx, s, c, ku, 2))
        goto out;
    if (!JS_IsUndefined(sm)) {
        size_t n0;
        if (A(ctx, c, IA_SP, NULL, 0) || A(ctx, c, IA_OPEN, NULL, 0))
            goto out;
        n0 = c->nargs;
        if (seq_plain(ctx, s, c, sq, 6))
            goto out;
        if (c->nargs > n0 && c->args[n0].k == IA_SP) {
            memmove(&c->args[n0], &c->args[n0 + 1], (c->nargs - n0 - 1) * sizeof c->args[0]);
            c->nargs--;
        }
        if (seq_plain(ctx, s, c, su, 6) || A(ctx, c, IA_CLOSE, NULL, 0))
            goto out;
    }
    rc = A(ctx, c, IA_RAW, "))", 2);
out:
    JS_FreeValue(ctx, uv);
    JS_FreeValue(ctx, ms);
    JS_FreeValue(ctx, ku);
    JS_FreeValue(ctx, sm);
    JS_FreeValue(ctx, sq);
    JS_FreeValue(ctx, su);
    return rc ? -1 : 0;
}

static JSValue m_select(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "readOnly", "condstore", "qresync" };
    imap_cmd_t* c;
    JSValue o, acc, qv = JS_UNDEFINED;
    int ro, cs, bad = 0;
    THIS_HELD(s);
    o = get_opts(ctx, argc, argv, 1, keys, 3, "ImapClient.select");
    if (JS_IsException(o))
        return o;
    ro = opt_bool(ctx, o, "readOnly", 0, &bad);
    cs = opt_bool(ctx, o, "condstore", 0, &bad);
    if (!bad) {
        qv = JS_GetPropertyStr(ctx, o, "qresync");
        bad = JS_IsException(qv);
    }
    JS_FreeValue(ctx, o);
    if (bad || !(c = new_cmd(ctx, ro ? "EXAMINE" : "SELECT", K_SELECT, CF_BARRIER, W_SELECT))) {
        JS_FreeValue(ctx, qv);
        return JS_EXCEPTION;
    }
    c->opt = cs != 0;
    c->qr = !JS_IsUndefined(qv);
    c->shape = shape_select;
    if (arg_str(ctx, c, IA_MBOX, argc > 0 ? argv[0] : JS_UNDEFINED, "mailbox", 1) || (c->qr && qresync_args(ctx, s, c, qv))) {
        JS_FreeValue(ctx, qv);
        imap_cmd_free(s->rt, c);
        return JS_EXCEPTION;
    }
    JS_FreeValue(ctx, qv);
    acc = JS_NewObject(ctx);
    if (JS_IsException(acc) || JS_SetPropertyStr(ctx, acc, "name", JS_DupValue(ctx, argv[0])) < 0 || JS_SetPropertyStr(ctx, acc, "readOnly", JS_NewBool(ctx, ro)) < 0
        || JS_SetPropertyStr(ctx, acc, "exists", JS_NewInt32(ctx, 0)) < 0 || JS_SetPropertyStr(ctx, acc, "uidValidity", JS_NewInt32(ctx, 0)) < 0
        || JS_SetPropertyStr(ctx, acc, "uidNext", JS_NewInt32(ctx, 0)) < 0 || JS_SetPropertyStr(ctx, acc, "flags", JS_NewArray(ctx)) < 0
        || JS_SetPropertyStr(ctx, acc, "permanentFlags", JS_NewArray(ctx)) < 0 || JS_SetPropertyStr(ctx, acc, "highestModseq", JS_NULL) < 0) {
        JS_FreeValue(ctx, acc);
        imap_cmd_free(s->rt, c);
        return JS_EXCEPTION;
    }
    c->acc = acc;
    return run(ctx, this_val, s, c);
}

static JSValue m_unselect(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    THIS(s);
    (void)argc;
    (void)argv;
    return simple(ctx, this_val, s, "UNSELECT", K_UNSELECT, CF_BARRIER, 0, shape_unselect);
}

static int sect_ok(const char* s, size_t n, int binary)
{
    size_t i = 0;
    int part = 0;
    while (i < n && s[i] >= '1' && s[i] <= '9') {
        part = 1;
        while (i < n && s[i] >= '0' && s[i] <= '9')
            i++;
        if (i < n && s[i] == '.' && i + 1 < n && s[i + 1] >= '1' && s[i + 1] <= '9')
            i++;
        else
            break;
    }
    if (i == n)
        return 1;
    if (binary)
        return 0;
    if (part) {
        if (s[i] != '.')
            return 0;
        i++;
    }
    if ((n - i == 6 && !strncasecmp(s + i, "HEADER", 6)) || (n - i == 4 && !strncasecmp(s + i, "TEXT", 4)) || (part && n - i == 4 && !strncasecmp(s + i, "MIME", 4)))
        return 1;
    if (n - i > 15 && !strncasecmp(s + i, "HEADER.FIELDS", 13)) {
        size_t j = i + 13, k;
        if (n - j > 4 && !strncasecmp(s + j, ".NOT", 4))
            j += 4;
        if (j + 3 > n || s[j] != ' ' || s[j + 1] != '(' || s[n - 1] != ')')
            return 0;
        for (k = j + 2; k < n - 1; k++) {
            if (s[k] == ' ' && k > j + 2 && s[k - 1] != ' ' && s[k + 1] != ')')
                continue;
            if (!imapk_atom_char((uint8_t)s[k]) || s[k] == ']')
                return 0;
        }
        return n - 1 > j + 2;
    }
    return 0;
}

static int fetch_section(JSContext* ctx, imap_cmd_t* c, JSValueConst e, imapk_buf_t* seen, int* first)
{
    static const char* const keys[] = { "section", "partial", "peek", "binary" };
    JSValue sv = JS_UNDEFINED, pv = JS_UNDEFINED;
    int peek = 1, bin = 0, bad = 0;
    double po = -1, pc = -1;
    const char* ss = NULL;
    size_t sn = 0;
    char head[48];
    dyn_sb_t b;
    if (JS_IsString(e))
        sv = JS_DupValue(ctx, e);
    else if (JS_IsObject(e)) {
        if (dyn_opts_strict(ctx, e, keys, 4))
            return -1;
        sv = JS_GetPropertyStr(ctx, e, "section");
        if (JS_IsException(sv))
            return -1;
        pv = JS_GetPropertyStr(ctx, e, "partial");
        if (JS_IsException(pv)) {
            JS_FreeValue(ctx, sv);
            return -1;
        }
        peek = opt_bool(ctx, e, "peek", 1, &bad);
        bin = opt_bool(ctx, e, "binary", 0, &bad);
    } else {
        JS_ThrowTypeError(ctx, "IMAP: a fetch section is a string or { section, partial, peek, binary }");
        return -1;
    }
    if (!bad && !JS_IsString(sv)) {
        JS_ThrowTypeError(ctx, "IMAP: section must be a string");
        bad = 1;
    }
    if (!bad && !(ss = JS_ToCStringLen(ctx, &sn, sv)))
        bad = 1;
    if (!bad && (sn > 4096 || !sect_ok(ss, sn, bin))) {
        JS_ThrowTypeError(ctx, "IMAP: bad section spec (RFC 9051 section-spec: '', 1.2, HEADER, TEXT, 1.MIME, HEADER.FIELDS (A B))");
        bad = 1;
    }
    if (!bad && !JS_IsUndefined(pv)) {
        JSValue a0, a1;
        uint32_t pn = 0;
        if (!JS_IsArray(ctx, pv) || dyn_js_len_u32(ctx, pv, &pn) || pn != 2) {
            if (!JS_HasException(ctx))
                JS_ThrowTypeError(ctx, "IMAP: partial is [origin, count]");
            bad = 1;
        } else {
            a0 = JS_GetPropertyUint32(ctx, pv, 0);
            bad = JS_IsException(a0) || imap_number(ctx, a0, "partial origin", &po) < 0;
            JS_FreeValue(ctx, a0);
            if (!bad) {
                a1 = JS_GetPropertyUint32(ctx, pv, 1);
                bad = JS_IsException(a1) || imap_number(ctx, a1, "partial count", &pc) < 0;
                JS_FreeValue(ctx, a1);
            }
            if (!bad && !(po >= 0 && po <= 4294967295.0 && po == floor(po) && pc >= 1 && pc <= 9007199254740991.0 && pc == floor(pc))) {
                JS_ThrowRangeError(ctx, "IMAP: partial origin is 0..4294967295 (the reply origin is a 32-bit number, RFC 9051) and count 1..2^53-1");
                bad = 1;
            }
        }
    }
    dyn_sb_init(&b);
    if (!bad) {
        int dup = imapk_section_take(seen, ss, sn, (int64_t)po, (int64_t)pc, bin);
        if (dup) {
            if (dup < 0)
                JS_ThrowOutOfMemory(ctx);
            else
                JS_ThrowTypeError(ctx, "IMAP: two sections differing in count or binary would share a reply key (spec and origin)");
            bad = 1;
        }
    }
    if (!bad) {
        snprintf(head, sizeof head, "%s%s[", bin ? "BINARY" : "BODY", peek ? ".PEEK" : "");
        if (!*first)
            dyn_sb_putc(&b, ' ');
        dyn_sb_puts(&b, head);
        dyn_sb_put(&b, ss, sn);
        dyn_sb_putc(&b, ']');
        if (po >= 0) {
            snprintf(head, sizeof head, "<%.0f.%.0f>", po, pc);
            dyn_sb_puts(&b, head);
        }
        if (b.oom) {
            JS_ThrowOutOfMemory(ctx);
            bad = 1;
        } else if (A(ctx, c, IA_RAW, b.p, b.n))
            bad = 1;
        *first = 0;
    }
    dyn_sb_free(&b);
    if (ss)
        JS_FreeCString(ctx, ss);
    JS_FreeValue(ctx, sv);
    JS_FreeValue(ctx, pv);
    return bad ? -1 : 0;
}

static int bigint_arg(JSContext* ctx, JSValueConst v, uint64_t* out, const char* what)
{
    int64_t x = 0;
    double d;
    if (JS_IsBigInt(ctx, v)) {
        if (JS_ToBigInt64(ctx, &x, v) < 0)
            return -1;
    } else {
        if (!JS_IsNumber(v)) {
            JS_ThrowTypeError(ctx, "IMAP: %s must be a bigint or a number", what);
            return -1;
        }
        if (JS_ToFloat64(ctx, &d, v) < 0)
            return -1;
        if (!(d >= 0 && d <= 9007199254740991.0 && d == floor(d))) {
            JS_ThrowRangeError(ctx, "IMAP: %s is a bigint or integer in 0..2^63-1", what);
            return -1;
        }
        x = (int64_t)d;
    }
    if (x < 0) {
        JS_ThrowRangeError(ctx, "IMAP: %s is a bigint or integer in 0..2^63-1", what);
        return -1;
    }
    *out = (uint64_t)x;
    return 0;
}

static const char* shape_condstore(imap_t* s, imap_cmd_t* c)
{
    if ((c->opt & 2u) && !(s->enabled & EN_QRESYNC))
        return "IMAP: fetch vanished needs QRESYNC enabled (enable: ['QRESYNC'], RFC 7162 3.2.6)";
    return !c->opt || (s->capfl & CAP_CONDSTORE) ? NULL : c->kind == K_FETCH ? "IMAP: changedSince needs CONDSTORE" : "IMAP: unchangedSince needs CONDSTORE";
}

static JSValue m_fetch(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "uid", "flags", "envelope", "bodyStructure", "internalDate", "size", "sections", "changedSince", "vanished" };
    static const struct {
        const char* key;
        const char* wire;
    } items[] = { { "uid", "UID" }, { "flags", "FLAGS" }, { "envelope", "ENVELOPE" }, { "bodyStructure", "BODYSTRUCTURE" }, { "internalDate", "INTERNALDATE" },
        { "size", "RFC822.SIZE" } };
    JSValueConst q = argc > 1 ? argv[1] : JS_UNDEFINED;
    imap_cmd_t* c = NULL;
    imap_iter_t* it;
    JSValue secs, cs = JS_UNDEFINED, iter;
    uint64_t since = 0;
    int uid, van, bad = 0, first = 1, n = 0;
    size_t k;
    THIS_HELD(s);
    if (!JS_IsObject(q))
        return JS_ThrowTypeError(ctx, "ImapClient.fetch: expects (seq, query)");
    if (dyn_opts_strict(ctx, q, keys, (int)countof(keys)))
        return JS_EXCEPTION;
    uid = opt_bool(ctx, q, "uid", 0, &bad);
    van = opt_bool(ctx, q, "vanished", 0, &bad);
    if (bad || !(c = new_cmd(ctx, uid ? "UID FETCH" : "FETCH", K_FETCH, uid ? CF_UID : CF_SEQ | CF_NOEXP, W_FETCH)))
        return JS_EXCEPTION;
    if (arg_seq(ctx, s, c, argc > 0 ? argv[0] : JS_UNDEFINED, 1, 0) || A(ctx, c, IA_SP, NULL, 0) || A(ctx, c, IA_OPEN, NULL, 0))
        goto fail;
    for (k = 0; k < countof(items); k++)
        if (opt_bool(ctx, q, items[k].key, 0, &bad) && !bad) {
            if ((!first && A(ctx, c, IA_SP, NULL, 0)) || A(ctx, c, IA_ATOM, items[k].wire, strlen(items[k].wire)))
                goto fail;
            first = 0;
            n++;
        }
    if (bad)
        goto fail;
    secs = JS_GetPropertyStr(ctx, q, "sections");
    if (JS_IsException(secs))
        goto fail;
    if (!JS_IsUndefined(secs)) {
        uint32_t sn = 0, i;
        imapk_buf_t seen;
        if (!JS_IsArray(ctx, secs) || dyn_js_len_u32(ctx, secs, &sn) || sn > 64) {
            if (!JS_HasException(ctx))
                JS_ThrowTypeError(ctx, "IMAP: sections is an array of at most 64 entries");
            JS_FreeValue(ctx, secs);
            goto fail;
        }
        imapk_buf_init(&seen, NULL);
        for (i = 0; i < sn; i++) {
            JSValue e = JS_GetPropertyUint32(ctx, secs, i);
            int rc = JS_IsException(e) ? -1 : fetch_section(ctx, c, e, &seen, &first);
            JS_FreeValue(ctx, e);
            if (rc) {
                imapk_buf_free(&seen);
                JS_FreeValue(ctx, secs);
                goto fail;
            }
            n++;
        }
        imapk_buf_free(&seen);
    }
    JS_FreeValue(ctx, secs);
    cs = JS_GetPropertyStr(ctx, q, "changedSince");
    if (JS_IsException(cs))
        goto fail;
    if (!JS_IsUndefined(cs)) {
        if (bigint_arg(ctx, cs, &since, "changedSince"))
            goto fail;
        if ((!first && A(ctx, c, IA_SP, NULL, 0)) || A(ctx, c, IA_ATOM, "MODSEQ", 6))
            goto fail;
        first = 0;
        n++;
    }
    if (!n) {
        JS_ThrowTypeError(ctx, "ImapClient.fetch: the query requests nothing");
        goto fail;
    }
    if (A(ctx, c, IA_CLOSE, NULL, 0))
        goto fail;
    if (van && (!uid || JS_IsUndefined(cs))) {
        JS_ThrowTypeError(ctx, "ImapClient.fetch: vanished needs uid: true and changedSince (RFC 7162 3.2.6)");
        goto fail;
    }
    if (!JS_IsUndefined(cs) && (AS(ctx, c, IA_RAW, "(CHANGEDSINCE") || AN(ctx, c, since) || (van && AS(ctx, c, IA_RAW, "VANISHED")) || A(ctx, c, IA_CLOSE, NULL, 0)))
        goto fail;
    c->opt = (JS_IsUndefined(cs) ? 0u : 1u) | (van ? 2u : 0u);
    c->shape = shape_condstore;
    JS_FreeValue(ctx, cs);
    cs = JS_UNDEFINED;
    it = imap_iter_new(ctx, &iter);
    if (!it)
        goto fail;
    if (s->st == ST_DEAD || s->st == ST_IDLE || s->st == ST_LOGOUT || s->closing) {
        imap_iter_end(ctx, it, closed_err(ctx, s));
        imap_cmd_free(s->rt, c);
        return iter;
    }
    c->iter = JS_DupValue(ctx, iter);
    imap_enqueue(s, c, 0);
    imap_hold(ctx, this_val, s);
    imap_enter(s);
    imap_pump(s);
    imap_leave(s);
    return iter;
fail:
    JS_FreeValue(ctx, cs);
    if (c)
        imap_cmd_free(s->rt, c);
    return JS_EXCEPTION;
}

static int ymd_of(JSContext* ctx, JSValueConst v, uint64_t* out)
{
    double ms;
    int64_t z, era, doe, yoe, doy, mp, y, d, m;
    if (!JS_IsObject(v) && !JS_IsNumber(v)) {
        JS_ThrowTypeError(ctx, "IMAP: a search date is a Date");
        return -1;
    }
    if (JS_ToFloat64(ctx, &ms, v) < 0)
        return -1;
    if (!isfinite(ms) || ms < -62167219200000.0 || ms > 253402300799999.0) {
        JS_ThrowRangeError(ctx, "IMAP: a search date must be a valid Date in years 0..9999");
        return -1;
    }
    z = (int64_t)floor(ms / 86400000.0) + 719468;
    era = (z >= 0 ? z : z - 146096) / 146097;
    doe = z - era * 146097;
    yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    y = yoe + era * 400;
    doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    mp = (5 * doy + 2) / 153;
    d = doy - (153 * mp + 2) / 5 + 1;
    m = mp < 10 ? mp + 3 : mp - 9;
    y += m <= 2;
    *out = (uint64_t)(y * 10000 + m * 100 + d);
    return 0;
}

static const char* const search_keys[] = { "all", "seq", "uid", "flag", "not", "header", "value", "from", "to", "cc", "subject", "body", "text", "since",
    "before", "on", "sentSince", "sentBefore", "larger", "smaller", "modseq", "and", "or" };

static int search_key(JSContext* ctx, imap_t* s, imap_cmd_t* c, JSValueConst q, unsigned depth, int* utf8);

static int search_str(JSContext* ctx, imap_cmd_t* c, const char* kw, JSValueConst v, int* utf8, int kind)
{
    const char* str;
    size_t n, i;
    int rc;
    if (!JS_IsString(v)) {
        JS_ThrowTypeError(ctx, "IMAP: search %s takes a string", kw);
        return -1;
    }
    if (!(str = JS_ToCStringLen(ctx, &n, v)))
        return -1;
    if (!str_ok(str, n) || n > 65536) {
        JS_FreeCString(ctx, str);
        JS_ThrowTypeError(ctx, "IMAP: search strings have no NUL, are valid UTF-16 and at most 65536 octets");
        return -1;
    }
    for (i = 0; i < n; i++)
        if ((uint8_t)str[i] >= 0x80)
            *utf8 = 1;
    rc = (kw && (A(ctx, c, IA_ATOM, kw, strlen(kw)) || A(ctx, c, IA_SP, NULL, 0))) || A(ctx, c, kind, str, n);
    JS_FreeCString(ctx, str);
    return rc ? -1 : 0;
}

static int search_list(JSContext* ctx, imap_t* s, imap_cmd_t* c, JSValueConst v, unsigned depth, int* utf8, int is_or)
{
    uint32_t n = 0, i;
    if (!JS_IsArray(ctx, v)) {
        JS_ThrowTypeError(ctx, "IMAP: search and/or take an array of search keys");
        return -1;
    }
    if (dyn_js_len_u32(ctx, v, &n))
        return -1;
    if (is_or ? n != 2 : (!n || n > 1024)) {
        JS_ThrowRangeError(ctx, is_or ? "IMAP: search or takes exactly two keys" : "IMAP: search and takes 1..1024 keys");
        return -1;
    }
    if (is_or && A(ctx, c, IA_ATOM, "OR", 2))
        return -1;
    if (!is_or && A(ctx, c, IA_OPEN, NULL, 0))
        return -1;
    for (i = 0; i < n; i++) {
        JSValue e = JS_GetPropertyUint32(ctx, v, i);
        int rc;
        if (JS_IsException(e))
            return -1;
        rc = ((is_or || i) && A(ctx, c, IA_SP, NULL, 0)) || search_key(ctx, s, c, e, depth + 1, utf8);
        JS_FreeValue(ctx, e);
        if (rc)
            return -1;
    }
    return is_or ? 0 : A(ctx, c, IA_CLOSE, NULL, 0);
}

static int search_key(JSContext* ctx, imap_t* s, imap_cmd_t* c, JSValueConst q, unsigned depth, int* utf8)
{
    JSValue v[countof(search_keys)];
    size_t k, nset = 0, which = 0;
    int rc = -1;
    uint64_t x;
    if (depth > IMAP_SEARCH_DEPTH) {
        JS_ThrowRangeError(ctx, "IMAP: search keys nest at most 32 deep");
        return -1;
    }
    if (!JS_IsObject(q)) {
        JS_ThrowTypeError(ctx, "IMAP: a search key is an object such as { all: true } or { from: 'x' }");
        return -1;
    }
    if (dyn_opts_strict(ctx, q, search_keys, (int)countof(search_keys)))
        return -1;
    for (k = 0; k < countof(search_keys); k++)
        v[k] = JS_UNDEFINED;
    for (k = 0; k < countof(search_keys); k++) {
        v[k] = JS_GetPropertyStr(ctx, q, search_keys[k]);
        if (JS_IsException(v[k]))
            goto out;
        if (!JS_IsUndefined(v[k]) && k != 4 && k != 6) {
            nset++;
            which = k;
        }
    }
    if (!JS_IsUndefined(v[4]) && JS_IsUndefined(v[3])) {
        nset++;
        which = 4;
    }
    if (nset != 1 || (!JS_IsUndefined(v[6]) && which != 5) || (which == 5 && JS_IsUndefined(v[6]))) {
        JS_ThrowTypeError(ctx, "IMAP: a search key has exactly one criterion (flag may add not; header needs value)");
        goto out;
    }
    switch (which) {
    case 0:
        if (JS_ToBool(ctx, v[0]) != 1) {
            JS_ThrowTypeError(ctx, "IMAP: search all must be true");
            break;
        }
        rc = A(ctx, c, IA_ATOM, "ALL", 3);
        break;
    case 1:
    case 2: {
        size_t before = c->nargs;
        imapk_range_t* keep = c->set;
        size_t keepn = c->nset;
        int keepany = c->anyset;
        c->set = NULL;
        if (which == 2 && A(ctx, c, IA_ATOM, "UID", 3))
            break;
        rc = arg_seq(ctx, s, c, v[which], 1, 0);
        free(c->set);
        c->set = keep;
        c->nset = keepn;
        c->anyset = keepany;
        if (!rc && c->nargs > before + (which == 2 ? 1u : 0u)) {
            size_t sp = before + (which == 2 ? 1u : 0u);
            if (which == 1) {
                imap_arg_t t = c->args[sp];
                memmove(&c->args[sp], &c->args[sp + 1], (c->nargs - sp - 1) * sizeof t);
                c->nargs--;
                free(t.s);
            }
        }
        break;
    }
    case 3: {
        static const struct {
            const char* f;
            const char* on;
            const char* off;
        } sys[] = { { "\\Seen", "SEEN", "UNSEEN" }, { "\\Answered", "ANSWERED", "UNANSWERED" }, { "\\Deleted", "DELETED", "UNDELETED" },
            { "\\Draft", "DRAFT", "UNDRAFT" }, { "\\Flagged", "FLAGGED", "UNFLAGGED" } };
        int neg = JS_IsUndefined(v[4]) ? 0 : JS_ToBool(ctx, v[4]);
        const char* fs;
        size_t fn, i;
        if (neg < 0)
            break;
        if (!JS_IsString(v[3])) {
            JS_ThrowTypeError(ctx, "IMAP: search flag takes a string");
            break;
        }
        if (!(fs = dyn_nat_cstring_nonul_len(ctx, &fn, v[3], "ImapClient: flag"))) {
            rc = -1;
            break;
        }
        for (i = 0; i < countof(sys); i++)
            if (!strcasecmp(fs, sys[i].f))
                break;
        if (i < countof(sys))
            rc = A(ctx, c, IA_ATOM, neg ? sys[i].off : sys[i].on, strlen(neg ? sys[i].off : sys[i].on));
        else if (fs[0] == '\\' || !atom_ok(fs, fn, 0))
            JS_ThrowTypeError(ctx, "IMAP: search flag is \\Seen \\Answered \\Deleted \\Draft \\Flagged or a keyword atom");
        else
            rc = A(ctx, c, IA_ATOM, neg ? "UNKEYWORD" : "KEYWORD", neg ? 9 : 7) || A(ctx, c, IA_SP, NULL, 0) || A(ctx, c, IA_ATOM, fs, fn) ? -1 : 0;
        JS_FreeCString(ctx, fs);
        break;
    }
    case 4:
        rc = A(ctx, c, IA_ATOM, "NOT", 3) || A(ctx, c, IA_SP, NULL, 0) || search_key(ctx, s, c, v[4], depth + 1, utf8);
        break;
    case 5: {
        const char* hn;
        size_t hl;
        if (!JS_IsString(v[5])) {
            JS_ThrowTypeError(ctx, "IMAP: search header takes a field name");
            break;
        }
        if (!(hn = JS_ToCStringLen(ctx, &hl, v[5])))
            break;
        if (!atom_ok(hn, hl, 0) || memchr(hn, ':', hl))
            JS_ThrowTypeError(ctx, "IMAP: a header field name is printable ASCII without SP, ':' or specials");
        else
            rc = A(ctx, c, IA_ATOM, "HEADER", 6) || A(ctx, c, IA_SP, NULL, 0) || A(ctx, c, IA_ASTR, hn, hl) || A(ctx, c, IA_SP, NULL, 0)
                ? -1
                : search_str(ctx, c, NULL, v[6], utf8, IA_STR);
        JS_FreeCString(ctx, hn);
        break;
    }
    case 7:
    case 8:
    case 9:
    case 10:
    case 11:
    case 12: {
        static const char* const kw[] = { "FROM", "TO", "CC", "SUBJECT", "BODY", "TEXT" };
        rc = search_str(ctx, c, kw[which - 7], v[which], utf8, IA_STR);
        break;
    }
    case 13:
    case 14:
    case 15:
    case 16:
    case 17: {
        static const char* const kw[] = { "SINCE", "BEFORE", "ON", "SENTSINCE", "SENTBEFORE" };
        if (ymd_of(ctx, v[which], &x))
            break;
        rc = A(ctx, c, IA_ATOM, kw[which - 13], strlen(kw[which - 13])) || A(ctx, c, IA_SP, NULL, 0) || AN0(ctx, c, IA_DATE, x);
        break;
    }
    case 18:
    case 19:
    case 20:
        if (bigint_arg(ctx, v[which], &x, search_keys[which]))
            break;
        if (which < 20 && x > 4294967295ull) {
            JS_ThrowRangeError(ctx, "IMAP: larger/smaller take 0..4294967295 octets");
            break;
        }
        if (which == 20)
            c->opt |= 4u;
        rc = A(ctx, c, IA_ATOM, which == 18 ? "LARGER" : which == 19 ? "SMALLER" : "MODSEQ", which == 20 ? 6 : which == 18 ? 6 : 7) || AN(ctx, c, x);
        break;
    case 21:
        rc = search_list(ctx, s, c, v[21], depth, utf8, 0);
        break;
    case 22:
        rc = search_list(ctx, s, c, v[22], depth, utf8, 1);
        break;
    }
out:
    for (k = 0; k < countof(search_keys); k++)
        JS_FreeValue(ctx, v[k]);
    return rc ? -1 : 0;
}

#define SO_SAVE 1u
#define SO_UTF8 2u
#define SO_MODSEQ 4u

static const char* shape_search(imap_t* s, imap_cmd_t* c)
{
    int es = (s->capfl & CAP_ESEARCH) != 0;
    if ((c->opt & SO_MODSEQ) && !(s->capfl & CAP_CONDSTORE))
        return "IMAP: search modseq needs CONDSTORE";
    if ((c->opt & SO_SAVE) && !(es && (s->capfl & CAP_SEARCHRES)))
        return "IMAP: save needs SEARCHRES and ESEARCH, or IMAP4rev2";
    if ((c->opt & SO_UTF8) && !(s->enabled & EN_UTF8) && (imap_arg_at(c, 0, IA_SP, NULL) || imap_arg_at(c, 1, IA_RAW, "CHARSET UTF-8")))
        return oom_msg;
    if (es && (imap_arg_at(c, 0, IA_SP, NULL) || imap_arg_at(c, 1, IA_RAW, c->opt & SO_SAVE ? "RETURN (SAVE MIN MAX COUNT ALL)" : "RETURN (MIN MAX COUNT ALL)")))
        return oom_msg;
    c->want = es ? W_ESEARCH : W_SEARCH;
    c->esearch = es;
    return NULL;
}

static JSValue m_search(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "uid", "charset", "save" };
    imap_cmd_t* c = NULL;
    JSValue o, cs;
    int uid, save, bad = 0, utf8 = 0, csf = 0;
    THIS_HELD(s);
    o = get_opts(ctx, argc, argv, 1, keys, 3, "ImapClient.search");
    if (JS_IsException(o))
        return o;
    uid = opt_bool(ctx, o, "uid", 0, &bad);
    save = opt_bool(ctx, o, "save", 0, &bad);
    cs = bad ? JS_UNDEFINED : JS_GetPropertyStr(ctx, o, "charset");
    JS_FreeValue(ctx, o);
    if (bad || JS_IsException(cs))
        return JS_EXCEPTION;
    if (!JS_IsUndefined(cs)) {
        const char* x = JS_IsString(cs) ? dyn_nat_cstring_nonul(ctx, cs, "ImapClient.search: charset") : NULL;
        csf = x && !strcmp(x, "UTF-8");
        if (x)
            JS_FreeCString(ctx, x);
        JS_FreeValue(ctx, cs);
        if (!csf) {
            if (!JS_HasException(ctx))
                JS_ThrowRangeError(ctx, "IMAP: charset is 'UTF-8'");
            return JS_EXCEPTION;
        }
    }
    if (!(c = new_cmd(ctx, uid ? "UID SEARCH" : "SEARCH", K_SEARCH, uid ? CF_UID : CF_SEQ | CF_NOEXP, W_SEARCH)))
        return JS_EXCEPTION;
    if (A(ctx, c, IA_SP, NULL, 0) || search_key(ctx, s, c, argc > 0 ? argv[0] : JS_UNDEFINED, 0, &utf8))
        goto fail;
    c->opt |= (save ? SO_SAVE : 0u) | (utf8 || csf ? SO_UTF8 : 0u);
    c->shape = shape_search;
    return run(ctx, this_val, s, c);
fail:
    imap_cmd_free(s->rt, c);
    return JS_EXCEPTION;
}

static JSValue m_store(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "uid", "silent", "unchangedSince" };
    imap_cmd_t* c = NULL;
    JSValue o, us = JS_UNDEFINED;
    const char* op = NULL;
    int uid, silent, bad = 0;
    uint64_t since = 0;
    char item[24];
    THIS_HELD(s);
    o = get_opts(ctx, argc, argv, 3, keys, 3, "ImapClient.store");
    if (JS_IsException(o))
        return o;
    uid = opt_bool(ctx, o, "uid", 0, &bad);
    silent = opt_bool(ctx, o, "silent", 0, &bad);
    if (!bad) {
        us = JS_GetPropertyStr(ctx, o, "unchangedSince");
        if (JS_IsException(us))
            bad = 1;
    }
    JS_FreeValue(ctx, o);
    if (!bad && !JS_IsUndefined(us) && bigint_arg(ctx, us, &since, "unchangedSince"))
        bad = 1;
    if (!bad) {
        if (argc > 1 && JS_IsString(argv[1]))
            op = dyn_nat_cstring_nonul(ctx, argv[1], "ImapClient.store: op");
        if (!op || (strcmp(op, "add") && strcmp(op, "remove") && strcmp(op, "set"))) {
            if (!JS_HasException(ctx))
                JS_ThrowTypeError(ctx, "ImapClient.store: op is 'add', 'remove' or 'set'");
            bad = 1;
        }
    }
    if (!bad && !(c = new_cmd(ctx, uid ? "UID STORE" : "STORE", K_STORE, uid ? CF_UID : CF_SEQ | CF_NOEXP, silent ? 0 : W_FETCH)))
        bad = 1;
    if (!bad && arg_seq(ctx, s, c, argc > 0 ? argv[0] : JS_UNDEFINED, 1, 0))
        bad = 1;
    if (!bad && !JS_IsUndefined(us) && (AS(ctx, c, IA_RAW, "(UNCHANGEDSINCE") || AN(ctx, c, since) || A(ctx, c, IA_CLOSE, NULL, 0)))
        bad = 1;
    if (!bad) {
        c->opt = !JS_IsUndefined(us);
        c->shape = shape_condstore;
    }
    if (!bad) {
        snprintf(item, sizeof item, "%sFLAGS%s", !strcmp(op, "add") ? "+" : !strcmp(op, "remove") ? "-" : "", silent ? ".SILENT" : "");
        bad = AS(ctx, c, IA_RAW, item) || A(ctx, c, IA_SP, NULL, 0) || arg_flags(ctx, c, argc > 2 ? argv[2] : JS_UNDEFINED);
    }
    if (op)
        JS_FreeCString(ctx, op);
    JS_FreeValue(ctx, us);
    if (bad) {
        if (c)
            imap_cmd_free(s->rt, c);
        return JS_EXCEPTION;
    }
    return run(ctx, this_val, s, c);
}

static const char* shape_move(imap_t* s, imap_cmd_t* c)
{
    if (s->capfl & CAP_MOVE)
        return NULL;
    if (!(s->capfl & CAP_UIDPLUS))
        return "IMAP: the server offers neither MOVE nor UIDPLUS";
    c->kind = K_MOVEFB;
    snprintf(c->verb, sizeof c->verb, "%s", c->opt ? "UID COPY" : "COPY");
    c->fl |= CF_BARRIER;
    c->want = 0;
    return NULL;
}

static JSValue copy_move(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int move)
{
    static const char* const keys[] = { "uid" };
    imap_cmd_t* c;
    JSValue o;
    int uid, bad = 0, kind;
    const char* verb;
    THIS_HELD(s);
    o = get_opts(ctx, argc, argv, 2, keys, 1, move ? "ImapClient.move" : "ImapClient.copy");
    if (JS_IsException(o))
        return o;
    uid = opt_bool(ctx, o, "uid", 0, &bad);
    JS_FreeValue(ctx, o);
    if (bad)
        return JS_EXCEPTION;
    kind = move ? K_MOVE : K_COPY;
    verb = move ? (uid ? "UID MOVE" : "MOVE") : (uid ? "UID COPY" : "COPY");
    if (!(c = new_cmd(ctx, verb, kind, uid ? CF_UID : CF_SEQ, move ? W_COPYUID : 0)))
        return JS_EXCEPTION;
    if (arg_seq(ctx, s, c, argc > 0 ? argv[0] : JS_UNDEFINED, 1, move && uid) || arg_str(ctx, c, IA_MBOX, argc > 1 ? argv[1] : JS_UNDEFINED, move ? "move(to): mailbox" : "copy(to): mailbox", 1)) {
        imap_cmd_free(s->rt, c);
        return JS_EXCEPTION;
    }
    c->opt = uid != 0;
    if (move)
        c->shape = shape_move;
    return run(ctx, this_val, s, c);
}

static JSValue m_copy(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    return copy_move(ctx, this_val, argc, argv, 0);
}

static JSValue m_move(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    return copy_move(ctx, this_val, argc, argv, 1);
}

static uint8_t* bytes_of(JSContext* ctx, JSValueConst v, size_t* n)
{
    static uint8_t empty[1];
    int k = JS_GetBufferKind(v);
    if (k == JS_BUFFER_KIND_BUFFER) {
        uint8_t* p = JS_GetArrayBuffer(ctx, n, v);
        return p ? p : (*n == 0 ? empty : NULL);
    }
    if (k == JS_BUFFER_KIND_VIEW) {
        size_t off = 0, len = 0, bpe = 0, bl = 0;
        JSValue b = JS_GetTypedArrayBuffer(ctx, v, &off, &len, &bpe);
        uint8_t* p;
        if (JS_IsException(b)) {
            dyn_exc_drop(ctx);
            return NULL;
        }
        p = JS_GetArrayBuffer(ctx, &bl, b);
        JS_FreeValue(ctx, b);
        if (!p || off + len > bl)
            return len == 0 ? empty : NULL;
        *n = len;
        return p + off;
    }
    return NULL;
}

static JSValue m_append(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "flags", "date", "binary" };
    imap_cmd_t* c = NULL;
    JSValue o, fl = JS_UNDEFINED, dt = JS_UNDEFINED;
    JSValueConst msg = argc > 1 ? argv[1] : JS_UNDEFINED;
    int bin, bad = 0;
    THIS_HELD(s);
    o = get_opts(ctx, argc, argv, 2, keys, 3, "ImapClient.append");
    if (JS_IsException(o))
        return o;
    bin = opt_bool(ctx, o, "binary", 0, &bad);
    if (!bad) {
        fl = JS_GetPropertyStr(ctx, o, "flags");
        if (JS_IsException(fl))
            bad = 1;
    }
    if (!bad) {
        dt = JS_GetPropertyStr(ctx, o, "date");
        if (JS_IsException(dt))
            bad = 1;
    }
    JS_FreeValue(ctx, o);
    if (!bad && !(c = new_cmd(ctx, "APPEND", K_APPEND, 0, 0)))
        bad = 1;
    if (!bad && arg_str(ctx, c, IA_MBOX, argc > 0 ? argv[0] : JS_UNDEFINED, "mailbox", 1))
        bad = 1;
    if (!bad && !JS_IsUndefined(fl) && (A(ctx, c, IA_SP, NULL, 0) || arg_flags(ctx, c, fl)))
        bad = 1;
    if (!bad && !JS_IsUndefined(dt)) {
        double ms;
        if (!JS_IsObject(dt) || JS_ToFloat64(ctx, &ms, dt) < 0 || !isfinite(ms) || ms < -62167219200000.0 || ms > 253402300799999.0) {
            if (!JS_HasException(ctx))
                JS_ThrowRangeError(ctx, "IMAP: append date must be a valid Date in years 0..9999");
            bad = 1;
        } else if (imap_arg(c, IA_SP, NULL, 0) || imap_arg_num(c, IA_DTIME, 0)) {
            JS_ThrowOutOfMemory(ctx);
            bad = 1;
        } else
            c->args[c->nargs - 1].t = (int64_t)floor(ms / 1000.0);
    }
    if (!bad) {
        size_t n = 0;
        const char* str = NULL;
        const uint8_t* p;
        if (JS_IsString(msg)) {
            str = JS_ToCStringLen(ctx, &n, msg);
            p = (const uint8_t*)str;
        } else
            p = bytes_of(ctx, msg, &n);
        if (!p) {
            if (!JS_HasException(ctx))
                JS_ThrowTypeError(ctx, "ImapClient.append: message must be a string, Uint8Array or ArrayBuffer");
            bad = 1;
        } else if (A(ctx, c, IA_SP, NULL, 0) || A(ctx, c, IA_LIT, (const char*)p, n))
            bad = 1;
        else
            c->args[c->nargs - 1].bin = (uint8_t)bin;
        if (str)
            JS_FreeCString(ctx, str);
    }
    JS_FreeValue(ctx, fl);
    JS_FreeValue(ctx, dt);
    if (bad) {
        if (c)
            imap_cmd_free(s->rt, c);
        return JS_EXCEPTION;
    }
    return run(ctx, this_val, s, c);
}

static const char* shape_expunge(imap_t* s, imap_cmd_t* c)
{
    return !(c->fl & CF_UID) || (s->capfl & CAP_UIDPLUS) ? NULL : "IMAP: UID EXPUNGE needs UIDPLUS or IMAP4rev2";
}

static JSValue m_expunge(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    imap_cmd_t* c;
    int uids = argc > 0 && !JS_IsUndefined(argv[0]);
    THIS_HELD(s);
    if (!(c = new_cmd(ctx, uids ? "UID EXPUNGE" : "EXPUNGE", K_EXPUNGE, uids ? CF_UID : 0, W_EXPUNGE)))
        return JS_EXCEPTION;
    c->shape = shape_expunge;
    if (uids && arg_seq(ctx, s, c, argv[0], 1, 0)) {
        imap_cmd_free(s->rt, c);
        return JS_EXCEPTION;
    }
    return run(ctx, this_val, s, c);
}

static JSValue m_close(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    JSValue f[2], p;
    imap_cmd_t *c, *keep = NULL, **tail = &keep;
    DynResource* res = (DynResource*)JS_GetOpaque(this_val, imap_class_id);
    if (res && (res->closed || !res->native))
        return settled(ctx, 0, JS_UNDEFINED);
    THIS(s);
    (void)argc;
    (void)argv;
    if (s->st == ST_DEAD || s->st == ST_IDLE) {
        s->st = ST_DEAD;
        return settled(ctx, 0, JS_UNDEFINED);
    }
    if (JS_IsObject(s->close_p))
        return JS_DupValue(ctx, s->close_p);
    p = JS_NewPromiseCapability(ctx, f);
    if (JS_IsException(p))
        return p;
    JS_FreeValue(ctx, f[1]);
    JS_FreeValue(ctx, s->close_res);
    JS_FreeValue(ctx, s->close_p);
    s->close_res = f[0];
    s->close_p = JS_DupValue(ctx, p);
    s->closing = 1;
    imap_hold(ctx, this_val, s);
    imap_enter(s);
    while ((c = s->qh) != NULL) {
        s->qh = c->next;
        c->next = NULL;
        if (c->fl & CF_INTERNAL) {
            *tail = c;
            tail = &c->next;
            continue;
        }
        if (JS_IsObject(c->iter)) {
            imap_iter_t* it = imap_iter_of(c->iter);
            if (it)
                imap_iter_end(ctx, it, imap_error(ctx, "IMAP_CLOSED", "IMAP: closed before the command was sent", NULL));
        }
        imap_settle(s, c, 1, imap_error(ctx, "IMAP_CLOSED", "IMAP: closed before the command was sent", NULL));
    }
    s->qh = keep;
    for (s->qt = keep; s->qt && s->qt->next; s->qt = s->qt->next)
        ;
    s->idle_want = 0;
    if (!s->idle_c && JS_IsObject(s->idle_h))
        imap_idle_end(s, JS_UNDEFINED);
    if (s->st != ST_READY)
        imap_kill(s, "IMAP_CLOSED", "IMAP: closed");
    else if ((c = imap_cmd_new("LOGOUT", K_LOGOUT, CF_BARRIER, 0)) == NULL)
        imap_kill(s, "IMAP_CLOSED", "IMAP: closed");
    else {
        imap_enqueue(s, c, 0);
        s->st = ST_LOGOUT;
        imap_pump(s);
    }
    imap_leave(s);
    return p;
}

static JSValue m_dispose(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    DynResource* r = (DynResource*)JS_GetOpaque(this_val, imap_class_id);
    void* native;
    (void)argc;
    (void)argv;
    if (!r)
        return JS_ThrowTypeError(ctx, "not an ImapClient");
    if (r->closed || !r->native)
        return JS_UNDEFINED;
    if (JS_IsNativeBorrowed(ctx, r->use_seq, r->use_span))
        return JS_ThrowTypeError(ctx, "cannot close a native resource while one of its methods is running");
    native = r->native;
    dyn_res_mark_closed(JS_GetRuntime(ctx), this_val, imap_class_id);
    r->dispose = NULL;
    imap_dispose(native);
    return JS_UNDEFINED;
}

static JSValue g_closed(JSContext* ctx, JSValueConst this_val)
{
    DynResource* r = (DynResource*)JS_GetOpaque(this_val, imap_class_id);
    if (!r)
        return JS_ThrowTypeError(ctx, "not an ImapClient");
    return JS_NewBool(ctx, r->closed || !r->native || ((imap_t*)r->native)->st == ST_DEAD);
}

static JSValue g_caps(JSContext* ctx, JSValueConst this_val)
{
    JSValue g, ctor, arr, set;
    uint32_t i;
    THIS(s);
    arr = JS_NewArray(ctx);
    if (JS_IsException(arr))
        return arr;
    for (i = 0; i < s->ncaps; i++)
        if (JS_DefinePropertyValueUint32(ctx, arr, i, JS_NewString(ctx, s->caps[i]), JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
    g = JS_GetGlobalObject(ctx);
    ctor = JS_GetPropertyStr(ctx, g, "Set");
    JS_FreeValue(ctx, g);
    if (JS_IsException(ctor)) {
        JS_FreeValue(ctx, arr);
        return ctor;
    }
    set = JS_CallConstructor(ctx, ctor, 1, (JSValueConst*)&arr);
    JS_FreeValue(ctx, ctor);
    JS_FreeValue(ctx, arr);
    return set;
}

static JSValue g_selected(JSContext* ctx, JSValueConst this_val)
{
    THIS(s);
    return JS_IsObject(s->selv) ? JS_DupValue(ctx, s->selv) : JS_NULL;
}

static JSValue g_onevent(JSContext* ctx, JSValueConst this_val)
{
    THIS(s);
    return JS_IsFunction(ctx, s->onevent) ? JS_DupValue(ctx, s->onevent) : JS_NULL;
}

static JSValue s_onevent(JSContext* ctx, JSValueConst this_val, JSValueConst v)
{
    THIS(s);
    if (!JS_IsFunction(ctx, v) && !JS_IsNull(v) && !JS_IsUndefined(v))
        return JS_ThrowTypeError(ctx, "ImapClient.onEvent must be a function or null");
    JS_FreeValue(ctx, s->onevent);
    s->onevent = JS_IsFunction(ctx, v) ? JS_DupValue(ctx, v) : JS_UNDEFINED;
    return JS_UNDEFINED;
}

static double pct(const uint32_t* ring, uint64_t n, double q)
{
    uint32_t tmp[IMAP_SAMPLES];
    size_t k = n < IMAP_SAMPLES ? (size_t)n : IMAP_SAMPLES;
    if (!k)
        return 0;
    memcpy(tmp, ring, k * sizeof *tmp);
    qsort(tmp, k, sizeof *tmp, u32cmp);
    return tmp[(size_t)(q * (double)(k - 1))];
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
        || JS_DefinePropertyValueStr(ctx, o, "bytesOut", JS_NewFloat64(ctx, (double)s->bytes_out), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, o, "rttP50Us", JS_NewFloat64(ctx, pct(s->rtt, s->rttn, 0.5)), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, o, "rttP99Us", JS_NewFloat64(ctx, pct(s->rtt, s->rttn, 0.99)), JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, o);
        return JS_EXCEPTION;
    }
    return o;
}

typedef struct {
    JSValue client, endp, endres, endrej, err;
    int fin, failed;
} imap_idle_t;

static void idle_settle_end(JSContext* ctx, imap_idle_t* h)
{
    JSValue res, rej, fn, r;
    if (!h->fin || !JS_IsObject(h->endp) || imap_in_final)
        return;
    res = h->endres;
    rej = h->endrej;
    h->endres = h->endrej = JS_UNDEFINED;
    fn = h->failed ? rej : res;
    if (JS_IsFunction(ctx, fn)) {
        r = JS_Call(ctx, fn, JS_UNDEFINED, 1, (JSValueConst*)&h->err);
        JS_FreeValue(ctx, r);
    }
    JS_FreeValue(ctx, res);
    JS_FreeValue(ctx, rej);
}

void imap_idle_end(imap_t* s, JSValue err)
{
    JSContext* ctx = s->ctx;
    JSValue h = s->idle_h, res = s->idle_res, rej = s->idle_rej, p0 = s->idle_p0, r;
    imap_idle_t* hp = JS_IsObject(h) ? (imap_idle_t*)JS_GetOpaque(h, idle_class_id) : NULL;
    int failed = !JS_IsUndefined(err);
    s->idle_want = 0;
    s->idle_h = s->idle_p0 = s->idle_res = s->idle_rej = JS_UNDEFINED;
    if (JS_IsException(err)) {
        dyn_exc_drop(ctx);
        err = JS_NULL;
    }
    if (hp) {
        hp->fin = 1;
        hp->failed = failed;
        hp->err = JS_DupValue(ctx, err);
    }
    if (failed && JS_IsFunction(ctx, rej)) {
        r = JS_Call(ctx, rej, JS_UNDEFINED, 1, (JSValueConst*)&err);
        JS_FreeValue(ctx, r);
    } else if (!failed && JS_IsFunction(ctx, res)) {
        r = JS_Call(ctx, res, JS_UNDEFINED, 1, (JSValueConst*)&h);
        JS_FreeValue(ctx, r);
    }
    JS_FreeValue(ctx, res);
    JS_FreeValue(ctx, rej);
    if (hp)
        idle_settle_end(ctx, hp);
    JS_FreeValue(ctx, h);
    JS_FreeValue(ctx, p0);
    JS_FreeValue(ctx, err);
}

void imap_idle_silent(imap_t* s)
{
    s->idle_want = 0;
    JS_FreeValueRT(s->rt, s->idle_h);
    JS_FreeValueRT(s->rt, s->idle_p0);
    JS_FreeValueRT(s->rt, s->idle_res);
    JS_FreeValueRT(s->rt, s->idle_rej);
    s->idle_h = s->idle_p0 = s->idle_res = s->idle_rej = JS_UNDEFINED;
}

static imap_t* client_of(JSValueConst v)
{
    DynResource* r = (DynResource*)JS_GetOpaque(v, imap_class_id);
    return r && !r->closed && r->native ? (imap_t*)r->native : NULL;
}

static JSValue idle_g_ended(JSContext* ctx, JSValueConst this_val)
{
    imap_idle_t* h = (imap_idle_t*)JS_GetOpaque2(ctx, this_val, idle_class_id);
    if (!h)
        return JS_EXCEPTION;
    if (!JS_IsObject(h->endp)) {
        JSValue f[2], p = JS_NewPromiseCapability(ctx, f);
        if (JS_IsException(p))
            return p;
        h->endp = p;
        h->endres = f[0];
        h->endrej = f[1];
        idle_settle_end(ctx, h);
    }
    return JS_DupValue(ctx, h->endp);
}

static JSValue idle_g_active(JSContext* ctx, JSValueConst this_val)
{
    imap_idle_t* h = (imap_idle_t*)JS_GetOpaque2(ctx, this_val, idle_class_id);
    if (!h)
        return JS_EXCEPTION;
    return JS_NewBool(ctx, !h->fin);
}

static JSValue idle_m_done(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    imap_idle_t* h = (imap_idle_t*)JS_GetOpaque2(ctx, this_val, idle_class_id);
    imap_t* s;
    (void)argc;
    (void)argv;
    if (!h)
        return JS_EXCEPTION;
    s = client_of(h->client);
    if (!h->fin && s) {
        imap_enter(s);
        s->idle_want = 0;
        if (s->idle_c && s->qh == s->idle_c && !s->idle_c->in_job) {
            imap_cmd_t* c = s->qh;
            s->qh = c->next;
            if (!s->qh)
                s->qt = NULL;
            c->next = NULL;
            imap_settle(s, c, 0, JS_UNDEFINED);
        }
        if (!s->idle_c)
            imap_idle_end(s, JS_UNDEFINED);
        else
            imap_pump(s);
        imap_release_if_idle(s);
        imap_leave(s);
    }
    return idle_g_ended(ctx, this_val);
}

static void idle_finalizer(JSRuntime* rt, JSValue val)
{
    imap_idle_t* h = (imap_idle_t*)JS_GetOpaque(val, idle_class_id);
    if (!h)
        return;
    JS_FreeValueRT(rt, h->client);
    JS_FreeValueRT(rt, h->endp);
    JS_FreeValueRT(rt, h->endres);
    JS_FreeValueRT(rt, h->endrej);
    JS_FreeValueRT(rt, h->err);
    free(h);
}

static void idle_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark_func)
{
    imap_idle_t* h = (imap_idle_t*)JS_GetOpaque(val, idle_class_id);
    if (!h)
        return;
    JS_MarkValue(rt, h->client, mark_func);
    JS_MarkValue(rt, h->endp, mark_func);
    JS_MarkValue(rt, h->endres, mark_func);
    JS_MarkValue(rt, h->endrej, mark_func);
    JS_MarkValue(rt, h->err, mark_func);
}

static const JSClassDef idle_class = {
    "ImapIdle",
    .finalizer = idle_finalizer,
    .gc_mark = idle_mark,
};

static const JSCFunctionListEntry idle_proto[] = {
    JS_CFUNC_DEF("done", 0, idle_m_done),
    JS_CGETSET_DEF("ended", idle_g_ended, NULL),
    JS_CGETSET_DEF("active", idle_g_active, NULL),
};

static JSValue m_idle(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    JSValue f[2], h, p;
    imap_idle_t* hp;
    THIS(s);
    (void)argc;
    (void)argv;
    if (s->st == ST_DEAD || s->st == ST_IDLE || s->st == ST_LOGOUT || s->closing)
        return settled(ctx, 1, closed_err(ctx, s));
    if (s->idle_want)
        return JS_DupValue(ctx, s->idle_p0);
    if (!(hp = (imap_idle_t*)calloc(1, sizeof *hp)))
        return JS_ThrowOutOfMemory(ctx);
    hp->client = hp->endp = hp->endres = hp->endrej = hp->err = JS_UNDEFINED;
    h = JS_NewObjectClass(ctx, (int)idle_class_id);
    if (JS_IsException(h)) {
        free(hp);
        return h;
    }
    JS_SetOpaque(h, hp);
    hp->client = JS_DupValue(ctx, this_val);
    p = JS_NewPromiseCapability(ctx, f);
    if (JS_IsException(p)) {
        JS_FreeValue(ctx, h);
        return p;
    }
    imap_enter(s);
    if (JS_IsObject(s->idle_h))
        imap_idle_end(s, JS_UNDEFINED);
    s->idle_h = h;
    s->idle_p0 = JS_DupValue(ctx, p);
    s->idle_res = f[0];
    s->idle_rej = f[1];
    s->idle_want = 1;
    imap_hold(ctx, this_val, s);
    imap_pump(s);
    imap_leave(s);
    return p;
}

typedef struct {
    JSValue client, ctrl;
    char* sect;
    uint64_t off, gen;
    uint32_t seq, uid, chunk;
    int bin, peek, inflight, done, started;
} imap_dl_t;

static void dl_call(JSContext* ctx, imap_dl_t* d, const char* m, JSValue arg)
{
    JSValue fn = JS_GetPropertyStr(ctx, d->ctrl, m), r;
    int bad = JS_IsException(fn);
    if (!bad && JS_IsFunction(ctx, fn)) {
        r = JS_Call(ctx, fn, d->ctrl, JS_IsUndefined(arg) ? 0 : 1, (JSValueConst*)&arg);
        bad = JS_IsException(r);
        JS_FreeValue(ctx, r);
    }
    JS_FreeValue(ctx, fn);
    JS_FreeValue(ctx, arg);
    if (!bad && !JS_HasException(ctx))
        return;
    if (JS_HasUncatchableException(ctx) || !strcmp(m, "error")) {
        dyn_exc_drop(ctx);
        return;
    }
    d->done = 1;
    dl_call(ctx, d, "error", JS_GetException(ctx));
}

static void dl_fail(JSContext* ctx, imap_dl_t* d, JSValue err)
{
    d->done = 1;
    if (JS_IsException(err)) {
        dyn_exc_drop(ctx);
        err = JS_NULL;
    }
    dl_call(ctx, d, "error", err);
}

static JSValue dl_exc(JSContext* ctx, imap_dl_t* d)
{
    d->done = 1;
    if (JS_HasUncatchableException(ctx))
        return JS_EXCEPTION;
    dl_call(ctx, d, "error", JS_GetException(ctx));
    return JS_UNDEFINED;
}

static const char* shape_dl(imap_t* s, imap_cmd_t* c)
{
    return !(c->opt & 1u) || (s->capfl & CAP_BINARY) ? NULL : "IMAP: binary download needs BINARY or IMAP4rev2";
}

static JSValue dl_settle(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic, JSValue* data)
{
    imap_dl_t* d = (imap_dl_t*)JS_GetOpaque(data[0], dl_class_id);
    JSValueConst v = argc > 0 ? argv[0] : JS_UNDEFINED;
    JSValue b, u;
    uint32_t uid = 0;
    size_t off = 0, n = 0, bpe = 0;
    (void)this_val;
    if (!d)
        return JS_UNDEFINED;
    d->inflight = 0;
    if (d->done)
        return JS_UNDEFINED;
    if (magic) {
        dl_fail(ctx, d, JS_DupValue(ctx, v));
        return JS_UNDEFINED;
    }
    if (!JS_IsArray(ctx, v)) {
        dl_fail(ctx, d, imap_error(ctx, "IMAP_NO", "IMAP: the server returned no data for the download (message expunged, or no such UID or section)", NULL));
        return JS_UNDEFINED;
    }
    u = JS_GetPropertyUint32(ctx, v, 1);
    if (JS_IsException(u) || JS_ToUint32(ctx, &uid, u) < 0) {
        JS_FreeValue(ctx, u);
        return dl_exc(ctx, d);
    }
    if (!d->uid)
        d->uid = uid;
    b = JS_GetPropertyUint32(ctx, v, 0);
    if (JS_IsException(b))
        return dl_exc(ctx, d);
    u = JS_GetTypedArrayBuffer(ctx, b, &off, &n, &bpe);
    if (JS_IsException(u)) {
        JS_FreeValue(ctx, b);
        return dl_exc(ctx, d);
    }
    JS_FreeValue(ctx, u);
    d->off += n;
    if (n)
        dl_call(ctx, d, "enqueue", b);
    else
        JS_FreeValue(ctx, b);
    if (!d->done && n < d->chunk) {
        d->done = 1;
        dl_call(ctx, d, "close", JS_UNDEFINED);
    }
    return JS_UNDEFINED;
}

static JSValue dl_issue(JSContext* ctx, imap_dl_t* d, JSValueConst self)
{
    imap_t* s = client_of(d->client);
    imap_cmd_t* c;
    dyn_sb_t b;
    char head[96];
    uint32_t n = d->uid ? d->uid : d->seq;
    if (!s || s->st == ST_DEAD || s->st == ST_IDLE || s->st == ST_LOGOUT || s->closing) {
        dl_fail(ctx, d, imap_error(ctx, "IMAP_CLOSED", "IMAP: the client is closed or not connected", NULL));
        return JS_UNDEFINED;
    }
    if (d->started && s->selgen != d->gen) {
        dl_fail(ctx, d, imap_error(ctx, "IMAP_LOCAL", "IMAP: the selected mailbox changed during the download", NULL));
        return JS_UNDEFINED;
    }
    if (d->off > 4294967295ull) {
        dl_fail(ctx, d, imap_error(ctx, "IMAP_LOCAL", "IMAP: download past octet 4294967295 (the reply origin is 32-bit, RFC 9051)", NULL));
        return JS_UNDEFINED;
    }
    if (!(c = new_cmd(ctx, d->uid ? "UID FETCH" : "FETCH", K_DOWNLOAD, d->uid ? CF_UID : CF_SEQ | CF_NOEXP, W_FETCH)))
        return JS_EXCEPTION;
    dyn_sb_init(&b);
    snprintf(head, sizeof head, " %u (UID %s%s[", (unsigned)n, d->bin ? "BINARY" : "BODY", d->peek ? ".PEEK" : "");
    dyn_sb_puts(&b, head);
    dyn_sb_puts(&b, d->sect);
    snprintf(head, sizeof head, "]<%llu.%u>)", (unsigned long long)d->off, (unsigned)d->chunk);
    dyn_sb_puts(&b, head);
    c->set = (imapk_range_t*)malloc(sizeof *c->set);
    c->name = strdup(d->sect);
    if (b.oom || !c->set || !c->name || imap_arg(c, IA_RAW, b.p, b.n)) {
        dyn_sb_free(&b);
        imap_cmd_free(s->rt, c);
        return JS_ThrowOutOfMemory(ctx);
    }
    dyn_sb_free(&b);
    c->set[0].lo = c->set[0].hi = n;
    c->nset = 1;
    c->org = d->off;
    c->chunk = d->chunk;
    c->opt = d->bin ? 1u : 0u;
    c->shape = shape_dl;
    c->resolve = JS_NewCFunctionData(ctx, dl_settle, 1, 0, 1, &self);
    c->reject = JS_NewCFunctionData(ctx, dl_settle, 1, 1, 1, &self);
    if (JS_IsException(c->resolve) || JS_IsException(c->reject)) {
        imap_cmd_free(s->rt, c);
        return JS_EXCEPTION;
    }
    c->acc = JS_DupValue(ctx, self);
    if (!d->started) {
        d->started = 1;
        d->gen = s->selgen;
    }
    d->inflight = 1;
    imap_enqueue(s, c, 0);
    imap_hold(ctx, d->client, s);
    imap_enter(s);
    imap_pump(s);
    imap_leave(s);
    return JS_UNDEFINED;
}

static JSValue dl_source(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic, JSValue* data)
{
    imap_dl_t* d = (imap_dl_t*)JS_GetOpaque(data[0], dl_class_id);
    (void)this_val;
    if (!d)
        return JS_UNDEFINED;
    if (magic == 0) {
        JS_FreeValue(ctx, d->ctrl);
        d->ctrl = argc > 0 ? JS_DupValue(ctx, argv[0]) : JS_UNDEFINED;
        return JS_UNDEFINED;
    }
    if (magic == 2) {
        d->done = 1;
        return JS_UNDEFINED;
    }
    if (d->done || d->inflight)
        return JS_UNDEFINED;
    return dl_issue(ctx, d, data[0]);
}

static int dl_fn(JSContext* ctx, JSValueConst o, const char* k, int magic, JSValueConst obj)
{
    JSValue fn = JS_NewCFunctionData(ctx, dl_source, 1, magic, 1, &obj);
    if (JS_IsException(fn))
        return -1;
    return JS_SetPropertyStr(ctx, o, k, fn) < 0 ? -1 : 0;
}

static void dl_finalizer(JSRuntime* rt, JSValue val)
{
    imap_dl_t* d = (imap_dl_t*)JS_GetOpaque(val, dl_class_id);
    if (!d)
        return;
    JS_FreeValueRT(rt, d->client);
    JS_FreeValueRT(rt, d->ctrl);
    free(d->sect);
    free(d);
}

static void dl_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark_func)
{
    imap_dl_t* d = (imap_dl_t*)JS_GetOpaque(val, dl_class_id);
    if (!d)
        return;
    JS_MarkValue(rt, d->client, mark_func);
    JS_MarkValue(rt, d->ctrl, mark_func);
}

static const JSClassDef dl_class = {
    "ImapDownload",
    .finalizer = dl_finalizer,
    .gc_mark = dl_mark,
};

static JSValue m_download(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "uid", "binary", "peek", "chunkBytes" };
    JSValue o, sv, obj, g, ctor, src = JS_UNDEFINED, strat = JS_UNDEFINED, rs = JS_EXCEPTION;
    imap_dl_t* d;
    int uid, bin, peek, bad = 0;
    double seq = 0;
    int64_t lim, chunk;
    const char* ss = NULL;
    size_t sn = 0;
    THIS_HELD(s);
    if (argc < 1 || !JS_IsNumber(argv[0]) || JS_ToFloat64(ctx, &seq, argv[0]) < 0 || !(seq >= 1 && seq <= 4294967295.0 && seq == floor(seq)))
        return JS_ThrowRangeError(ctx, "ImapClient.download: seq is a message number or UID in 1..4294967295");
    o = get_opts(ctx, argc, argv, 2, keys, 4, "ImapClient.download");
    if (JS_IsException(o))
        return o;
    lim = (int64_t)(s->eng.cfg.literal_max < 67108864u ? s->eng.cfg.literal_max : 67108864u);
    uid = opt_bool(ctx, o, "uid", 0, &bad);
    bin = opt_bool(ctx, o, "binary", 0, &bad);
    peek = opt_bool(ctx, o, "peek", 1, &bad);
    chunk = lim < 1 ? 0 : opt_num(ctx, o, "chunkBytes", lim < 1048576 ? lim : 1048576, 1, lim, &bad);
    JS_FreeValue(ctx, o);
    if (bad)
        return JS_EXCEPTION;
    if (chunk < 1)
        return JS_ThrowRangeError(ctx, "ImapClient.download: needs limits.literalBytes of at least 1");
    sv = argc > 1 && !JS_IsUndefined(argv[1]) ? JS_DupValue(ctx, argv[1]) : JS_NewString(ctx, "");
    if (JS_IsException(sv))
        return sv;
    if (!JS_IsString(sv)) {
        JS_FreeValue(ctx, sv);
        return JS_ThrowTypeError(ctx, "ImapClient.download: section must be a string");
    }
    ss = JS_ToCStringLen(ctx, &sn, sv);
    JS_FreeValue(ctx, sv);
    if (!ss)
        return JS_EXCEPTION;
    if (sn > 4096 || !sect_ok(ss, sn, bin)) {
        JS_FreeCString(ctx, ss);
        return JS_ThrowTypeError(ctx, "IMAP: bad section spec (RFC 9051 section-spec; binary takes part numbers only)");
    }
    if (!(d = (imap_dl_t*)calloc(1, sizeof *d)) || !(d->sect = strdup(ss))) {
        free(d);
        JS_FreeCString(ctx, ss);
        return JS_ThrowOutOfMemory(ctx);
    }
    JS_FreeCString(ctx, ss);
    d->client = JS_DupValue(ctx, this_val);
    d->ctrl = JS_UNDEFINED;
    d->seq = (uint32_t)seq;
    d->uid = uid ? (uint32_t)seq : 0;
    d->bin = bin;
    d->peek = peek;
    d->chunk = (uint32_t)chunk;
    obj = JS_NewObjectClass(ctx, (int)dl_class_id);
    if (JS_IsException(obj)) {
        JS_FreeValue(ctx, d->client);
        free(d->sect);
        free(d);
        return obj;
    }
    JS_SetOpaque(obj, d);
    g = JS_GetGlobalObject(ctx);
    ctor = JS_GetPropertyStr(ctx, g, "ReadableStream");
    JS_FreeValue(ctx, g);
    if (JS_IsException(ctor))
        goto out;
    if (!JS_IsConstructor(ctx, ctor)) {
        JS_ThrowTypeError(ctx, "ImapClient.download: ReadableStream is not available");
        goto out;
    }
    src = JS_NewObject(ctx);
    strat = JS_NewObject(ctx);
    if (JS_IsException(src) || JS_IsException(strat) || dl_fn(ctx, src, "start", 0, obj) || dl_fn(ctx, src, "pull", 1, obj) || dl_fn(ctx, src, "cancel", 2, obj)
        || JS_SetPropertyStr(ctx, strat, "highWaterMark", JS_NewInt32(ctx, 0)) < 0)
        goto out;
    {
        JSValueConst a[2] = { src, strat };
        rs = JS_CallConstructor(ctx, ctor, 2, a);
    }
out:
    JS_FreeValue(ctx, ctor);
    JS_FreeValue(ctx, src);
    JS_FreeValue(ctx, strat);
    JS_FreeValue(ctx, obj);
    return rs;
}

static const JSCFunctionListEntry imap_proto[] = {
    JS_CFUNC_DEF("connect", 0, m_connect),
    JS_CFUNC_DEF("noop", 0, m_noop),
    JS_CFUNC_DEF("namespaces", 0, m_namespaces),
    JS_CFUNC_DEF("list", 3, m_list),
    JS_CFUNC_DEF("status", 2, m_status),
    JS_CFUNC_DEF("create", 2, m_create),
    JS_CFUNC_DEF("delete", 1, m_delete),
    JS_CFUNC_DEF("rename", 2, m_rename),
    JS_CFUNC_DEF("subscribe", 1, m_subscribe),
    JS_CFUNC_DEF("unsubscribe", 1, m_unsubscribe),
    JS_CFUNC_DEF("select", 2, m_select),
    JS_CFUNC_DEF("unselect", 0, m_unselect),
    JS_CFUNC_DEF("fetch", 2, m_fetch),
    JS_CFUNC_DEF("search", 2, m_search),
    JS_CFUNC_DEF("store", 4, m_store),
    JS_CFUNC_DEF("copy", 3, m_copy),
    JS_CFUNC_DEF("move", 3, m_move),
    JS_CFUNC_DEF("append", 3, m_append),
    JS_CFUNC_DEF("expunge", 1, m_expunge),
    JS_CFUNC_DEF("idle", 0, m_idle),
    JS_CFUNC_DEF("download", 3, m_download),
    JS_CFUNC_DEF("stats", 0, m_stats),
    JS_CFUNC_DEF("close", 0, m_close),
    JS_CFUNC_DEF("[Symbol.asyncDispose]", 0, m_close),
    JS_CFUNC_DEF("dispose", 0, m_dispose),
    JS_CFUNC_DEF("[Symbol.dispose]", 0, m_dispose),
    JS_CGETSET_DEF("closed", g_closed, NULL),
    JS_CGETSET_DEF("capabilities", g_caps, NULL),
    JS_CGETSET_DEF("selected", g_selected, NULL),
    JS_CGETSET_DEF("onEvent", g_onevent, s_onevent),
};

static const JSClassDef imap_class = {
    "ImapClient",
    .finalizer = imap_finalizer,
    .gc_mark = imap_gc_mark,
};

imap_iter_t* imap_iter_of(JSValueConst obj)
{
    return (imap_iter_t*)JS_GetOpaque(obj, iter_class_id);
}

static JSValue iter_result(JSContext* ctx, JSValue v, int done)
{
    JSValue o = JS_NewObject(ctx);
    if (JS_IsException(o)) {
        JS_FreeValue(ctx, v);
        return o;
    }
    if (JS_SetPropertyStr(ctx, o, "value", v) < 0 || JS_SetPropertyStr(ctx, o, "done", JS_NewBool(ctx, done)) < 0) {
        JS_FreeValue(ctx, o);
        return JS_EXCEPTION;
    }
    return o;
}

static void waiter_settle(JSContext* ctx, imap_iter_t* it, int reject, JSValue v)
{
    JSValue pair = JS_GetPropertyUint32(ctx, it->waiters, it->wh), fn, r;
    JS_SetPropertyUint32(ctx, it->waiters, it->wh, JS_UNDEFINED);
    it->wh++;
    if (JS_IsException(pair)) {
        dyn_exc_drop(ctx);
        pair = JS_UNDEFINED;
    }
    fn = JS_GetPropertyUint32(ctx, pair, reject ? 1 : 0);
    if (JS_IsException(fn)) {
        dyn_exc_drop(ctx);
        fn = JS_UNDEFINED;
    }
    if (!imap_in_final && JS_IsFunction(ctx, fn)) {
        r = JS_Call(ctx, fn, JS_UNDEFINED, 1, (JSValueConst*)&v);
        JS_FreeValue(ctx, r);
    }
    JS_FreeValue(ctx, fn);
    JS_FreeValue(ctx, pair);
    JS_FreeValue(ctx, v);
}

static void iter_push_failed(JSContext* ctx, imap_iter_t* it)
{
    if (JS_HasUncatchableException(ctx))
        dyn_exc_drop(ctx);
    else
        imap_iter_end(ctx, it, JS_GetException(ctx));
}

void imap_iter_push(JSContext* ctx, imap_iter_t* it, JSValue v)
{
    if (it->done || it->dropped) {
        JS_FreeValue(ctx, v);
        return;
    }
    if (it->wh < it->wn) {
        JSValue r = iter_result(ctx, v, 0);
        if (JS_IsException(r))
            iter_push_failed(ctx, it);
        else
            waiter_settle(ctx, it, 0, r);
        return;
    }
    if (JS_SetPropertyUint32(ctx, it->q, it->qn, v) < 0)
        iter_push_failed(ctx, it);
    else
        it->qn++;
}

void imap_iter_end(JSContext* ctx, imap_iter_t* it, JSValue err)
{
    if (it->done) {
        JS_FreeValue(ctx, err);
        return;
    }
    it->done = 1;
    if (!JS_IsUndefined(err)) {
        JS_FreeValue(ctx, it->err);
        it->err = err;
    }
    while (it->wh < it->wn) {
        if (!JS_IsUndefined(it->err)) {
            JSValue e = it->err;
            it->err = JS_UNDEFINED;
            waiter_settle(ctx, it, 1, e);
        } else {
            JSValue r = iter_result(ctx, JS_UNDEFINED, 1);
            if (JS_IsException(r)) {
                dyn_exc_drop(ctx);
                break;
            }
            waiter_settle(ctx, it, 0, r);
        }
    }
}

static JSValue iter_next(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    imap_iter_t* it = imap_iter_of(this_val);
    JSValue f[2], p, pair;
    (void)argc;
    (void)argv;
    if (!it)
        return JS_ThrowTypeError(ctx, "not an ImapClient fetch iterator");
    if (it->qh < it->qn) {
        JSValue v = JS_GetPropertyUint32(ctx, it->q, it->qh);
        if (JS_IsException(v))
            return v;
        JS_SetPropertyUint32(ctx, it->q, it->qh, JS_UNDEFINED);
        it->qh++;
        return settled(ctx, 0, iter_result(ctx, v, 0));
    }
    if (it->done) {
        if (!JS_IsUndefined(it->err)) {
            JSValue e = it->err;
            it->err = JS_UNDEFINED;
            return settled(ctx, 1, e);
        }
        return settled(ctx, 0, iter_result(ctx, JS_UNDEFINED, 1));
    }
    p = JS_NewPromiseCapability(ctx, f);
    if (JS_IsException(p))
        return p;
    pair = JS_NewArray(ctx);
    if (JS_IsException(pair)) {
        JS_FreeValue(ctx, f[0]);
        JS_FreeValue(ctx, f[1]);
    } else if (JS_SetPropertyUint32(ctx, pair, 0, f[0]) < 0) {
        JS_FreeValue(ctx, f[1]);
        JS_FreeValue(ctx, pair);
    } else if (JS_SetPropertyUint32(ctx, pair, 1, f[1]) < 0) {
        JS_FreeValue(ctx, pair);
    } else if (JS_SetPropertyUint32(ctx, it->waiters, it->wn, pair) >= 0) {
        it->wn++;
        return p;
    }
    JS_FreeValue(ctx, p);
    return JS_EXCEPTION;
}

static JSValue iter_return(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    imap_iter_t* it = imap_iter_of(this_val);
    JSValue q;
    (void)argc;
    (void)argv;
    if (!it)
        return JS_ThrowTypeError(ctx, "not an ImapClient fetch iterator");
    it->dropped = 1;
    q = JS_NewArray(ctx);
    if (JS_IsException(q))
        return q;
    JS_FreeValue(ctx, it->q);
    it->q = q;
    it->qh = it->qn = 0;
    JS_FreeValue(ctx, it->err);
    it->err = JS_UNDEFINED;
    imap_iter_end(ctx, it, JS_UNDEFINED);
    return settled(ctx, 0, iter_result(ctx, argc > 0 ? JS_DupValue(ctx, argv[0]) : JS_UNDEFINED, 1));
}

static JSValue iter_self(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return JS_DupValue(ctx, this_val);
}

static void iter_finalizer(JSRuntime* rt, JSValue val)
{
    imap_iter_t* it = imap_iter_of(val);
    if (!it)
        return;
    JS_FreeValueRT(rt, it->q);
    JS_FreeValueRT(rt, it->waiters);
    JS_FreeValueRT(rt, it->err);
    free(it);
}

static void iter_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark_func)
{
    imap_iter_t* it = imap_iter_of(val);
    if (!it)
        return;
    JS_MarkValue(rt, it->q, mark_func);
    JS_MarkValue(rt, it->waiters, mark_func);
    JS_MarkValue(rt, it->err, mark_func);
}

static const JSClassDef iter_class = {
    "ImapFetchIterator",
    .finalizer = iter_finalizer,
    .gc_mark = iter_mark,
};

static const JSCFunctionListEntry iter_proto[] = {
    JS_CFUNC_DEF("next", 0, iter_next),
    JS_CFUNC_DEF("return", 1, iter_return),
    JS_CFUNC_DEF("[Symbol.asyncIterator]", 0, iter_self),
};

imap_iter_t* imap_iter_new(JSContext* ctx, JSValue* obj)
{
    imap_iter_t* it = (imap_iter_t*)calloc(1, sizeof *it);
    if (!it) {
        JS_ThrowOutOfMemory(ctx);
        return NULL;
    }
    it->err = JS_UNDEFINED;
    it->q = JS_NewArray(ctx);
    it->waiters = JS_NewArray(ctx);
    *obj = JS_NewObjectClass(ctx, (int)iter_class_id);
    if (JS_IsException(it->q) || JS_IsException(it->waiters) || JS_IsException(*obj)) {
        JS_FreeValue(ctx, it->q);
        JS_FreeValue(ctx, it->waiters);
        JS_FreeValue(ctx, *obj);
        free(it);
        return NULL;
    }
    JS_SetOpaque(*obj, it);
    return it;
}

static JSValue f_encode(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    const char* s;
    size_t n;
    int utf8 = argc > 1 ? JS_ToBool(ctx, argv[1]) : 0, rc;
    imapk_buf_t o;
    JSValue v;
    (void)this_val;
    if (utf8 < 0)
        return JS_EXCEPTION;
    if (argc < 1 || !JS_IsString(argv[0]))
        return JS_ThrowTypeError(ctx, "encodeMailboxName: name must be a string");
    if (!(s = JS_ToCStringLen(ctx, &n, argv[0])))
        return JS_EXCEPTION;
    if (!str_ok(s, n)) {
        JS_FreeCString(ctx, s);
        return JS_ThrowTypeError(ctx, "encodeMailboxName: NUL or invalid UTF-16 in the name");
    }
    if (utf8) {
        v = JS_NewStringLenWtf8(ctx, s, n);
        JS_FreeCString(ctx, s);
        return v;
    }
    imapk_buf_init(&o, NULL);
    rc = imapk_mutf7_encode(&o, s, n);
    JS_FreeCString(ctx, s);
    v = rc == IMAPK_OK ? JS_NewStringLenWtf8(ctx, o.p ? o.p : "", o.n) : rc == IMAPK_ENOMEM ? JS_ThrowOutOfMemory(ctx) : JS_ThrowTypeError(ctx, "encodeMailboxName: cannot encode the name");
    imapk_buf_free(&o);
    return v;
}

static JSValue f_decode(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    const char* s;
    size_t n;
    int utf8 = argc > 1 ? JS_ToBool(ctx, argv[1]) : 0, rc;
    imapk_buf_t o;
    JSValue v;
    (void)this_val;
    if (utf8 < 0)
        return JS_EXCEPTION;
    if (argc < 1 || !JS_IsString(argv[0]))
        return JS_ThrowTypeError(ctx, "decodeMailboxName: wire must be a string");
    if (!(s = JS_ToCStringLen(ctx, &n, argv[0])))
        return JS_EXCEPTION;
    imapk_buf_init(&o, NULL);
    rc = memchr(s, 0, n) ? IMAPK_EBAD : imapk_mbox_decode(&o, s, n, utf8 ? IMAPK_F_UTF8 : 0);
    JS_FreeCString(ctx, s);
    v = rc == IMAPK_OK ? JS_NewStringLenWtf8(ctx, o.p ? o.p : "", o.n) : rc == IMAPK_ENOMEM ? JS_ThrowOutOfMemory(ctx) : JS_ThrowTypeError(ctx, "decodeMailboxName: not canonical modified UTF-7 (RFC 9051 5.1.3) or not UTF-8");
    imapk_buf_free(&o);
    return v;
}

static const JSCFunctionListEntry imap_funcs[] = {
    JS_CFUNC_DEF("encodeMailboxName", 2, f_encode),
    JS_CFUNC_DEF("decodeMailboxName", 2, f_decode),
};

static int reg_class(JSContext* ctx, JSClassID* id, const JSClassDef* def, const JSCFunctionListEntry* fns, int n)
{
    JSValue proto;
    if (dyn_class_ensure(ctx, id, def) < 0)
        return -1;
    proto = JS_NewObject(ctx);
    if (JS_IsException(proto))
        return -1;
    if (n && JS_SetPropertyFunctionList(ctx, proto, fns, n) < 0) {
        JS_FreeValue(ctx, proto);
        return -1;
    }
    JS_SetClassProto(ctx, *id, proto);
    return 0;
}

static int imap_register(JSContext* ctx, JSModuleDef* m)
{
    JSValue proto;
    if (dyn_class_ensure(ctx, &iter_class_id, &iter_class) < 0)
        return -1;
    proto = JS_NewObject(ctx);
    if (JS_IsException(proto))
        return -1;
    if (JS_SetPropertyFunctionList(ctx, proto, iter_proto, countof(iter_proto)) < 0) {
        JS_FreeValue(ctx, proto);
        return -1;
    }
    JS_SetClassProto(ctx, iter_class_id, proto);
    if (reg_class(ctx, &idle_class_id, &idle_class, idle_proto, countof(idle_proto)) < 0 || reg_class(ctx, &dl_class_id, &dl_class, NULL, 0) < 0)
        return -1;
    if (dyn_register_class(ctx, m, &imap_class_id, &imap_class, imap_proto, countof(imap_proto), imap_ctor, "ImapClient") < 0)
        return -1;
    return JS_SetModuleExportList(ctx, m, imap_funcs, countof(imap_funcs));
}

int js_nat_init_imap(JSContext* ctx)
{
    JSModuleDef* m = JS_NewCModule(ctx, "dyna:imap", imap_register);
    if (!m)
        return -1;
    JS_AddModuleExport(ctx, m, "ImapClient");
    return JS_AddModuleExportList(ctx, m, imap_funcs, countof(imap_funcs));
}
#endif
