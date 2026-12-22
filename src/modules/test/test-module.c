#include "test-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_TEST)

#include <stdlib.h>
#include <string.h>
#include <stdio.h>

typedef enum {
    CASE_STD = 0,
    CASE_PARAM = 1,
    CASE_PROP = 2,
} dyn_case_kind_t;

typedef struct {
    char* mod_name;
    char* cls_name;
    char* fn_name;
    char* target;
    char* name;
    char* tags;
    dyn_case_kind_t kind;
    JSValue fn;
    JSValue rows;
    JSValue gens;
    int64_t trials;
    int64_t seed;
    int32_t retries;
    double slow_ms;
    int shrink;
    int only;
    int skip;
    char* skip_reason;
} dyn_tcase_t;

typedef struct {
    JSValue fn;
    char* cls_name;
    char* fn_name;
} dyn_thook_t;

typedef struct {
    char* mod_name;
    dyn_tcase_t* cases;
    size_t n_cases;
    size_t cap_cases;
    dyn_thook_t* befores;
    size_t n_befores;
    dyn_thook_t* afters;
    size_t n_afters;
    dyn_thook_t* before_eaches;
    size_t n_before_eaches;
    dyn_thook_t* after_eaches;
    size_t n_after_eaches;
    int ran;
} dyn_tsuite_t;

typedef struct {
    JSValue suite_obj;
    char* cls_name;
    char* fn_name;
} dyn_tscope_t;

static JSClassID dyn_tsuite_class_id;
static JSClassID dyn_tscope_class_id;

static void free_tcase(JSRuntime* rt, dyn_tcase_t* c)
{
    free(c->mod_name);
    free(c->cls_name);
    free(c->fn_name);
    free(c->target);
    free(c->name);
    free(c->tags);
    free(c->skip_reason);
    JS_FreeValueRT(rt, c->fn);
    JS_FreeValueRT(rt, c->rows);
    JS_FreeValueRT(rt, c->gens);
}

static void free_hooks(JSRuntime* rt, dyn_thook_t* arr, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++) {
        JS_FreeValueRT(rt, arr[i].fn);
        free(arr[i].cls_name);
        free(arr[i].fn_name);
    }
    free(arr);
}

static void tsuite_finalizer(JSRuntime* rt, JSValue val)
{
    dyn_tsuite_t* s = (dyn_tsuite_t*)JS_GetOpaque(val, dyn_tsuite_class_id);
    size_t i;
    if (!s)
        return;
    for (i = 0; i < s->n_cases; i++)
        free_tcase(rt, &s->cases[i]);
    free(s->cases);
    free_hooks(rt, s->befores, s->n_befores);
    free_hooks(rt, s->afters, s->n_afters);
    free_hooks(rt, s->before_eaches, s->n_before_eaches);
    free_hooks(rt, s->after_eaches, s->n_after_eaches);
    free(s->mod_name);
    free(s);
}

static void tsuite_gc_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark_func)
{
    dyn_tsuite_t* s = (dyn_tsuite_t*)JS_GetOpaque(val, dyn_tsuite_class_id);
    size_t i;
    if (!s)
        return;
    for (i = 0; i < s->n_cases; i++) {
        JS_MarkValue(rt, s->cases[i].fn, mark_func);
        JS_MarkValue(rt, s->cases[i].rows, mark_func);
        JS_MarkValue(rt, s->cases[i].gens, mark_func);
    }
    for (i = 0; i < s->n_befores; i++)
        JS_MarkValue(rt, s->befores[i].fn, mark_func);
    for (i = 0; i < s->n_afters; i++)
        JS_MarkValue(rt, s->afters[i].fn, mark_func);
    for (i = 0; i < s->n_before_eaches; i++)
        JS_MarkValue(rt, s->before_eaches[i].fn, mark_func);
    for (i = 0; i < s->n_after_eaches; i++)
        JS_MarkValue(rt, s->after_eaches[i].fn, mark_func);
}

static const JSClassDef tsuite_class = {
    "TestSuite",
    .finalizer = tsuite_finalizer,
    .gc_mark = tsuite_gc_mark,
};

static void tscope_finalizer(JSRuntime* rt, JSValue val)
{
    dyn_tscope_t* sc = (dyn_tscope_t*)JS_GetOpaque(val, dyn_tscope_class_id);
    if (!sc)
        return;
    JS_FreeValueRT(rt, sc->suite_obj);
    free(sc->cls_name);
    free(sc->fn_name);
    free(sc);
}

static void tscope_gc_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark_func)
{
    dyn_tscope_t* sc = (dyn_tscope_t*)JS_GetOpaque(val, dyn_tscope_class_id);
    if (sc)
        JS_MarkValue(rt, sc->suite_obj, mark_func);
}

static const JSClassDef tscope_class = {
    "TestScope",
    .finalizer = tscope_finalizer,
    .gc_mark = tscope_gc_mark,
};

static dyn_tsuite_t* suite_from_this(JSContext* ctx, JSValueConst v, const char** out_cls, const char** out_fn)
{
    dyn_tsuite_t* s = (dyn_tsuite_t*)JS_GetOpaque(v, dyn_tsuite_class_id);
    if (s) {
        if (out_cls)
            *out_cls = NULL;
        if (out_fn)
            *out_fn = NULL;
        return s;
    }
    {
        dyn_tscope_t* sc = (dyn_tscope_t*)JS_GetOpaque(v, dyn_tscope_class_id);
        if (sc) {
            s = (dyn_tsuite_t*)JS_GetOpaque(sc->suite_obj, dyn_tsuite_class_id);
            if (out_cls)
                *out_cls = sc->cls_name;
            if (out_fn)
                *out_fn = sc->fn_name;
            return s;
        }
    }
    JS_ThrowTypeError(ctx, "expected TestSuite or TestScope");
    return NULL;
}

static JSValue make_scope(JSContext* ctx, JSValueConst suite_obj, const char* cls_name, const char* fn_name)
{
    dyn_tscope_t* sc = (dyn_tscope_t*)calloc(1, sizeof(*sc));
    JSValue obj;
    if (!sc)
        return JS_ThrowOutOfMemory(ctx);
    sc->suite_obj = JS_DupValue(ctx, suite_obj);
    sc->cls_name = cls_name ? strdup(cls_name) : NULL;
    sc->fn_name = fn_name ? strdup(fn_name) : NULL;
    obj = JS_NewObjectClass(ctx, (int)dyn_tscope_class_id);
    if (JS_IsException(obj)) {
        JS_FreeValue(ctx, sc->suite_obj);
        free(sc->cls_name);
        free(sc->fn_name);
        free(sc);
        return JS_EXCEPTION;
    }
    JS_SetOpaque(obj, sc);
    return obj;
}

static char* build_target(const char* mod, const char* cls, const char* fn)
{
    size_t len = strlen(mod) + (cls ? strlen(cls) + 2u : 0u) + (fn ? strlen(fn) + 2u : 0u) + 2u;
    char* out = (char*)malloc(len);
    if (!out)
        return NULL;
    if (cls && fn)
        snprintf(out, len, "%s#%s.%s", mod, cls, fn);
    else if (cls)
        snprintf(out, len, "%s#%s", mod, cls);
    else if (fn)
        snprintf(out, len, "%s.%s", mod, fn);
    else
        snprintf(out, len, "%s", mod);
    return out;
}

static dyn_tcase_t* suite_push_case(JSContext* ctx, dyn_tsuite_t* s, const char* cls, const char* fn,
    const char* name, dyn_case_kind_t kind)
{
    dyn_tcase_t* c;
    if (s->n_cases == s->cap_cases) {
        size_t nc = s->cap_cases ? s->cap_cases * 2u : 16u;
        dyn_tcase_t* na = (dyn_tcase_t*)realloc(s->cases, nc * sizeof(*na));
        if (!na) {
            JS_ThrowOutOfMemory(ctx);
            return NULL;
        }
        s->cases = na;
        s->cap_cases = nc;
    }
    c = &s->cases[s->n_cases++];
    memset(c, 0, sizeof(*c));
    c->kind = kind;
    c->fn = JS_UNDEFINED;
    c->rows = JS_UNDEFINED;
    c->gens = JS_UNDEFINED;
    c->mod_name = strdup(s->mod_name);
    c->cls_name = cls ? strdup(cls) : NULL;
    c->fn_name = fn ? strdup(fn) : NULL;
    c->target = build_target(s->mod_name, cls, fn);
    c->name = strdup(name);
    c->trials = 100;
    c->seed = 1;
    c->shrink = 1;
    if (!c->mod_name || !c->target || !c->name) {
        free_tcase(JS_GetRuntime(ctx), c);
        s->n_cases--;
        JS_ThrowOutOfMemory(ctx);
        return NULL;
    }
    return c;
}

static void parse_case_opts(JSContext* ctx, dyn_tcase_t* c, JSValueConst opts)
{
    if (!JS_IsObject(opts) || JS_IsNull(opts))
        return;
    {
        JSValue v = JS_GetPropertyStr(ctx, opts, "skip");
        if (JS_IsString(v)) {
            const char* sr = JS_ToCString(ctx, v);
            c->skip = 1;
            c->skip_reason = sr ? strdup(sr) : strdup("skipped");
            if (sr)
                JS_FreeCString(ctx, sr);
        } else if (!JS_IsUndefined(v) && JS_ToBool(ctx, v) > 0) {
            c->skip = 1;
            c->skip_reason = strdup("skipped");
        }
        JS_FreeValue(ctx, v);
    }
    {
        JSValue v = JS_GetPropertyStr(ctx, opts, "tags");
        if (JS_IsArray(ctx, v)) {
            int64_t n = 0, i;
            if (dyn_test_array_len(ctx, v, &n) == 0 && n > 0) {
                char buf[256] = "";
                size_t pos = 0;
                for (i = 0; i < n && pos + 2 < sizeof(buf); i++) {
                    JSValue el = JS_GetPropertyUint32(ctx, v, (uint32_t)i);
                    const char* s = JS_ToCString(ctx, el);
                    if (!s) {
                        JS_FreeValue(ctx, el);
                        if (!JS_HasUncatchableException(ctx))
                            JS_FreeValue(ctx, JS_GetException(ctx));
                        break;
                    }
                    pos += (size_t)snprintf(buf + pos, sizeof(buf) - pos, "%s%s", i ? "," : "", s);
                    JS_FreeCString(ctx, s);
                    JS_FreeValue(ctx, el);
                }
                c->tags = strdup(buf);
            }
        }
        JS_FreeValue(ctx, v);
    }
    {
        JSValue tv = JS_GetPropertyStr(ctx, opts, "trials");
        JSValue sv = JS_GetPropertyStr(ctx, opts, "seed");
        JSValue shv = JS_GetPropertyStr(ctx, opts, "shrink");
        JSValue rv = JS_GetPropertyStr(ctx, opts, "retries");
        JSValue slv = JS_GetPropertyStr(ctx, opts, "slowMs");
        JSValue ov = JS_GetPropertyStr(ctx, opts, "only");
        if (!JS_IsUndefined(tv) && JS_ToInt64(ctx, &c->trials, tv) < 0)
            (void)dyn_test_clear_exc(ctx);
        if (!JS_IsUndefined(sv) && JS_ToInt64(ctx, &c->seed, sv) < 0)
            (void)dyn_test_clear_exc(ctx);
        if (!JS_IsUndefined(shv))
            c->shrink = JS_ToBool(ctx, shv) > 0;
        if (!JS_IsUndefined(rv) && JS_ToInt32(ctx, &c->retries, rv) < 0)
            (void)dyn_test_clear_exc(ctx);
        if (!JS_IsUndefined(slv) && JS_ToFloat64(ctx, &c->slow_ms, slv) < 0)
            (void)dyn_test_clear_exc(ctx);
        if (!JS_IsUndefined(ov))
            c->only = JS_ToBool(ctx, ov) > 0;
        if (c->retries < 0)
            c->retries = 0;
        if (c->retries > 20)
            c->retries = 20;
        JS_FreeValue(ctx, tv);
        JS_FreeValue(ctx, sv);
        JS_FreeValue(ctx, shv);
        JS_FreeValue(ctx, rv);
        JS_FreeValue(ctx, slv);
        JS_FreeValue(ctx, ov);
    }
}

static JSValue scope_cls(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    const char *cls = NULL, *fn = NULL;
    dyn_tsuite_t* s = suite_from_this(ctx, this_val, &cls, &fn);
    JSValue suite_obj, sub, r;
    const char* name;
    if (!s)
        return JS_EXCEPTION;
    if (argc < 2 || !JS_IsString(argv[0]) || !JS_IsFunction(ctx, argv[1]))
        return JS_ThrowTypeError(ctx, "cls: expected (className, defineFn)");
    suite_obj = JS_GetOpaque(this_val, dyn_tsuite_class_id)
        ? JS_DupValue(ctx, this_val)
        : JS_DupValue(ctx, ((dyn_tscope_t*)JS_GetOpaque(this_val, dyn_tscope_class_id))->suite_obj);
    name = JS_ToCString(ctx, argv[0]);
    if (!name) {
        JS_FreeValue(ctx, suite_obj);
        return JS_EXCEPTION;
    }
    sub = make_scope(ctx, suite_obj, name, NULL);
    JS_FreeCString(ctx, name);
    JS_FreeValue(ctx, suite_obj);
    if (JS_IsException(sub))
        return JS_EXCEPTION;
    r = JS_Call(ctx, argv[1], JS_UNDEFINED, 1, (JSValueConst*)&sub);
    JS_FreeValue(ctx, sub);
    if (JS_IsException(r))
        return JS_EXCEPTION;
    JS_FreeValue(ctx, r);
    return JS_DupValue(ctx, this_val);
}

static JSValue scope_fn(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    const char *cls = NULL, *fn = NULL;
    dyn_tsuite_t* s = suite_from_this(ctx, this_val, &cls, &fn);
    JSValue suite_obj, sub, r;
    const char* name;
    if (!s)
        return JS_EXCEPTION;
    if (argc < 2 || !JS_IsString(argv[0]) || !JS_IsFunction(ctx, argv[1]))
        return JS_ThrowTypeError(ctx, "fn: expected (fnName, defineFn)");
    suite_obj = JS_GetOpaque(this_val, dyn_tsuite_class_id)
        ? JS_DupValue(ctx, this_val)
        : JS_DupValue(ctx, ((dyn_tscope_t*)JS_GetOpaque(this_val, dyn_tscope_class_id))->suite_obj);
    name = JS_ToCString(ctx, argv[0]);
    if (!name) {
        JS_FreeValue(ctx, suite_obj);
        return JS_EXCEPTION;
    }
    sub = make_scope(ctx, suite_obj, cls, name);
    JS_FreeCString(ctx, name);
    JS_FreeValue(ctx, suite_obj);
    if (JS_IsException(sub))
        return JS_EXCEPTION;
    r = JS_Call(ctx, argv[1], JS_UNDEFINED, 1, (JSValueConst*)&sub);
    JS_FreeValue(ctx, sub);
    if (JS_IsException(r))
        return JS_EXCEPTION;
    JS_FreeValue(ctx, r);
    return JS_DupValue(ctx, this_val);
}

static JSValue scope_test(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    const char *cls = NULL, *fn = NULL;
    dyn_tsuite_t* s = suite_from_this(ctx, this_val, &cls, &fn);
    const char* name;
    dyn_tcase_t* c;
    if (!s)
        return JS_EXCEPTION;
    if (argc < 2 || !JS_IsString(argv[0]) || !JS_IsFunction(ctx, argv[1]))
        return JS_ThrowTypeError(ctx, "test: expected (name, fn, opts?)");
    name = JS_ToCString(ctx, argv[0]);
    if (!name)
        return JS_EXCEPTION;
    c = suite_push_case(ctx, s, cls, fn, name, CASE_STD);
    JS_FreeCString(ctx, name);
    if (!c)
        return JS_EXCEPTION;
    c->fn = JS_DupValue(ctx, argv[1]);
    if (argc >= 3)
        parse_case_opts(ctx, c, argv[2]);
    return JS_DupValue(ctx, this_val);
}

static JSValue scope_test_only(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    const char *cls = NULL, *fn = NULL;
    dyn_tsuite_t* s = suite_from_this(ctx, this_val, &cls, &fn);
    const char* name;
    dyn_tcase_t* c;
    if (!s)
        return JS_EXCEPTION;
    if (argc < 2 || !JS_IsString(argv[0]) || !JS_IsFunction(ctx, argv[1]))
        return JS_ThrowTypeError(ctx, "only: expected (name, fn, opts?)");
    name = JS_ToCString(ctx, argv[0]);
    if (!name)
        return JS_EXCEPTION;
    c = suite_push_case(ctx, s, cls, fn, name, CASE_STD);
    JS_FreeCString(ctx, name);
    if (!c)
        return JS_EXCEPTION;
    c->fn = JS_DupValue(ctx, argv[1]);
    c->only = 1;
    if (argc >= 3)
        parse_case_opts(ctx, c, argv[2]);
    return JS_DupValue(ctx, this_val);
}

static JSValue scope_test_skip(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    const char *cls = NULL, *fn = NULL;
    dyn_tsuite_t* s = suite_from_this(ctx, this_val, &cls, &fn);
    const char* name;
    dyn_tcase_t* c;
    if (!s)
        return JS_EXCEPTION;
    if (argc < 1 || !JS_IsString(argv[0]))
        return JS_ThrowTypeError(ctx, "xit/todo: expected case name");
    name = JS_ToCString(ctx, argv[0]);
    if (!name)
        return JS_EXCEPTION;
    c = suite_push_case(ctx, s, cls, fn, name, CASE_STD);
    JS_FreeCString(ctx, name);
    if (!c)
        return JS_EXCEPTION;
    c->skip = 1;
    c->skip_reason = strdup(argc >= 2 && JS_IsFunction(ctx, argv[1]) ? "skipped" : "todo");
    return JS_DupValue(ctx, this_val);
}

static JSValue scope_param(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    const char *cls = NULL, *fn = NULL;
    dyn_tsuite_t* s = suite_from_this(ctx, this_val, &cls, &fn);
    const char* name;
    dyn_tcase_t* c;
    if (!s)
        return JS_EXCEPTION;
    if (argc < 3 || !JS_IsString(argv[0]) || !JS_IsArray(ctx, argv[1]) || !JS_IsFunction(ctx, argv[2]))
        return JS_ThrowTypeError(ctx, "param: expected (name, rowsArray, fn, opts?)");
    name = JS_ToCString(ctx, argv[0]);
    if (!name)
        return JS_EXCEPTION;
    c = suite_push_case(ctx, s, cls, fn, name, CASE_PARAM);
    JS_FreeCString(ctx, name);
    if (!c)
        return JS_EXCEPTION;
    c->rows = JS_DupValue(ctx, argv[1]);
    c->fn = JS_DupValue(ctx, argv[2]);
    if (argc >= 4)
        parse_case_opts(ctx, c, argv[3]);
    return JS_DupValue(ctx, this_val);
}

static JSValue scope_property(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    const char *cls = NULL, *fn = NULL;
    dyn_tsuite_t* s = suite_from_this(ctx, this_val, &cls, &fn);
    const char* name;
    dyn_tcase_t* c;
    if (!s)
        return JS_EXCEPTION;
    if (argc < 4 || !JS_IsString(argv[0]) || !JS_IsArray(ctx, argv[2]) || !JS_IsFunction(ctx, argv[3]))
        return JS_ThrowTypeError(ctx, "property: expected (name, opts, gensArray, fn)");
    name = JS_ToCString(ctx, argv[0]);
    if (!name)
        return JS_EXCEPTION;
    c = suite_push_case(ctx, s, cls, fn, name, CASE_PROP);
    JS_FreeCString(ctx, name);
    if (!c)
        return JS_EXCEPTION;
    parse_case_opts(ctx, c, argv[1]);
    c->gens = JS_DupValue(ctx, argv[2]);
    c->fn = JS_DupValue(ctx, argv[3]);
    return JS_DupValue(ctx, this_val);
}

static int push_hook(JSContext* ctx, dyn_thook_t** arr, size_t* n, JSValueConst fn,
    const char* cls_name, const char* fn_name)
{
    dyn_thook_t* na = (dyn_thook_t*)realloc(*arr, (*n + 1u) * sizeof(dyn_thook_t));
    if (!na) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    na[*n].fn = JS_DupValue(ctx, fn);
    na[*n].cls_name = cls_name ? strdup(cls_name) : NULL;
    na[*n].fn_name = fn_name ? strdup(fn_name) : NULL;
    (*n)++;
    *arr = na;
    return 0;
}

static int hook_matches_case(const dyn_thook_t* h, const dyn_tcase_t* c)
{
    if (h->cls_name && (!c->cls_name || strcmp(h->cls_name, c->cls_name) != 0))
        return 0;
    if (h->fn_name && (!c->fn_name || strcmp(h->fn_name, c->fn_name) != 0))
        return 0;
    return 1;
}

static JSValue scope_hook(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    const char *cls = NULL, *fn = NULL;
    dyn_tsuite_t* s = suite_from_this(ctx, this_val, &cls, &fn);
    if (!s)
        return JS_EXCEPTION;
    if (argc < 1 || !JS_IsFunction(ctx, argv[0]))
        return JS_ThrowTypeError(ctx, "hook: expected function");
    if (magic == 0 && push_hook(ctx, &s->befores, &s->n_befores, argv[0], cls, fn) < 0)
        return JS_EXCEPTION;
    else if (magic == 1 && push_hook(ctx, &s->afters, &s->n_afters, argv[0], cls, fn) < 0)
        return JS_EXCEPTION;
    else if (magic == 2 && push_hook(ctx, &s->before_eaches, &s->n_before_eaches, argv[0], cls, fn) < 0)
        return JS_EXCEPTION;
    else if (magic == 3 && push_hook(ctx, &s->after_eaches, &s->n_after_eaches, argv[0], cls, fn) < 0)
        return JS_EXCEPTION;
    return JS_DupValue(ctx, this_val);
}

typedef struct {
    char* targets[32];
    size_t n_targets;
    char* mod_f;
    char* cls_f;
    char* fn_f;
    char* case_f;
    char* tag_f;
    int list;
    int list_targets;
    int bail;
    int verbose;
    int json;
    int none_ok;
    int tap;
    int dot;
    int64_t seed_override;
    int has_seed;
} run_cfg_t;

static void free_cfg(run_cfg_t* cfg)
{
    size_t i;
    for (i = 0; i < cfg->n_targets; i++)
        free(cfg->targets[i]);
    free(cfg->mod_f);
    free(cfg->cls_f);
    free(cfg->fn_f);
    free(cfg->case_f);
    free(cfg->tag_f);
}

static void parse_cli_cfg(JSContext* ctx, run_cfg_t* cfg)
{
    JSValue global = JS_GetGlobalObject(ctx);
    JSValue sa = JS_GetPropertyStr(ctx, global, "scriptArgs");
    int64_t len = 0, i;
    memset(cfg, 0, sizeof(*cfg));
    if (JS_IsArray(ctx, sa) && dyn_test_array_len(ctx, sa, &len) == 0) {
        for (i = 1; i < len; i++) {
            JSValue v = JS_GetPropertyUint32(ctx, sa, (uint32_t)i);
            const char* s = JS_ToCString(ctx, v);
            JS_FreeValue(ctx, v);
            if (!s) {
                if (!JS_HasUncatchableException(ctx))
                    JS_FreeValue(ctx, JS_GetException(ctx));
                continue;
            }
            if (strcmp(s, "--list") == 0)
                cfg->list = 1;
            else if (strcmp(s, "--list-targets") == 0)
                cfg->list_targets = 1;
            else if (strcmp(s, "--bail") == 0)
                cfg->bail = 1;
            else if (strcmp(s, "--verbose") == 0)
                cfg->verbose = 1;
            else if (strcmp(s, "--json") == 0)
                cfg->json = 1;
            else if (strcmp(s, "--none-ok") == 0)
                cfg->none_ok = 1;
            else if (strcmp(s, "--reporter=tap") == 0)
                cfg->tap = 1;
            else if (strcmp(s, "--reporter=dot") == 0)
                cfg->dot = 1;
            else if (strcmp(s, "--reporter=json") == 0)
                cfg->json = 1;
            else if (strncmp(s, "--target=", 9) == 0 && cfg->n_targets < 32)
                cfg->targets[cfg->n_targets++] = strdup(s + 9);
            else if (strcmp(s, "--target") == 0 && i + 1 < len && cfg->n_targets < 32) {
                JSValue nv = JS_GetPropertyUint32(ctx, sa, (uint32_t)++i);
                const char* ns = JS_ToCString(ctx, nv);
                if (!ns) {
                    if (!JS_HasUncatchableException(ctx))
                        JS_FreeValue(ctx, JS_GetException(ctx));
                } else {
                    cfg->targets[cfg->n_targets++] = strdup(ns);
                    JS_FreeCString(ctx, ns);
                }
                JS_FreeValue(ctx, nv);
            } else if (strncmp(s, "--module=", 9) == 0) {
                free(cfg->mod_f);
                cfg->mod_f = strdup(s + 9);
            } else if (strncmp(s, "--class=", 8) == 0) {
                free(cfg->cls_f);
                cfg->cls_f = strdup(s + 8);
            } else if (strncmp(s, "--fn=", 5) == 0) {
                free(cfg->fn_f);
                cfg->fn_f = strdup(s + 5);
            } else if (strncmp(s, "--case=", 7) == 0) {
                free(cfg->case_f);
                cfg->case_f = strdup(s + 7);
            } else if (strncmp(s, "--tag=", 6) == 0) {
                free(cfg->tag_f);
                cfg->tag_f = strdup(s + 6);
            } else if (strncmp(s, "--seed=", 7) == 0) {
                cfg->seed_override = strtoll(s + 7, NULL, 10);
                cfg->has_seed = 1;
            }
            JS_FreeCString(ctx, s);
        }
    }
    JS_FreeValue(ctx, sa);
    JS_FreeValue(ctx, global);
}

static int target_matches(const char* target, const char* pat)
{
    size_t pl = strlen(pat);
    if (strcmp(target, pat) == 0)
        return 1;
    if (strncmp(target, pat, pl) == 0 && (target[pl] == '#' || target[pl] == '.' || target[pl] == '\0'))
        return 1;
    return strstr(target, pat) != NULL;
}

static int case_selected(const dyn_tcase_t* c, const run_cfg_t* cfg)
{
    if (cfg->n_targets > 0) {
        size_t i;
        int hit = 0;
        for (i = 0; i < cfg->n_targets; i++) {
            if (target_matches(c->target, cfg->targets[i])) {
                hit = 1;
                break;
            }
        }
        if (!hit)
            return 0;
    }
    if (cfg->mod_f && strcmp(c->mod_name, cfg->mod_f) != 0)
        return 0;
    if (cfg->cls_f && (!c->cls_name || strcmp(c->cls_name, cfg->cls_f) != 0))
        return 0;
    if (cfg->fn_f && (!c->fn_name || strcmp(c->fn_name, cfg->fn_f) != 0))
        return 0;
    if (cfg->case_f && strstr(c->name, cfg->case_f) == NULL)
        return 0;
    if (cfg->tag_f && (!c->tags || strstr(c->tags, cfg->tag_f) == NULL))
        return 0;
    return 1;
}

static int is_sentinel_err(JSContext* ctx, JSValueConst exc, const char* prefix)
{
    JSValue m = JS_GetPropertyStr(ctx, exc, "message");
    const char* s = JS_IsString(m) ? JS_ToCString(ctx, m) : NULL;
    int hit = (s && strncmp(s, prefix, strlen(prefix)) == 0);
    if (s)
        JS_FreeCString(ctx, s);
    JS_FreeValue(ctx, m);
    return hit;
}

static int await_if_promise(JSContext* ctx, JSValue val, JSValue* out_err)
{
    JSValue then_fn;
    *out_err = JS_UNDEFINED;
    if (JS_IsException(val)) {
        if (JS_HasUncatchableException(ctx))
            return -2;
        *out_err = JS_GetException(ctx);
        return -1;
    }
    if (!JS_IsObject(val)) {
        JS_FreeValue(ctx, val);
        return 0;
    }
    then_fn = JS_GetPropertyStr(ctx, val, "then");
    if (JS_IsException(then_fn)) {
        JS_FreeValue(ctx, val);
        if (JS_HasUncatchableException(ctx))
            return -2;
        *out_err = JS_GetException(ctx);
        return -1;
    }
    if (!JS_IsFunction(ctx, then_fn)) {
        JS_FreeValue(ctx, then_fn);
        JS_FreeValue(ctx, val);
        return 0;
    }
    JS_FreeValue(ctx, then_fn);
    {
        JSValue awaited = js_std_await(ctx, val);
        if (JS_IsException(awaited)) {
            if (JS_HasUncatchableException(ctx))
                return -2;
            *out_err = JS_GetException(ctx);
            return -1;
        }
        JS_FreeValue(ctx, awaited);
        return 0;
    }
}

static int run_property_case(JSContext* ctx, dyn_tcase_t* c, JSValueConst aobj, dyn_test_assert_t* a,
    int64_t seed)
{
    int64_t ngens = 0, t, g;
    dyn_test_rng_t* r;
    JSValue rng_obj;
    if (dyn_test_array_len(ctx, c->gens, &ngens) < 0 || ngens < 1 || ngens > 8)
        return -1;
    r = (dyn_test_rng_t*)malloc(sizeof(*r));
    if (!r)
        return -1;
    dyn_test_rng_seed(r, (uint64_t)seed);
    rng_obj = JS_NewObjectClass(ctx, (int)dyn_test_rng_class_id);
    if (JS_IsException(rng_obj)) {
        free(r);
        return -1;
    }
    JS_SetOpaque(rng_obj, r);

    for (t = 0; t < c->trials; t++) {
        JSValue args[9];
        JSValue err = JS_UNDEFINED;
        int fail_before = a->failed;
        int rc;
        args[0] = JS_DupValue(ctx, aobj);
        for (g = 0; g < ngens; g++) {
            JSValue gen_o = JS_GetPropertyUint32(ctx, c->gens, (uint32_t)g);
            JSValue gfn = JS_GetPropertyStr(ctx, gen_o, "generate");
            args[g + 1] = JS_Call(ctx, gfn, gen_o, 1, (JSValueConst*)&rng_obj);
            JS_FreeValue(ctx, gfn);
            JS_FreeValue(ctx, gen_o);
            if (JS_IsException(args[g + 1])) {
                int64_t k;
                for (k = 0; k <= g; k++)
                    JS_FreeValue(ctx, args[k]);
                JS_FreeValue(ctx, rng_obj);
                return -1;
            }
        }
        rc = await_if_promise(ctx, JS_Call(ctx, c->fn, JS_UNDEFINED, (int)(ngens + 1), (JSValueConst*)args), &err);
        if (rc == -2) {
            JS_FreeValue(ctx, err);
            for (g = 0; g <= ngens; g++)
                JS_FreeValue(ctx, args[g]);
            JS_FreeValue(ctx, rng_obj);
            return -2;
        }
        if (rc < 0 || a->failed > fail_before) {
            int shrinks = 0;
            if (c->shrink && ngens == 1) {
                JSValue gen0 = JS_GetPropertyUint32(ctx, c->gens, 0);
                JSValue sfn = JS_GetPropertyStr(ctx, gen0, "shrink");
                if (JS_IsFunction(ctx, sfn)) {
                    int round;
                    int uncatchable = 0;
                    for (round = 0; round < 20 && !uncatchable; round++) {
                        JSValue cands = JS_Call(ctx, sfn, gen0, 1, (JSValueConst*)&args[1]);
                        int64_t clen = 0, ci;
                        int improved = 0;
                        if (JS_IsException(cands)) {
                            if (dyn_test_clear_exc(ctx) < 0)
                                uncatchable = 1;
                            break;
                        }
                        if (!JS_IsArray(ctx, cands) || dyn_test_array_len(ctx, cands, &clen) < 0) {
                            JS_FreeValue(ctx, cands);
                            break;
                        }
                        for (ci = 0; ci < clen; ci++) {
                            JSValue cand = JS_GetPropertyUint32(ctx, cands, (uint32_t)ci);
                            JSValue probe_a = dyn_test_assert_new(ctx, c->target, c->name);
                            dyn_test_assert_t* pa = dyn_test_assert_get(probe_a);
                            JSValueConst pargs[2] = { probe_a, cand };
                            JSValue perr = JS_UNDEFINED;
                            int prc;
                            if (pa)
                                pa->silent = 1;
                            prc = await_if_promise(ctx, JS_Call(ctx, c->fn, JS_UNDEFINED, 2, pargs), &perr);
                            int pfail = (prc < 0 || (pa && pa->failed > 0));
                            JS_FreeValue(ctx, perr);
                            JS_FreeValue(ctx, probe_a);
                            if (prc == -2) {
                                JS_FreeValue(ctx, cand);
                                uncatchable = 1;
                                break;
                            }
                            if (pfail) {
                                JS_FreeValue(ctx, args[1]);
                                args[1] = cand;
                                shrinks++;
                                improved = 1;
                                break;
                            }
                            JS_FreeValue(ctx, cand);
                        }
                        JS_FreeValue(ctx, cands);
                        if (!improved)
                            break;
                    }
                    if (uncatchable) {
                        JS_FreeValue(ctx, sfn);
                        JS_FreeValue(ctx, gen0);
                        JS_FreeValue(ctx, err);
                        for (g = 0; g <= ngens; g++)
                            JS_FreeValue(ctx, args[g]);
                        JS_FreeValue(ctx, rng_obj);
                        return -2;
                    }
                }
                JS_FreeValue(ctx, sfn);
                JS_FreeValue(ctx, gen0);
            }
            {
                JSValue sv = dyn_test_show_val(ctx, args[1]);
                const char* cs = JS_IsException(sv) ? "?" : JS_ToCString(ctx, sv);
                fprintf(stdout, "FAIL: [%s :: %s] property failed (seed=%lld, trial=%lld, shrinks=%d, replay=--seed=%lld) input=%s\n",
                    c->target, c->name, (long long)seed, (long long)t, shrinks, (long long)seed, cs ? cs : "?");
                if (cs && !JS_IsException(sv))
                    JS_FreeCString(ctx, cs);
                JS_FreeValue(ctx, sv);
                if (rc < 0 && !JS_IsUndefined(err)) {
                    JSValue se = JS_ToString(ctx, err);
                    const char* ce = JS_IsException(se) ? "?" : JS_ToCString(ctx, se);
                    fprintf(stdout, "  error: %s\n", ce ? ce : "?");
                    if (ce && !JS_IsException(se))
                        JS_FreeCString(ctx, ce);
                    JS_FreeValue(ctx, se);
                }
                fflush(stdout);
                if (a->failed == fail_before)
                    a->failed++;
            }
            JS_FreeValue(ctx, err);
            for (g = 0; g <= ngens; g++)
                JS_FreeValue(ctx, args[g]);
            JS_FreeValue(ctx, rng_obj);
            return 0;
        }
        JS_FreeValue(ctx, err);
        for (g = 0; g <= ngens; g++)
            JS_FreeValue(ctx, args[g]);
    }
    JS_FreeValue(ctx, rng_obj);
    return 0;
}

static void fprint_json_str(FILE* f, const char* s)
{
    fputc('"', f);
    if (s) {
        for (; *s; s++) {
            unsigned char c = (unsigned char)*s;
            if (c == '"' || c == '\\') {
                fputc('\\', f);
                fputc((int)c, f);
            } else if (c == '\n') {
                fputs("\\n", f);
            } else if (c == '\r') {
                fputs("\\r", f);
            } else if (c == '\t') {
                fputs("\\t", f);
            } else if (c < 0x20u) {
                fprintf(f, "\\u%04x", (unsigned int)c);
            } else {
                fputc((int)c, f);
            }
        }
    }
    fputc('"', f);
}

static JSValue suite_run(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_tsuite_t* s = (dyn_tsuite_t*)JS_GetOpaque2(ctx, this_val, dyn_tsuite_class_id);
    run_cfg_t cfg;
    size_t i, selected = 0;
    int32_t passed = 0, failed = 0, skipped = 0, total_checks = 0;
    double t0 = dyn_test_now_ms();
    JSValue out;
    (void)argc;
    (void)argv;
    if (!s)
        return JS_EXCEPTION;
    s->ran = 1;
    parse_cli_cfg(ctx, &cfg);

    if (cfg.list_targets) {
        for (i = 0; i < s->n_cases; i++) {
            const dyn_tcase_t* c = &s->cases[i];
            if (!case_selected(c, &cfg))
                continue;
            fputs("{\"target\":", stdout);
            fprint_json_str(stdout, c->target);
            fputs(",\"module\":", stdout);
            fprint_json_str(stdout, c->mod_name);
            fputs(",\"class\":", stdout);
            if (c->cls_name)
                fprint_json_str(stdout, c->cls_name);
            else
                fputs("null", stdout);
            fputs(",\"fn\":", stdout);
            if (c->fn_name)
                fprint_json_str(stdout, c->fn_name);
            else
                fputs("null", stdout);
            fputs(",\"case\":", stdout);
            fprint_json_str(stdout, c->name);
            fputs(",\"tags\":", stdout);
            fprint_json_str(stdout, c->tags ? c->tags : "");
            fputs("}\n", stdout);
        }
        fflush(stdout);
        free_cfg(&cfg);
        out = JS_NewObject(ctx);
        JS_SetPropertyStr(ctx, out, "listed", JS_NewBool(ctx, 1));
        return out;
    }
    if (cfg.list) {
        for (i = 0; i < s->n_cases; i++) {
            if (case_selected(&s->cases[i], &cfg))
                fprintf(stdout, "%s :: %s\n", s->cases[i].target, s->cases[i].name);
        }
        fflush(stdout);
        free_cfg(&cfg);
        out = JS_NewObject(ctx);
        JS_SetPropertyStr(ctx, out, "listed", JS_NewBool(ctx, 1));
        return out;
    }

    int has_only = 0;
    for (i = 0; i < s->n_cases; i++) {
        if (s->cases[i].only && case_selected(&s->cases[i], &cfg))
            has_only = 1;
    }
    for (i = 0; i < s->n_cases; i++) {
        if (case_selected(&s->cases[i], &cfg) && (!has_only || s->cases[i].only))
            selected++;
    }
    if (selected == 0 && !cfg.none_ok) {
        char ebuf[192];
        snprintf(ebuf, sizeof(ebuf), "%s: filter matched 0 test cases", s->mod_name);
        free_cfg(&cfg);
        return dyn_test_throw_err(ctx, ebuf);
    }
    if (cfg.tap)
        fprintf(stdout, "TAP version 13\n1..%zu\n", selected);

    for (i = 0; i < s->n_befores; i++) {
        JSValue err = JS_UNDEFINED;
        int rc = await_if_promise(ctx, JS_Call(ctx, s->befores[i].fn, JS_UNDEFINED, 0, NULL), &err);
        if (rc < 0) {
            free_cfg(&cfg);
            return rc == -2 ? JS_EXCEPTION : JS_Throw(ctx, err);
        }
    }

    size_t tap_idx = 0;
    for (i = 0; i < s->n_cases; i++) {
        dyn_tcase_t* c = &s->cases[i];
        JSValue aobj = JS_UNDEFINED;
        dyn_test_assert_t* a = NULL;
        double ct0;
        size_t h;
        int32_t attempt;
        if (!case_selected(c, &cfg) || (has_only && !c->only))
            continue;
        tap_idx++;
        if (c->skip) {
            skipped++;
            if (cfg.tap)
                fprintf(stdout, "ok %zu - %s :: %s # SKIP %s\n", tap_idx, c->target, c->name, c->skip_reason ? c->skip_reason : "skipped");
            else if (cfg.dot)
                fputc('-', stdout);
            else
                fprintf(stdout, "SKIP: [%s :: %s] %s\n", c->target, c->name, c->skip_reason ? c->skip_reason : "skipped");
            continue;
        }
        ct0 = dyn_test_now_ms();
        for (attempt = 0; attempt <= c->retries; attempt++) {
            int hook_err = 0;
            int interrupted = 0;
            for (h = 0; h < s->n_before_eaches; h++) {
                JSValue err = JS_UNDEFINED;
                int hrc;
                if (!hook_matches_case(&s->before_eaches[h], c))
                    continue;
                hrc = await_if_promise(ctx, JS_Call(ctx, s->before_eaches[h].fn, JS_UNDEFINED, 0, NULL), &err);
                if (hrc < 0) {
                    JS_FreeValue(ctx, err);
                    if (hrc == -2) {
                        interrupted = 1;
                        break;
                    }
                    hook_err = 1;
                    break;
                }
            }
            if (interrupted) {
                JS_FreeValue(ctx, aobj);
                free_cfg(&cfg);
                return JS_EXCEPTION;
            }
            if (!JS_IsUndefined(aobj)) {
                JS_FreeValue(ctx, aobj);
                aobj = JS_UNDEFINED;
            }
            aobj = dyn_test_assert_new(ctx, c->target, c->name);
            if (JS_IsException(aobj)) {
                free_cfg(&cfg);
                return JS_EXCEPTION;
            }
            a = dyn_test_assert_get(aobj);
            a->silent = (uint8_t)(attempt < c->retries);
            if (hook_err) {
                dyn_test_assert_fail(ctx, a, "beforeEach hook threw");
            } else if (c->kind == CASE_STD) {
                JSValue err = JS_UNDEFINED;
                int crc = await_if_promise(ctx, JS_Call(ctx, c->fn, JS_UNDEFINED, 1, (JSValueConst*)&aobj), &err);
                if (crc == -2) {
                    JS_FreeValue(ctx, err);
                    JS_FreeValue(ctx, aobj);
                    free_cfg(&cfg);
                    return JS_EXCEPTION;
                }
                if (crc < 0) {
                    if (is_sentinel_err(ctx, err, "__dyna_test_skip__:")) {
                        a->skipped = 1;
                    } else if (!is_sentinel_err(ctx, err, "__dyna_test_abort__:")) {
                        JSValue se = dyn_test_show_val(ctx, err);
                        const char* ce = JS_IsException(se) ? "?" : JS_ToCString(ctx, se);
                        char buf[512];
                        snprintf(buf, sizeof(buf), "threw %s", ce ? ce : "?");
                        dyn_test_assert_fail(ctx, a, buf);
                        if (ce && !JS_IsException(se))
                            JS_FreeCString(ctx, ce);
                        JS_FreeValue(ctx, se);
                    }
                    JS_FreeValue(ctx, err);
                }
            } else if (c->kind == CASE_PARAM) {
                int64_t nr = 0, ri;
                if (dyn_test_array_len(ctx, c->rows, &nr) == 0) {
                    for (ri = 0; ri < nr; ri++) {
                        JSValue row = JS_GetPropertyUint32(ctx, c->rows, (uint32_t)ri);
                        JSValueConst pargs[3] = { aobj, row, JS_NewInt64(ctx, ri) };
                        JSValue err = JS_UNDEFINED;
                        int prc = await_if_promise(ctx, JS_Call(ctx, c->fn, JS_UNDEFINED, 3, pargs), &err);
                        if (prc == -2) {
                            JS_FreeValue(ctx, err);
                            JS_FreeValue(ctx, (JSValue)pargs[2]);
                            JS_FreeValue(ctx, row);
                            JS_FreeValue(ctx, aobj);
                            free_cfg(&cfg);
                            return JS_EXCEPTION;
                        }
                        if (prc < 0) {
                            if (is_sentinel_err(ctx, err, "__dyna_test_skip__:")) {
                                a->skipped = 1;
                                JS_FreeValue(ctx, err);
                                JS_FreeValue(ctx, (JSValue)pargs[2]);
                                JS_FreeValue(ctx, row);
                                break;
                            } else if (!is_sentinel_err(ctx, err, "__dyna_test_abort__:")) {
                                JSValue se = dyn_test_show_val(ctx, err);
                                const char* ce = JS_IsException(se) ? "?" : JS_ToCString(ctx, se);
                                char buf[512];
                                snprintf(buf, sizeof(buf), "row#%lld threw %s", (long long)ri, ce ? ce : "?");
                                dyn_test_assert_fail(ctx, a, buf);
                                if (ce && !JS_IsException(se))
                                    JS_FreeCString(ctx, ce);
                                JS_FreeValue(ctx, se);
                            }
                            JS_FreeValue(ctx, err);
                        }
                        JS_FreeValue(ctx, (JSValue)pargs[2]);
                        JS_FreeValue(ctx, row);
                    }
                }
            } else if (c->kind == CASE_PROP) {
                int64_t seed = cfg.has_seed ? cfg.seed_override : c->seed;
                int prc = run_property_case(ctx, c, aobj, a, seed);
                if (prc == -2) {
                    JS_FreeValue(ctx, aobj);
                    free_cfg(&cfg);
                    return JS_EXCEPTION;
                }
                if (prc < 0)
                    dyn_test_assert_fail(ctx, a, "invalid property generator specification");
            }
            for (h = s->n_after_eaches; h > 0; h--) {
                JSValue err = JS_UNDEFINED;
                int hrc;
                if (!hook_matches_case(&s->after_eaches[h - 1], c))
                    continue;
                hrc = await_if_promise(ctx, JS_Call(ctx, s->after_eaches[h - 1].fn, JS_UNDEFINED, 0, NULL), &err);
                if (hrc == -2) {
                    JS_FreeValue(ctx, err);
                    JS_FreeValue(ctx, aobj);
                    free_cfg(&cfg);
                    return JS_EXCEPTION;
                }
                if (hrc < 0) {
                    JS_FreeValue(ctx, err);
                    dyn_test_assert_fail(ctx, a, "afterEach hook threw");
                }
            }
            if (a->skipped || a->failed == 0)
                break;
        }
        if (!a)
            continue;
        if (a->failed > 0 && a->silent)
            dyn_test_assert_flush_fails(ctx, a);

        total_checks += a->passed + a->failed;
        if (a->skipped) {
            skipped++;
            if (cfg.tap)
                fprintf(stdout, "ok %zu - %s :: %s # SKIP %s\n", tap_idx, c->target, c->name, a->skip_reason ? a->skip_reason : "skipped");
            else if (cfg.dot)
                fputc('-', stdout);
            else
                fprintf(stdout, "SKIP: [%s :: %s] %s\n", c->target, c->name, a->skip_reason ? a->skip_reason : "skipped");
        } else if (a->failed > 0) {
            failed++;
            if (cfg.tap)
                fprintf(stdout, "not ok %zu - %s :: %s\n", tap_idx, c->target, c->name);
            else if (cfg.dot)
                fputc('F', stdout);
        } else {
            double c_ms = dyn_test_now_ms() - ct0;
            passed++;
            if (cfg.tap)
                fprintf(stdout, "ok %zu - %s :: %s\n", tap_idx, c->target, c->name);
            else if (cfg.dot)
                fputc('.', stdout);
            else if (cfg.verbose || (c->slow_ms > 0.0 && c_ms >= c->slow_ms)) {
                fprintf(stdout, "  ok  %s :: %s (%d checks, %.1f ms%s)\n",
                    c->target, c->name, a->passed, c_ms, (c->slow_ms > 0.0 && c_ms >= c->slow_ms) ? " SLOW" : "");
            }
        }
        JS_FreeValue(ctx, aobj);
        if (cfg.bail && failed > 0)
            break;
    }

    for (i = s->n_afters; i > 0; i--) {
        JSValue err = JS_UNDEFINED;
        int arc = await_if_promise(ctx, JS_Call(ctx, s->afters[i - 1].fn, JS_UNDEFINED, 0, NULL), &err);
        if (arc == -2) {
            JS_FreeValue(ctx, err);
            free_cfg(&cfg);
            return JS_EXCEPTION;
        }
        if (arc < 0) {
            JS_FreeValue(ctx, err);
            failed++;
        }
    }

    {
        double dur = dyn_test_now_ms() - t0;
        if (cfg.dot)
            fputc('\n', stdout);
        if (skipped > 0)
            fprintf(stdout, "%s: %d passed, %d failed, %d skipped (%d checks, %.0f ms)\n",
                s->mod_name, passed, failed, skipped, total_checks, dur);
        else
            fprintf(stdout, "%s: %d passed, %d failed (%d checks, %.0f ms)\n",
                s->mod_name, passed, failed, total_checks, dur);
        if (cfg.json) {
            fputs("DYNA_TEST_JSON {\"module\":", stdout);
            fprint_json_str(stdout, s->mod_name);
            fprintf(stdout, ",\"passed\":%d,\"failed\":%d,\"skipped\":%d,\"checks\":%d,\"durationMs\":%.2f}\n",
                passed, failed, skipped, total_checks, dur);
        }
        fflush(stdout);
        free_cfg(&cfg);
        if (failed > 0) {
            char ebuf[192];
            snprintf(ebuf, sizeof(ebuf), "%s: %d failing case(s)", s->mod_name, failed);
            return dyn_test_throw_err(ctx, ebuf);
        }
        out = JS_NewObject(ctx);
        if (JS_IsException(out))
            return JS_EXCEPTION;
        JS_SetPropertyStr(ctx, out, "module", JS_NewString(ctx, s->mod_name));
        JS_SetPropertyStr(ctx, out, "passed", JS_NewInt32(ctx, passed));
        JS_SetPropertyStr(ctx, out, "failed", JS_NewInt32(ctx, failed));
        JS_SetPropertyStr(ctx, out, "skipped", JS_NewInt32(ctx, skipped));
        JS_SetPropertyStr(ctx, out, "checks", JS_NewInt32(ctx, total_checks));
        JS_SetPropertyStr(ctx, out, "durationMs", JS_NewFloat64(ctx, dur));
        return out;
    }
}

static const JSCFunctionListEntry tsuite_proto[] = {
    JS_CFUNC_DEF("cls", 2, scope_cls),
    JS_CFUNC_DEF("describe", 2, scope_cls),
    JS_CFUNC_DEF("context", 2, scope_cls),
    JS_CFUNC_DEF("fn", 2, scope_fn),
    JS_CFUNC_DEF("test", 3, scope_test),
    JS_CFUNC_DEF("it", 3, scope_test),
    JS_CFUNC_DEF("only", 3, scope_test_only),
    JS_CFUNC_DEF("fit", 3, scope_test_only),
    JS_CFUNC_DEF("xit", 2, scope_test_skip),
    JS_CFUNC_DEF("pending", 1, scope_test_skip),
    JS_CFUNC_DEF("param", 4, scope_param),
    JS_CFUNC_DEF("property", 4, scope_property),
    JS_CFUNC_MAGIC_DEF("before", 1, scope_hook, 0),
    JS_CFUNC_MAGIC_DEF("beforeAll", 1, scope_hook, 0),
    JS_CFUNC_MAGIC_DEF("after", 1, scope_hook, 1),
    JS_CFUNC_MAGIC_DEF("afterAll", 1, scope_hook, 1),
    JS_CFUNC_MAGIC_DEF("beforeEach", 1, scope_hook, 2),
    JS_CFUNC_MAGIC_DEF("afterEach", 1, scope_hook, 3),
    JS_CFUNC_DEF("run", 0, suite_run),
};

static const JSCFunctionListEntry tscope_proto[] = {
    JS_CFUNC_DEF("cls", 2, scope_cls),
    JS_CFUNC_DEF("describe", 2, scope_cls),
    JS_CFUNC_DEF("context", 2, scope_cls),
    JS_CFUNC_DEF("fn", 2, scope_fn),
    JS_CFUNC_DEF("test", 3, scope_test),
    JS_CFUNC_DEF("it", 3, scope_test),
    JS_CFUNC_DEF("only", 3, scope_test_only),
    JS_CFUNC_DEF("fit", 3, scope_test_only),
    JS_CFUNC_DEF("xit", 2, scope_test_skip),
    JS_CFUNC_DEF("pending", 1, scope_test_skip),
    JS_CFUNC_DEF("param", 4, scope_param),
    JS_CFUNC_DEF("property", 4, scope_property),
    JS_CFUNC_MAGIC_DEF("before", 1, scope_hook, 0),
    JS_CFUNC_MAGIC_DEF("beforeAll", 1, scope_hook, 0),
    JS_CFUNC_MAGIC_DEF("after", 1, scope_hook, 1),
    JS_CFUNC_MAGIC_DEF("afterAll", 1, scope_hook, 1),
    JS_CFUNC_MAGIC_DEF("beforeEach", 1, scope_hook, 2),
    JS_CFUNC_MAGIC_DEF("afterEach", 1, scope_hook, 3),
};

static JSValue js_describe_module(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    const char* name;
    dyn_tsuite_t* s;
    JSValue obj;
    (void)this_val;
    if (argc < 1 || !JS_IsString(argv[0]))
        return JS_ThrowTypeError(ctx, "describeModule: expected module name string");
    name = JS_ToCString(ctx, argv[0]);
    if (!name)
        return JS_EXCEPTION;
    s = (dyn_tsuite_t*)calloc(1, sizeof(*s));
    if (!s) {
        JS_FreeCString(ctx, name);
        return JS_ThrowOutOfMemory(ctx);
    }
    s->mod_name = strdup(name);
    JS_FreeCString(ctx, name);
    if (!s->mod_name) {
        free(s);
        return JS_ThrowOutOfMemory(ctx);
    }
    obj = JS_NewObjectClass(ctx, (int)dyn_tsuite_class_id);
    if (JS_IsException(obj)) {
        free(s->mod_name);
        free(s);
        return JS_EXCEPTION;
    }
    JS_SetOpaque(obj, s);
    return obj;
}

static int test_init_module(JSContext* ctx, JSModuleDef* m)
{
    JSRuntime* rt = JS_GetRuntime(ctx);
    JSValue rng_ctor = JS_UNDEFINED, gen_ns = JS_UNDEFINED;
    JSValue deep_fn = JS_UNDEFINED, verify_ns = JS_UNDEFINED;
    JSValue expect_fn = JS_UNDEFINED, match_ns = JS_UNDEFINED;
    JSValue spy_fn = JS_UNDEFINED, spyon_fn = JS_UNDEFINED, clock_fn = JS_UNDEFINED;
    JSValue sp, scp, dm_fn, par_fn;

    if (!dyn_tsuite_class_id) {
        if (!JS_NewClassID(&dyn_tsuite_class_id))
            return -1;
    }
    if (!JS_IsRegisteredClass(rt, dyn_tsuite_class_id)) {
        if (JS_NewClass(rt, dyn_tsuite_class_id, &tsuite_class) < 0)
            return -1;
    }
    if (!dyn_tscope_class_id) {
        if (!JS_NewClassID(&dyn_tscope_class_id))
            return -1;
    }
    if (!JS_IsRegisteredClass(rt, dyn_tscope_class_id)) {
        if (JS_NewClass(rt, dyn_tscope_class_id, &tscope_class) < 0)
            return -1;
    }

    sp = JS_NewObject(ctx);
    if (JS_IsException(sp) || JS_SetPropertyFunctionList(ctx, sp, tsuite_proto, countof(tsuite_proto)) < 0) {
        JS_FreeValue(ctx, sp);
        return -1;
    }
    JS_SetClassProto(ctx, dyn_tsuite_class_id, sp);

    scp = JS_NewObject(ctx);
    if (JS_IsException(scp) || JS_SetPropertyFunctionList(ctx, scp, tscope_proto, countof(tscope_proto)) < 0) {
        JS_FreeValue(ctx, scp);
        return -1;
    }
    JS_SetClassProto(ctx, dyn_tscope_class_id, scp);

    if (dyn_test_init_rng(ctx, &rng_ctor, &gen_ns) < 0)
        return -1;
    if (dyn_test_init_assert(ctx, &deep_fn, &verify_ns) < 0) {
        JS_FreeValue(ctx, rng_ctor);
        JS_FreeValue(ctx, gen_ns);
        return -1;
    }
    if (dyn_test_init_expect(ctx, &expect_fn, &match_ns) < 0) {
        JS_FreeValue(ctx, rng_ctor);
        JS_FreeValue(ctx, gen_ns);
        JS_FreeValue(ctx, deep_fn);
        JS_FreeValue(ctx, verify_ns);
        return -1;
    }
    if (dyn_test_init_spy(ctx, &spy_fn, &spyon_fn, &clock_fn) < 0) {
        JS_FreeValue(ctx, rng_ctor);
        JS_FreeValue(ctx, gen_ns);
        JS_FreeValue(ctx, deep_fn);
        JS_FreeValue(ctx, verify_ns);
        JS_FreeValue(ctx, expect_fn);
        JS_FreeValue(ctx, match_ns);
        return -1;
    }

    dm_fn = JS_NewCFunction(ctx, js_describe_module, "describeModule", 1);
    par_fn = JS_NewCFunction(ctx, dyn_test_run_parallel, "runParallel", 2);
    if (JS_IsException(dm_fn) || JS_IsException(par_fn)) {
        JS_FreeValue(ctx, dm_fn);
        JS_FreeValue(ctx, par_fn);
        JS_FreeValue(ctx, rng_ctor);
        JS_FreeValue(ctx, gen_ns);
        JS_FreeValue(ctx, deep_fn);
        JS_FreeValue(ctx, verify_ns);
        JS_FreeValue(ctx, expect_fn);
        JS_FreeValue(ctx, match_ns);
        JS_FreeValue(ctx, spy_fn);
        JS_FreeValue(ctx, spyon_fn);
        JS_FreeValue(ctx, clock_fn);
        return -1;
    }

    {
        struct {
            const char* name;
            JSValue val;
        } exps[12] = {
            { "describeModule", JS_DupValue(ctx, dm_fn) },
            { "suite", dm_fn },
            { "runParallel", par_fn },
            { "deepEqual", deep_fn },
            { "expect", expect_fn },
            { "match", match_ns },
            { "spy", spy_fn },
            { "spyOn", spyon_fn },
            { "createClock", clock_fn },
            { "TestRng", rng_ctor },
            { "gen", gen_ns },
            { "verify", verify_ns },
        };
        size_t ei;
        for (ei = 0; ei < countof(exps); ei++) {
            if (JS_SetModuleExport(ctx, m, exps[ei].name, exps[ei].val) < 0) {
                size_t ej;
                for (ej = ei + 1; ej < countof(exps); ej++)
                    JS_FreeValue(ctx, exps[ej].val);
                return -1;
            }
        }
    }
    return 0;
}

int js_nat_init_test(JSContext* ctx)
{
    JSModuleDef* m = JS_NewCModule(ctx, "dyna:test", test_init_module);
    if (!m)
        return -1;
    if (JS_AddModuleExport(ctx, m, "describeModule") < 0
        || JS_AddModuleExport(ctx, m, "suite") < 0
        || JS_AddModuleExport(ctx, m, "runParallel") < 0
        || JS_AddModuleExport(ctx, m, "deepEqual") < 0
        || JS_AddModuleExport(ctx, m, "expect") < 0
        || JS_AddModuleExport(ctx, m, "match") < 0
        || JS_AddModuleExport(ctx, m, "spy") < 0
        || JS_AddModuleExport(ctx, m, "spyOn") < 0
        || JS_AddModuleExport(ctx, m, "createClock") < 0
        || JS_AddModuleExport(ctx, m, "TestRng") < 0
        || JS_AddModuleExport(ctx, m, "gen") < 0
        || JS_AddModuleExport(ctx, m, "verify") < 0)
        return -1;
    return 0;
}

#endif
