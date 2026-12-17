#include "ftp-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_FTP)
#include <arpa/inet.h>
#include <math.h>
#include <netinet/in.h>
#include <stdio.h>

static JSClassID ftp_class_id;
static _Thread_local int ftp_in_final;

static const char* const ftp_keys[] = {
    "host", "port", "name", "tls", "cert", "key", "requireTls", "requireProtP", "requireSessionReuse", "activeMode",
    "passivePorts", "passiveAddress", "strictDataPeer", "onAuth", "onCommand", "limits", "meta",
};
static const char* const lim_keys[] = {
    "maxConnections", "maxPerIp", "maxLoginFailures", "loginDelayMs", "idleTimeoutMs", "dataTimeoutMs", "bandwidth", "lineBytes", "listBytes",
};
static const char* const meta_keys[] = { "sendfile" };
static const char perm_letters[] = "elradfmw";

static void ftp_srv_free(ftp_srv_t* sv)
{
    if (sv->hooked)
        dyn_net_off_drain(sv);
    if (sv->aio && !sv->released)
        dyn_net_reactor_release_rt(sv->rt);
#ifdef CONFIG_TLS
    if (sv->tls_ctx)
        dyn_tls_ctx_free(sv->tls_ctx);
#endif
    JS_FreeValueRT(sv->rt, sv->on_auth);
    JS_FreeValueRT(sv->rt, sv->on_command);
    free(sv->host);
    free(sv->name);
    free(sv->cert);
    free(sv->key);
    free(sv);
}

void ftp_srv_unref(ftp_srv_t* sv)
{
    if (--sv->refs == 0 && sv->cb_depth == 0)
        ftp_srv_free(sv);
}

static void set_str(JSContext* ctx, JSValueConst o, const char* k, const char* p, size_t n)
{
    JS_SetPropertyStr(ctx, o, k, p ? JS_NewStringLen(ctx, p, n) : JS_NULL);
}

int ftp_session_new(ftp_conn_t* c)
{
    ftp_srv_t* sv = c->sv;
    JSContext* ctx = sv->ctx;
    JSValue o = JS_NewObject(ctx);
    if (JS_IsException(o)) {
        JS_FreeValue(ctx, JS_GetException(ctx));
        return -1;
    }
    JS_SetPropertyStr(ctx, o, "id", JS_NewFloat64(ctx, (double)sv->sessions));
    set_str(ctx, o, "remoteAddress", c->peer_ip, strlen(c->peer_ip));
    JS_SetPropertyStr(ctx, o, "remotePort", JS_NewInt32(ctx, c->peer_port));
    JS_SetPropertyStr(ctx, o, "tls", JS_FALSE);
    set_str(ctx, o, "user", NULL, 0);
    if (JS_HasException(ctx))
        dyn_exc_drop(ctx);
    c->session = o;
    return 0;
}

static void dec_reset(ftpe_t* e)
{
    free(e->dec_root);
    free(e->dec_text);
    e->dec_root = e->dec_text = NULL;
    e->dec_ok = e->dec_code = 0;
    e->dec_perms = 0;
}

static int str_ok(const char* s, size_t n)
{
    return !memchr(s, 0, n) && ftpk_utf8_valid((const uint8_t*)s, n);
}

static char* prop_str(JSContext* ctx, JSValueConst o, const char* k, size_t max, int* bad, int* missing)
{
    JSValue v = JS_GetPropertyStr(ctx, o, k);
    const char* s;
    size_t n;
    char* out = NULL;
    *missing = 0;
    if (JS_IsException(v)) {
        *bad = 1;
        return NULL;
    }
    if (JS_IsUndefined(v)) {
        *missing = 1;
        return NULL;
    }
    if (!JS_IsString(v)) {
        JS_FreeValue(ctx, v);
        *bad = 1;
        return NULL;
    }
    s = JS_ToCStringLen(ctx, &n, v);
    JS_FreeValue(ctx, v);
    if (!s) {
        *bad = 1;
        return NULL;
    }
    if (n > max || !str_ok(s, n) || !(out = strdup(s)))
        *bad = 1;
    JS_FreeCString(ctx, s);
    return out;
}

static int perms_of(const char* s, unsigned* out)
{
    unsigned m = 0;
    for (; *s; s++) {
        const char* p = strchr(perm_letters, *s);
        if (!p)
            return -1;
        m |= 1u << (p - perm_letters);
    }
    *out = m;
    return 0;
}

static void auth_verdict(ftp_conn_t* c, int rejected, JSValueConst v)
{
    JSContext* ctx = c->sv->ctx;
    ftpe_t* e = &c->eng;
    int bad = 0, miss = 0;
    dec_reset(e);
    if (rejected || JS_IsUndefined(v) || JS_IsNull(v) || JS_IsBool(v)) {
        if (rejected || (JS_IsBool(v) && JS_ToBool(ctx, v)))
            c->sv->hook_errors += rejected || JS_IsBool(v);
        c->sv->login_failures++;
        return;
    }
    if (!JS_IsObject(v))
        bad = 1;
    if (!bad) {
        char* root = prop_str(ctx, v, "root", FTPK_PATH_MAX - 1, &bad, &miss);
        char* perms = bad ? NULL : prop_str(ctx, v, "perms", 64, &bad, &miss);
        unsigned pm = FTP_P_E | FTP_P_L | FTP_P_R;
        if (!bad && perms && perms_of(perms, &pm) < 0)
            bad = 1;
        if (!bad && (!root || root[0] != '/'))
            bad = 1;
        free(perms);
        if (!bad) {
            e->dec_ok = 1;
            e->dec_root = root;
            e->dec_perms = pm;
        } else
            free(root);
    }
    if (JS_HasException(ctx))
        dyn_exc_drop(ctx);
    if (bad) {
        c->sv->hook_errors++;
        c->sv->login_failures++;
    } else
        c->sv->logins++;
}

static void cmd_verdict(ftp_conn_t* c, int rejected, JSValueConst v)
{
    JSContext* ctx = c->sv->ctx;
    ftpe_t* e = &c->eng;
    dec_reset(e);
    if (rejected) {
        c->sv->hook_errors++;
        e->dec_code = 451;
        e->dec_text = strdup("Local error in processing");
        return;
    }
    if (JS_IsUndefined(v) || (JS_IsBool(v) && JS_ToBool(ctx, v))) {
        e->dec_ok = 1;
        return;
    }
    if (JS_IsBool(v))
        return;
    if (JS_IsObject(v)) {
        JSValue cv = JS_GetPropertyStr(ctx, v, "code");
        int32_t code = 0;
        int bad = JS_IsException(cv) || !JS_IsNumber(cv) || JS_ToInt32(ctx, &code, cv) != 0 || code < 400 || code > 599, miss = 0;
        char* m;
        JS_FreeValue(ctx, cv);
        m = bad ? NULL : prop_str(ctx, v, "message", 512, &bad, &miss);
        if (JS_HasException(ctx))
            dyn_exc_drop(ctx);
        if (!bad) {
            e->dec_code = code;
            e->dec_text = m;
            return;
        }
        free(m);
    }
    if (JS_HasException(ctx))
        dyn_exc_drop(ctx);
    c->sv->hook_errors++;
    e->dec_code = 451;
    e->dec_text = strdup("Local error in processing");
}

static void settle(ftp_conn_t* c, int rejected, JSValueConst v)
{
    c->waiting = 0;
    if (c->dead || c->closing)
        return;
    if (c->eng.pend == PE_AUTH)
        auth_verdict(c, rejected, v);
    else
        cmd_verdict(c, rejected, v);
    ftp_decided(c);
}

static JSValue on_react(JSContext* ctx, JSValueConst data, int magic, int is_reject, JSValueConst arg)
{
    DynResource* r = (DynResource*)JS_GetOpaque(data, ftp_class_id);
    ftp_srv_t* sv;
    ftp_conn_t* c;
    (void)ctx;
    if (!r || r->closed || !r->native)
        return JS_UNDEFINED;
    sv = (ftp_srv_t*)r->native;
    for (c = sv->conns; c; c = c->next)
        if (c->waiting && c->wait_seq == (uint32_t)magic) {
            c->refs++;
            settle(c, is_reject, arg);
            ftp_conn_unref(c);
            break;
        }
    if (sv->cb_depth == 0) {
        sv->cb_depth++;
        ftp_run_parked(sv);
        sv->cb_depth--;
        sv->refs++;
        ftp_srv_unref(sv);
    }
    return JS_UNDEFINED;
}

static void call_hook(ftp_conn_t* c, JSValueConst fn, JSValue arg)
{
    ftp_srv_t* sv = c->sv;
    JSContext* ctx = sv->ctx;
    JSValueConst argv[2] = { c->session, arg };
    JSValue r;
    c->refs++;
    r = JS_Call(ctx, fn, JS_UNDEFINED, 2, argv);
    JS_FreeValue(ctx, arg);
    if (JS_IsException(r)) {
        int unc = JS_HasUncatchableException(ctx);
        JSValue ex = JS_GetException(ctx);
        if (unc)
            js_std_set_job_error_rt(JS_GetRuntime(ctx), JS_DupValue(ctx, ex));
        settle(c, 1, ex);
        JS_FreeValue(ctx, ex);
    } else if ((int)JS_PromiseState(ctx, r) >= 0) {
        JSValue rx = JS_NewPromiseReaction(ctx, on_react, sv->self, (int)++sv->seq);
        c->waiting = 1;
        c->wait_seq = sv->seq;
        if (JS_IsException(rx) || JS_PromiseReact(ctx, r, rx) < 0) {
            dyn_exc_drop(ctx);
            settle(c, 1, JS_UNDEFINED);
        }
        JS_FreeValue(ctx, rx);
    } else
        settle(c, 0, r);
    JS_FreeValue(ctx, r);
    ftp_conn_unref(c);
}

void ftp_dispatch(ftp_conn_t* c)
{
    ftp_srv_t* sv = c->sv;
    JSContext* ctx = sv->ctx;
    ftpe_t* e = &c->eng;
    JSValue o;
    if (ftp_in_final || c->dead || sv->closing)
        return;
    JS_SetPropertyStr(ctx, c->session, "tls", JS_NewBool(ctx, e->tls_on));
    o = JS_NewObject(ctx);
    if (e->pend == PE_AUTH) {
        set_str(ctx, o, "user", e->user ? e->user : "", e->user ? strlen(e->user) : 0);
        set_str(ctx, o, "password", (const char*)e->cmd.arg, e->cmd.argn);
        if (JS_HasException(ctx) || JS_IsException(o)) {
            dyn_exc_drop(ctx);
            JS_FreeValue(ctx, o);
            settle(c, 1, JS_UNDEFINED);
            return;
        }
        call_hook(c, sv->on_auth, o);
        return;
    }
    if (e->authed)
        set_str(ctx, c->session, "user", e->user ? e->user : "", e->user ? strlen(e->user) : 0);
    JS_SetPropertyStr(ctx, o, "command", JS_NewString(ctx, ftpk_verb_name(e->cmd.verb)));
    set_str(ctx, o, "argument", (const char*)e->cmd.arg, e->cmd.argn);
    set_str(ctx, o, "path", e->has_path ? e->path : NULL, e->pathn);
    if (JS_HasException(ctx) || JS_IsException(o)) {
        dyn_exc_drop(ctx);
        JS_FreeValue(ctx, o);
        settle(c, 1, JS_UNDEFINED);
        return;
    }
    call_hook(c, sv->on_command, o);
}

static void ftp_shutdown(ftp_srv_t* sv, int bye)
{
    ftp_conn_t* c;
    if (sv->closing)
        return;
    sv->closing = 1;
    if (sv->listen_fd >= 0) {
        dyn_aio_close(sv->aio, sv->listen_fd);
        sv->listen_fd = -1;
    }
    for (;;) {
        for (c = sv->conns; c && (c->dead || c->closing); c = c->next)
            ;
        if (!c)
            break;
        ftp_kill(c, bye);
    }
    for (;;) {
        for (c = sv->conns; c && c->dead; c = c->next)
            ;
        if (!c || bye)
            break;
        ftp_kill(c, 0);
    }
    ftp_run_parked(sv);
    if (sv->hooked) {
        dyn_net_off_drain(sv);
        sv->hooked = 0;
    }
}

static void ftp_dispose(void* native)
{
    ftp_srv_t* sv = (ftp_srv_t*)native;
    if (!sv)
        return;
    sv->cb_depth++;
    ftp_shutdown(sv, !ftp_in_final);
    sv->cb_depth--;
    ftp_srv_unref(sv);
}

static void ftp_finalizer(JSRuntime* rt, JSValue val)
{
    ftp_in_final++;
    dyn_res_finalizer(rt, val);
    ftp_in_final--;
}

static char* opt_str(JSContext* ctx, JSValueConst o, const char* k, int* bad)
{
    JSValue v;
    const char* s;
    size_t n, i;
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
        JS_ThrowTypeError(ctx, "FtpServer: option '%s' must be a string", k);
        *bad = 1;
        return NULL;
    }
    s = JS_ToCStringLen(ctx, &n, v);
    JS_FreeValue(ctx, v);
    if (!s) {
        *bad = 1;
        return NULL;
    }
    for (i = 0; i < n && s[i] != 0 && s[i] != '\r' && s[i] != '\n'; i++)
        ;
    if (i < n || !ftpk_utf8_valid((const uint8_t*)s, n)) {
        JS_ThrowTypeError(ctx, "FtpServer: option '%s' contains NUL, CR, LF or invalid UTF-16", k);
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
    if (*bad || JS_IsUndefined(o))
        return dflt;
    v = JS_GetPropertyStr(ctx, o, k);
    if (JS_IsException(v)) {
        *bad = 1;
        return dflt;
    }
    if (JS_IsUndefined(v))
        return dflt;
    if (JS_ToFloat64(ctx, &d, v) < 0 || !(d >= (double)lo && d <= (double)hi) || d != floor(d)) {
        JS_FreeValue(ctx, v);
        if (!JS_HasException(ctx))
            JS_ThrowRangeError(ctx, "FtpServer: option '%s' must be an integer in %lld..%lld", k, (long long)lo, (long long)hi);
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
    if (*bad || JS_IsUndefined(o))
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
        JS_ThrowTypeError(ctx, "FtpServer: option '%s' must be an object", k);
        return -1;
    }
    if (dyn_opts_strict(ctx, v, keys, nk)) {
        JS_FreeValue(ctx, v);
        return -1;
    }
    *out = v;
    return 0;
}

static int opt_fn(JSContext* ctx, JSValueConst o, const char* k, JSValue* out)
{
    JSValue v = JS_GetPropertyStr(ctx, o, k);
    if (JS_IsException(v))
        return -1;
    if (!JS_IsUndefined(v) && !JS_IsFunction(ctx, v)) {
        JS_FreeValue(ctx, v);
        JS_ThrowTypeError(ctx, "FtpServer: %s must be a function", k);
        return -1;
    }
    *out = v;
    return 0;
}

static int opt_ports(JSContext* ctx, JSValueConst o, ftp_cfg_t* cfg)
{
    JSValue v = JS_GetPropertyStr(ctx, o, "passivePorts"), x;
    uint32_t n = 0, i;
    double d[2];
    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v))
        return 0;
    if (!JS_IsArray(ctx, v) || dyn_js_len_u32(ctx, v, &n) || n != 2) {
        JS_FreeValue(ctx, v);
        if (!JS_HasException(ctx))
            JS_ThrowTypeError(ctx, "FtpServer: passivePorts must be [low, high]");
        return -1;
    }
    for (i = 0; i < 2; i++) {
        x = JS_GetPropertyUint32(ctx, v, i);
        if (JS_IsException(x) || JS_ToFloat64(ctx, &d[i], x) < 0) {
            JS_FreeValue(ctx, x);
            JS_FreeValue(ctx, v);
            return -1;
        }
        JS_FreeValue(ctx, x);
    }
    JS_FreeValue(ctx, v);
    if (!(d[0] >= 1024 && d[1] <= 65535 && d[0] <= d[1]) || d[0] != floor(d[0]) || d[1] != floor(d[1])) {
        JS_ThrowRangeError(ctx, "FtpServer: passivePorts must be integers with 1024 <= low <= high <= 65535");
        return -1;
    }
    cfg->pasv_lo = (uint16_t)d[0];
    cfg->pasv_hi = (uint16_t)d[1];
    return 0;
}

int ftp_opts(JSContext* ctx, ftp_srv_t* sv, JSValueConst o)
{
    ftp_cfg_t* cfg = &sv->cfg;
    JSValue lim = JS_UNDEFINED, meta = JS_UNDEFINED;
    int bad = 0, sec;
    char *tls, *pip;
    if (dyn_opts_strict(ctx, o, ftp_keys, (int)countof(ftp_keys)))
        return -1;
    sv->host = opt_str(ctx, o, "host", &bad);
    sv->name = opt_str(ctx, o, "name", &bad);
    sv->cert = opt_str(ctx, o, "cert", &bad);
    sv->key = opt_str(ctx, o, "key", &bad);
    tls = opt_str(ctx, o, "tls", &bad);
    cfg->tls = sv->cert ? FTP_TLS_EXPLICIT : FTP_TLS_NONE;
    if (!bad && tls)
        cfg->tls = !strcmp(tls, "none") ? FTP_TLS_NONE : !strcmp(tls, "explicit") ? FTP_TLS_EXPLICIT : !strcmp(tls, "implicit") ? FTP_TLS_IMPLICIT : -1;
    free(tls);
    if (bad)
        return -1;
    if (cfg->tls < 0) {
        JS_ThrowRangeError(ctx, "FtpServer: tls must be 'none', 'explicit' or 'implicit'");
        return -1;
    }
    if (cfg->tls != FTP_TLS_NONE && (!sv->cert || !sv->key)) {
        JS_ThrowTypeError(ctx, "FtpServer: tls needs cert and key (PEM file paths)");
        return -1;
    }
    sec = cfg->tls != FTP_TLS_NONE;
    sv->port = (uint16_t)opt_num(ctx, o, "port", cfg->tls == FTP_TLS_IMPLICIT ? 990 : 21, 0, 65535, &bad);
    cfg->require_tls = opt_bool(ctx, o, "requireTls", sec, &bad);
    cfg->require_prot = opt_bool(ctx, o, "requireProtP", sec, &bad);
    cfg->require_reuse = opt_bool(ctx, o, "requireSessionReuse", sec, &bad);
    cfg->active = opt_bool(ctx, o, "activeMode", 0, &bad);
    cfg->strict_peer = opt_bool(ctx, o, "strictDataPeer", 1, &bad);
    if (bad)
        return -1;
    if (!sec && (cfg->require_tls || cfg->require_prot || cfg->require_reuse)) {
        JS_ThrowTypeError(ctx, "FtpServer: requireTls, requireProtP and requireSessionReuse need tls");
        return -1;
    }
    if (opt_ports(ctx, o, cfg) < 0)
        return -1;
    pip = opt_str(ctx, o, "passiveAddress", &bad);
    if (bad)
        return -1;
    if (pip) {
        int ok = inet_pton(AF_INET, pip, cfg->pasv_ip) == 1;
        free(pip);
        if (!ok) {
            JS_ThrowTypeError(ctx, "FtpServer: passiveAddress must be an IPv4 address");
            return -1;
        }
        cfg->has_pasv_ip = 1;
    }
    if (opt_fn(ctx, o, "onAuth", &sv->on_auth) < 0 || opt_fn(ctx, o, "onCommand", &sv->on_command) < 0)
        return -1;
    if (JS_IsUndefined(sv->on_auth)) {
        JS_ThrowTypeError(ctx, "FtpServer: onAuth is required");
        return -1;
    }
    cfg->has_cmd_hook = !JS_IsUndefined(sv->on_command);
    if (sub_bag(ctx, o, "limits", lim_keys, (int)countof(lim_keys), &lim) < 0)
        return -1;
    cfg->max_conns = (uint32_t)opt_num(ctx, lim, "maxConnections", 100, 1, 100000, &bad);
    cfg->max_per_ip = (uint32_t)opt_num(ctx, lim, "maxPerIp", 8, 1, 100000, &bad);
    cfg->max_fails = (uint32_t)opt_num(ctx, lim, "maxLoginFailures", 3, 1, 100, &bad);
    cfg->login_delay_ms = (uint32_t)opt_num(ctx, lim, "loginDelayMs", 1000, 0, 60000, &bad);
    cfg->idle_ms = (uint32_t)opt_num(ctx, lim, "idleTimeoutMs", 300000, 1000, 86400000, &bad);
    cfg->data_ms = (uint32_t)opt_num(ctx, lim, "dataTimeoutMs", 60000, 1000, 3600000, &bad);
    cfg->bandwidth = (uint64_t)opt_num(ctx, lim, "bandwidth", 0, 0, (int64_t)1 << 40, &bad);
    cfg->line_max = (uint32_t)opt_num(ctx, lim, "lineBytes", FTPK_LINE_MAX_DEFAULT, 512, 65536, &bad);
    cfg->list_max = (uint64_t)opt_num(ctx, lim, "listBytes", 16777216, 4096, (int64_t)1 << 30, &bad);
    JS_FreeValue(ctx, lim);
    if (bad || sub_bag(ctx, o, "meta", meta_keys, (int)countof(meta_keys), &meta) < 0)
        return -1;
    cfg->sendfile = opt_bool(ctx, meta, "sendfile", 1, &bad);
    JS_FreeValue(ctx, meta);
    if (bad)
        return -1;
    if (!sv->name && !(sv->name = strdup("dynajs FTP")))
        return JS_ThrowOutOfMemory(ctx), -1;
    cfg->name = sv->name;
    return 0;
}

static JSValue ftp_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    JSValueConst o = argc > 0 ? argv[0] : JS_UNDEFINED;
    ftp_srv_t* sv;
    if (!JS_IsObject(o))
        return JS_ThrowTypeError(ctx, "FtpServer: expects an options object with onAuth");
    sv = (ftp_srv_t*)calloc(1, sizeof *sv);
    if (!sv)
        return JS_ThrowOutOfMemory(ctx);
    sv->ctx = ctx;
    sv->rt = JS_GetRuntime(ctx);
    sv->refs = 1;
    sv->listen_fd = -1;
    sv->self = sv->on_auth = sv->on_command = JS_UNDEFINED;
    sv->released = 1;
    if (ftp_opts(ctx, sv, o) < 0) {
        ftp_srv_free(sv);
        return JS_EXCEPTION;
    }
#ifdef CONFIG_TLS
    if (sv->cfg.tls != FTP_TLS_NONE) {
        dyn_tls_srv_opts_t to;
        char terr[192];
        memset(&to, 0, sizeof to);
        to.cert = sv->cert;
        to.key = sv->key;
        sv->tls_ctx = dyn_tls_ctx_server(&to, terr, sizeof terr);
        if (!sv->tls_ctx) {
            ftp_srv_free(sv);
            return JS_ThrowTypeError(ctx, "FtpServer: %s", terr);
        }
    }
#else
    if (sv->cfg.tls != FTP_TLS_NONE) {
        ftp_srv_free(sv);
        return dyn_tls_missing(ctx, "FtpServer", "tls");
    }
#endif
    sv->aio = dyn_net_reactor_acquire(ctx);
    if (!sv->aio) {
        ftp_srv_free(sv);
        return dyn_net_throw_no_reactor(ctx, "FtpServer");
    }
    sv->released = 0;
    return dyn_res_wrap(ctx, new_target, ftp_class_id, sv, ftp_dispose);
}

static ftp_srv_t* ftp_this(JSContext* ctx, JSValueConst this_val)
{
    return (ftp_srv_t*)dyn_res_native(ctx, this_val, ftp_class_id);
}

static JSValue ftp_listen(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    ftp_srv_t* sv = ftp_this(ctx, this_val);
    struct sockaddr_storage ss;
    socklen_t sl = sizeof ss;
    const char* h;
    (void)argc;
    (void)argv;
    if (!sv)
        return JS_EXCEPTION;
    if (sv->listening || sv->closing)
        return JS_ThrowTypeError(ctx, "FtpServer: already listening or closed");
    h = sv->host ? sv->host : "127.0.0.1";
    sv->listen_fd = dyn_aio_listen(sv->aio, h, sv->port, 512);
    if (sv->listen_fd < 0)
        return JS_ThrowInternalError(ctx, "FtpServer: cannot listen on %s:%u", h, sv->port);
    if (getsockname(sv->listen_fd, (struct sockaddr*)&ss, &sl) == 0)
        sv->port = ntohs(ss.ss_family == AF_INET6 ? ((struct sockaddr_in6*)&ss)->sin6_port : ((struct sockaddr_in*)&ss)->sin_port);
    if (dyn_net_on_drain(ftp_tick, sv) == 0)
        sv->hooked = 1;
    if (dyn_aio_accept(sv->aio, sv->listen_fd, ftp_on_accept, sv) < 0 || dyn_res_pin(ctx, this_val, ftp_class_id) < 0) {
        ftp_shutdown(sv, 0);
        return JS_ThrowInternalError(ctx, "FtpServer: accept failed");
    }
    sv->self = this_val;
    sv->listening = 1;
    return JS_NewInt32(ctx, sv->port);
}

static JSValue ftp_get_port(JSContext* ctx, JSValueConst this_val)
{
    ftp_srv_t* sv = ftp_this(ctx, this_val);
    return sv ? JS_NewInt32(ctx, sv->port) : JS_EXCEPTION;
}

static JSValue ftp_stats(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    ftp_srv_t* sv = ftp_this(ctx, this_val);
    JSValue o;
    (void)argc;
    (void)argv;
    if (!sv)
        return JS_EXCEPTION;
    o = JS_NewObject(ctx);
    JS_DefinePropertyValueStr(ctx, o, "connections", JS_NewInt32(ctx, sv->nconns), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "sessions", JS_NewFloat64(ctx, (double)sv->sessions), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "refused", JS_NewFloat64(ctx, (double)sv->refused), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "logins", JS_NewFloat64(ctx, (double)sv->logins), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "loginFailures", JS_NewFloat64(ctx, (double)sv->login_failures), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "hookErrors", JS_NewFloat64(ctx, (double)sv->hook_errors), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "filesIn", JS_NewFloat64(ctx, (double)sv->files_in), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "filesOut", JS_NewFloat64(ctx, (double)sv->files_out), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "bytesIn", JS_NewFloat64(ctx, (double)sv->bytes_in), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "bytesOut", JS_NewFloat64(ctx, (double)sv->bytes_out), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "jobs", JS_NewFloat64(ctx, (double)sv->jobs), JS_PROP_C_W_E);
    return o;
}

static const JSCFunctionListEntry ftp_proto[] = {
    JS_CFUNC_DEF("listen", 0, ftp_listen),
    JS_CFUNC_DEF("stats", 0, ftp_stats),
    JS_CGETSET_DEF("port", ftp_get_port, NULL),
};

static void ftp_gc_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark_func)
{
    DynResource* res = (DynResource*)JS_GetOpaque(val, ftp_class_id);
    ftp_srv_t* sv;
    ftp_conn_t* c;
    if (!res || res->closed || !res->native)
        return;
    sv = (ftp_srv_t*)res->native;
    JS_MarkValue(rt, sv->on_auth, mark_func);
    JS_MarkValue(rt, sv->on_command, mark_func);
    for (c = sv->conns; c; c = c->next)
        JS_MarkValue(rt, c->session, mark_func);
}

static const JSClassDef ftp_class = {
    "FtpServer",
    .finalizer = ftp_finalizer,
    .gc_mark = ftp_gc_mark,
};

static int ftp_register(JSContext* ctx, JSModuleDef* m)
{
    if (dyn_register_class(ctx, m, &ftp_class_id, &ftp_class, ftp_proto, countof(ftp_proto), ftp_ctor, "FtpServer") < 0)
        return -1;
    return ftp_client_register(ctx, m);
}

int js_nat_init_ftp(JSContext* ctx)
{
    JSModuleDef* m = JS_NewCModule(ctx, "dyna:ftp", ftp_register);
    if (!m)
        return -1;
    JS_AddModuleExport(ctx, m, "FtpServer");
    JS_AddModuleExport(ctx, m, "FtpClient");
    return 0;
}
#endif
