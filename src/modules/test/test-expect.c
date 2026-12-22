#include "test-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_TEST)

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <math.h>

JSClassID dyn_test_matcher_class_id;
JSClassID dyn_test_expect_class_id;

typedef enum {
    MATCH_ANYTHING = 0,
    MATCH_ANY,
    MATCH_STR_CONTAINING,
    MATCH_STR_MATCHING,
    MATCH_ARR_CONTAINING,
    MATCH_OBJ_CONTAINING,
    MATCH_CLOSE_TO,
    MATCH_PREDICATE,
} dyn_matcher_kind_t;

typedef struct {
    dyn_matcher_kind_t kind;
    JSValue arg;
    double target;
    double tol;
    char* label;
} dyn_matcher_t;

static void matcher_finalizer(JSRuntime* rt, JSValue val)
{
    dyn_matcher_t* m = (dyn_matcher_t*)JS_GetOpaque(val, dyn_test_matcher_class_id);
    if (!m)
        return;
    JS_FreeValueRT(rt, m->arg);
    free(m->label);
    free(m);
}

static void matcher_gc_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark_func)
{
    dyn_matcher_t* m = (dyn_matcher_t*)JS_GetOpaque(val, dyn_test_matcher_class_id);
    if (m)
        JS_MarkValue(rt, m->arg, mark_func);
}

static const JSClassDef matcher_class = {
    "TestMatcher",
    .finalizer = matcher_finalizer,
    .gc_mark = matcher_gc_mark,
};

int dyn_test_is_matcher(JSValueConst v)
{
    return JS_GetOpaque(v, dyn_test_matcher_class_id) != NULL;
}

static int object_contains(JSContext* ctx, JSValueConst actual, JSValueConst partial)
{
    JSPropertyEnum* ks = NULL;
    uint32_t nk = 0, i;
    int ok = 1;
    if (!JS_IsObject(actual) || JS_IsNull(actual) || !JS_IsObject(partial) || JS_IsNull(partial))
        return 0;
    if (JS_GetOwnPropertyNames(ctx, &ks, &nk, partial, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) < 0) {
        (void)dyn_test_clear_exc(ctx);
        return 0;
    }
    for (i = 0; i < nk; i++) {
        int has = JS_HasProperty(ctx, actual, ks[i].atom);
        if (has <= 0) {
            ok = 0;
            break;
        }
        {
            JSValue va = JS_GetProperty(ctx, actual, ks[i].atom);
            JSValue vp = JS_GetProperty(ctx, partial, ks[i].atom);
            if (JS_IsException(va) || JS_IsException(vp)) {
                if (JS_HasException(ctx))
                    (void)dyn_test_clear_exc(ctx);
                ok = 0;
            } else if (!dyn_test_deep_eq(ctx, va, vp, NULL, 0, NULL, 0)) {
                ok = 0;
            }
            JS_FreeValue(ctx, va);
            JS_FreeValue(ctx, vp);
            if (!ok)
                break;
        }
    }
    for (i = 0; i < nk; i++)
        JS_FreeAtom(ctx, ks[i].atom);
    js_free(ctx, ks);
    return ok;
}

int dyn_test_matcher_eval(JSContext* ctx, JSValueConst matcher, JSValueConst actual, char* diff, size_t diff_cap)
{
    dyn_matcher_t* m = (dyn_matcher_t*)JS_GetOpaque(matcher, dyn_test_matcher_class_id);
    int ok = 0;
    if (!m)
        return 0;
    switch (m->kind) {
    case MATCH_ANYTHING:
        ok = !JS_IsNull(actual) && !JS_IsUndefined(actual);
        break;
    case MATCH_ANY: {
        JSValue g = JS_GetGlobalObject(ctx);
        JSValue c_num = JS_GetPropertyStr(ctx, g, "Number");
        JSValue c_str = JS_GetPropertyStr(ctx, g, "String");
        JSValue c_bool = JS_GetPropertyStr(ctx, g, "Boolean");
        JSValue c_fn = JS_GetPropertyStr(ctx, g, "Function");
        JSValue c_arr = JS_GetPropertyStr(ctx, g, "Array");
        JSValue c_obj = JS_GetPropertyStr(ctx, g, "Object");
        JSValue c_big = JS_GetPropertyStr(ctx, g, "BigInt");
        JSValue c_sym = JS_GetPropertyStr(ctx, g, "Symbol");
        if (JS_StrictEq(ctx, m->arg, c_num) == 1)
            ok = JS_IsNumber(actual);
        else if (JS_StrictEq(ctx, m->arg, c_str) == 1)
            ok = JS_IsString(actual);
        else if (JS_StrictEq(ctx, m->arg, c_bool) == 1)
            ok = JS_IsBool(actual);
        else if (JS_StrictEq(ctx, m->arg, c_fn) == 1)
            ok = JS_IsFunction(ctx, actual);
        else if (JS_StrictEq(ctx, m->arg, c_arr) == 1)
            ok = JS_IsArray(ctx, actual) == 1;
        else if (JS_StrictEq(ctx, m->arg, c_obj) == 1)
            ok = JS_IsObject(actual) && !JS_IsNull(actual);
        else if (JS_StrictEq(ctx, m->arg, c_big) == 1)
            ok = JS_IsBigInt(ctx, actual);
        else if (JS_StrictEq(ctx, m->arg, c_sym) == 1)
            ok = JS_IsSymbol(actual);
        else if (JS_IsFunction(ctx, m->arg))
            ok = JS_IsInstanceOf(ctx, actual, m->arg) == 1;
        JS_FreeValue(ctx, c_num);
        JS_FreeValue(ctx, c_str);
        JS_FreeValue(ctx, c_bool);
        JS_FreeValue(ctx, c_fn);
        JS_FreeValue(ctx, c_arr);
        JS_FreeValue(ctx, c_obj);
        JS_FreeValue(ctx, c_big);
        JS_FreeValue(ctx, c_sym);
        JS_FreeValue(ctx, g);
        break;
    }
    case MATCH_STR_CONTAINING:
        if (JS_IsString(actual) && JS_IsString(m->arg)) {
            size_t hl = 0, nl = 0;
            const char* h = JS_ToCStringLen(ctx, &hl, actual);
            const char* n = JS_ToCStringLen(ctx, &nl, m->arg);
            ok = dyn_test_mem_contains(h, hl, n, nl);
            if (h)
                JS_FreeCString(ctx, h);
            if (n)
                JS_FreeCString(ctx, n);
        }
        break;
    case MATCH_STR_MATCHING:
        if (JS_IsString(actual)) {
            JSValue tf = JS_GetPropertyStr(ctx, m->arg, "test");
            if (JS_IsFunction(ctx, tf)) {
                JSValue r = JS_Call(ctx, tf, m->arg, 1, &actual);
                ok = !JS_IsException(r) && JS_ToBool(ctx, r) > 0;
                if (JS_IsException(r))
                    (void)dyn_test_clear_exc(ctx);
                JS_FreeValue(ctx, r);
            }
            JS_FreeValue(ctx, tf);
        }
        break;
    case MATCH_ARR_CONTAINING:
        if (JS_IsArray(ctx, actual) && JS_IsArray(ctx, m->arg)) {
            int64_t la = 0, ls = 0, i, j;
            if (dyn_test_array_len(ctx, actual, &la) == 0 && dyn_test_array_len(ctx, m->arg, &ls) == 0) {
                ok = 1;
                for (i = 0; i < ls && ok; i++) {
                    JSValue* fs = NULL;
                    uint32_t fcs = 0;
                    JSValue want = (JS_GetFastArray(ctx, m->arg, &fs, &fcs) && (uint64_t)i < (uint64_t)fcs)
                        ? JS_DupValue(ctx, fs[i])
                        : JS_GetPropertyUint32(ctx, m->arg, (uint32_t)i);
                    int found = 0;
                    for (j = 0; j < la; j++) {
                        JSValue* fa = NULL;
                        uint32_t fca = 0;
                        JSValue got = (JS_GetFastArray(ctx, actual, &fa, &fca) && (uint64_t)j < (uint64_t)fca)
                            ? JS_DupValue(ctx, fa[j])
                            : JS_GetPropertyUint32(ctx, actual, (uint32_t)j);
                        if (dyn_test_deep_eq(ctx, got, want, NULL, 0, NULL, 0)) {
                            found = 1;
                            JS_FreeValue(ctx, got);
                            break;
                        }
                        JS_FreeValue(ctx, got);
                    }
                    JS_FreeValue(ctx, want);
                    if (!found)
                        ok = 0;
                }
            }
        }
        break;
    case MATCH_OBJ_CONTAINING:
        ok = object_contains(ctx, actual, m->arg);
        break;
    case MATCH_CLOSE_TO:
        if (JS_IsNumber(actual)) {
            double v = 0.0;
            if (JS_ToFloat64(ctx, &v, actual) == 0 && isfinite(v))
                ok = fabs(v - m->target) <= m->tol;
        }
        break;
    case MATCH_PREDICATE:
        if (JS_IsFunction(ctx, m->arg)) {
            JSValue r = JS_Call(ctx, m->arg, JS_UNDEFINED, 1, &actual);
            ok = !JS_IsException(r) && JS_ToBool(ctx, r) > 0;
            if (JS_IsException(r))
                (void)dyn_test_clear_exc(ctx);
            JS_FreeValue(ctx, r);
        }
        break;
    }
    if (!ok && diff && diff_cap > 0) {
        JSValue sa = dyn_test_show_val(ctx, actual);
        const char* ca = JS_IsException(sa) ? "?" : JS_ToCString(ctx, sa);
        snprintf(diff, diff_cap, "got %s, did not match %s", ca ? ca : "?", m->label ? m->label : "matcher");
        if (ca && !JS_IsException(sa))
            JS_FreeCString(ctx, ca);
        JS_FreeValue(ctx, sa);
    }
    return ok;
}

static JSValue make_matcher(JSContext* ctx, dyn_matcher_kind_t kind, JSValueConst arg,
    double target, double tol, const char* label)
{
    dyn_matcher_t* m = (dyn_matcher_t*)calloc(1, sizeof(*m));
    JSValue obj;
    if (!m)
        return JS_ThrowOutOfMemory(ctx);
    m->kind = kind;
    m->arg = JS_DupValue(ctx, arg);
    m->target = target;
    m->tol = tol;
    m->label = label ? strdup(label) : NULL;
    obj = JS_NewObjectClass(ctx, (int)dyn_test_matcher_class_id);
    if (JS_IsException(obj)) {
        JS_FreeValue(ctx, m->arg);
        free(m->label);
        free(m);
        return JS_EXCEPTION;
    }
    JS_SetOpaque(obj, m);
    return obj;
}

static JSValue match_anything(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    (void)argc;
    (void)argv;
    return make_matcher(ctx, MATCH_ANYTHING, JS_UNDEFINED, 0.0, 0.0, "match.anything()");
}

static JSValue match_any(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    if (argc < 1 || !JS_IsFunction(ctx, argv[0]))
        return JS_ThrowTypeError(ctx, "match.any: expected constructor");
    return make_matcher(ctx, MATCH_ANY, argv[0], 0.0, 0.0, "match.any(...)");
}

static JSValue match_str_containing(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    if (argc < 1 || !JS_IsString(argv[0]))
        return JS_ThrowTypeError(ctx, "match.stringContaining: expected string");
    return make_matcher(ctx, MATCH_STR_CONTAINING, argv[0], 0.0, 0.0, "match.stringContaining(...)");
}

static JSValue match_str_matching(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    if (argc < 1 || !JS_IsObject(argv[0]))
        return JS_ThrowTypeError(ctx, "match.stringMatching: expected RegExp");
    return make_matcher(ctx, MATCH_STR_MATCHING, argv[0], 0.0, 0.0, "match.stringMatching(...)");
}

static JSValue match_arr_containing(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    if (argc < 1 || !JS_IsArray(ctx, argv[0]))
        return JS_ThrowTypeError(ctx, "match.arrayContaining: expected array");
    return make_matcher(ctx, MATCH_ARR_CONTAINING, argv[0], 0.0, 0.0, "match.arrayContaining(...)");
}

static JSValue match_obj_containing(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    if (argc < 1 || !JS_IsObject(argv[0]) || JS_IsNull(argv[0]))
        return JS_ThrowTypeError(ctx, "match.objectContaining: expected object");
    return make_matcher(ctx, MATCH_OBJ_CONTAINING, argv[0], 0.0, 0.0, "match.objectContaining(...)");
}

static JSValue match_close_to(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    double target = 0.0, tol = 1e-6;
    (void)this_val;
    if (argc < 1 || JS_ToFloat64(ctx, &target, argv[0]) < 0)
        return JS_EXCEPTION;
    if (argc >= 2 && !JS_IsUndefined(argv[1]) && JS_ToFloat64(ctx, &tol, argv[1]) < 0)
        return JS_EXCEPTION;
    return make_matcher(ctx, MATCH_CLOSE_TO, JS_UNDEFINED, target, tol, "match.closeTo(...)");
}

static JSValue match_predicate(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    const char* lbl = NULL;
    JSValue out;
    (void)this_val;
    if (argc < 1 || !JS_IsFunction(ctx, argv[0]))
        return JS_ThrowTypeError(ctx, "match.predicate: expected predicate function");
    if (argc >= 2 && JS_IsString(argv[1]))
        lbl = JS_ToCString(ctx, argv[1]);
    out = make_matcher(ctx, MATCH_PREDICATE, argv[0], 0.0, 0.0, lbl ? lbl : "match.predicate(...)");
    if (lbl)
        JS_FreeCString(ctx, lbl);
    return out;
}

static const JSCFunctionListEntry match_ns_funcs[] = {
    JS_CFUNC_DEF("anything", 0, match_anything),
    JS_CFUNC_DEF("any", 1, match_any),
    JS_CFUNC_DEF("stringContaining", 1, match_str_containing),
    JS_CFUNC_DEF("stringMatching", 1, match_str_matching),
    JS_CFUNC_DEF("arrayContaining", 1, match_arr_containing),
    JS_CFUNC_DEF("objectContaining", 1, match_obj_containing),
    JS_CFUNC_DEF("closeTo", 2, match_close_to),
    JS_CFUNC_DEF("predicate", 2, match_predicate),
};

typedef struct {
    JSValue actual;
    JSValue assert_obj;
    uint8_t negated;
    uint8_t soft;
} dyn_expect_t;

static void expect_finalizer(JSRuntime* rt, JSValue val)
{
    dyn_expect_t* e = (dyn_expect_t*)JS_GetOpaque(val, dyn_test_expect_class_id);
    if (!e)
        return;
    JS_FreeValueRT(rt, e->actual);
    JS_FreeValueRT(rt, e->assert_obj);
    free(e);
}

static void expect_gc_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark_func)
{
    dyn_expect_t* e = (dyn_expect_t*)JS_GetOpaque(val, dyn_test_expect_class_id);
    if (!e)
        return;
    JS_MarkValue(rt, e->actual, mark_func);
    JS_MarkValue(rt, e->assert_obj, mark_func);
}

static const JSClassDef expect_class = {
    "TestExpect",
    .finalizer = expect_finalizer,
    .gc_mark = expect_gc_mark,
};

JSValue dyn_test_expect_new(JSContext* ctx, JSValueConst actual, JSValueConst assert_obj, int soft)
{
    dyn_expect_t* e = (dyn_expect_t*)calloc(1, sizeof(*e));
    JSValue obj;
    if (!e)
        return JS_ThrowOutOfMemory(ctx);
    e->actual = JS_DupValue(ctx, actual);
    e->assert_obj = JS_DupValue(ctx, assert_obj);
    e->soft = (uint8_t)(soft != 0);
    obj = JS_NewObjectClass(ctx, (int)dyn_test_expect_class_id);
    if (JS_IsException(obj)) {
        JS_FreeValue(ctx, e->actual);
        JS_FreeValue(ctx, e->assert_obj);
        free(e);
        return JS_EXCEPTION;
    }
    JS_SetOpaque(obj, e);
    return obj;
}

static dyn_expect_t* expect_of(JSContext* ctx, JSValueConst v)
{
    return (dyn_expect_t*)JS_GetOpaque2(ctx, v, dyn_test_expect_class_id);
}

static JSValue expect_verdict(JSContext* ctx, dyn_expect_t* e, int cond, const char* msg)
{
    int pass = e->negated ? !cond : cond;
    dyn_test_assert_t* a = JS_IsObject(e->assert_obj) ? dyn_test_assert_get(e->assert_obj) : NULL;
    if (pass) {
        if (a)
            a->passed++;
        return JS_UNDEFINED;
    }
    {
        char buf[640];
        snprintf(buf, sizeof(buf), "%s%s", e->negated ? "expected NOT: " : "", msg);
        if (a) {
            dyn_test_assert_fail(ctx, a, buf);
            if (!e->soft) {
                a->aborted = 1;
                return JS_ThrowInternalError(ctx, "__dyna_test_abort__:%s", buf);
            }
            return JS_UNDEFINED;
        }
        return dyn_test_throw_err(ctx, buf);
    }
}

static JSValue exp_not_get(JSContext* ctx, JSValueConst this_val)
{
    dyn_expect_t* e = expect_of(ctx, this_val);
    JSValue child;
    dyn_expect_t* ce;
    if (!e)
        return JS_EXCEPTION;
    child = dyn_test_expect_new(ctx, e->actual, e->assert_obj, e->soft);
    if (JS_IsException(child))
        return JS_EXCEPTION;
    ce = expect_of(ctx, child);
    if (ce)
        ce->negated = !e->negated;
    return child;
}

static JSValue exp_to_be(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_expect_t* e = expect_of(ctx, this_val);
    JSValueConst want = argc >= 1 ? argv[0] : JS_UNDEFINED;
    int eq;
    if (!e)
        return JS_EXCEPTION;
    eq = dyn_test_is_strict_same(ctx, e->actual, want);
    if (eq == !e->negated)
        return expect_verdict(ctx, e, eq, "");
    {
        JSValue sa = dyn_test_show_val(ctx, e->actual);
        JSValue sw = dyn_test_show_val(ctx, want);
        const char* ca = JS_IsException(sa) ? "?" : JS_ToCString(ctx, sa);
        const char* cw = JS_IsException(sw) ? "?" : JS_ToCString(ctx, sw);
        char buf[512];
        snprintf(buf, sizeof(buf), "toBe: got %s, expected %s", ca ? ca : "?", cw ? cw : "?");
        if (ca && !JS_IsException(sa))
            JS_FreeCString(ctx, ca);
        if (cw && !JS_IsException(sw))
            JS_FreeCString(ctx, cw);
        JS_FreeValue(ctx, sa);
        JS_FreeValue(ctx, sw);
        return expect_verdict(ctx, e, eq, buf);
    }
}

static JSValue exp_to_equal(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_expect_t* e = expect_of(ctx, this_val);
    JSValueConst want = argc >= 1 ? argv[0] : JS_UNDEFINED;
    char path[256] = "$";
    char diff[384] = "";
    int eq;
    if (!e)
        return JS_EXCEPTION;
    eq = dyn_test_deep_eq(ctx, e->actual, want, path, sizeof(path), diff, sizeof(diff));
    if (eq == !e->negated)
        return expect_verdict(ctx, e, eq, "");
    {
        char buf[700];
        snprintf(buf, sizeof(buf), "toEqual at %s: %s", path, diff[0] ? diff : "values matched unexpectedly");
        return expect_verdict(ctx, e, eq, buf);
    }
}

static JSValue exp_to_be_close_to(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_expect_t* e = expect_of(ctx, this_val);
    double got = 0.0, want = 0.0, prec = 2.0, tol;
    int ok;
    if (!e)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "toBeCloseTo: expected target number");
    if (JS_ToFloat64(ctx, &got, e->actual) < 0 || JS_ToFloat64(ctx, &want, argv[0]) < 0)
        return JS_EXCEPTION;
    if (argc >= 2 && !JS_IsUndefined(argv[1]) && JS_ToFloat64(ctx, &prec, argv[1]) < 0)
        return JS_EXCEPTION;
    tol = (prec > 0.0 && prec < 1.0) ? prec : (0.5 * pow(10.0, -prec));
    ok = isfinite(got) && isfinite(want) && fabs(got - want) <= tol;
    {
        char buf[256];
        snprintf(buf, sizeof(buf), "toBeCloseTo: got %.17g, expected %.17g (tol %.6g)", got, want, tol);
        return expect_verdict(ctx, e, ok, buf);
    }
}

static int read_num_seq(JSContext* ctx, JSValueConst v, double** out, size_t* out_n)
{
    int64_t len = 0, i;
    double* buf;
    if (dyn_test_array_len(ctx, v, &len) < 0 || len < 0 || len > (1 << 20))
        return -1;
    buf = (double*)calloc(len > 0 ? (size_t)len : 1u, sizeof(double));
    if (!buf)
        return -1;
    for (i = 0; i < len; i++) {
        JSValue* fe = NULL;
        uint32_t fc = 0;
        JSValue el = (JS_GetFastArray(ctx, v, &fe, &fc) && (uint64_t)i < (uint64_t)fc)
            ? JS_DupValue(ctx, fe[i])
            : JS_GetPropertyUint32(ctx, v, (uint32_t)i);
        int rc = JS_ToFloat64(ctx, &buf[i], el);
        JS_FreeValue(ctx, el);
        if (rc < 0) {
            free(buf);
            return -1;
        }
    }
    *out = buf;
    *out_n = (size_t)len;
    return 0;
}

static JSValue exp_to_be_all_close(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_expect_t* e = expect_of(ctx, this_val);
    double rtol = 1e-5, atol = 1e-8;
    double *ga = NULL, *wa = NULL;
    size_t gn = 0, wn = 0, i;
    int ok = 1;
    char buf[320] = "toBeAllClose";
    if (!e)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "toBeAllClose: expected array or TypedArray");
    if (argc >= 2 && !JS_IsUndefined(argv[1]) && JS_ToFloat64(ctx, &rtol, argv[1]) < 0)
        return JS_EXCEPTION;
    if (argc >= 3 && !JS_IsUndefined(argv[2]) && JS_ToFloat64(ctx, &atol, argv[2]) < 0)
        return JS_EXCEPTION;
    if (read_num_seq(ctx, e->actual, &ga, &gn) < 0 || read_num_seq(ctx, argv[0], &wa, &wn) < 0) {
        free(ga);
        free(wa);
        return expect_verdict(ctx, e, 0, "toBeAllClose: non-numeric sequence");
    }
    if (gn != wn) {
        ok = 0;
        snprintf(buf, sizeof(buf), "toBeAllClose: length %zu !== %zu", gn, wn);
    } else {
        for (i = 0; i < gn; i++) {
            if (!(isfinite(ga[i]) && isfinite(wa[i]) && fabs(ga[i] - wa[i]) <= atol + rtol * fabs(wa[i]))) {
                ok = 0;
                snprintf(buf, sizeof(buf), "toBeAllClose[%zu]: got %.12g, expected %.12g (rtol=%.3g, atol=%.3g)",
                    i, ga[i], wa[i], rtol, atol);
                break;
            }
        }
    }
    free(ga);
    free(wa);
    return expect_verdict(ctx, e, ok, buf);
}

static JSValue exp_simple_pred(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    dyn_expect_t* e = expect_of(ctx, this_val);
    int ok = 0;
    const char* name = "";
    (void)argc;
    (void)argv;
    if (!e)
        return JS_EXCEPTION;
    if (magic == 0) {
        double d = 0.0;
        ok = JS_IsNumber(e->actual) && JS_ToFloat64(ctx, &d, e->actual) == 0 && isnan(d);
        name = "toBeNaN";
    } else if (magic == 1) {
        double d = 0.0;
        ok = JS_IsNumber(e->actual) && JS_ToFloat64(ctx, &d, e->actual) == 0 && isfinite(d);
        name = "toBeFinite";
    } else if (magic == 2) {
        ok = JS_IsNull(e->actual);
        name = "toBeNull";
    } else if (magic == 3) {
        ok = JS_IsUndefined(e->actual);
        name = "toBeUndefined";
    } else if (magic == 4) {
        ok = !JS_IsUndefined(e->actual);
        name = "toBeDefined";
    } else if (magic == 5) {
        ok = JS_ToBool(ctx, e->actual) > 0;
        name = "toBeTruthy";
    } else if (magic == 6) {
        ok = JS_ToBool(ctx, e->actual) == 0;
        name = "toBeFalsy";
    }
    return expect_verdict(ctx, e, ok, name);
}

static JSValue exp_num_cmp(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    dyn_expect_t* e = expect_of(ctx, this_val);
    double x = 0.0, y = 0.0;
    int ok = 0;
    static const char* const ops[4] = { ">", ">=", "<", "<=" };
    char buf[256];
    if (!e)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "numeric comparison requires 1 argument");
    if (JS_ToFloat64(ctx, &x, e->actual) < 0 || JS_ToFloat64(ctx, &y, argv[0]) < 0)
        return JS_EXCEPTION;
    if (magic == 0)
        ok = x > y;
    else if (magic == 1)
        ok = x >= y;
    else if (magic == 2)
        ok = x < y;
    else
        ok = x <= y;
    snprintf(buf, sizeof(buf), "expected %.17g %s %.17g", x, ops[magic & 3], y);
    return expect_verdict(ctx, e, ok, buf);
}

static JSValue exp_to_be_between(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_expect_t* e = expect_of(ctx, this_val);
    double x = 0.0, lo = 0.0, hi = 0.0;
    char buf[256];
    if (!e)
        return JS_EXCEPTION;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "toBeBetween: expected (lo, hi)");
    if (JS_ToFloat64(ctx, &x, e->actual) < 0
        || JS_ToFloat64(ctx, &lo, argv[0]) < 0 || JS_ToFloat64(ctx, &hi, argv[1]) < 0)
        return JS_EXCEPTION;
    snprintf(buf, sizeof(buf), "expected %.17g in [%.17g, %.17g]", x, lo, hi);
    return expect_verdict(ctx, e, x >= lo && x <= hi, buf);
}

static JSValue exp_to_be_instance_of(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_expect_t* e = expect_of(ctx, this_val);
    int ok;
    if (!e)
        return JS_EXCEPTION;
    if (argc < 1 || !JS_IsFunction(ctx, argv[0]))
        return JS_ThrowTypeError(ctx, "toBeInstanceOf: expected constructor");
    ok = JS_IsInstanceOf(ctx, e->actual, argv[0]) == 1;
    return expect_verdict(ctx, e, ok, "toBeInstanceOf failed");
}

static JSValue exp_to_be_type_of(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_expect_t* e = expect_of(ctx, this_val);
    const char* got = "object";
    const char* want;
    char buf[160];
    int ok;
    if (!e)
        return JS_EXCEPTION;
    if (argc < 1 || !JS_IsString(argv[0]))
        return JS_ThrowTypeError(ctx, "toBeTypeOf: expected type string");
    if (JS_IsUndefined(e->actual))
        got = "undefined";
    else if (JS_IsBool(e->actual))
        got = "boolean";
    else if (JS_IsNumber(e->actual))
        got = "number";
    else if (JS_IsString(e->actual))
        got = "string";
    else if (JS_IsSymbol(e->actual))
        got = "symbol";
    else if (JS_IsBigInt(ctx, e->actual))
        got = "bigint";
    else if (JS_IsFunction(ctx, e->actual))
        got = "function";
    want = JS_ToCString(ctx, argv[0]);
    if (!want)
        return JS_EXCEPTION;
    ok = strcmp(got, want) == 0;
    snprintf(buf, sizeof(buf), "toBeTypeOf: got %s, expected %s", got, want);
    JS_FreeCString(ctx, want);
    return expect_verdict(ctx, e, ok, buf);
}

static JSValue exp_to_contain(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    dyn_expect_t* e = expect_of(ctx, this_val);
    JSValueConst item = argc >= 1 ? argv[0] : JS_UNDEFINED;
    int found = 0;
    if (!e)
        return JS_EXCEPTION;
    if (JS_IsString(e->actual)) {
        size_t hl = 0, nl = 0;
        const char* h = JS_ToCStringLen(ctx, &hl, e->actual);
        const char* n;
        if (!h)
            return JS_EXCEPTION;
        n = JS_ToCStringLen(ctx, &nl, item);
        if (!n) {
            JS_FreeCString(ctx, h);
            return JS_EXCEPTION;
        }
        found = dyn_test_mem_contains(h, hl, n, nl);
        JS_FreeCString(ctx, h);
        JS_FreeCString(ctx, n);
    } else if (JS_IsArray(ctx, e->actual)) {
        int64_t len = 0, i;
        if (dyn_test_array_len(ctx, e->actual, &len) == 0) {
            for (i = 0; i < len; i++) {
                JSValue* fe = NULL;
                uint32_t fc = 0;
                JSValue el = (JS_GetFastArray(ctx, e->actual, &fe, &fc) && (uint64_t)i < (uint64_t)fc)
                    ? JS_DupValue(ctx, fe[i])
                    : JS_GetPropertyUint32(ctx, e->actual, (uint32_t)i);
                int eq = magic ? dyn_test_deep_eq(ctx, el, item, NULL, 0, NULL, 0)
                               : dyn_test_is_strict_same(ctx, el, item);
                JS_FreeValue(ctx, el);
                if (eq) {
                    found = 1;
                    break;
                }
            }
        }
    } else if (JS_IsObject(e->actual)) {
        JSValue has_fn = JS_GetPropertyStr(ctx, e->actual, "has");
        if (JS_IsFunction(ctx, has_fn)) {
            JSValue r = JS_Call(ctx, has_fn, e->actual, 1, &item);
            found = !JS_IsException(r) && JS_ToBool(ctx, r) > 0;
            if (JS_IsException(r))
                (void)dyn_test_clear_exc(ctx);
            JS_FreeValue(ctx, r);
        }
        JS_FreeValue(ctx, has_fn);
    }
    return expect_verdict(ctx, e, found, magic ? "toContainEqual: item not found" : "toContain: item not found");
}

static JSValue exp_to_have_length(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_expect_t* e = expect_of(ctx, this_val);
    int64_t want = 0, got = -1;
    char buf[160];
    if (!e)
        return JS_EXCEPTION;
    if (argc < 1 || JS_ToInt64(ctx, &want, argv[0]) < 0)
        return JS_EXCEPTION;
    if (dyn_test_array_len(ctx, e->actual, &got) < 0) {
        if (JS_HasException(ctx) && dyn_test_clear_exc(ctx) < 0)
            return JS_EXCEPTION;
        JSValue sv = JS_GetPropertyStr(ctx, e->actual, "size");
        if (!JS_IsUndefined(sv) && !JS_IsNull(sv)) {
            if (JS_ToInt64(ctx, &got, sv) < 0) {
                if (dyn_test_clear_exc(ctx) < 0) {
                    JS_FreeValue(ctx, sv);
                    return JS_EXCEPTION;
                }
                got = -1;
            }
        }
        JS_FreeValue(ctx, sv);
    }
    snprintf(buf, sizeof(buf), "toHaveLength: got %lld, expected %lld", (long long)got, (long long)want);
    return expect_verdict(ctx, e, got == want, buf);
}

static JSValue exp_str_check(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    dyn_expect_t* e = expect_of(ctx, this_val);
    int ok = 0;
    if (!e)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "string matcher requires 1 argument");
    if (magic == 0) {
        if (JS_IsString(argv[0])) {
            const char* h = JS_ToCString(ctx, e->actual);
            if (!h) {
                if (dyn_test_clear_exc(ctx) < 0)
                    return JS_EXCEPTION;
            } else {
                const char* n = JS_ToCString(ctx, argv[0]);
                if (!n) {
                    JS_FreeCString(ctx, h);
                    if (dyn_test_clear_exc(ctx) < 0)
                        return JS_EXCEPTION;
                } else {
                    ok = (strstr(h, n) != NULL);
                    JS_FreeCString(ctx, h);
                    JS_FreeCString(ctx, n);
                }
            }
        } else {
            JSValue tf = JS_GetPropertyStr(ctx, argv[0], "test");
            if (JS_IsFunction(ctx, tf)) {
                JSValue r = JS_Call(ctx, tf, argv[0], 1, &e->actual);
                ok = !JS_IsException(r) && JS_ToBool(ctx, r) > 0;
                if (JS_IsException(r))
                    (void)dyn_test_clear_exc(ctx);
                JS_FreeValue(ctx, r);
            }
            JS_FreeValue(ctx, tf);
        }
        return expect_verdict(ctx, e, ok, "toMatch failed");
    }
    {
        size_t hl = 0, nl = 0;
        const char* h = JS_ToCStringLen(ctx, &hl, e->actual);
        if (!h) {
            if (dyn_test_clear_exc(ctx) < 0)
                return JS_EXCEPTION;
        } else {
            const char* n = JS_ToCStringLen(ctx, &nl, argv[0]);
            if (!n) {
                JS_FreeCString(ctx, h);
                if (dyn_test_clear_exc(ctx) < 0)
                    return JS_EXCEPTION;
            } else {
                if (hl >= nl)
                    ok = (magic == 1) ? (memcmp(h, n, nl) == 0) : (memcmp(h + hl - nl, n, nl) == 0);
                JS_FreeCString(ctx, h);
                JS_FreeCString(ctx, n);
            }
        }
        return expect_verdict(ctx, e, ok, magic == 1 ? "toStartWith failed" : "toEndWith failed");
    }
}

static JSValue exp_to_have_property(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_expect_t* e = expect_of(ctx, this_val);
    const char* path;
    JSValue cur;
    int has = 1;
    if (!e)
        return JS_EXCEPTION;
    if (argc < 1 || !JS_IsString(argv[0]))
        return JS_ThrowTypeError(ctx, "toHaveProperty: expected path string");
    path = JS_ToCString(ctx, argv[0]);
    if (!path)
        return JS_EXCEPTION;
    cur = JS_DupValue(ctx, e->actual);
    {
        const char* p = path;
        while (*p && has) {
            char seg[128];
            size_t sl = 0;
            while (*p && *p != '.' && sl + 1 < sizeof(seg))
                seg[sl++] = *p++;
            seg[sl] = '\0';
            if (*p == '.')
                p++;
            if (!JS_IsObject(cur) || JS_IsNull(cur)) {
                has = 0;
                break;
            }
            {
                JSAtom atom = JS_NewAtom(ctx, seg);
                if (JS_HasProperty(ctx, cur, atom) <= 0) {
                    JS_FreeAtom(ctx, atom);
                    has = 0;
                    break;
                }
                {
                    JSValue next = JS_GetProperty(ctx, cur, atom);
                    JS_FreeAtom(ctx, atom);
                    JS_FreeValue(ctx, cur);
                    cur = next;
                }
            }
        }
    }
    if (has && argc >= 2)
        has = dyn_test_deep_eq(ctx, cur, argv[1], NULL, 0, NULL, 0);
    JS_FreeValue(ctx, cur);
    {
        char buf[256];
        snprintf(buf, sizeof(buf), "toHaveProperty(%s) failed", path);
        JS_FreeCString(ctx, path);
        return expect_verdict(ctx, e, has, buf);
    }
}

static JSValue exp_to_match_object(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_expect_t* e = expect_of(ctx, this_val);
    int ok;
    if (!e)
        return JS_EXCEPTION;
    if (argc < 1 || !JS_IsObject(argv[0]))
        return JS_ThrowTypeError(ctx, "toMatchObject: expected subset object");
    ok = object_contains(ctx, e->actual, argv[0]);
    return expect_verdict(ctx, e, ok, "toMatchObject: subset mismatch");
}

static JSValue exp_to_have_keys(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_expect_t* e = expect_of(ctx, this_val);
    int64_t n = 0, i;
    int ok = 1;
    if (!e)
        return JS_EXCEPTION;
    if (argc < 1 || !JS_IsArray(ctx, argv[0]) || dyn_test_array_len(ctx, argv[0], &n) < 0)
        return JS_ThrowTypeError(ctx, "toHaveKeys: expected array of key names");
    if (!JS_IsObject(e->actual) || JS_IsNull(e->actual))
        return expect_verdict(ctx, e, 0, "toHaveKeys: value is not an object");
    for (i = 0; i < n; i++) {
        JSValue* fe = NULL;
        uint32_t fc = 0;
        JSValue kv = (JS_GetFastArray(ctx, argv[0], &fe, &fc) && (uint64_t)i < (uint64_t)fc)
            ? JS_DupValue(ctx, fe[i])
            : JS_GetPropertyUint32(ctx, argv[0], (uint32_t)i);
        const char* ks = JS_ToCString(ctx, kv);
        JS_FreeValue(ctx, kv);
        if (!ks) {
            if (dyn_test_clear_exc(ctx) < 0)
                return JS_EXCEPTION;
            ok = 0;
            break;
        }
        {
            JSAtom a = JS_NewAtom(ctx, ks);
            int h = JS_HasProperty(ctx, e->actual, a);
            JS_FreeAtom(ctx, a);
            JS_FreeCString(ctx, ks);
            if (h < 0)
                return JS_EXCEPTION;
            if (h == 0) {
                ok = 0;
                break;
            }
        }
    }
    return expect_verdict(ctx, e, ok, "toHaveKeys: missing expected key");
}

static JSValue exp_to_be_sorted(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_expect_t* e = expect_of(ctx, this_val);
    JSValueConst cmp = (argc >= 1 && JS_IsFunction(ctx, argv[0])) ? argv[0] : JS_UNDEFINED;
    int64_t len = 0, i;
    int ok = 1;
    if (!e)
        return JS_EXCEPTION;
    if (dyn_test_array_len(ctx, e->actual, &len) < 0) {
        (void)dyn_test_clear_exc(ctx);
        return expect_verdict(ctx, e, 0, "toBeSorted: value has no length");
    }
    for (i = 1; i < len; i++) {
        JSValue* fe = NULL;
        uint32_t fc = 0;
        JSValue prev, cur;
        if (JS_GetFastArray(ctx, e->actual, &fe, &fc) && (uint64_t)i < (uint64_t)fc) {
            prev = JS_DupValue(ctx, fe[i - 1]);
            cur = JS_DupValue(ctx, fe[i]);
        } else {
            prev = JS_GetPropertyUint32(ctx, e->actual, (uint32_t)(i - 1));
            cur = JS_GetPropertyUint32(ctx, e->actual, (uint32_t)i);
        }
        if (!JS_IsUndefined(cmp)) {
            JSValueConst cargs[2] = { prev, cur };
            JSValue r = JS_Call(ctx, cmp, JS_UNDEFINED, 2, cargs);
            double d = 0.0;
            if (JS_IsException(r) || JS_ToFloat64(ctx, &d, r) < 0 || d > 0.0)
                ok = 0;
            if (JS_IsException(r) && dyn_test_clear_exc(ctx) < 0) {
                JS_FreeValue(ctx, prev);
                JS_FreeValue(ctx, cur);
                return JS_EXCEPTION;
            }
            JS_FreeValue(ctx, r);
        } else {
            double a = 0.0, b = 0.0;
            if (JS_ToFloat64(ctx, &a, prev) < 0 || JS_ToFloat64(ctx, &b, cur) < 0) {
                if (JS_HasException(ctx) && dyn_test_clear_exc(ctx) < 0) {
                    JS_FreeValue(ctx, prev);
                    JS_FreeValue(ctx, cur);
                    return JS_EXCEPTION;
                }
                ok = 0;
            } else if (!(a <= b)) {
                ok = 0;
            }
        }
        JS_FreeValue(ctx, prev);
        JS_FreeValue(ctx, cur);
        if (!ok)
            break;
    }
    return expect_verdict(ctx, e, ok, "toBeSorted: sequence is not sorted");
}

static JSValue exp_to_have_unique(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_expect_t* e = expect_of(ctx, this_val);
    int64_t len = 0, i, j;
    int ok = 1;
    (void)argc;
    (void)argv;
    if (!e)
        return JS_EXCEPTION;
    if (dyn_test_array_len(ctx, e->actual, &len) < 0) {
        (void)dyn_test_clear_exc(ctx);
        return expect_verdict(ctx, e, 0, "toHaveUniqueElements: value has no length");
    }
    {
        JSValue* fe = NULL;
        uint32_t fc = 0;
        int fast = JS_GetFastArray(ctx, e->actual, &fe, &fc) && (int64_t)fc == len;
        for (i = 0; i < len && ok; i++) {
            JSValue a = fast ? fe[i] : JS_GetPropertyUint32(ctx, e->actual, (uint32_t)i);
            for (j = i + 1; j < len; j++) {
                JSValue b = fast ? fe[j] : JS_GetPropertyUint32(ctx, e->actual, (uint32_t)j);
                if (dyn_test_is_strict_same(ctx, a, b)) {
                    ok = 0;
                    if (!fast)
                        JS_FreeValue(ctx, b);
                    break;
                }
                if (!fast)
                    JS_FreeValue(ctx, b);
            }
            if (!fast)
                JS_FreeValue(ctx, a);
        }
    }
    return expect_verdict(ctx, e, ok, "toHaveUniqueElements: duplicate element found");
}

static JSValue exp_to_satisfy(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_expect_t* e = expect_of(ctx, this_val);
    JSValue r;
    int ok;
    const char* lbl = NULL;
    JSValue out;
    if (!e)
        return JS_EXCEPTION;
    if (argc < 1 || !JS_IsFunction(ctx, argv[0]))
        return JS_ThrowTypeError(ctx, "toSatisfy: expected predicate function");
    r = JS_Call(ctx, argv[0], JS_UNDEFINED, 1, (JSValueConst*)&e->actual);
    if (JS_IsException(r)) {
        if (dyn_test_clear_exc(ctx) < 0)
            return JS_EXCEPTION;
        ok = 0;
    } else {
        ok = JS_ToBool(ctx, r) > 0;
        JS_FreeValue(ctx, r);
    }
    if (argc >= 2 && JS_IsString(argv[1]))
        lbl = JS_ToCString(ctx, argv[1]);
    out = expect_verdict(ctx, e, ok, lbl ? lbl : "toSatisfy predicate returned falsy");
    if (lbl)
        JS_FreeCString(ctx, lbl);
    return out;
}

static JSValue exp_to_throw(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_expect_t* e = expect_of(ctx, this_val);
    JSValueConst want = argc >= 1 ? argv[0] : JS_UNDEFINED;
    JSValue r;
    if (!e)
        return JS_EXCEPTION;
    if (!JS_IsFunction(ctx, e->actual))
        return JS_ThrowTypeError(ctx, "toThrow: actual value must be a function");
    r = JS_Call(ctx, e->actual, JS_UNDEFINED, 0, NULL);
    if (!JS_IsException(r)) {
        JS_FreeValue(ctx, r);
        return expect_verdict(ctx, e, 0, "toThrow: function did not throw");
    }
    {
        if (JS_HasUncatchableException(ctx))
            return JS_EXCEPTION;
        JSValue exc = JS_GetException(ctx);
        int ok = dyn_test_err_matches(ctx, exc, want);
        JS_FreeValue(ctx, exc);
        return expect_verdict(ctx, e, ok, "toThrow: thrown error did not match");
    }
}

static JSValue exp_to_resolve(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_expect_t* e = expect_of(ctx, this_val);
    JSValue awaited;
    if (!e)
        return JS_EXCEPTION;
    awaited = js_std_await(ctx, JS_DupValue(ctx, e->actual));
    if (JS_IsException(awaited)) {
        if (dyn_test_clear_exc(ctx) < 0)
            return JS_EXCEPTION;
        return expect_verdict(ctx, e, 0, "toResolve: promise rejected");
    }
    if (argc >= 1) {
        int eq = dyn_test_deep_eq(ctx, awaited, argv[0], NULL, 0, NULL, 0);
        JS_FreeValue(ctx, awaited);
        return expect_verdict(ctx, e, eq, "toResolve: resolved value did not match");
    }
    JS_FreeValue(ctx, awaited);
    return expect_verdict(ctx, e, 1, "");
}

static JSValue noop_catch_cb(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)ctx;
    (void)this_val;
    (void)argc;
    (void)argv;
    return JS_UNDEFINED;
}

static JSValue exp_to_reject(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_expect_t* e = expect_of(ctx, this_val);
    JSValueConst want = argc >= 1 ? argv[0] : JS_UNDEFINED;
    JSValue awaited;
    if (!e)
        return JS_EXCEPTION;
    {
        JSValue cfn = JS_GetPropertyStr(ctx, e->actual, "catch");
        if (JS_IsFunction(ctx, cfn)) {
            JSValue cb = JS_NewCFunction(ctx, noop_catch_cb, "", 1);
            JSValue h = JS_Call(ctx, cfn, e->actual, 1, (JSValueConst*)&cb);
            JS_FreeValue(ctx, h);
            JS_FreeValue(ctx, cb);
        }
        JS_FreeValue(ctx, cfn);
    }
    awaited = js_std_await(ctx, JS_DupValue(ctx, e->actual));
    if (!JS_IsException(awaited)) {
        JS_FreeValue(ctx, awaited);
        return expect_verdict(ctx, e, 0, "toReject: promise fulfilled instead of rejecting");
    }
    if (JS_HasUncatchableException(ctx))
        return JS_EXCEPTION;
    {
        JSValue exc = JS_GetException(ctx);
        int ok = dyn_test_err_matches(ctx, exc, want);
        JS_FreeValue(ctx, exc);
        return expect_verdict(ctx, e, ok, "toReject: rejection error did not match");
    }
}

static JSValue exp_spy_check(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    dyn_expect_t* e = expect_of(ctx, this_val);
    JSValue calls = JS_UNDEFINED;
    int64_t n = 0;
    int ok = 0;
    char buf[256] = "spy check failed";
    if (!e)
        return JS_EXCEPTION;
    if (!dyn_test_spy_info(ctx, e->actual, &calls) || dyn_test_array_len(ctx, calls, &n) < 0) {
        JS_FreeValue(ctx, calls);
        return JS_ThrowTypeError(ctx, "spy matcher requires a spy created with spy() or spyOn()");
    }
    if (magic == 0) {
        ok = n > 0;
        snprintf(buf, sizeof(buf), "toHaveBeenCalled: spy was called %lld time(s)", (long long)n);
    } else if (magic == 1) {
        int64_t want = 0;
        if (argc >= 1 && JS_ToInt64(ctx, &want, argv[0]) < 0) {
            JS_FreeValue(ctx, calls);
            return JS_EXCEPTION;
        }
        ok = n == want;
        snprintf(buf, sizeof(buf), "toHaveBeenCalledTimes: got %lld, expected %lld", (long long)n, (long long)want);
    } else {
        JSValue want_arr = JS_NewArray(ctx);
        int start = (magic == 4) ? 1 : 0;
        int k;
        for (k = start; k < argc; k++)
            JS_SetPropertyUint32(ctx, want_arr, (uint32_t)(k - start), JS_DupValue(ctx, argv[k]));
        if (magic == 2) {
            int64_t i;
            for (i = 0; i < n; i++) {
                JSValue* fe = NULL;
                uint32_t fc = 0;
                JSValue rec = (JS_GetFastArray(ctx, calls, &fe, &fc) && (uint64_t)i < (uint64_t)fc)
                    ? JS_DupValue(ctx, fe[i])
                    : JS_GetPropertyUint32(ctx, calls, (uint32_t)i);
                JSValue ra = JS_GetPropertyStr(ctx, rec, "args");
                if (dyn_test_deep_eq(ctx, ra, want_arr, NULL, 0, NULL, 0))
                    ok = 1;
                JS_FreeValue(ctx, ra);
                JS_FreeValue(ctx, rec);
                if (ok)
                    break;
            }
            snprintf(buf, sizeof(buf), "toHaveBeenCalledWith: no matching call among %lld call(s)", (long long)n);
        } else if (magic == 3 && n > 0) {
            JSValue rec = JS_GetPropertyUint32(ctx, calls, (uint32_t)(n - 1));
            JSValue ra = JS_GetPropertyStr(ctx, rec, "args");
            ok = dyn_test_deep_eq(ctx, ra, want_arr, NULL, 0, NULL, 0);
            JS_FreeValue(ctx, ra);
            JS_FreeValue(ctx, rec);
            snprintf(buf, sizeof(buf), "toHaveBeenLastCalledWith: last call args did not match");
        } else if (magic == 4 && argc >= 1) {
            int64_t nth = 0;
            if (JS_ToInt64(ctx, &nth, argv[0]) < 0) {
                JS_FreeValue(ctx, want_arr);
                JS_FreeValue(ctx, calls);
                return JS_EXCEPTION;
            }
            if (nth >= 1 && nth <= n) {
                JSValue rec = JS_GetPropertyUint32(ctx, calls, (uint32_t)(nth - 1));
                JSValue ra = JS_GetPropertyStr(ctx, rec, "args");
                ok = dyn_test_deep_eq(ctx, ra, want_arr, NULL, 0, NULL, 0);
                JS_FreeValue(ctx, ra);
                JS_FreeValue(ctx, rec);
            }
            snprintf(buf, sizeof(buf), "toHaveBeenNthCalledWith(%lld): args did not match", (long long)nth);
        }
        JS_FreeValue(ctx, want_arr);
    }
    JS_FreeValue(ctx, calls);
    return expect_verdict(ctx, e, ok, buf);
}

static int extract_u8_span(JSContext* ctx, JSValueConst v, const uint8_t** out_p, size_t* out_len, JSValue* out_ab)
{
    size_t off = 0, len = 0, bpe = 0, asz = 0;
    JSValue ab = JS_GetArrayBufferView(ctx, v, &off, &len, &bpe);
    if (!JS_IsException(ab)) {
        uint8_t* base = JS_GetArrayBuffer(ctx, &asz, ab);
        if (base && off <= asz && len <= asz - off) {
            *out_p = base + off;
            *out_len = len;
            *out_ab = ab;
            return 0;
        }
        JS_FreeValue(ctx, ab);
        return -1;
    }
    (void)dyn_test_clear_exc(ctx);
    {
        uint8_t* base = JS_GetArrayBuffer(ctx, &asz, v);
        if (base) {
            *out_p = base;
            *out_len = asz;
            *out_ab = JS_UNDEFINED;
            return 0;
        }
        (void)dyn_test_clear_exc(ctx);
    }
    return -1;
}

static JSValue exp_to_complete_within(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_expect_t* e = expect_of(ctx, this_val);
    double max_ms = 0.0, t0, dt;
    JSValue r;
    char buf[192];
    if (!e)
        return JS_EXCEPTION;
    if (argc < 1 || !JS_IsFunction(ctx, e->actual))
        return JS_ThrowTypeError(ctx, "toCompleteWithin: actual must be a function and maxMs required");
    if (JS_ToFloat64(ctx, &max_ms, argv[0]) < 0 || !isfinite(max_ms) || max_ms < 0.0)
        return JS_ThrowRangeError(ctx, "toCompleteWithin: maxMs must be finite >= 0");
    t0 = dyn_test_now_ms();
    r = JS_Call(ctx, e->actual, JS_UNDEFINED, 0, NULL);
    dt = dyn_test_now_ms() - t0;
    if (JS_IsException(r))
        return JS_EXCEPTION;
    JS_FreeValue(ctx, r);
    snprintf(buf, sizeof(buf), "toCompleteWithin: took %.2f ms (budget %.2f ms)", dt, max_ms);
    return expect_verdict(ctx, e, dt <= max_ms, buf);
}

static JSValue exp_to_allocate_less_than(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_expect_t* e = expect_of(ctx, this_val);
    double max_b = 0.0;
    uint64_t r0, r1, delta;
    JSValue r;
    char buf[192];
    if (!e)
        return JS_EXCEPTION;
    if (argc < 1 || !JS_IsFunction(ctx, e->actual))
        return JS_ThrowTypeError(ctx, "toAllocateLessThan: actual must be a function and maxBytes required");
    if (JS_ToFloat64(ctx, &max_b, argv[0]) < 0 || !isfinite(max_b) || max_b < 0.0)
        return JS_ThrowRangeError(ctx, "toAllocateLessThan: maxBytes must be finite >= 0");
    JS_RunGC(JS_GetRuntime(ctx));
    r0 = dyn_test_rss_bytes();
    r = JS_Call(ctx, e->actual, JS_UNDEFINED, 0, NULL);
    if (JS_IsException(r))
        return JS_EXCEPTION;
    JS_FreeValue(ctx, r);
    JS_RunGC(JS_GetRuntime(ctx));
    r1 = dyn_test_rss_bytes();
    delta = (r1 > r0) ? (r1 - r0) : 0ULL;
    snprintf(buf, sizeof(buf), "toAllocateLessThan: RSS grew by %llu bytes (budget %.0f bytes)",
        (unsigned long long)delta, max_b);
    return expect_verdict(ctx, e, (double)delta <= max_b, buf);
}

static JSValue exp_byte_check(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    dyn_expect_t* e = expect_of(ctx, this_val);
    const uint8_t *p = NULL, *q = NULL;
    size_t plen = 0, qlen = 0;
    JSValue ab1 = JS_UNDEFINED, ab2 = JS_UNDEFINED;
    char buf[256] = "byte assertion failed";
    int ok = 0;
    if (!e)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "byte matcher requires 1 argument");
    if (extract_u8_span(ctx, e->actual, &p, &plen, &ab1) < 0)
        return expect_verdict(ctx, e, 0, "actual is not a TypedArray or ArrayBuffer");
    if (magic == 0) {
        int64_t want = 0;
        if (JS_ToInt64(ctx, &want, argv[0]) < 0) {
            JS_FreeValue(ctx, ab1);
            return JS_EXCEPTION;
        }
        ok = (want >= 0 && (size_t)want == plen);
        snprintf(buf, sizeof(buf), "toHaveByteLength: got %zu, expected %lld", plen, (long long)want);
    } else if (magic == 1 || magic == 2) {
        if (extract_u8_span(ctx, argv[0], &q, &qlen, &ab2) == 0 && plen >= qlen) {
            ok = (magic == 1)
                ? (qlen == 0 || memcmp(p, q, qlen) == 0)
                : (qlen == 0 || memcmp(p + plen - qlen, q, qlen) == 0);
        }
        snprintf(buf, sizeof(buf), magic == 1 ? "toStartWithBytes mismatch" : "toEndWithBytes mismatch");
    } else if (magic == 3) {
        size_t hlen = 0, i;
        const char* hs = JS_ToCStringLen(ctx, &hlen, argv[0]);
        if (!hs) {
            JS_FreeValue(ctx, ab1);
            return JS_EXCEPTION;
        }
        if (hlen == plen * 2u) {
            ok = 1;
            for (i = 0; i < plen; i++) {
                unsigned int hi = (unsigned int)hs[i * 2u], lo = (unsigned int)hs[i * 2u + 1u];
                unsigned int hv = (hi >= '0' && hi <= '9') ? (hi - '0') : ((hi >= 'a' && hi <= 'f') ? (hi - 'a' + 10u) : ((hi >= 'A' && hi <= 'F') ? (hi - 'A' + 10u) : 255u));
                unsigned int lv = (lo >= '0' && lo <= '9') ? (lo - '0') : ((lo >= 'a' && lo <= 'f') ? (lo - 'a' + 10u) : ((lo >= 'A' && lo <= 'F') ? (lo - 'A' + 10u) : 255u));
                if (hv > 15u || lv > 15u || ((hv << 4) | lv) != p[i]) {
                    ok = 0;
                    snprintf(buf, sizeof(buf), "toEqualHex mismatch at byte %zu: got 0x%02x, expected %c%c",
                        i, p[i], hs[i * 2u], hs[i * 2u + 1u]);
                    break;
                }
            }
        } else {
            snprintf(buf, sizeof(buf), "toEqualHex: byte length %zu does not match hex length %zu", plen, hlen);
        }
        JS_FreeCString(ctx, hs);
    }
    JS_FreeValue(ctx, ab1);
    JS_FreeValue(ctx, ab2);
    return expect_verdict(ctx, e, ok, buf);
}

static JSValue exp_to_be_monotonic(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_expect_t* e = expect_of(ctx, this_val);
    double* xs = NULL;
    size_t n = 0, i;
    int mode = 0;
    int ok = 1;
    char buf[192] = "toBeMonotonic";
    if (!e)
        return JS_EXCEPTION;
    if (argc >= 1 && JS_IsString(argv[0])) {
        const char* d = JS_ToCString(ctx, argv[0]);
        if (d) {
            if (strcmp(d, "desc") == 0)
                mode = 1;
            else if (strcmp(d, "strict-asc") == 0)
                mode = 2;
            else if (strcmp(d, "strict-desc") == 0)
                mode = 3;
            JS_FreeCString(ctx, d);
        }
    }
    if (read_num_seq(ctx, e->actual, &xs, &n) < 0)
        return expect_verdict(ctx, e, 0, "toBeMonotonic: non-numeric sequence");
    for (i = 1; i < n; i++) {
        int step = (mode == 0) ? (xs[i - 1] <= xs[i])
                 : (mode == 1) ? (xs[i - 1] >= xs[i])
                 : (mode == 2) ? (xs[i - 1] < xs[i])
                               : (xs[i - 1] > xs[i]);
        if (!step) {
            ok = 0;
            snprintf(buf, sizeof(buf), "toBeMonotonic failed at index %zu (%.12g vs %.12g)", i, xs[i - 1], xs[i]);
            break;
        }
    }
    free(xs);
    return expect_verdict(ctx, e, ok, buf);
}

static JSValue exp_to_have_mean_close_to(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_expect_t* e = expect_of(ctx, this_val);
    double want = 0.0, tol = 1e-6, sum = 0.0, mean;
    double* xs = NULL;
    size_t n = 0, i;
    char buf[256];
    if (!e)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "toHaveMeanCloseTo: expected target mean");
    if (JS_ToFloat64(ctx, &want, argv[0]) < 0)
        return JS_EXCEPTION;
    if (argc >= 2 && !JS_IsUndefined(argv[1]) && JS_ToFloat64(ctx, &tol, argv[1]) < 0)
        return JS_EXCEPTION;
    if (read_num_seq(ctx, e->actual, &xs, &n) < 0 || n == 0) {
        free(xs);
        return expect_verdict(ctx, e, 0, "toHaveMeanCloseTo: empty or non-numeric sequence");
    }
    for (i = 0; i < n; i++)
        sum += xs[i];
    free(xs);
    mean = sum / (double)n;
    snprintf(buf, sizeof(buf), "toHaveMeanCloseTo: got %.12g, expected %.12g (tol %.3g)", mean, want, tol);
    return expect_verdict(ctx, e, isfinite(mean) && fabs(mean - want) <= tol, buf);
}

static JSValue exp_to_be_valid_json(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_expect_t* e = expect_of(ctx, this_val);
    size_t len = 0;
    const char* s;
    JSValue parsed;
    int ok = 0;
    (void)argc;
    (void)argv;
    if (!e)
        return JS_EXCEPTION;
    if (!JS_IsString(e->actual))
        return expect_verdict(ctx, e, 0, "toBeValidJSON: value is not a string");
    s = JS_ToCStringLen(ctx, &len, e->actual);
    if (!s)
        return JS_EXCEPTION;
    parsed = JS_ParseJSON(ctx, s, len, "<json>");
    JS_FreeCString(ctx, s);
    if (JS_IsException(parsed)) {
        if (dyn_test_clear_exc(ctx) < 0)
            return JS_EXCEPTION;
        ok = 0;
    } else {
        ok = 1;
        JS_FreeValue(ctx, parsed);
    }
    return expect_verdict(ctx, e, ok, "toBeValidJSON: invalid JSON string");
}

static const JSCFunctionListEntry expect_proto[] = {
    JS_CGETSET_DEF("not", exp_not_get, NULL),
    JS_CFUNC_DEF("toBe", 1, exp_to_be),
    JS_CFUNC_DEF("toEqual", 1, exp_to_equal),
    JS_CFUNC_DEF("toStrictEqual", 1, exp_to_equal),
    JS_CFUNC_DEF("toBeCloseTo", 2, exp_to_be_close_to),
    JS_CFUNC_DEF("toBeAllClose", 3, exp_to_be_all_close),
    JS_CFUNC_DEF("toCompleteWithin", 1, exp_to_complete_within),
    JS_CFUNC_DEF("toAllocateLessThan", 1, exp_to_allocate_less_than),
    JS_CFUNC_MAGIC_DEF("toHaveByteLength", 1, exp_byte_check, 0),
    JS_CFUNC_MAGIC_DEF("toStartWithBytes", 1, exp_byte_check, 1),
    JS_CFUNC_MAGIC_DEF("toEndWithBytes", 1, exp_byte_check, 2),
    JS_CFUNC_MAGIC_DEF("toEqualHex", 1, exp_byte_check, 3),
    JS_CFUNC_DEF("toBeMonotonic", 1, exp_to_be_monotonic),
    JS_CFUNC_DEF("toHaveMeanCloseTo", 2, exp_to_have_mean_close_to),
    JS_CFUNC_DEF("toBeValidJSON", 0, exp_to_be_valid_json),
    JS_CFUNC_MAGIC_DEF("toBeNaN", 0, exp_simple_pred, 0),
    JS_CFUNC_MAGIC_DEF("toBeFinite", 0, exp_simple_pred, 1),
    JS_CFUNC_MAGIC_DEF("toBeNull", 0, exp_simple_pred, 2),
    JS_CFUNC_MAGIC_DEF("toBeUndefined", 0, exp_simple_pred, 3),
    JS_CFUNC_MAGIC_DEF("toBeDefined", 0, exp_simple_pred, 4),
    JS_CFUNC_MAGIC_DEF("toBeTruthy", 0, exp_simple_pred, 5),
    JS_CFUNC_MAGIC_DEF("toBeFalsy", 0, exp_simple_pred, 6),
    JS_CFUNC_MAGIC_DEF("toBeGreaterThan", 1, exp_num_cmp, 0),
    JS_CFUNC_MAGIC_DEF("toBeGreaterThanOrEqual", 1, exp_num_cmp, 1),
    JS_CFUNC_MAGIC_DEF("toBeLessThan", 1, exp_num_cmp, 2),
    JS_CFUNC_MAGIC_DEF("toBeLessThanOrEqual", 1, exp_num_cmp, 3),
    JS_CFUNC_DEF("toBeBetween", 2, exp_to_be_between),
    JS_CFUNC_DEF("toBeInstanceOf", 1, exp_to_be_instance_of),
    JS_CFUNC_DEF("toBeTypeOf", 1, exp_to_be_type_of),
    JS_CFUNC_MAGIC_DEF("toContain", 1, exp_to_contain, 0),
    JS_CFUNC_MAGIC_DEF("toContainEqual", 1, exp_to_contain, 1),
    JS_CFUNC_DEF("toHaveLength", 1, exp_to_have_length),
    JS_CFUNC_MAGIC_DEF("toMatch", 1, exp_str_check, 0),
    JS_CFUNC_MAGIC_DEF("toStartWith", 1, exp_str_check, 1),
    JS_CFUNC_MAGIC_DEF("toEndWith", 1, exp_str_check, 2),
    JS_CFUNC_DEF("toHaveProperty", 2, exp_to_have_property),
    JS_CFUNC_DEF("toMatchObject", 1, exp_to_match_object),
    JS_CFUNC_DEF("toHaveKeys", 1, exp_to_have_keys),
    JS_CFUNC_DEF("toBeSorted", 1, exp_to_be_sorted),
    JS_CFUNC_DEF("toHaveUniqueElements", 0, exp_to_have_unique),
    JS_CFUNC_DEF("toSatisfy", 2, exp_to_satisfy),
    JS_CFUNC_DEF("toThrow", 1, exp_to_throw),
    JS_CFUNC_DEF("toResolve", 1, exp_to_resolve),
    JS_CFUNC_DEF("toReject", 1, exp_to_reject),
    JS_CFUNC_MAGIC_DEF("toHaveBeenCalled", 0, exp_spy_check, 0),
    JS_CFUNC_MAGIC_DEF("toHaveBeenCalledTimes", 1, exp_spy_check, 1),
    JS_CFUNC_MAGIC_DEF("toHaveBeenCalledWith", 0, exp_spy_check, 2),
    JS_CFUNC_MAGIC_DEF("toHaveBeenLastCalledWith", 0, exp_spy_check, 3),
    JS_CFUNC_MAGIC_DEF("toHaveBeenNthCalledWith", 1, exp_spy_check, 4),
};

static JSValue js_expect_fn(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    JSValueConst actual = argc >= 1 ? argv[0] : JS_UNDEFINED;
    (void)this_val;
    return dyn_test_expect_new(ctx, actual, JS_UNDEFINED, 0);
}

int dyn_test_init_expect(JSContext* ctx, JSValue* out_expect_fn, JSValue* out_match_ns)
{
    JSRuntime* rt = JS_GetRuntime(ctx);
    JSValue mp, ep, mns, efn;
    if (!dyn_test_matcher_class_id) {
        if (!JS_NewClassID(&dyn_test_matcher_class_id))
            return -1;
    }
    if (!JS_IsRegisteredClass(rt, dyn_test_matcher_class_id)) {
        if (JS_NewClass(rt, dyn_test_matcher_class_id, &matcher_class) < 0)
            return -1;
    }
    if (!dyn_test_expect_class_id) {
        if (!JS_NewClassID(&dyn_test_expect_class_id))
            return -1;
    }
    if (!JS_IsRegisteredClass(rt, dyn_test_expect_class_id)) {
        if (JS_NewClass(rt, dyn_test_expect_class_id, &expect_class) < 0)
            return -1;
    }
    mp = JS_NewObject(ctx);
    if (JS_IsException(mp))
        return -1;
    JS_SetClassProto(ctx, dyn_test_matcher_class_id, mp);

    ep = JS_NewObject(ctx);
    if (JS_IsException(ep) || JS_SetPropertyFunctionList(ctx, ep, expect_proto, countof(expect_proto)) < 0) {
        JS_FreeValue(ctx, ep);
        return -1;
    }
    JS_SetClassProto(ctx, dyn_test_expect_class_id, ep);

    mns = JS_NewObject(ctx);
    if (JS_IsException(mns) || JS_SetPropertyFunctionList(ctx, mns, match_ns_funcs, countof(match_ns_funcs)) < 0) {
        JS_FreeValue(ctx, mns);
        return -1;
    }
    efn = JS_NewCFunction(ctx, js_expect_fn, "expect", 1);
    if (JS_IsException(efn)) {
        JS_FreeValue(ctx, mns);
        return -1;
    }
    *out_expect_fn = efn;
    *out_match_ns = mns;
    return 0;
}

#endif
