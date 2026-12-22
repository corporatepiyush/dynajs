#include "args-internal.h"
#include "dyna-class.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_ARGS)

#include <stdlib.h>

JSClassID ajs_cmd_class_id;
JSClassID ajs_err_class_id;

static void ajs_cmd_finalizer(JSRuntime* rt, JSValue val)
{
    ajs_cmd* c = JS_GetOpaque(val, ajs_cmd_class_id);
    (void)rt;
    if (!c)
        return;
    args_spec_free(c->spec);
    free(c->name);
    free(c);
}

static JSClassDef ajs_cmd_class = {
    "Command",
    .finalizer = ajs_cmd_finalizer,
};

static ajs_cmd* cmd_of(JSContext* ctx, JSValueConst v)
{
    return dyn_plain_get(ctx, v, ajs_cmd_class_id);
}

static JSValue ajs_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    ajs_cmd* c;
    JSValue obj;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "dyna:args: new Command(spec) needs a spec object");
    c = calloc(1, sizeof *c);
    if (!c)
        return JS_ThrowOutOfMemory(ctx);
    if (ajs_build_spec(ctx, argv[0], c)) {
        free(c);
        return JS_EXCEPTION;
    }
    obj = dyn_plain_wrap(ctx, new_target, ajs_cmd_class_id, c, NULL);
    if (JS_IsException(obj)) {
        args_spec_free(c->spec);
        free(c->name);
        free(c);
    }
    return obj;
}

typedef struct {
    JSContext* ctx;
    JSValue env;
    JSValue config;
    char* keep;
} ajs_src;

static int own_get(JSContext* ctx, JSValueConst obj, const char* name, JSValue* out)
{
    JSAtom a = JS_NewAtom(ctx, name);
    JSPropertyDescriptor d;
    int rc;
    *out = JS_UNDEFINED;
    if (a == JS_ATOM_NULL)
        return -1;
    rc = JS_GetOwnProperty(ctx, &d, obj, a);
    if (rc > 0) {
        JS_FreeValue(ctx, d.value);
        JS_FreeValue(ctx, d.getter);
        JS_FreeValue(ctx, d.setter);
        *out = JS_GetProperty(ctx, obj, a);
        rc = JS_IsException(*out) ? -1 : 1;
    }
    JS_FreeAtom(ctx, a);
    return rc;
}

static int env_cb(void* ud, const char* name, const char** value)
{
    ajs_src* s = ud;
    JSValue v;
    int rc;
    const char* c;
    size_t n;
    if (JS_IsUndefined(s->env)) {
        c = getenv(name);
        *value = c;
        return c ? 1 : 0;
    }
    rc = own_get(s->ctx, s->env, name, &v);
    if (rc < 0)
        return -1;
    if (rc == 0 || JS_IsUndefined(v)) {
        JS_FreeValue(s->ctx, v);
        return 0;
    }
    if (!JS_IsString(v)) {
        JS_FreeValue(s->ctx, v);
        JS_ThrowTypeError(s->ctx, "dyna:args: env.%s must be a string", name);
        return -1;
    }
    c = JS_ToCStringLen(s->ctx, &n, v);
    JS_FreeValue(s->ctx, v);
    if (!c)
        return -1;
    if (strlen(c) != n) {
        JS_FreeCString(s->ctx, c);
        JS_ThrowTypeError(s->ctx, "dyna:args: env.%s contains a NUL byte", name);
        return -1;
    }
    free(s->keep);
    s->keep = strdup(c);
    JS_FreeCString(s->ctx, c);
    if (!s->keep) {
        JS_ThrowOutOfMemory(s->ctx);
        return -1;
    }
    *value = s->keep;
    return 1;
}

static int push_scalar(ajs_src* s, JSValueConst v, const char* name, args_sink* out)
{
    char buf[64];
    if (JS_IsString(v)) {
        size_t n;
        const char* t = JS_ToCStringLen(s->ctx, &n, v);
        int rc;
        if (!t)
            return -1;
        if (strlen(t) != n) {
            JS_FreeCString(s->ctx, t);
            JS_ThrowTypeError(s->ctx, "dyna:args: config.%s contains a NUL byte", name);
            return -1;
        }
        rc = args_sink_push(out, t, n);
        JS_FreeCString(s->ctx, t);
        if (rc == ARGS_E_NOMEM)
            JS_ThrowOutOfMemory(s->ctx);
        else if (rc)
            JS_ThrowRangeError(s->ctx, "dyna:args: config.%s has too many values", name);
        return rc ? -1 : 0;
    }
    if (JS_IsBool(v)) {
        int b = JS_ToBool(s->ctx, v);
        if (args_sink_push(out, b ? "true" : "false", b ? 4u : 5u)) {
            JS_ThrowOutOfMemory(s->ctx);
            return -1;
        }
        return 0;
    }
    if (JS_IsNumber(v)) {
        double d;
        if (JS_ToFloat64(s->ctx, &d, v))
            return -1;
        if (!isfinite(d)) {
            JS_ThrowRangeError(s->ctx, "dyna:args: config.%s must be a finite number", name);
            return -1;
        }
        if (d == floor(d) && fabs(d) < 1e15)
            (void)snprintf(buf, sizeof buf, "%lld", (long long)d);
        else
            (void)snprintf(buf, sizeof buf, "%.17g", d);
        if (args_sink_push(out, buf, strlen(buf))) {
            JS_ThrowOutOfMemory(s->ctx);
            return -1;
        }
        return 0;
    }
    JS_ThrowTypeError(s->ctx, "dyna:args: config.%s must be a string, number, boolean or an array of them", name);
    return -1;
}

static int config_cb(void* ud, const char* const* path, uint32_t depth, const char* name, args_sink* out)
{
    ajs_src* s = ud;
    JSValue cur = JS_DupValue(s->ctx, s->config), next, v;
    uint32_t i;
    int rc;
    for (i = 0; i < depth; i++) {
        rc = own_get(s->ctx, cur, path[i], &next);
        JS_FreeValue(s->ctx, cur);
        if (rc <= 0)
            return rc;
        if (!JS_IsObject(next)) {
            JS_FreeValue(s->ctx, next);
            return 0;
        }
        cur = next;
    }
    rc = own_get(s->ctx, cur, name, &v);
    JS_FreeValue(s->ctx, cur);
    if (rc <= 0)
        return rc;
    if (JS_IsUndefined(v) || JS_IsNull(v)) {
        JS_FreeValue(s->ctx, v);
        return 0;
    }
    if (JS_IsObject(v)) {
        int isarr = JS_IsArray(s->ctx, v);
        int64_t len = 0, k;
        if (isarr <= 0 || dyn_js_len(s->ctx, v, &len) || len < 0 || len > (int64_t)ARGS_MAX_ITEMS) {
            if (isarr == 0)
                JS_ThrowTypeError(s->ctx, "dyna:args: config.%s must be a string, number, boolean or an array of them", name);
            else if (!JS_HasException(s->ctx))
                JS_ThrowRangeError(s->ctx, "dyna:args: config.%s has too many values", name);
            JS_FreeValue(s->ctx, v);
            return -1;
        }
        for (k = 0; k < len; k++) {
            JSValue e = JS_GetPropertyUint32(s->ctx, v, (uint32_t)k);
            if (JS_IsException(e) || JS_IsObject(e) || push_scalar(s, e, name, out)) {
                if (!JS_IsException(e) && JS_IsObject(e))
                    JS_ThrowTypeError(s->ctx, "dyna:args: config.%s entries must be strings, numbers or booleans", name);
                JS_FreeValue(s->ctx, e);
                JS_FreeValue(s->ctx, v);
                return -1;
            }
            JS_FreeValue(s->ctx, e);
            if (JS_CheckInterrupt(s->ctx)) {
                JS_FreeValue(s->ctx, v);
                return -1;
            }
        }
        JS_FreeValue(s->ctx, v);
        return 1;
    }
    rc = push_scalar(s, v, name, out);
    JS_FreeValue(s->ctx, v);
    return rc ? -1 : 1;
}

static int poll_cb(void* ud)
{
    return JS_CheckInterrupt(((ajs_src*)ud)->ctx) != 0;
}

static int read_argv(JSContext* ctx, JSValueConst arr, const char*** out, uint32_t* n, ajs_hold* h)
{
    int64_t len = 0;
    uint32_t i;
    const char** av;
    int isarr = JS_IsArray(ctx, arr);
    if (isarr < 0)
        return -1;
    if (!isarr) {
        JS_ThrowTypeError(ctx, "dyna:args: argv must be an array of strings");
        return -1;
    }
    if (dyn_js_len(ctx, arr, &len))
        return -1;
    if (len < 0 || len > (int64_t)ARGS_MAX_ARGC) {
        JS_ThrowRangeError(ctx, "dyna:args: more than %u arguments", ARGS_MAX_ARGC);
        return -1;
    }
    av = ajs_hold_alloc(h, sizeof *av * (size_t)(len ? len : 1));
    if (!av)
        return -1;
    for (i = 0; i < (uint32_t)len; i++) {
        JSValue e = JS_GetPropertyUint32(ctx, arr, i);
        char p[48];
        int rc;
        if (JS_IsException(e))
            return -1;
        (void)snprintf(p, sizeof p, "argv[%u]", i);
        rc = ajs_hold_cstr(h, e, p, ARGS_MAX_ARG_BYTES, &av[i], NULL);
        JS_FreeValue(ctx, e);
        if (rc)
            return -1;
        if ((i & 4095u) == 4095u && JS_CheckInterrupt(ctx))
            return -1;
    }
    *out = av;
    *n = (uint32_t)len;
    return 0;
}

static int opt_bool(JSContext* ctx, JSValueConst o, const char* key, uint32_t bit, uint32_t* flags)
{
    JSValue v = JS_GetPropertyStr(ctx, o, key);
    if (JS_IsException(v))
        return -1;
    if (!JS_IsUndefined(v)) {
        if (!JS_IsBool(v)) {
            JS_FreeValue(ctx, v);
            JS_ThrowTypeError(ctx, "dyna:args: options.%s must be a boolean", key);
            return -1;
        }
        if (JS_ToBool(ctx, v))
            *flags |= bit;
    }
    JS_FreeValue(ctx, v);
    return 0;
}

static JSValue ajs_parse(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    ajs_cmd* c = cmd_of(ctx, this_val);
    ajs_hold h;
    ajs_src src;
    args_parse_opts po;
    const char** av = NULL;
    uint32_t n = 0;
    JSValue g = JS_UNDEFINED, sa = JS_UNDEFINED, res = JS_EXCEPTION, arr = JS_UNDEFINED;
    args_result* r;
    static const char* const keys[] = { "env", "config", "abbrev", "posix" };
    if (!c)
        return JS_EXCEPTION;
    ajs_hold_init(&h, ctx);
    memset(&po, 0, sizeof po);
    src.ctx = ctx;
    src.env = JS_UNDEFINED;
    src.config = JS_UNDEFINED;
    src.keep = NULL;
    if (argc > 1 && !JS_IsUndefined(argv[1]) && !JS_IsNull(argv[1])) {
        JSValue v;
        if (!JS_IsObject(argv[1])) {
            JS_ThrowTypeError(ctx, "dyna:args: options must be an object");
            goto out;
        }
        if (dyn_opts_strict(ctx, argv[1], keys, 4) || opt_bool(ctx, argv[1], "abbrev", ARGS_P_ABBREV, &po.flags) || opt_bool(ctx, argv[1], "posix", ARGS_P_POSIX, &po.flags))
            goto out;
        v = JS_GetPropertyStr(ctx, argv[1], "env");
        if (JS_IsException(v))
            goto out;
        if (!JS_IsUndefined(v) && !JS_IsObject(v)) {
            JS_FreeValue(ctx, v);
            JS_ThrowTypeError(ctx, "dyna:args: options.env must be an object");
            goto out;
        }
        src.env = v;
        v = JS_GetPropertyStr(ctx, argv[1], "config");
        if (JS_IsException(v))
            goto out;
        if (!JS_IsUndefined(v) && !JS_IsObject(v)) {
            JS_FreeValue(ctx, v);
            JS_ThrowTypeError(ctx, "dyna:args: options.config must be an object");
            goto out;
        }
        src.config = v;
    }
    if (argc < 1 || JS_IsUndefined(argv[0])) {
        JSValue f, one;
        g = JS_GetGlobalObject(ctx);
        sa = JS_GetPropertyStr(ctx, g, "scriptArgs");
        if (JS_IsException(sa))
            goto out;
        f = JS_GetPropertyStr(ctx, sa, "slice");
        if (JS_IsException(f))
            goto out;
        one = JS_NewInt32(ctx, 1);
        arr = JS_Call(ctx, f, sa, 1, (JSValueConst*)&one);
        JS_FreeValue(ctx, one);
        JS_FreeValue(ctx, f);
        if (JS_IsException(arr))
            goto out;
        if (read_argv(ctx, arr, &av, &n, &h))
            goto out;
    } else if (read_argv(ctx, argv[0], &av, &n, &h))
        goto out;
    po.ud = &src;
    po.env = env_cb;
    po.poll = poll_cb;
    po.config = JS_IsUndefined(src.config) ? NULL : config_cb;
    r = args_parse(c->spec, &po, n, av);
    if (!r) {
        JS_ThrowOutOfMemory(ctx);
        goto out;
    }
    {
        int code = args_res_code(r);
        if (code == ARGS_E_OK)
            res = ajs_result_object(ctx, r);
        else if (code == ARGS_E_HOST) {
            if (!JS_HasException(ctx))
                JS_ThrowInternalError(ctx, "dyna:args: %s", args_res_message(r));
        } else if (code == ARGS_E_LIMIT)
            JS_ThrowRangeError(ctx, "dyna:args: %s", args_res_message(r));
        else if (code == ARGS_E_SPEC)
            JS_ThrowTypeError(ctx, "dyna:args: %s", args_res_message(r));
        else {
            JSValue e = ajs_usage_error(ctx, r);
            if (!JS_IsException(e))
                JS_Throw(ctx, e);
        }
    }
    args_result_free(r);
out:
    free(src.keep);
    JS_FreeValue(ctx, src.env);
    JS_FreeValue(ctx, src.config);
    JS_FreeValue(ctx, g);
    JS_FreeValue(ctx, sa);
    JS_FreeValue(ctx, arr);
    ajs_hold_free(&h);
    return res;
}

static int ajs_check_line(JSContext* ctx, const char* s, const char* what)
{
    const unsigned char* p = (const unsigned char*)s;
    for (; *p; p++)
        if (*p < 0x20 || *p == 0x7f || (*p == 0xc2 && p[1] < 0xa0)) {
            JS_ThrowTypeError(ctx, "dyna:args: %s has a control byte", what);
            return -1;
        }
    return 0;
}

static int get_width(JSContext* ctx, JSValueConst o, uint32_t* w)
{
    JSValue v;
    double d;
    *w = 80;
    if (JS_IsUndefined(o) || JS_IsNull(o))
        return 0;
    if (!JS_IsObject(o)) {
        JS_ThrowTypeError(ctx, "dyna:args: options must be an object");
        return -1;
    }
    v = JS_GetPropertyStr(ctx, o, "width");
    if (JS_IsException(v))
        return -1;
    if (!JS_IsUndefined(v)) {
        if (!JS_IsNumber(v)) {
            JS_ThrowTypeError(ctx, "dyna:args: width must be a number");
            JS_FreeValue(ctx, v);
            return -1;
        }
        if (JS_ToFloat64(ctx, &d, v) || !isfinite(d) || d != floor(d) || d < 1 || d > 1e9) {
            if (!JS_HasException(ctx))
                JS_ThrowRangeError(ctx, "dyna:args: width must be a positive integer");
            JS_FreeValue(ctx, v);
            return -1;
        }
        *w = d < ARGS_WIDTH_MIN ? ARGS_WIDTH_MIN : d > ARGS_WIDTH_MAX ? ARGS_WIDTH_MAX : (uint32_t)d;
    }
    JS_FreeValue(ctx, v);
    return 0;
}

static const args_cmd* resolve_path(JSContext* ctx, ajs_cmd* c, JSValueConst names)
{
    const args_cmd* cur = args_spec_root(c->spec);
    int64_t len = 0, i;
    ajs_hold h;
    int isarr;
    if (JS_IsUndefined(names))
        return cur;
    isarr = JS_IsArray(ctx, names);
    if (isarr <= 0) {
        if (isarr == 0)
            JS_ThrowTypeError(ctx, "dyna:args: command must be an array of command names");
        return NULL;
    }
    if (dyn_js_len(ctx, names, &len))
        return NULL;
    if (len < 0 || len > (int64_t)ARGS_MAX_DEPTH) {
        JS_ThrowRangeError(ctx, "dyna:args: command is longer than %u names", ARGS_MAX_DEPTH);
        return NULL;
    }
    ajs_hold_init(&h, ctx);
    for (i = 0; i < len; i++) {
        JSValue e = JS_GetPropertyUint32(ctx, names, (uint32_t)i);
        const char* s;
        size_t n;
        const args_cmd* nx;
        int rc;
        if (JS_IsException(e))
            goto bad;
        rc = ajs_hold_cstr(&h, e, "command[]", ARGS_MAX_NAME, &s, &n);
        JS_FreeValue(ctx, e);
        if (rc)
            goto bad;
        nx = args_cmd_find(cur, s, n);
        if (!nx) {
            char shown[128];
            (void)args_escape(s, n, 60, shown, sizeof shown);
            JS_ThrowRangeError(ctx, "dyna:args: unknown command '%s'", shown);
            goto bad;
        }
        cur = nx;
    }
    ajs_hold_free(&h);
    return cur;
bad:
    ajs_hold_free(&h);
    return NULL;
}

static JSValue sb_result(JSContext* ctx, dyn_sb_t* sb, int rc)
{
    JSValue r;
    if (rc || sb->oom) {
        dyn_sb_free(sb);
        return JS_ThrowOutOfMemory(ctx);
    }
    r = JS_NewStringLenWtf8(ctx, sb->p ? sb->p : "", sb->n);
    dyn_sb_free(sb);
    return r;
}

static JSValue ajs_text(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    ajs_cmd* c = cmd_of(ctx, this_val);
    const args_cmd* leaf;
    uint32_t w;
    dyn_sb_t sb;
    int rc = 0;
    JSValue names = JS_UNDEFINED, date = JS_UNDEFINED;
    JSValueConst o = argc > 0 ? argv[0] : JS_UNDEFINED;
    ajs_hold h;
    const char* ds = "";
    if (!c)
        return JS_EXCEPTION;
    if (get_width(ctx, o, &w))
        return JS_EXCEPTION;
    ajs_hold_init(&h, ctx);
    if (JS_IsObject(o)) {
        names = JS_GetPropertyStr(ctx, o, "command");
        if (JS_IsException(names))
            return JS_EXCEPTION;
        if (magic == 2) {
            date = JS_GetPropertyStr(ctx, o, "date");
            if (JS_IsException(date)) {
                JS_FreeValue(ctx, names);
                return JS_EXCEPTION;
            }
            if (!JS_IsUndefined(date) && (ajs_hold_cstr(&h, date, "date", 64, &ds, NULL) || ajs_check_line(ctx, ds, "date"))) {
                JS_FreeValue(ctx, names);
                JS_FreeValue(ctx, date);
                ajs_hold_free(&h);
                return JS_EXCEPTION;
            }
        }
    }
    leaf = resolve_path(ctx, c, names);
    JS_FreeValue(ctx, names);
    JS_FreeValue(ctx, date);
    if (!leaf) {
        ajs_hold_free(&h);
        return JS_EXCEPTION;
    }
    dyn_sb_init(&sb);
    if (magic == 0)
        rc = args_help(leaf, w, &sb);
    else if (magic == 1)
        rc = args_usage(leaf, w, &sb);
    else
        rc = args_man(leaf, ds, &sb);
    ajs_hold_free(&h);
    return sb_result(ctx, &sb, rc);
}

static JSValue ajs_completion(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    ajs_cmd* c = cmd_of(ctx, this_val);
    ajs_hold h;
    const char *sh, *prog;
    uint32_t shell;
    dyn_sb_t sb;
    JSValue nm = JS_UNDEFINED;
    int rc;
    if (!c)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "dyna:args: completion(shell) needs a shell name");
    ajs_hold_init(&h, ctx);
    if (ajs_hold_cstr(&h, argv[0], "shell", 16, &sh, NULL)) {
        ajs_hold_free(&h);
        return JS_EXCEPTION;
    }
    if (!strcmp(sh, "bash"))
        shell = ARGS_SH_BASH;
    else if (!strcmp(sh, "zsh"))
        shell = ARGS_SH_ZSH;
    else if (!strcmp(sh, "fish"))
        shell = ARGS_SH_FISH;
    else {
        ajs_hold_free(&h);
        return JS_ThrowRangeError(ctx, "dyna:args: shell must be \"bash\", \"zsh\" or \"fish\"");
    }
    prog = c->name;
    if (argc > 1 && !JS_IsUndefined(argv[1]) && !JS_IsNull(argv[1]) && !JS_IsObject(argv[1])) {
        ajs_hold_free(&h);
        return JS_ThrowTypeError(ctx, "dyna:args: options must be an object");
    }
    if (argc > 1 && JS_IsObject(argv[1])) {
        nm = JS_GetPropertyStr(ctx, argv[1], "name");
        if (JS_IsException(nm) || (!JS_IsUndefined(nm) && ajs_hold_cstr(&h, nm, "name", ARGS_MAX_NAME, &prog, NULL))) {
            JS_FreeValue(ctx, nm);
            ajs_hold_free(&h);
            return JS_EXCEPTION;
        }
        JS_FreeValue(ctx, nm);
    }
    if (!args_name_ok(prog, strlen(prog))) {
        ajs_hold_free(&h);
        return JS_ThrowTypeError(ctx, "dyna:args: completion needs a program name matching [A-Za-z0-9][A-Za-z0-9_.+-]*");
    }
    dyn_sb_init(&sb);
    rc = args_completion(c->spec, shell, prog, &sb);
    ajs_hold_free(&h);
    return sb_result(ctx, &sb, rc);
}

static int is_args_error(JSContext* ctx, JSValueConst v)
{
    JSValue proto = JS_GetClassProto(ctx, ajs_err_class_id), cur = JS_DupValue(ctx, v);
    int found = 0, depth;
    for (depth = 0; depth < 256 && !found; depth++) {
        JSValue nx = JS_GetPrototype(ctx, cur);
        JS_FreeValue(ctx, cur);
        cur = nx;
        if (JS_IsException(cur)) {
            JS_FreeValue(ctx, proto);
            return -1;
        }
        if (!JS_IsObject(cur))
            break;
        found = JS_VALUE_GET_PTR(cur) == JS_VALUE_GET_PTR(proto);
    }
    JS_FreeValue(ctx, cur);
    JS_FreeValue(ctx, proto);
    return found;
}

static JSValue ajs_format_error(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    ajs_cmd* c = cmd_of(ctx, this_val);
    JSValue msg, cmd;
    const args_cmd* leaf;
    uint32_t w;
    ajs_hold h;
    const char* m;
    dyn_sb_t sb;
    int rc;
    if (!c)
        return JS_EXCEPTION;
    if (argc < 1 || !JS_IsObject(argv[0]))
        return JS_ThrowTypeError(ctx, "dyna:args: formatError(err) needs an ArgsError");
    rc = is_args_error(ctx, argv[0]);
    if (rc < 0)
        return JS_EXCEPTION;
    if (!rc)
        return JS_ThrowTypeError(ctx, "dyna:args: formatError(err) needs an ArgsError");
    if (get_width(ctx, argc > 1 ? argv[1] : JS_UNDEFINED, &w))
        return JS_EXCEPTION;
    ajs_hold_init(&h, ctx);
    msg = JS_GetPropertyStr(ctx, argv[0], "message");
    cmd = JS_GetPropertyStr(ctx, argv[0], "command");
    if (JS_IsException(msg) || JS_IsException(cmd) || ajs_hold_cstr(&h, msg, "err.message", ARGS_MAX_TEXT, &m, NULL)) {
        JS_FreeValue(ctx, msg);
        JS_FreeValue(ctx, cmd);
        ajs_hold_free(&h);
        return JS_EXCEPTION;
    }
    JS_FreeValue(ctx, msg);
    leaf = resolve_path(ctx, c, cmd);
    JS_FreeValue(ctx, cmd);
    if (!leaf) {
        ajs_hold_free(&h);
        return JS_EXCEPTION;
    }
    dyn_sb_init(&sb);
    rc = args_error_render(leaf, m, w, &sb);
    ajs_hold_free(&h);
    return sb_result(ctx, &sb, rc);
}

static JSValue ajs_get_name(JSContext* ctx, JSValueConst this_val)
{
    ajs_cmd* c = cmd_of(ctx, this_val);
    return c ? JS_NewString(ctx, c->name) : JS_EXCEPTION;
}

static JSValue ajs_get_version(JSContext* ctx, JSValueConst this_val)
{
    ajs_cmd* c = cmd_of(ctx, this_val);
    const char* v;
    if (!c)
        return JS_EXCEPTION;
    v = args_cmd_version(args_spec_root(c->spec));
    return v ? JS_NewString(ctx, v) : JS_UNDEFINED;
}

static const JSCFunctionListEntry ajs_proto[] = {
    JS_CFUNC_MAGIC_DEF("help", 1, ajs_text, 0),
    JS_CFUNC_MAGIC_DEF("usage", 1, ajs_text, 1),
    JS_CFUNC_MAGIC_DEF("man", 1, ajs_text, 2),
    JS_CFUNC_DEF("parse", 2, ajs_parse),
    JS_CFUNC_DEF("completion", 2, ajs_completion),
    JS_CFUNC_DEF("formatError", 2, ajs_format_error),
    JS_CGETSET_DEF("name", ajs_get_name, NULL),
    JS_CGETSET_DEF("version", ajs_get_version, NULL),
};

static JSValue ajs_err_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    JSValue err, proto;
    const char* msg = NULL;
    if (argc > 0 && !JS_IsUndefined(argv[0])) {
        if (!JS_IsString(argv[0]))
            return JS_ThrowTypeError(ctx, "dyna:args: ArgsError message must be a string");
        msg = JS_ToCString(ctx, argv[0]);
        if (!msg)
            return JS_EXCEPTION;
    }
    err = JS_NewError(ctx);
    if (JS_IsException(err)) {
        JS_FreeCString(ctx, msg);
        return err;
    }
    proto = JS_IsObject(new_target) ? JS_GetPropertyStr(ctx, new_target, "prototype") : JS_UNDEFINED;
    if (JS_IsException(proto) || (JS_IsObject(proto) && JS_SetPrototype(ctx, err, proto) < 0)
        || JS_DefinePropertyValueStr(ctx, err, "message", JS_NewString(ctx, msg ? msg : ""), JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE) < 0) {
        JS_FreeValue(ctx, proto);
        JS_FreeValue(ctx, err);
        JS_FreeCString(ctx, msg);
        return JS_EXCEPTION;
    }
    JS_FreeValue(ctx, proto);
    JS_FreeCString(ctx, msg);
    return err;
}

static int register_error(JSContext* ctx, JSModuleDef* m)
{
    JSClassDef def = { "ArgsError" };
    JSValue global, errctor, errproto, proto, ctor;
    if (dyn_class_ensure(ctx, &ajs_err_class_id, &def) < 0)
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
    if (JS_DefinePropertyValueStr(ctx, proto, "name", JS_NewString(ctx, "ArgsError"), JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE) < 0
        || JS_DefinePropertyValueStr(ctx, proto, "exitCode", JS_NewInt32(ctx, ARGS_EXIT_USAGE), JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE) < 0) {
        JS_FreeValue(ctx, proto);
        return -1;
    }
    ctor = JS_NewCFunction2(ctx, (JSCFunction*)ajs_err_ctor, "ArgsError", 1, JS_CFUNC_constructor, 0);
    if (JS_IsException(ctor)) {
        JS_FreeValue(ctx, proto);
        return -1;
    }
    if (JS_SetConstructor(ctx, ctor, proto) < 0) {
        JS_FreeValue(ctx, ctor);
        JS_FreeValue(ctx, proto);
        return -1;
    }
    JS_SetClassProto(ctx, ajs_err_class_id, proto);
    return JS_SetModuleExport(ctx, m, "ArgsError", ctor);
}

static const JSCFunctionListEntry ajs_consts[] = {
    JS_PROP_INT32_DEF("EXIT_OK", ARGS_EXIT_OK, JS_PROP_ENUMERABLE),
    JS_PROP_INT32_DEF("EXIT_USAGE", ARGS_EXIT_USAGE, JS_PROP_ENUMERABLE),
};

static int ajs_init_module(JSContext* ctx, JSModuleDef* m)
{
    if (dyn_register_plain_class(ctx, m, &ajs_cmd_class_id, &ajs_cmd_class, ajs_proto, countof(ajs_proto), ajs_ctor, "Command") < 0)
        return -1;
    if (register_error(ctx, m))
        return -1;
    return JS_SetModuleExportList(ctx, m, ajs_consts, countof(ajs_consts));
}

int js_nat_init_args(JSContext* ctx)
{
    JSModuleDef* m = JS_NewCModule(ctx, "dyna:args", ajs_init_module);
    if (!m)
        return -1;
    JS_AddModuleExport(ctx, m, "Command");
    JS_AddModuleExport(ctx, m, "ArgsError");
    return JS_AddModuleExportList(ctx, m, ajs_consts, countof(ajs_consts));
}

#endif
