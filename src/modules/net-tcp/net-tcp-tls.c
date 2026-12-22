#include "net-tcp-internal.h"
#include "core/dyn-sb.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_NET)

#ifdef CONFIG_TLS
static const char* const tcp_tls_srv_keys[] = { "cert", "key", "alpn", "ca", "requestCert" };
static const char* const tcp_tls_cli_keys[] = { "ca", "servername", "minVersion", "rejectUnauthorized", "cert", "key",
    "alpn" };
#endif

#ifdef CONFIG_TLS
#define TCP_TLS_PROTO_MAX 64

static JSValue tcp_opt_get(JSContext* ctx, JSValueConst obj, const char* key)
{
    JSAtom a = JS_NewAtom(ctx, key);
    JSValue plain, root, o, next, v = JS_UNDEFINED;
    int r = 0, depth;
    if (a == JS_ATOM_NULL)
        return JS_EXCEPTION;
    plain = JS_NewObject(ctx);
    root = JS_IsException(plain) ? JS_EXCEPTION : JS_GetPrototype(ctx, plain);
    JS_FreeValue(ctx, plain);
    if (JS_IsException(root)) {
        JS_FreeAtom(ctx, a);
        return root;
    }
    o = JS_DupValue(ctx, obj);
    for (depth = 0; JS_IsObject(o) && JS_VALUE_GET_PTR(o) != JS_VALUE_GET_PTR(root); depth++) {
        if (depth == TCP_TLS_PROTO_MAX) {
            JS_ThrowTypeError(ctx, "tls: the prototype chain is longer than %d", TCP_TLS_PROTO_MAX);
            r = -1;
            break;
        }
        r = JS_GetOwnProperty(ctx, NULL, o, a);
        if (r)
            break;
        next = JS_GetPrototype(ctx, o);
        JS_FreeValue(ctx, o);
        o = next;
    }
    if (r > 0)
        v = JS_GetProperty(ctx, obj, a);
    else if (r < 0 || JS_IsException(o))
        v = JS_EXCEPTION;
    JS_FreeValue(ctx, o);
    JS_FreeValue(ctx, root);
    JS_FreeAtom(ctx, a);
    return v;
}

static int tcp_tls_text(JSContext* ctx, JSValueConst v, const char* key, int path, char** out)
{
    const char* s;
    size_t n;
    *out = NULL;
    if (!JS_IsString(v) && !(path && dyn_value_is_path(v))) {
        JS_ThrowTypeError(ctx, "tls: %s must be a string%s", key, path ? " or a Path" : "");
        return -1;
    }
    s = JS_ToCStringLen(ctx, &n, v);
    if (!s)
        return -1;
    if (strlen(s) != n) {
        JS_FreeCString(ctx, s);
        JS_ThrowTypeError(ctx, "tls: %s must not contain a NUL byte", key);
        return -1;
    }
    *out = strdup(s);
    JS_FreeCString(ctx, s);
    if (!*out) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    return 0;
}

static int tcp_tls_str(JSContext* ctx, JSValueConst opts, const char* key, int path, char** out)
{
    JSValue w = tcp_opt_get(ctx, opts, key);
    int rc;
    *out = NULL;
    if (JS_IsException(w))
        return -1;
    rc = JS_IsUndefined(w) ? 0 : tcp_tls_text(ctx, w, key, path, out);
    JS_FreeValue(ctx, w);
    return rc;
}

static int tcp_tls_flag(JSContext* ctx, JSValueConst opts, const char* key, int* out)
{
    JSValue w = tcp_opt_get(ctx, opts, key);
    if (JS_IsException(w))
        return -1;
    if (JS_IsUndefined(w))
        return 0;
    if (!JS_IsBool(w)) {
        JS_FreeValue(ctx, w);
        JS_ThrowTypeError(ctx, "tls: %s must be a boolean", key);
        return -1;
    }
    *out = JS_ToBool(ctx, w);
    return 0;
}

static int tcp_tls_protocols(JSContext* ctx, JSValueConst list, char** out)
{
    dyn_sb_t b;
    uint32_t i, n = 0;
    dyn_sb_init(&b);
    if (dyn_js_len_u32(ctx, list, &n))
        return -1;
    if (!n)
        return 0;
    for (i = 0; i < n; i++) {
        JSValue e = JS_GetPropertyUint32(ctx, list, i);
        char* name = NULL;
        int rc = JS_IsException(e) ? -1 : tcp_tls_text(ctx, e, "alpn", 0, &name);
        JS_FreeValue(ctx, e);
        if (rc == 0 && (!*name || strchr(name, ','))) {
            JS_ThrowTypeError(ctx, "tls: alpn names are non-empty and hold no comma");
            rc = -1;
        }
        if (rc == 0) {
            if (i)
                dyn_sb_putc(&b, ',');
            dyn_sb_puts(&b, name);
            if (b.n > 65535) {
                JS_ThrowRangeError(ctx, "tls: alpn is longer than 65535 bytes");
                rc = -1;
            }
        }
        free(name);
        if (rc) {
            dyn_sb_free(&b);
            return -1;
        }
    }
    dyn_sb_putc(&b, 0);
    if (b.oom) {
        dyn_sb_free(&b);
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    *out = b.p;
    return 0;
}

static int tcp_tls_alpn(JSContext* ctx, JSValueConst opts, int allow_list, char** out)
{
    JSValue w = tcp_opt_get(ctx, opts, "alpn");
    int rc = 0;
    *out = NULL;
    if (JS_IsException(w))
        return -1;
    if (allow_list && JS_IsArray(ctx, w))
        rc = tcp_tls_protocols(ctx, w, out);
    else if (!JS_IsUndefined(w))
        rc = tcp_tls_text(ctx, w, "alpn", 0, out);
    JS_FreeValue(ctx, w);
    return rc;
}

int tcp_setup_tls_server(JSContext* ctx, dyn_tcp_t* t, JSValueConst opts)
{
    JSValue v;
    char *cert = NULL, *key = NULL, *ca = NULL, *alpn = NULL, err[256];
    dyn_tls_srv_opts_t so;
    int rc = -1, request_cert = 0;

    if (!JS_IsObject(opts))
        return 0;
    v = JS_GetPropertyStr(ctx, opts, "tls");
    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v))
        return 0;
    if (!JS_IsObject(v)) {
        JS_FreeValue(ctx, v);
        JS_ThrowTypeError(ctx, "TCPServer: tls must be an object { cert, key, alpn, ca, requestCert }");
        return -1;
    }
    if (dyn_opts_strict(ctx, v, tcp_tls_srv_keys, 5)
        || tcp_tls_str(ctx, v, "cert", 1, &cert)
        || tcp_tls_str(ctx, v, "key", 1, &key)
        || tcp_tls_alpn(ctx, v, 0, &alpn)
        || tcp_tls_str(ctx, v, "ca", 1, &ca)
        || tcp_tls_flag(ctx, v, "requestCert", &request_cert))
        goto done;
    memset(&so, 0, sizeof so);
    so.cert = cert;
    so.key = key;
    so.alpn = alpn;
    so.ca_file = ca;
    so.request_cert = request_cert;
    if (!cert || !key) {
        JS_ThrowTypeError(ctx, "TCPServer: tls needs both `cert` and `key` "
                               "(PEM paths); there is no self-signed default");
        goto done;
    }
    t->tls_ctx = dyn_tls_ctx_server(&so, err, sizeof err);
    if (!t->tls_ctx) {
        JS_ThrowInternalError(ctx, "TCPServer: tls: %s", err);
        goto done;
    }
    rc = 0;
done:
    free(cert);
    free(key);
    free(ca);
    free(alpn);
    JS_FreeValue(ctx, v);
    return rc;
}

int tcp_setup_tls(JSContext* ctx, dyn_tcp_t* t, JSValueConst opts,
    const char* host)
{
    JSValue v = JS_GetPropertyStr(ctx, opts, "tls");
    dyn_tls_opts_t o;
    char *ca = NULL, *sni = NULL, *minv = NULL, *cert = NULL, *key = NULL;
    char *alpn = NULL, err[192];
    int rc = -1, verify = 1;

    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v) || (JS_IsBool(v) && !JS_ToBool(ctx, v)))
        return 0;
    memset(&o, 0, sizeof o);
    o.min_version = 12;
    if (!JS_IsBool(v)) {
        if (!JS_IsObject(v)) {
            JS_ThrowTypeError(ctx, "tls must be a boolean or an object { ca, servername, minVersion, rejectUnauthorized, cert, key, alpn }");
            goto out;
        }
        if (dyn_opts_strict(ctx, v, tcp_tls_cli_keys, 7)
            || tcp_tls_str(ctx, v, "ca", 1, &ca)
            || tcp_tls_str(ctx, v, "servername", 0, &sni)
            || tcp_tls_str(ctx, v, "minVersion", 0, &minv)
            || tcp_tls_flag(ctx, v, "rejectUnauthorized", &verify)
            || tcp_tls_str(ctx, v, "cert", 1, &cert)
            || tcp_tls_str(ctx, v, "key", 1, &key)
            || tcp_tls_alpn(ctx, v, 1, &alpn))
            goto out;
    }
    if (minv && strcmp(minv, "1.2") && strcmp(minv, "1.3")) {
        JS_ThrowRangeError(ctx, "tls: minVersion is \"1.2\" or \"1.3\"");
        goto out;
    }
    if (minv && !strcmp(minv, "1.3"))
        o.min_version = 13;
    o.insecure = !verify;
    o.ca_file = ca;
    o.cert = cert;
    o.key = key;
    o.alpn = alpn;

    t->tls_servername = strdup(sni ? sni : (host ? host : ""));
    if (!t->tls_servername) {
        JS_ThrowOutOfMemory(ctx);
        goto out;
    }
    t->tls_ctx = dyn_tls_ctx_client(&o, err, sizeof err);
    if (!t->tls_ctx)
        JS_ThrowInternalError(ctx, "tls: %s", err);
    else
        rc = 0;

out:
    free(ca);
    free(cert);
    free(key);
    free(sni);
    free(minv);
    free(alpn);
    JS_FreeValue(ctx, v);
    return rc;
}
#endif

#endif
