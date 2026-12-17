#include "s3-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_S3) && defined(CONFIG_NATIVE_MODULE_HTTP)

JSClassID s3_client_class_id;
JSClassID s3_error_class_id;

static JSClassDef s3_client_class = { "S3Client", dyn_res_finalizer, NULL, NULL, NULL };
static JSClassDef s3_error_class = { "S3Error", NULL, NULL, NULL, NULL };

s3_client_t* s3_client_this(JSContext* ctx, JSValueConst this_val)
{
    return (s3_client_t*)dyn_res_native(ctx, this_val, s3_client_class_id);
}

static void s3_client_dispose(void* native)
{
    s3_client_t* cl = (s3_client_t*)native;
    atomic_store(&cl->closed, 1);
    s3_client_drop_idle(cl);
    s3_client_unref(cl);
}

static int s3_env(const char* name, char** out)
{
    const char* v = getenv(name);
    if (!v || !*v)
        return 0;
    *out = strdup(v);
    return *out ? 0 : -1;
}

static int s3_opt_str(JSContext* ctx, JSValueConst opts, const char* key, char** out)
{
    JSValue v;
    size_t n;
    char who[64];
    if (dyn_get(ctx, opts, key, &v))
        return -1;
    if (JS_IsUndefined(v))
        return 0;
    snprintf(who, sizeof who, "S3Client: %s", key);
    free(*out);
    *out = s3_dup_string(ctx, v, who, &n);
    JS_FreeValue(ctx, v);
    if (!*out)
        return -1;
    if (!n || strlen(*out) != n) {
        JS_ThrowTypeError(ctx, "%s must be a non-empty string without NUL", who);
        return -1;
    }
    return 0;
}

static int s3_opt_int(JSContext* ctx, JSValueConst opts, const char* key, int64_t lo, int64_t hi, int64_t* out)
{
    JSValue v;
    double d = 0;
    if (dyn_get(ctx, opts, key, &v))
        return -1;
    if (JS_IsUndefined(v))
        return 0;
    if (!JS_IsNumber(v) || JS_ToFloat64(ctx, &d, v) || !(d >= (double)lo && d <= (double)hi) || d != (double)(int64_t)d) {
        JS_FreeValue(ctx, v);
        JS_ThrowRangeError(ctx, "S3Client: %s must be an integer in %lld..%lld", key, (long long)lo, (long long)hi);
        return -1;
    }
    JS_FreeValue(ctx, v);
    *out = (int64_t)d;
    return 0;
}

static int s3_region_ok(const char* r)
{
    size_t i, n = strlen(r);
    if (!n || n > 64)
        return 0;
    for (i = 0; i < n; i++)
        if (!((r[i] >= 'a' && r[i] <= 'z') || (r[i] >= '0' && r[i] <= '9') || r[i] == '-'))
            return 0;
    return 1;
}

static int s3_set_endpoint(JSContext* ctx, s3_client_t* cl, const char* url)
{
    httpk_url_t u;
    size_t n = strlen(url);
    if (!httpk_value_ok(url, n) || strchr(url, '@') || httpk_url_split(url, n, &u) < 0 || u.query_len || u.path_len > 1) {
        JS_ThrowTypeError(ctx, "S3Client: endpoint must be http(s)://host[:port] without a path or query");
        return -1;
    }
    cl->https = u.https;
    cl->port = u.port;
    cl->default_port = u.default_port;
    free(cl->host);
    cl->host = strndup(url + u.host, u.host_len);
    if (!cl->host) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    return 0;
}

static const char* const s3_ctor_keys[] = { "region", "endpoint", "pathStyle", "accessKeyId", "secretAccessKey",
    "sessionToken", "credentials", "profile", "roleArn", "webIdentityTokenFile", "roleSessionName", "maxAttempts",
    "timeout", "ca", "dyna" };
static const char* const s3_dyna_keys[] = { "checksum", "verifyChecksum", "payloadSigning", "partSize", "concurrency" };

static int s3_ctor_dyna(JSContext* ctx, JSValueConst opts, s3_client_t* cl)
{
    JSValue d, v;
    int64_t part = (int64_t)cl->part_size, conc = cl->concurrency;
    int rc = -1;
    if (dyn_get(ctx, opts, "dyna", &d))
        return -1;
    if (JS_IsUndefined(d))
        return 0;
    if (!JS_IsObject(d)) {
        JS_ThrowTypeError(ctx, "S3Client: dyna must be an object");
        goto out;
    }
    if (dyn_opts_strict(ctx, d, s3_dyna_keys, (int)countof(s3_dyna_keys)))
        goto out;
    if (dyn_get(ctx, d, "checksum", &v))
        goto out;
    if (JS_IsBool(v) && !JS_ToBool(ctx, v)) {
        cl->checksum = S3K_SUM_NONE;
    } else if (!JS_IsUndefined(v)) {
        size_t n = 0;
        char* s = s3_dup_string(ctx, v, "S3Client: dyna.checksum", &n);
        JS_FreeValue(ctx, v);
        if (!s)
            goto out;
        cl->checksum = s3k_sum_by_name(s, n);
        free(s);
        if (!cl->checksum) {
            JS_ThrowTypeError(ctx, "S3Client: dyna.checksum must be CRC32, CRC32C, CRC64NVME, SHA1, SHA256 or false");
            goto out;
        }
        v = JS_UNDEFINED;
    }
    JS_FreeValue(ctx, v);
    if (dyn_opt_bool(ctx, d, "verifyChecksum", "S3Client", &cl->verify))
        goto out;
    if (dyn_get(ctx, d, "payloadSigning", &v))
        goto out;
    if (!JS_IsUndefined(v)) {
        size_t n = 0;
        char* s = s3_dup_string(ctx, v, "S3Client: dyna.payloadSigning", &n);
        JS_FreeValue(ctx, v);
        if (!s)
            goto out;
        if (!strcmp(s, "unsigned")) {
            cl->unsigned_payload = 1;
        } else if (strcmp(s, "signed")) {
            free(s);
            JS_ThrowTypeError(ctx, "S3Client: dyna.payloadSigning must be \"signed\" or \"unsigned\"");
            goto out;
        }
        free(s);
    }
    if (s3_opt_int(ctx, d, "partSize", S3_PART_MIN, S3_PART_MAX, &part)
        || s3_opt_int(ctx, d, "concurrency", 1, S3_CONC_MAX, &conc))
        goto out;
    cl->part_size = (uint64_t)part;
    cl->concurrency = (int)conc;
    rc = 0;
out:
    JS_FreeValue(ctx, d);
    return rc;
}

static int s3_ctor_creds(JSContext* ctx, JSValueConst opts, s3_client_t* cl)
{
    static const struct {
        const char* name;
        int mode;
    } modes[] = { { "chain", S3_CREDS_CHAIN }, { "env", S3_CREDS_ENV }, { "profile", S3_CREDS_PROFILE },
        { "web-identity", S3_CREDS_WEB }, { "imds", S3_CREDS_IMDS }, { "anonymous", S3_CREDS_ANON } };
    char *mode = NULL, *ak = NULL, *sk = NULL, *tk = NULL, *s = NULL;
    const char* home = getenv("HOME");
    char path[1024];
    size_t i;
    int rc = -1;
    if (s3_opt_str(ctx, opts, "accessKeyId", &ak) || s3_opt_str(ctx, opts, "secretAccessKey", &sk)
        || s3_opt_str(ctx, opts, "sessionToken", &tk) || s3_opt_str(ctx, opts, "credentials", &mode))
        goto out;
    if (!ak != !sk || (tk && !ak)) {
        JS_ThrowTypeError(ctx, "S3Client: accessKeyId and secretAccessKey go together (sessionToken needs both)");
        goto out;
    }
    if (mode) {
        for (i = 0; i < countof(modes); i++)
            if (!strcmp(mode, modes[i].name))
                break;
        if (i == countof(modes)) {
            JS_ThrowTypeError(ctx, "S3Client: credentials must be chain, env, profile, web-identity, imds or anonymous");
            goto out;
        }
        cl->creds_mode = modes[i].mode;
        if (ak) {
            JS_ThrowTypeError(ctx, "S3Client: give either credentials or accessKeyId, not both");
            goto out;
        }
    }
    if (ak) {
        cl->creds_mode = S3_CREDS_STATIC;
        cl->fixed.ak = ak;
        cl->fixed.sk = sk;
        cl->fixed.token = tk;
        ak = sk = tk = NULL;
    } else if (cl->creds_mode == S3_CREDS_CHAIN || cl->creds_mode == S3_CREDS_ENV) {
        if (s3_env("AWS_ACCESS_KEY_ID", &ak) || s3_env("AWS_SECRET_ACCESS_KEY", &sk) || s3_env("AWS_SESSION_TOKEN", &tk))
            goto oom;
        if (ak && sk) {
            cl->fixed.ak = ak;
            cl->fixed.sk = sk;
            cl->fixed.token = tk;
            ak = sk = tk = NULL;
        } else if (cl->creds_mode == S3_CREDS_ENV) {
            JS_ThrowTypeError(ctx, "S3Client: AWS_ACCESS_KEY_ID and AWS_SECRET_ACCESS_KEY are not set");
            goto out;
        }
    }
    if ((cl->fixed.ak && !httpk_value_ok(cl->fixed.ak, strlen(cl->fixed.ak)))
        || (cl->fixed.token && !httpk_value_ok(cl->fixed.token, strlen(cl->fixed.token)))) {
        JS_ThrowTypeError(ctx, "S3Client: a credential holds a character not allowed in a header");
        goto out;
    }
    if (s3_opt_str(ctx, opts, "profile", &cl->profile) || s3_opt_str(ctx, opts, "roleArn", &cl->role_arn)
        || s3_opt_str(ctx, opts, "webIdentityTokenFile", &cl->web_token_file)
        || s3_opt_str(ctx, opts, "roleSessionName", &cl->session_name))
        goto out;
    if ((!cl->profile && s3_env("AWS_PROFILE", &cl->profile))
        || (!cl->role_arn && s3_env("AWS_ROLE_ARN", &cl->role_arn))
        || (!cl->web_token_file && s3_env("AWS_WEB_IDENTITY_TOKEN_FILE", &cl->web_token_file))
        || (!cl->session_name && s3_env("AWS_ROLE_SESSION_NAME", &cl->session_name))
        || s3_env("AWS_SHARED_CREDENTIALS_FILE", &cl->cred_file) || s3_env("AWS_CONFIG_FILE", &cl->config_file)
        || s3_env("AWS_EC2_METADATA_SERVICE_ENDPOINT", &cl->imds_url) || s3_env("AWS_ENDPOINT_URL_STS", &cl->sts_url)
        || s3_env("AWS_EC2_METADATA_DISABLED", &s))
        goto oom;
    cl->imds_off = s && !strcasecmp(s, "true");
    if (!cl->profile && !(cl->profile = strdup("default")))
        goto oom;
    if (!cl->session_name && !(cl->session_name = strdup("dynajs-s3")))
        goto oom;
    if (home && !cl->cred_file) {
        snprintf(path, sizeof path, "%s/.aws/credentials", home);
        if (!(cl->cred_file = strdup(path)))
            goto oom;
    }
    if (home && !cl->config_file) {
        snprintf(path, sizeof path, "%s/.aws/config", home);
        if (!(cl->config_file = strdup(path)))
            goto oom;
    }
    if (!cl->imds_url && !(cl->imds_url = strdup("http://169.254.169.254")))
        goto oom;
    i = strlen(cl->imds_url);
    while (i && cl->imds_url[i - 1] == '/')
        cl->imds_url[--i] = 0;
    if (!cl->sts_url) {
        snprintf(path, sizeof path, "https://sts.%s.amazonaws.com/", strcmp(cl->region, "auto") ? cl->region : "us-east-1");
        if (!(cl->sts_url = strdup(path)))
            goto oom;
    }
    rc = 0;
    goto out;
oom:
    JS_ThrowOutOfMemory(ctx);
out:
    free(ak);
    free(sk);
    free(tk);
    free(mode);
    free(s);
    return rc;
}

static JSValue s3_client_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    JSValueConst opts = argc > 0 ? argv[0] : JS_UNDEFINED;
    JSValue own = JS_UNDEFINED, style;
    s3_client_t* cl;
    char *endpoint = NULL, *ca = NULL, def[160];
    int64_t attempts = S3_ATTEMPTS_DEFAULT, timeout = S3_TIMEOUT_DEFAULT;
    int path_style = -1, custom;
    if (JS_IsUndefined(new_target))
        return JS_ThrowTypeError(ctx, "S3Client: use new");
    if (!JS_IsUndefined(opts) && !JS_IsObject(opts))
        return JS_ThrowTypeError(ctx, "S3Client: options must be an object");
    cl = (s3_client_t*)calloc(1, sizeof *cl);
    if (!cl)
        return JS_ThrowOutOfMemory(ctx);
    atomic_init(&cl->refs, 1);
    atomic_init(&cl->closed, 0);
    if (pthread_mutex_init(&cl->mu, NULL)) {
        free(cl);
        return JS_ThrowOutOfMemory(ctx);
    }
    cl->verify = 1;
    cl->checksum = S3K_SUM_CRC32;
    cl->part_size = S3_PART_DEFAULT;
    cl->concurrency = S3_CONC_DEFAULT;
    cl->port = 443;
    if (JS_IsUndefined(opts)) {
        own = JS_NewObject(ctx);
        if (JS_IsException(own))
            goto fail;
        opts = own;
    }
    if (dyn_opts_strict(ctx, opts, s3_ctor_keys, (int)countof(s3_ctor_keys)))
        goto fail;
    if (s3_opt_str(ctx, opts, "region", &cl->region) || s3_opt_str(ctx, opts, "endpoint", &endpoint)
        || s3_opt_str(ctx, opts, "ca", &ca))
        goto fail;
    if ((!cl->region && s3_env("AWS_REGION", &cl->region)) || (!cl->region && s3_env("AWS_DEFAULT_REGION", &cl->region))
        || (!cl->region && !(cl->region = strdup("us-east-1")))
        || (!endpoint && s3_env("AWS_ENDPOINT_URL_S3", &endpoint)) || (!endpoint && s3_env("AWS_ENDPOINT_URL", &endpoint))) {
        JS_ThrowOutOfMemory(ctx);
        goto fail;
    }
    if (!s3_region_ok(cl->region)) {
        JS_ThrowTypeError(ctx, "S3Client: region must be lowercase letters, digits and '-'");
        goto fail;
    }
    custom = endpoint != NULL;
    if (!endpoint) {
        snprintf(def, sizeof def, "https://s3.%s.amazonaws.com", cl->region);
        if (s3_set_endpoint(ctx, cl, def))
            goto fail;
    } else if (s3_set_endpoint(ctx, cl, endpoint)) {
        goto fail;
    }
    if (dyn_get(ctx, opts, "pathStyle", &style))
        goto fail;
    if (!JS_IsUndefined(style)) {
        JS_FreeValue(ctx, style);
        if (dyn_opt_bool(ctx, opts, "pathStyle", "S3Client", &path_style))
            goto fail;
    }
    cl->path_style = path_style >= 0 ? path_style : custom;
    if (s3_opt_int(ctx, opts, "maxAttempts", 1, S3_ATTEMPTS_MAX, &attempts)
        || s3_opt_int(ctx, opts, "timeout", 0, 86400000, &timeout) || s3_ctor_dyna(ctx, opts, cl)
        || s3_ctor_creds(ctx, opts, cl))
        goto fail;
    cl->max_attempts = (int)attempts;
    cl->timeout_ms = timeout;
    cl->ca = ca;
    ca = NULL;
#ifdef CONFIG_TLS
    if (cl->ca) {
        char why[192];
        why[0] = 0;
        cl->tls = hc_tls_client_ctx(cl->ca, why, sizeof why);
        if (!cl->tls) {
            JS_ThrowTypeError(ctx, "S3Client: TLS setup failed: %s", why);
            goto fail;
        }
    }
#else
    if (cl->https || cl->ca) {
        dyn_tls_missing(ctx, "dyna:s3", "https");
        goto fail;
    }
#endif
    JS_FreeValue(ctx, own);
    free(endpoint);
    free(ca);
    return dyn_res_wrap(ctx, new_target, s3_client_class_id, cl, s3_client_dispose);
fail:
    JS_FreeValue(ctx, own);
    free(endpoint);
    free(ca);
    s3_client_unref(cl);
    return JS_EXCEPTION;
}

static const char* s3_code_name(const s3_op_t* op)
{
    switch (op->code) {
    case HC_CALL_E_URL:
        return "InvalidURL";
    case HC_CALL_E_RESOLVE:
        return "ResolveError";
    case HC_CALL_E_CONNECT:
        return "ConnectError";
    case HC_CALL_E_TLS:
        return "TlsError";
    case HC_CALL_E_REQUEST:
        return "InvalidRequest";
    case HC_CALL_E_SEND:
    case HC_CALL_E_RECV:
        return "NetworkError";
    case HC_CALL_E_PARSE:
        return "MalformedResponse";
    case S3_E_CREDS:
        return "CredentialsError";
    case S3_E_INPUT:
        return "InvalidInput";
    case S3_E_TOO_BIG:
        return "ResponseTooLarge";
    case S3_E_CHECKSUM:
        return "ChecksumMismatch";
    case S3_E_CLOSED:
        return "ClientClosed";
    default:
        return op->err_code[0] ? op->err_code : "UnknownError";
    }
}

static int s3_def(JSContext* ctx, JSValueConst o, const char* k, JSValue v)
{
    if (JS_IsException(v))
        return -1;
    return JS_DefinePropertyValueStr(ctx, o, k, v, JS_PROP_C_W_E) < 0 ? -1 : 0;
}

static JSValue s3_new_error(JSContext* ctx, const char* code, const char* message)
{
    JSValue e = JS_NewError(ctx), proto;
    if (JS_IsException(e))
        return e;
    proto = JS_GetClassProto(ctx, s3_error_class_id);
    if (JS_IsObject(proto) && JS_SetPrototype(ctx, e, proto) < 0) {
        JS_FreeValue(ctx, proto);
        JS_FreeValue(ctx, e);
        return JS_EXCEPTION;
    }
    JS_FreeValue(ctx, proto);
    if (JS_DefinePropertyValueStr(ctx, e, "message", JS_NewString(ctx, message), JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE) < 0
        || s3_def(ctx, e, "code", JS_NewString(ctx, code))) {
        JS_FreeValue(ctx, e);
        return JS_EXCEPTION;
    }
    return e;
}

JSValue s3_error_msg(JSContext* ctx, const char* code, const char* message)
{
    JSValue e = s3_new_error(ctx, code, message);
    if (JS_IsException(e) || s3_def(ctx, e, "status", JS_NewInt32(ctx, 0))) {
        JS_FreeValue(ctx, e);
        return JS_EXCEPTION;
    }
    return JS_Throw(ctx, e);
}

static JSValue s3_header_value(JSContext* ctx, const s3_op_t* op, const char* name)
{
    size_t n = 0;
    const char* v = op->hd.raw ? hc_head_get(&op->hd, name, &n) : NULL;
    return v ? JS_NewStringLen(ctx, v, n) : JS_UNDEFINED;
}

JSValue s3_error_value(JSContext* ctx, s3_op_t* op)
{
    static const struct {
        const char* xml;
        const char* js;
        const char* header;
    } extra[] = { { "RequestId", "requestId", "x-amz-request-id" }, { "HostId", "hostId", "x-amz-id-2" },
        { "Resource", "resource", NULL }, { "Region", "bucketRegion", "x-amz-bucket-region" } };
    s3k_doc_t d;
    char msg[640];
    const char* code = s3_code_name(op);
    const char* m = "";
    size_t mn = 0, i;
    JSValue e;
    int parsed;
    if (op->code == S3_E_OOM || op->code == HC_CALL_E_OOM)
        return JS_ThrowOutOfMemory(ctx);
    parsed = op->resp.n && s3k_xml_parse(&d, op->resp.p, op->resp.n, 4096) == S3K_XML_OK;
    if (parsed && s3k_name_is(&d, 0, "Error"))
        m = s3k_child_text(&d, 0, "Message", &mn);
    if (op->code)
        snprintf(msg, sizeof msg, "%s %s failed: %s", op->method, code, op->why[0] ? op->why : code);
    else
        snprintf(msg, sizeof msg, "%s %s (status %d)%s%.*s", op->method, code, op->status,
            mn ? ": " : "", (int)(mn < 400 ? mn : 400), m);
    e = s3_new_error(ctx, code, msg);
    if (JS_IsException(e))
        goto out;
    if (s3_def(ctx, e, "status", JS_NewInt32(ctx, op->code ? 0 : op->status))
        || s3_def(ctx, e, "attempts", JS_NewInt32(ctx, op->attempts)))
        goto fail;
    for (i = 0; i < countof(extra); i++) {
        size_t n = 0;
        const char* t = parsed ? s3k_child_text(&d, 0, extra[i].xml, &n) : "";
        JSValue v = n ? JS_NewStringLen(ctx, t, n) : extra[i].header ? s3_header_value(ctx, op, extra[i].header)
                                                                     : JS_UNDEFINED;
        if (!JS_IsUndefined(v) && s3_def(ctx, e, extra[i].js, v))
            goto fail;
    }
    goto out;
fail:
    JS_FreeValue(ctx, e);
    e = JS_EXCEPTION;
out:
    if (parsed)
        s3k_doc_free(&d);
    return e;
}

JSValue s3_error_throw(JSContext* ctx, s3_op_t* op)
{
    JSValue e = s3_error_value(ctx, op);
    return JS_IsException(e) ? e : JS_Throw(ctx, e);
}

static JSValue s3_error_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    const char *code, *msg;
    JSValue e;
    (void)new_target;
    code = argc > 0 && !JS_IsUndefined(argv[0]) ? dyn_nat_cstring_nonul(ctx, argv[0], "S3Error: code") : NULL;
    if (argc > 0 && !JS_IsUndefined(argv[0]) && !code)
        return JS_EXCEPTION;
    msg = argc > 1 && !JS_IsUndefined(argv[1]) ? dyn_nat_cstring_nonul(ctx, argv[1], "S3Error: message") : NULL;
    if (argc > 1 && !JS_IsUndefined(argv[1]) && !msg) {
        JS_FreeCString(ctx, code);
        return JS_EXCEPTION;
    }
    e = s3_new_error(ctx, code ? code : "UnknownError", msg ? msg : "");
    JS_FreeCString(ctx, code);
    JS_FreeCString(ctx, msg);
    if (!JS_IsException(e) && s3_def(ctx, e, "status", JS_NewInt32(ctx, 0))) {
        JS_FreeValue(ctx, e);
        return JS_EXCEPTION;
    }
    return e;
}

int s3_error_register(JSContext* ctx, JSModuleDef* m)
{
    JSValue global, errctor, errproto, proto = JS_UNDEFINED, ctor = JS_UNDEFINED;
    int rc = -1;
    if (dyn_class_ensure(ctx, &s3_error_class_id, &s3_error_class) < 0)
        return -1;
    global = JS_GetGlobalObject(ctx);
    errctor = JS_GetPropertyStr(ctx, global, "Error");
    JS_FreeValue(ctx, global);
    errproto = JS_GetPropertyStr(ctx, errctor, "prototype");
    if (JS_IsException(errproto))
        goto out;
    proto = JS_NewObjectProto(ctx, errproto);
    JS_FreeValue(ctx, errproto);
    ctor = JS_NewCFunction2(ctx, s3_error_ctor, "S3Error", 2, JS_CFUNC_constructor_or_func, 0);
    if (JS_IsException(proto) || JS_IsException(ctor)
        || JS_DefinePropertyValueStr(ctx, proto, "name", JS_NewString(ctx, "S3Error"), JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE) < 0
        || JS_SetConstructor(ctx, ctor, proto) < 0 || JS_SetPrototype(ctx, ctor, errctor) < 0)
        goto out;
    JS_SetClassProto(ctx, s3_error_class_id, JS_DupValue(ctx, proto));
    rc = JS_SetModuleExport(ctx, m, "S3Error", JS_DupValue(ctx, ctor));
out:
    JS_FreeValue(ctx, errctor);
    JS_FreeValue(ctx, proto);
    JS_FreeValue(ctx, ctor);
    return rc;
}

static int s3_init_module(JSContext* ctx, JSModuleDef* m)
{
    if (s3_error_register(ctx, m) < 0 || s3_body_register(ctx, m) < 0 || s3_pager_register(ctx, m) < 0)
        return -1;
    return dyn_register_class(ctx, m, &s3_client_class_id, &s3_client_class, s3_client_methods,
        s3_client_nmethods, (JSCFunction*)s3_client_ctor, "S3Client");
}

int js_nat_init_s3(JSContext* ctx)
{
    JSModuleDef* m = JS_NewCModule(ctx, "dyna:s3", s3_init_module);
    if (!m)
        return -1;
    JS_AddModuleExport(ctx, m, "S3Client");
    JS_AddModuleExport(ctx, m, "S3Error");
    JS_AddModuleExport(ctx, m, "S3Pager");
    return 0;
}
#endif
