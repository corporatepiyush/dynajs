#include "pty-internal.h"
#include "dyna-class.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_PTY)

#include <math.h>

extern char** environ;

typedef struct {
    char** v;
    size_t n, cap;
    char *block, *block_end;
} pty_vec_t;

static void pty_vec_free(pty_vec_t* v)
{
    size_t i;
    for (i = 0; i < v->n; i++)
        if (!v->block || v->v[i] < v->block || v->v[i] >= v->block_end)
            free(v->v[i]);
    free(v->block);
    free(v->v);
    v->block = v->block_end = NULL;
    v->v = NULL;
    v->n = v->cap = 0;
}

static int pty_vec_push(JSContext* ctx, pty_vec_t* v, char* owned)
{
    if (v->n + 2 > v->cap) {
        size_t nc = v->cap ? v->cap * 2 : 16;
        char** nv = (char**)realloc(v->v, nc * sizeof *nv);
        if (!nv) {
            free(owned);
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        v->v = nv;
        v->cap = nc;
    }
    v->v[v->n++] = owned;
    v->v[v->n] = NULL;
    return 0;
}

static char* pty_cstr_dup(JSContext* ctx, JSValueConst v, const char* what, size_t* plen)
{
    size_t len;
    const char* s;
    char* d;
    if (!JS_IsString(v)) {
        JS_ThrowTypeError(ctx, "pty.spawn: %s must be a string", what);
        return NULL;
    }
    s = JS_ToCStringLen(ctx, &len, v);
    if (!s)
        return NULL;
    if (strlen(s) != len) {
        JS_FreeCString(ctx, s);
        JS_ThrowTypeError(ctx, "pty.spawn: %s contains a NUL byte", what);
        return NULL;
    }
    d = (char*)malloc(len + 1);
    if (!d) {
        JS_FreeCString(ctx, s);
        JS_ThrowOutOfMemory(ctx);
        return NULL;
    }
    memcpy(d, s, len + 1);
    JS_FreeCString(ctx, s);
    if (plen)
        *plen = len;
    return d;
}

static int pty_opt_int(JSContext* ctx, JSValueConst o, const char* key, int64_t lo, int64_t hi, int64_t dflt, int64_t* out)
{
    JSValue v = JS_GetPropertyStr(ctx, o, key);
    double d;
    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v) || JS_IsNull(v)) {
        JS_FreeValue(ctx, v);
        *out = dflt;
        return 0;
    }
    if (!JS_IsNumber(v) || JS_ToFloat64(ctx, &d, v) < 0 || !isfinite(d) || d != floor(d)) {
        JS_FreeValue(ctx, v);
        if (!JS_HasException(ctx))
            JS_ThrowTypeError(ctx, "pty.spawn: %s must be an integer", key);
        return -1;
    }
    JS_FreeValue(ctx, v);
    if (d < (double)lo || d > (double)hi) {
        JS_ThrowRangeError(ctx, "pty.spawn: %s must be %lld to %lld", key, (long long)lo, (long long)hi);
        return -1;
    }
    *out = (int64_t)d;
    return 0;
}

static int pty_opt_bool(JSContext* ctx, JSValueConst o, const char* key, int* out)
{
    JSValue v = JS_GetPropertyStr(ctx, o, key);
    if (JS_IsException(v))
        return -1;
    if (!JS_IsUndefined(v) && !JS_IsNull(v)) {
        if (!JS_IsBool(v)) {
            JS_FreeValue(ctx, v);
            JS_ThrowTypeError(ctx, "pty.spawn: %s must be a boolean", key);
            return -1;
        }
        *out = JS_ToBool(ctx, v);
    }
    JS_FreeValue(ctx, v);
    return 0;
}

static int pty_collect_args(JSContext* ctx, JSValueConst arr, pty_vec_t* v)
{
    JSValue lv;
    int64_t n, i;
    if (JS_IsArray(ctx, arr) != 1) {
        JS_ThrowTypeError(ctx, "pty.spawn: args must be an array (there is no shell)");
        return -1;
    }
    lv = JS_GetPropertyStr(ctx, arr, "length");
    if (JS_IsException(lv))
        return -1;
    if (!JS_IsNumber(lv) || JS_ToInt64(ctx, &n, lv) < 0) {
        JS_FreeValue(ctx, lv);
        if (!JS_HasException(ctx))
            JS_ThrowTypeError(ctx, "pty.spawn: args.length must be a number");
        return -1;
    }
    JS_FreeValue(ctx, lv);
    if (n < 0 || n >= (int64_t)DYN_PTY_MAX_ARGC) {
        JS_ThrowRangeError(ctx, "pty.spawn: too many arguments (max %u)", DYN_PTY_MAX_ARGC - 1);
        return -1;
    }
    for (i = 0; i < n; i++) {
        JSValue e = JS_GetPropertyUint32(ctx, arr, (uint32_t)i);
        char* s;
        if (JS_IsException(e))
            return -1;
        s = pty_cstr_dup(ctx, e, "every argument", NULL);
        JS_FreeValue(ctx, e);
        if (!s || pty_vec_push(ctx, v, s) < 0)
            return -1;
    }
    return 0;
}

static int pty_env_has_term(const pty_vec_t* v)
{
    size_t i;
    for (i = 0; i < v->n; i++)
        if (strncmp(v->v[i], "TERM=", 5) == 0)
            return 1;
    return 0;
}

typedef struct {
    const char *k, *v;
    size_t kl, vl;
} pty_pair_t;

static int pty_env_pair(JSContext* ctx, JSValueConst obj, JSAtom atom, pty_pair_t* p)
{
    JSValue val = JS_GetProperty(ctx, obj, atom);
    if (JS_IsException(val))
        return -1;
    if (JS_IsUndefined(val))
        return 0;
    if (!JS_IsString(val)) {
        JS_FreeValue(ctx, val);
        JS_ThrowTypeError(ctx, "pty.spawn: env values must be strings");
        return -1;
    }
    p->k = JS_AtomToCStringLen(ctx, &p->kl, atom);
    p->v = p->k ? JS_ToCStringLen(ctx, &p->vl, val) : NULL;
    JS_FreeValue(ctx, val);
    if (!p->v)
        return -1;
    if (p->kl == 0 || strlen(p->k) != p->kl || strchr(p->k, '=') || strlen(p->v) != p->vl) {
        JS_ThrowTypeError(ctx, "pty.spawn: env names must be non-empty without '=' and no NUL bytes in names or values");
        return -1;
    }
    return 0;
}

static int pty_env_pack(JSContext* ctx, pty_vec_t* v, const pty_pair_t* p, uint32_t len)
{
    size_t total = 1;
    uint32_t i;
    char* at;
    for (i = 0; i < len; i++)
        total += p[i].v ? p[i].kl + p[i].vl + 2 : 0;
    v->block = (char*)malloc(total);
    v->v = (char**)calloc((size_t)len + 2, sizeof *v->v);
    if (!v->block || !v->v) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    v->cap = (size_t)len + 2;
    v->block_end = v->block + total;
    at = v->block;
    for (i = 0; i < len; i++) {
        if (!p[i].v)
            continue;
        v->v[v->n++] = at;
        memcpy(at, p[i].k, p[i].kl);
        at[p[i].kl] = '=';
        memcpy(at + p[i].kl + 1, p[i].v, p[i].vl + 1);
        at += p[i].kl + p[i].vl + 2;
    }
    return 0;
}

static int pty_collect_env(JSContext* ctx, JSValueConst obj, pty_vec_t* v)
{
    JSPropertyEnum* tab = NULL;
    pty_pair_t* pairs = NULL;
    uint32_t len = 0, i;
    int rc = -1;
    if (JS_GetOwnPropertyNames(ctx, &tab, &len, obj, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) < 0)
        return -1;
    if (len > DYN_PTY_MAX_ENVC - 1u) {
        JS_ThrowRangeError(ctx, "pty.spawn: too many env entries (max %u)", DYN_PTY_MAX_ENVC - 1u);
        goto done;
    }
    pairs = (pty_pair_t*)calloc((size_t)len + 1, sizeof *pairs);
    if (!pairs) {
        JS_ThrowOutOfMemory(ctx);
        goto done;
    }
    for (i = 0; i < len; i++)
        if (pty_env_pair(ctx, obj, tab[i].atom, &pairs[i]) < 0)
            goto done;
    rc = pty_env_pack(ctx, v, pairs, len);
done:
    for (i = 0; pairs && i < len; i++) {
        if (pairs[i].k)
            JS_FreeCString(ctx, pairs[i].k);
        if (pairs[i].v)
            JS_FreeCString(ctx, pairs[i].v);
    }
    free(pairs);
    JS_FreePropertyEnum(ctx, tab, len);
    return rc;
}
static int pty_collect_environ(JSContext* ctx, pty_vec_t* v)
{
    char** e;
    for (e = environ; e && *e; e++) {
        char* d;
        if (strncmp(*e, "TERM=", 5) == 0)
            continue;
        d = strdup(*e);
        if (!d) {
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        if (pty_vec_push(ctx, v, d) < 0)
            return -1;
    }
    return 0;
}

static void pty_finalizer(JSRuntime* rt, JSValue val)
{
    jspty_t* jp = (jspty_t*)JS_GetOpaque(val, pty_class_id);
    (void)rt;
    if (jp) {
        JS_SetOpaque(val, NULL);
        pty_release(jp);
    }
}

static JSClassDef pty_class = {
    "Pty",
    .finalizer = pty_finalizer,
};

static const char* const pty_keys[] = { "args", "cwd", "env", "term", "cols", "rows", "pixelWidth", "pixelHeight", "raw", "maxBuffer", "maxWrite", "closeGraceMs" };

static JSValue pty_spawn_js(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    pty_vec_t av = { 0 }, ev = { 0 };
    char *cwd = NULL, *term = NULL, *cmd;
    JSValueConst opts = JS_UNDEFINED;
    JSValue v, proto, obj = JS_UNDEFINED, promise = JS_EXCEPTION;
    dyn_pty_spawn_t so;
    dyn_pty_t* k = NULL;
    jspty_t* jp;
    int attach_rc;
    struct dyn_aio* aio;
    int64_t cols = 80, rows = 24, px = 0, py = 0, rmax = 0, wmax = 0, grace = PTY_DEFAULT_GRACE_MS;
    int raw = 0, rc, have_env = 0;
    (void)this_val;
    memset(&so, 0, sizeof so);
    if (argc < 1 || !JS_IsString(argv[0])) {
        JS_ThrowTypeError(ctx, "pty.spawn: command must be a string");
        return JS_EXCEPTION;
    }
    if (argc > 1 && !JS_IsUndefined(argv[1]) && !JS_IsNull(argv[1])) {
        if (!JS_IsObject(argv[1])) {
            JS_ThrowTypeError(ctx, "pty.spawn: options must be an object");
            return JS_EXCEPTION;
        }
        if (dyn_opts_strict(ctx, argv[1], pty_keys, (int)(sizeof pty_keys / sizeof pty_keys[0])))
            return JS_EXCEPTION;
        opts = argv[1];
    }
    cmd = pty_cstr_dup(ctx, argv[0], "command", NULL);
    if (!cmd)
        goto out;
    if (pty_vec_push(ctx, &av, cmd) < 0)
        goto out;
    if (!JS_IsUndefined(opts)) {
        v = JS_GetPropertyStr(ctx, opts, "args");
        if (JS_IsException(v))
            goto out;
        if (!JS_IsUndefined(v) && !JS_IsNull(v) && pty_collect_args(ctx, v, &av) < 0) {
            JS_FreeValue(ctx, v);
            goto out;
        }
        JS_FreeValue(ctx, v);
        v = JS_GetPropertyStr(ctx, opts, "cwd");
        if (JS_IsException(v))
            goto out;
        if (!JS_IsUndefined(v) && !JS_IsNull(v)) {
            cwd = pty_cstr_dup(ctx, v, "cwd", NULL);
            JS_FreeValue(ctx, v);
            if (!cwd)
                goto out;
        } else {
            JS_FreeValue(ctx, v);
        }
        v = JS_GetPropertyStr(ctx, opts, "term");
        if (JS_IsException(v))
            goto out;
        if (!JS_IsUndefined(v) && !JS_IsNull(v)) {
            term = pty_cstr_dup(ctx, v, "term", NULL);
            JS_FreeValue(ctx, v);
            if (!term)
                goto out;
        } else {
            JS_FreeValue(ctx, v);
        }
        v = JS_GetPropertyStr(ctx, opts, "env");
        if (JS_IsException(v))
            goto out;
        if (!JS_IsUndefined(v) && !JS_IsNull(v)) {
            if (!JS_IsObject(v)) {
                JS_FreeValue(ctx, v);
                JS_ThrowTypeError(ctx, "pty.spawn: env must be an object");
                goto out;
            }
            have_env = 1;
            rc = pty_collect_env(ctx, v, &ev);
            JS_FreeValue(ctx, v);
            if (rc < 0)
                goto out;
        } else {
            JS_FreeValue(ctx, v);
        }
        if (pty_opt_int(ctx, opts, "cols", 1, DYN_PTY_MAX_DIM, 80, &cols) < 0
            || pty_opt_int(ctx, opts, "rows", 1, DYN_PTY_MAX_DIM, 24, &rows) < 0
            || pty_opt_int(ctx, opts, "pixelWidth", 0, DYN_PTY_MAX_DIM, 0, &px) < 0
            || pty_opt_int(ctx, opts, "pixelHeight", 0, DYN_PTY_MAX_DIM, 0, &py) < 0
            || pty_opt_int(ctx, opts, "maxBuffer", 1, DYN_PTY_MAX_BUF, 0, &rmax) < 0
            || pty_opt_int(ctx, opts, "maxWrite", 1, DYN_PTY_MAX_BUF, 0, &wmax) < 0
            || pty_opt_int(ctx, opts, "closeGraceMs", 0, PTY_MAX_GRACE_MS, PTY_DEFAULT_GRACE_MS, &grace) < 0
            || pty_opt_bool(ctx, opts, "raw", &raw) < 0)
            goto out;
    }
    if (!have_env) {
        if (pty_collect_environ(ctx, &ev) < 0)
            goto out;
        have_env = 1;
    }
    if (!pty_env_has_term(&ev)) {
        const char* t = term ? term : "xterm-256color";
        size_t tl = strlen(t);
        char* e = (char*)malloc(tl + 6);
        if (!e) {
            JS_ThrowOutOfMemory(ctx);
            goto out;
        }
        memcpy(e, "TERM=", 5);
        memcpy(e + 5, t, tl + 1);
        if (pty_vec_push(ctx, &ev, e) < 0)
            goto out;
    }
    so.file = av.v[0];
    so.argv = av.v;
    so.envp = ev.v;
    so.cwd = cwd;
    so.rows = (uint32_t)rows;
    so.cols = (uint32_t)cols;
    so.xpix = (uint32_t)px;
    so.ypix = (uint32_t)py;
    so.rbuf_max = (size_t)rmax;
    so.wbuf_max = (size_t)wmax;
    so.flags = raw ? DYN_PTY_F_RAW : 0;
    aio = dyn_net_reactor_acquire(ctx);
    if (!aio) {
        JS_ThrowInternalError(ctx, "pty.spawn: the async reactor is unavailable in this build");
        goto out;
    }
    rc = dyn_pty_spawn(&k, &so);
    if (rc < 0) {
        dyn_net_reactor_release_rt(JS_GetRuntime(ctx));
        if (rc == -E2BIG || rc == -EINVAL)
            JS_ThrowRangeError(ctx, "pty.spawn: %s", dyn_errstr(-rc));
        else if (rc == -ENOMEM)
            JS_ThrowOutOfMemory(ctx);
        else
            promise = pty_rejected(ctx, pty_error(ctx, "E", pty_errname(-rc), "pty.spawn: %s: %s", av.v[0], dyn_errstr(-rc)));
        goto out;
    }
    jp = (jspty_t*)calloc(1, sizeof *jp);
    if (!jp) {
        dyn_pty_free(k);
        dyn_net_reactor_release_rt(JS_GetRuntime(ctx));
        JS_ThrowOutOfMemory(ctx);
        goto out;
    }
    jp->refs = 1;
    jp->rt = JS_GetRuntime(ctx);
    jp->ctx = ctx;
    jp->k = k;
    jp->aio = aio;
    jp->xfd = -1;
    jp->grace_ms = grace;
    jp->wmax = wmax ? (size_t)wmax : DYN_PTY_DEFAULT_BUF;
    jp->rd_buf = jp->rd_res = jp->rd_rej = JS_UNDEFINED;
    jp->wait_promise = jp->wait_res = jp->wait_rej = JS_UNDEFINED;
    jp->spawn_val = jp->spawn_res = jp->spawn_rej = JS_UNDEFINED;
    proto = dyn_ctor_proto(ctx, JS_UNDEFINED, pty_class_id);
    if (JS_IsException(proto)) {
        pty_release(jp);
        goto out;
    }
    obj = JS_NewObjectProtoClass(ctx, proto, pty_class_id);
    JS_FreeValue(ctx, proto);
    if (JS_IsException(obj)) {
        pty_release(jp);
        obj = JS_UNDEFINED;
        goto out;
    }
    JS_SetOpaque(obj, jp);
    promise = pty_promise(ctx, &jp->spawn_res, &jp->spawn_rej);
    if (JS_IsException(promise))
        goto out;
    jp->spawn_val = JS_DupValue(ctx, obj);
    jp->spawn_pending = 1;
    jp->refs++;
    JS_AddShutdownSweep(jp->rt, pty_sweep, jp);
    if ((attach_rc = pty_attach(jp)) < 0) {
        JSValue sv = jp->spawn_val;
        jp->spawn_pending = 0;
        jp->spawn_val = JS_UNDEFINED;
        JS_FreeValue(ctx, sv);
        pty_settle(ctx, &jp->spawn_res, &jp->spawn_rej, pty_error(ctx, "E", pty_errname(-attach_rc), "pty.spawn: could not watch the pty: %s", dyn_errstr(-attach_rc)), 1);
        pty_release(jp);
    }
out:
    JS_FreeValue(ctx, obj);
    pty_vec_free(&av);
    pty_vec_free(&ev);
    free(cwd);
    free(term);
    return promise;
}

static JSValue pty_get_pid(JSContext* ctx, JSValueConst this_val)
{
    jspty_t* jp = (jspty_t*)JS_GetOpaque(this_val, pty_class_id);
    return JS_NewInt32(ctx, jp && jp->k ? (int32_t)dyn_pty_pid(jp->k) : -1);
}

static JSValue pty_get_closed(JSContext* ctx, JSValueConst this_val)
{
    jspty_t* jp = (jspty_t*)JS_GetOpaque(this_val, pty_class_id);
    return JS_NewBool(ctx, !jp || jp->closed);
}

static JSValue pty_get_exited(JSContext* ctx, JSValueConst this_val)
{
    jspty_t* jp = (jspty_t*)JS_GetOpaque(this_val, pty_class_id);
    if (!jp || jp->dead)
        return JS_TRUE;
    pty_ref(jp);
    pty_try_reap(jp);
    {
        JSValue r = JS_NewBool(ctx, jp->exited);
        pty_release(jp);
        return r;
    }
}

static JSValue pty_get_size(JSContext* ctx, JSValueConst this_val)
{
    jspty_t* jp = (jspty_t*)JS_GetOpaque(this_val, pty_class_id);
    uint32_t r, c, x, y;
    JSValue o;
    if (!jp || !jp->k || jp->closed)
        return JS_ThrowTypeError(ctx, "pty: the pty is closed");
    if (dyn_pty_size(jp->k, &r, &c, &x, &y) < 0)
        return JS_ThrowInternalError(ctx, "pty.size: %s", dyn_errstr(errno));
    o = JS_NewObject(ctx);
    if (JS_IsException(o))
        return o;
    if (JS_DefinePropertyValueStr(ctx, o, "cols", JS_NewUint32(ctx, c), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, o, "rows", JS_NewUint32(ctx, r), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, o, "pixelWidth", JS_NewUint32(ctx, x), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, o, "pixelHeight", JS_NewUint32(ctx, y), JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, o);
        return JS_EXCEPTION;
    }
    return o;
}

static JSValue pty_get_mode(JSContext* ctx, JSValueConst this_val)
{
    jspty_t* jp = (jspty_t*)JS_GetOpaque(this_val, pty_class_id);
    unsigned b = 0;
    JSValue o;
    if (!jp || !jp->k || jp->closed)
        return JS_ThrowTypeError(ctx, "pty: the pty is closed");
    if (dyn_pty_mode(jp->k, &b) < 0)
        return JS_ThrowInternalError(ctx, "pty.mode: %s", dyn_errstr(errno));
    o = JS_NewObject(ctx);
    if (JS_IsException(o))
        return o;
    if (JS_DefinePropertyValueStr(ctx, o, "canonical", JS_NewBool(ctx, (b & DYN_PTY_MODE_CANON) != 0), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, o, "echo", JS_NewBool(ctx, (b & DYN_PTY_MODE_ECHO) != 0), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, o, "signals", JS_NewBool(ctx, (b & DYN_PTY_MODE_ISIG) != 0), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, o, "output", JS_NewBool(ctx, (b & DYN_PTY_MODE_OPOST) != 0), JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, o);
        return JS_EXCEPTION;
    }
    return o;
}

static int pty_dim(JSContext* ctx, JSValueConst v, int lo, const char* what, uint32_t* out)
{
    double d;
    if (!JS_IsNumber(v) || JS_ToFloat64(ctx, &d, v) < 0 || !isfinite(d) || d != floor(d)) {
        if (!JS_HasException(ctx))
            JS_ThrowTypeError(ctx, "pty.resize: %s must be an integer", what);
        return -1;
    }
    if (d < lo || d > (double)DYN_PTY_MAX_DIM) {
        JS_ThrowRangeError(ctx, "pty.resize: %s must be %d to %u", what, lo, DYN_PTY_MAX_DIM);
        return -1;
    }
    *out = (uint32_t)d;
    return 0;
}

static JSValue pty_resize(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    jspty_t* jp = (jspty_t*)JS_GetOpaque(this_val, pty_class_id);
    uint32_t c, r, x = 0, y = 0;
    int e;
    if (!jp || jp->dead || !jp->k)
        return JS_ThrowTypeError(ctx, "pty: not a Pty");
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "pty.resize(cols, rows, pixelWidth?, pixelHeight?)");
    if (pty_dim(ctx, argv[0], 1, "cols", &c) < 0 || pty_dim(ctx, argv[1], 1, "rows", &r) < 0)
        return JS_EXCEPTION;
    if (argc > 2 && !JS_IsUndefined(argv[2]) && pty_dim(ctx, argv[2], 0, "pixelWidth", &x) < 0)
        return JS_EXCEPTION;
    if (argc > 3 && !JS_IsUndefined(argv[3]) && pty_dim(ctx, argv[3], 0, "pixelHeight", &y) < 0)
        return JS_EXCEPTION;
    if (jp->closed)
        return JS_ThrowTypeError(ctx, "pty: the pty is closed");
    e = dyn_pty_resize(jp->k, r, c, x, y);
    if (e < 0)
        return JS_ThrowInternalError(ctx, "pty.resize: %s", dyn_errstr(-e));
    return JS_UNDEFINED;
}

static JSValue pty_dispose(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    JSValue p = pty_close(ctx, this_val, argc, argv);
    if (JS_IsException(p))
        return p;
    JS_FreeValue(ctx, p);
    return JS_UNDEFINED;
}

static JSValue pty_self(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return JS_DupValue(ctx, this_val);
}

static JSValue pty_iter_return(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    JSValue o = JS_NewObject(ctx);
    (void)this_val;
    (void)argc;
    (void)argv;
    if (JS_IsException(o))
        return pty_rejected(ctx, JS_GetException(ctx));
    JS_DefinePropertyValueStr(ctx, o, "value", JS_UNDEFINED, JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "done", JS_TRUE, JS_PROP_C_W_E);
    return pty_resolved(ctx, o);
}

static JSValue pty_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    (void)new_target;
    (void)argc;
    (void)argv;
    return JS_ThrowTypeError(ctx, "Pty cannot be constructed: use spawn()");
}

static const JSCFunctionListEntry pty_proto_funcs[] = {
    JS_CFUNC_DEF("read", 1, pty_read),
    JS_CFUNC_DEF("next", 0, pty_next),
    JS_CFUNC_DEF("return", 0, pty_iter_return),
    JS_CFUNC_DEF("write", 1, pty_write),
    JS_CFUNC_DEF("resize", 2, pty_resize),
    JS_CFUNC_DEF("kill", 1, pty_kill),
    JS_CFUNC_DEF("wait", 0, pty_wait),
    JS_CFUNC_DEF("close", 0, pty_close),
    JS_CFUNC_DEF("[Symbol.dispose]", 0, pty_dispose),
    JS_CFUNC_DEF("[Symbol.asyncDispose]", 0, pty_close),
    JS_CFUNC_DEF("[Symbol.asyncIterator]", 0, pty_self),
    JS_CGETSET_DEF("pid", pty_get_pid, NULL),
    JS_CGETSET_DEF("closed", pty_get_closed, NULL),
    JS_CGETSET_DEF("exited", pty_get_exited, NULL),
    JS_CGETSET_DEF("size", pty_get_size, NULL),
    JS_CGETSET_DEF("mode", pty_get_mode, NULL),
};

static int pty_init_module(JSContext* ctx, JSModuleDef* m)
{
    JSValue proto, ctor, fn;
    if (dyn_class_ensure(ctx, &pty_class_id, &pty_class) < 0)
        return -1;
    proto = JS_NewObject(ctx);
    if (JS_IsException(proto))
        return -1;
    if (JS_SetPropertyFunctionList(ctx, proto, pty_proto_funcs, (int)(sizeof pty_proto_funcs / sizeof pty_proto_funcs[0])) < 0) {
        JS_FreeValue(ctx, proto);
        return -1;
    }
    JS_SetClassProto(ctx, pty_class_id, JS_DupValue(ctx, proto));
    ctor = JS_NewCFunction2(ctx, pty_ctor, "Pty", 0, JS_CFUNC_constructor, 0);
    if (JS_IsException(ctor) || JS_SetConstructor(ctx, ctor, proto) < 0) {
        JS_FreeValue(ctx, proto);
        JS_FreeValue(ctx, ctor);
        return -1;
    }
    JS_FreeValue(ctx, proto);
    if (JS_SetModuleExport(ctx, m, "Pty", ctor) < 0)
        return -1;
    fn = JS_NewCFunction(ctx, pty_spawn_js, "spawn", 1);
    if (JS_IsException(fn))
        return -1;
    return JS_SetModuleExport(ctx, m, "spawn", fn);
}

int js_nat_init_pty(JSContext* ctx)
{
    JSModuleDef* m = JS_NewCModule(ctx, "dyna:pty", pty_init_module);
    if (!m)
        return -1;
    if (JS_AddModuleExport(ctx, m, "Pty") < 0)
        return -1;
    return JS_AddModuleExport(ctx, m, "spawn");
}

#endif
