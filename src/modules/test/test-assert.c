#include "test-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_TEST)

#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <math.h>

JSClassID dyn_test_assert_class_id;

int dyn_test_is_strict_same(JSContext* ctx, JSValueConst a, JSValueConst b)
{
    int ta = JS_VALUE_GET_TAG(a), tb = JS_VALUE_GET_TAG(b);
    if (ta == JS_TAG_FLOAT64 || tb == JS_TAG_FLOAT64) {
        double da = 0.0, db = 0.0;
        if ((ta != JS_TAG_INT && ta != JS_TAG_FLOAT64) || (tb != JS_TAG_INT && tb != JS_TAG_FLOAT64))
            return 0;
        if (JS_ToFloat64(ctx, &da, a) < 0 || JS_ToFloat64(ctx, &db, b) < 0) {
            (void)dyn_test_clear_exc(ctx);
            return 0;
        }
        if (isnan(da) && isnan(db))
            return 1;
        if (da == 0.0 && db == 0.0)
            return signbit(da) == signbit(db);
        return da == db;
    }
    return JS_StrictEq(ctx, a, b) == 1;
}

int dyn_test_mem_contains(const char* hay, size_t hlen, const char* ned, size_t nlen)
{
    size_t i;
    if (nlen == 0)
        return 1;
    if (!hay || !ned || nlen > hlen)
        return 0;
    for (i = 0; i + nlen <= hlen; i++) {
        if (hay[i] == ned[0] && memcmp(hay + i, ned, nlen) == 0)
            return 1;
    }
    return 0;
}

JSValue dyn_test_show_val(JSContext* ctx, JSValueConst v)
{
    if (JS_IsUndefined(v))
        return JS_NewString(ctx, "undefined");
    if (JS_IsNull(v))
        return JS_NewString(ctx, "null");
    if (JS_IsBool(v))
        return JS_NewString(ctx, JS_ToBool(ctx, v) ? "true" : "false");
    if (JS_IsSymbol(v))
        return JS_NewString(ctx, "[Symbol]");
    if (JS_IsNumber(v)) {
        double d = 0.0;
        if (JS_ToFloat64(ctx, &d, v) == 0 && d == 0.0 && signbit(d))
            return JS_NewString(ctx, "-0");
        return JS_ToString(ctx, v);
    }
    if (JS_IsString(v)) {
        JSValue j = JS_JSONStringify(ctx, v, JS_UNDEFINED, JS_UNDEFINED);
        if (!JS_IsException(j) && JS_IsString(j)) {
            size_t len = 0;
            const char* s = JS_ToCStringLen(ctx, &len, j);
            if (s && len > 160) {
                char buf[168];
                memcpy(buf, s, 160);
                memcpy(buf + 160, "...", 4);
                JS_FreeCString(ctx, s);
                JS_FreeValue(ctx, j);
                return JS_NewStringLen(ctx, buf, 163);
            }
            if (s)
                JS_FreeCString(ctx, s);
            return j;
        }
        if (JS_IsException(j))
            (void)dyn_test_clear_exc(ctx);
        return JS_DupValue(ctx, v);
    }
    if (JS_IsFunction(ctx, v))
        return JS_NewString(ctx, "[Function]");
    if (JS_IsObject(v)) {
        JSValue j = JS_JSONStringify(ctx, v, JS_UNDEFINED, JS_UNDEFINED);
        if (!JS_IsException(j) && JS_IsString(j)) {
            size_t len = 0;
            const char* s = JS_ToCStringLen(ctx, &len, j);
            if (s && len > 160) {
                char buf[168];
                memcpy(buf, s, 160);
                memcpy(buf + 160, "...", 4);
                JS_FreeCString(ctx, s);
                JS_FreeValue(ctx, j);
                return JS_NewStringLen(ctx, buf, 163);
            }
            if (s)
                JS_FreeCString(ctx, s);
            return j;
        }
        if (JS_IsException(j))
            (void)dyn_test_clear_exc(ctx);
    }
    {
        JSValue s = JS_ToString(ctx, v);
        if (JS_IsException(s)) {
            (void)dyn_test_clear_exc(ctx);
            return JS_NewString(ctx, "[Object]");
        }
        return s;
    }
}

typedef struct {
    void* a;
    void* b;
} eq_pair_t;

typedef struct {
    eq_pair_t stack[32];
    eq_pair_t* heap;
    size_t len;
    size_t cap;
} eq_seen_t;

static int eq_seen_has_or_add(eq_seen_t* s, void* a, void* b)
{
    eq_pair_t* arr = s->heap ? s->heap : s->stack;
    size_t i;
    for (i = 0; i < s->len; i++) {
        if (arr[i].a == a && arr[i].b == b)
            return 1;
    }
    if (s->len == s->cap) {
        size_t nc = s->cap * 2u;
        eq_pair_t* nh = (eq_pair_t*)malloc(nc * sizeof(*nh));
        if (!nh)
            return -1;
        memcpy(nh, arr, s->len * sizeof(*nh));
        free(s->heap);
        s->heap = nh;
        s->cap = nc;
        arr = nh;
    }
    arr[s->len].a = a;
    arr[s->len].b = b;
    s->len++;
    return 0;
}

static void record_diff(JSContext* ctx, JSValueConst a, JSValueConst b,
    const char* cur_path, char* path, size_t path_cap, char* diff, size_t diff_cap)
{
    if (path && path_cap > 0)
        snprintf(path, path_cap, "%s", cur_path);
    if (diff && diff_cap > 0) {
        JSValue sa = dyn_test_show_val(ctx, a);
        JSValue sb = dyn_test_show_val(ctx, b);
        const char* ca = JS_IsException(sa) ? "<err>" : JS_ToCString(ctx, sa);
        const char* cb = JS_IsException(sb) ? "<err>" : JS_ToCString(ctx, sb);
        snprintf(diff, diff_cap, "got %s, expected %s", ca ? ca : "?", cb ? cb : "?");
        if (ca && !JS_IsException(sa))
            JS_FreeCString(ctx, ca);
        if (cb && !JS_IsException(sb))
            JS_FreeCString(ctx, cb);
        JS_FreeValue(ctx, sa);
        JS_FreeValue(ctx, sb);
    }
}

static int deep_eq_rec(JSContext* ctx, JSValueConst a, JSValueConst b,
    eq_seen_t* seen, const char* cur_path, char* path, size_t path_cap, char* diff, size_t diff_cap, int depth)
{
    JSValue pa, pb;
    size_t off_a = 0, len_a = 0, bpe_a = 0, off_b = 0, len_b = 0, bpe_b = 0;
    JSValue aba, abb;
    int seen_rc;

    if (dyn_test_is_matcher(b)) {
        if (dyn_test_matcher_eval(ctx, b, a, diff, diff_cap))
            return 1;
        if (path && path_cap > 0)
            snprintf(path, path_cap, "%s", cur_path);
        return 0;
    }
    if (dyn_test_is_strict_same(ctx, a, b))
        return 1;
    if (!JS_IsObject(a) || !JS_IsObject(b) || JS_IsNull(a) || JS_IsNull(b)) {
        record_diff(ctx, a, b, cur_path, path, path_cap, diff, diff_cap);
        return 0;
    }
    if (depth > 64) {
        if (path && path_cap > 0)
            snprintf(path, path_cap, "%s", cur_path);
        if (diff && diff_cap > 0)
            snprintf(diff, diff_cap, "maximum nesting depth exceeded");
        return 0;
    }
    pa = JS_GetPrototype(ctx, a);
    pb = JS_GetPrototype(ctx, b);
    if (JS_IsException(pa) || JS_IsException(pb) || JS_StrictEq(ctx, pa, pb) != 1) {
        if (JS_IsException(pa))
            (void)dyn_test_clear_exc(ctx);
        if (JS_IsException(pb))
            (void)dyn_test_clear_exc(ctx);
        JS_FreeValue(ctx, pa);
        JS_FreeValue(ctx, pb);
        record_diff(ctx, a, b, cur_path, path, path_cap, diff, diff_cap);
        return 0;
    }
    JS_FreeValue(ctx, pa);
    JS_FreeValue(ctx, pb);

    seen_rc = eq_seen_has_or_add(seen, JS_VALUE_GET_PTR(a), JS_VALUE_GET_PTR(b));
    if (seen_rc == 1)
        return 1;
    if (seen_rc < 0)
        return 0;

    aba = JS_GetArrayBufferView(ctx, a, &off_a, &len_a, &bpe_a);
    if (!JS_IsException(aba)) {
        abb = JS_GetArrayBufferView(ctx, b, &off_b, &len_b, &bpe_b);
        if (JS_IsException(abb)) {
            (void)dyn_test_clear_exc(ctx);
            JS_FreeValue(ctx, aba);
            record_diff(ctx, a, b, cur_path, path, path_cap, diff, diff_cap);
            return 0;
        }
        size_t sza = 0, szb = 0;
        uint8_t* ba = JS_GetArrayBuffer(ctx, &sza, aba);
        uint8_t* bb = JS_GetArrayBuffer(ctx, &szb, abb);
        int eq = 0;
        if (ba && bb && len_a == len_b && bpe_a == bpe_b && off_a <= sza && len_a <= sza - off_a
            && off_b <= szb && len_b <= szb - off_b) {
            eq = (len_a == 0 || memcmp(ba + off_a, bb + off_b, len_a) == 0);
        }
        JS_FreeValue(ctx, aba);
        JS_FreeValue(ctx, abb);
        if (!eq)
            record_diff(ctx, a, b, cur_path, path, path_cap, diff, diff_cap);
        return eq;
    }
    (void)dyn_test_clear_exc(ctx);

    {
        size_t sza = 0, szb = 0;
        uint8_t* ba = JS_GetArrayBuffer(ctx, &sza, a);
        if (ba) {
            uint8_t* bb = JS_GetArrayBuffer(ctx, &szb, b);
            int eq = (bb && sza == szb && (sza == 0 || memcmp(ba, bb, sza) == 0));
            if (!eq)
                record_diff(ctx, a, b, cur_path, path, path_cap, diff, diff_cap);
            return eq;
        }
        (void)dyn_test_clear_exc(ctx);
    }

    if (JS_IsArray(ctx, a) || JS_IsArray(ctx, b)) {
        int64_t la = 0, lb = 0, i;
        if (!JS_IsArray(ctx, a) || !JS_IsArray(ctx, b)
            || dyn_test_array_len(ctx, a, &la) < 0 || dyn_test_array_len(ctx, b, &lb) < 0) {
            if (JS_HasException(ctx))
                (void)dyn_test_clear_exc(ctx);
            record_diff(ctx, a, b, cur_path, path, path_cap, diff, diff_cap);
            return 0;
        }
        if (la != lb) {
            if (path && path_cap > 0)
                snprintf(path, path_cap, "%s.length", cur_path);
            if (diff && diff_cap > 0)
                snprintf(diff, diff_cap, "got length %lld, expected %lld", (long long)la, (long long)lb);
            return 0;
        }
        for (i = 0; i < la; i++) {
            JSValue va = JS_GetPropertyUint32(ctx, a, (uint32_t)i);
            JSValue vb = JS_GetPropertyUint32(ctx, b, (uint32_t)i);
            char next_path[256];
            int ok;
            if (JS_IsException(va) || JS_IsException(vb)) {
                if (JS_HasException(ctx))
                    (void)dyn_test_clear_exc(ctx);
                JS_FreeValue(ctx, va);
                JS_FreeValue(ctx, vb);
                return 0;
            }
            snprintf(next_path, sizeof(next_path), "%s[%lld]", cur_path, (long long)i);
            ok = deep_eq_rec(ctx, va, vb, seen, next_path, path, path_cap, diff, diff_cap, depth + 1);
            JS_FreeValue(ctx, va);
            JS_FreeValue(ctx, vb);
            if (!ok)
                return 0;
        }
        return 1;
    }

    {
        JSValue g = JS_GetGlobalObject(ctx);
        JSValue c_date = JS_GetPropertyStr(ctx, g, "Date");
        JSValue c_re = JS_GetPropertyStr(ctx, g, "RegExp");
        JSValue c_map = JS_GetPropertyStr(ctx, g, "Map");
        JSValue c_set = JS_GetPropertyStr(ctx, g, "Set");
        int is_date = JS_IsInstanceOf(ctx, a, c_date) == 1;
        int is_re = !is_date && JS_IsInstanceOf(ctx, a, c_re) == 1;
        int is_map = !is_date && !is_re && JS_IsInstanceOf(ctx, a, c_map) == 1;
        int is_set = !is_date && !is_re && !is_map && JS_IsInstanceOf(ctx, a, c_set) == 1;
        JS_FreeValue(ctx, c_date);
        JS_FreeValue(ctx, c_re);
        JS_FreeValue(ctx, c_map);
        JS_FreeValue(ctx, c_set);
        JS_FreeValue(ctx, g);
        if (is_date) {
            JSValue fn = JS_GetPropertyStr(ctx, a, "getTime");
            JSValue ta = JS_Call(ctx, fn, a, 0, NULL);
            JSValue tb = JS_Call(ctx, fn, b, 0, NULL);
            int eq = !JS_IsException(ta) && !JS_IsException(tb) && dyn_test_is_strict_same(ctx, ta, tb);
            if (JS_HasException(ctx))
                (void)dyn_test_clear_exc(ctx);
            JS_FreeValue(ctx, fn);
            JS_FreeValue(ctx, ta);
            JS_FreeValue(ctx, tb);
            if (!eq)
                record_diff(ctx, a, b, cur_path, path, path_cap, diff, diff_cap);
            return eq;
        }
        if (is_re) {
            JSValue sa = JS_GetPropertyStr(ctx, a, "source");
            JSValue sb = JS_GetPropertyStr(ctx, b, "source");
            JSValue fa = JS_GetPropertyStr(ctx, a, "flags");
            JSValue fb = JS_GetPropertyStr(ctx, b, "flags");
            int eq = dyn_test_is_strict_same(ctx, sa, sb) && dyn_test_is_strict_same(ctx, fa, fb);
            JS_FreeValue(ctx, sa);
            JS_FreeValue(ctx, sb);
            JS_FreeValue(ctx, fa);
            JS_FreeValue(ctx, fb);
            if (!eq)
                record_diff(ctx, a, b, cur_path, path, path_cap, diff, diff_cap);
            return eq;
        }
        if (is_map || is_set) {
            JSValue sa = JS_GetPropertyStr(ctx, a, "size");
            JSValue sb = JS_GetPropertyStr(ctx, b, "size");
            int64_t na = 0, nb = 0;
            int eq = (JS_ToInt64(ctx, &na, sa) == 0 && JS_ToInt64(ctx, &nb, sb) == 0 && na == nb);
            JS_FreeValue(ctx, sa);
            JS_FreeValue(ctx, sb);
            if (!eq) {
                record_diff(ctx, a, b, cur_path, path, path_cap, diff, diff_cap);
                return 0;
            }
            if (na == 0)
                return 1;
            {
                JSValue g2 = JS_GetGlobalObject(ctx);
                JSValue arr_c = JS_GetPropertyStr(ctx, g2, "Array");
                JSValue from_fn = JS_GetPropertyStr(ctx, arr_c, "from");
                JSValue ea = JS_Call(ctx, from_fn, arr_c, 1, &a);
                JSValue eb = JS_Call(ctx, from_fn, arr_c, 1, &b);
                int64_t i, j;
                uint8_t* used = NULL;
                JS_FreeValue(ctx, from_fn);
                JS_FreeValue(ctx, arr_c);
                JS_FreeValue(ctx, g2);
                if (JS_IsException(ea) || JS_IsException(eb)) {
                    (void)dyn_test_clear_exc(ctx);
                    JS_FreeValue(ctx, ea);
                    JS_FreeValue(ctx, eb);
                    return 0;
                }
                used = (uint8_t*)calloc((size_t)na, 1u);
                if (!used) {
                    JS_FreeValue(ctx, ea);
                    JS_FreeValue(ctx, eb);
                    return 0;
                }
                eq = 1;
                for (i = 0; i < na && eq; i++) {
                    JSValue va = JS_GetPropertyUint32(ctx, ea, (uint32_t)i);
                    int matched = 0;
                    for (j = 0; j < na; j++) {
                        if (used[j])
                            continue;
                        JSValue vb = JS_GetPropertyUint32(ctx, eb, (uint32_t)j);
                        if (deep_eq_rec(ctx, va, vb, seen, cur_path, NULL, 0, NULL, 0, depth + 1)) {
                            used[j] = 1;
                            matched = 1;
                            JS_FreeValue(ctx, vb);
                            break;
                        }
                        JS_FreeValue(ctx, vb);
                    }
                    JS_FreeValue(ctx, va);
                    if (!matched) {
                        eq = 0;
                        record_diff(ctx, a, b, cur_path, path, path_cap, diff, diff_cap);
                    }
                }
                free(used);
                JS_FreeValue(ctx, ea);
                JS_FreeValue(ctx, eb);
                return eq;
            }
        }
        if (JS_IsError(ctx, a) && JS_IsError(ctx, b)) {
            JSValue na = JS_GetPropertyStr(ctx, a, "name");
            JSValue nb = JS_GetPropertyStr(ctx, b, "name");
            JSValue ma = JS_GetPropertyStr(ctx, a, "message");
            JSValue mb = JS_GetPropertyStr(ctx, b, "message");
            int eq = dyn_test_is_strict_same(ctx, na, nb) && dyn_test_is_strict_same(ctx, ma, mb);
            JS_FreeValue(ctx, na);
            JS_FreeValue(ctx, nb);
            JS_FreeValue(ctx, ma);
            JS_FreeValue(ctx, mb);
            if (!eq)
                record_diff(ctx, a, b, cur_path, path, path_cap, diff, diff_cap);
            return eq;
        }
    }

    {
        JSPropertyEnum* pa_keys = NULL;
        JSPropertyEnum* pb_keys = NULL;
        uint32_t na = 0, nb = 0, i;
        int ok = 1;
        if (JS_GetOwnPropertyNames(ctx, &pa_keys, &na, a, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) < 0) {
            (void)dyn_test_clear_exc(ctx);
            return 0;
        }
        if (JS_GetOwnPropertyNames(ctx, &pb_keys, &nb, b, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) < 0) {
            (void)dyn_test_clear_exc(ctx);
            for (i = 0; i < na; i++)
                JS_FreeAtom(ctx, pa_keys[i].atom);
            js_free(ctx, pa_keys);
            return 0;
        }
        if (na != nb) {
            record_diff(ctx, a, b, cur_path, path, path_cap, diff, diff_cap);
            ok = 0;
        }
        for (i = 0; ok && i < na; i++) {
            JSPropertyDescriptor desc;
            int has = JS_GetOwnProperty(ctx, &desc, b, pa_keys[i].atom);
            const char* kstr = JS_AtomToCString(ctx, pa_keys[i].atom);
            char next_path[256];
            if (!kstr) {
                if (!JS_HasUncatchableException(ctx))
                    JS_FreeValue(ctx, JS_GetException(ctx));
            }
            snprintf(next_path, sizeof(next_path), "%s.%s", cur_path, kstr ? kstr : "?");
            if (kstr)
                JS_FreeCString(ctx, kstr);
            if (has > 0) {
                JS_FreeValue(ctx, desc.value);
                JS_FreeValue(ctx, desc.getter);
                JS_FreeValue(ctx, desc.setter);
            }
            if (has <= 0) {
                if (has < 0)
                    (void)dyn_test_clear_exc(ctx);
                if (path && path_cap > 0)
                    snprintf(path, path_cap, "%s", next_path);
                if (diff && diff_cap > 0)
                    snprintf(diff, diff_cap, "unexpected key (missing in expected)");
                ok = 0;
                break;
            }
            {
                JSValue va = JS_GetProperty(ctx, a, pa_keys[i].atom);
                JSValue vb = JS_GetProperty(ctx, b, pa_keys[i].atom);
                if (JS_IsException(va) || JS_IsException(vb)) {
                    (void)dyn_test_clear_exc(ctx);
                    ok = 0;
                } else {
                    ok = deep_eq_rec(ctx, va, vb, seen, next_path, path, path_cap, diff, diff_cap, depth + 1);
                }
                JS_FreeValue(ctx, va);
                JS_FreeValue(ctx, vb);
            }
        }
        for (i = 0; i < na; i++)
            JS_FreeAtom(ctx, pa_keys[i].atom);
        for (i = 0; i < nb; i++)
            JS_FreeAtom(ctx, pb_keys[i].atom);
        js_free(ctx, pa_keys);
        js_free(ctx, pb_keys);
        return ok;
    }
}

int dyn_test_deep_eq(JSContext* ctx, JSValueConst a, JSValueConst b,
    char* path, size_t path_cap, char* diff, size_t diff_cap)
{
    eq_seen_t seen;
    int rc;
    seen.heap = NULL;
    seen.len = 0;
    seen.cap = countof(seen.stack);
    rc = deep_eq_rec(ctx, a, b, &seen, "$", path, path_cap, diff, diff_cap, 0);
    free(seen.heap);
    return rc;
}

static JSValue js_deep_equal(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    if (argc < 2)
        return JS_NewBool(ctx, 0);
    return JS_NewBool(ctx, dyn_test_deep_eq(ctx, argv[0], argv[1], NULL, 0, NULL, 0));
}

void dyn_test_assert_fail(JSContext* ctx, dyn_test_assert_t* a, const char* msg)
{
    JSValue s;
    a->failed++;
    s = JS_NewString(ctx, msg);
    if (!JS_IsException(s)) {
        int64_t len = 0;
        if (dyn_test_array_len(ctx, a->msgs, &len) == 0)
            JS_SetPropertyUint32(ctx, a->msgs, (uint32_t)len, s);
        else
            JS_FreeValue(ctx, s);
    }
    if (!a->silent) {
        fprintf(stdout, "FAIL: [%s :: %s] %s\n",
            a->target ? a->target : "test",
            a->case_name ? a->case_name : "",
            msg);
        fflush(stdout);
    }
}

void dyn_test_assert_flush_fails(JSContext* ctx, dyn_test_assert_t* a)
{
    int64_t len = 0, i;
    JSValue* fe = NULL;
    uint32_t fc = 0;
    int fast;
    if (!a || !a->silent || dyn_test_array_len(ctx, a->msgs, &len) < 0)
        return;
    fast = JS_GetFastArray(ctx, a->msgs, &fe, &fc) && (int64_t)fc == len;
    for (i = 0; i < len; i++) {
        JSValue mv = fast ? fe[i] : JS_GetPropertyUint32(ctx, a->msgs, (uint32_t)i);
        const char* ms = JS_IsString(mv) ? JS_ToCString(ctx, mv) : NULL;
        if (JS_IsString(mv) && !ms) {
            if (!JS_HasUncatchableException(ctx))
                JS_FreeValue(ctx, JS_GetException(ctx));
        }
        fprintf(stdout, "FAIL: [%s :: %s] %s\n",
            a->target ? a->target : "test",
            a->case_name ? a->case_name : "",
            ms ? ms : "?");
        if (ms)
            JS_FreeCString(ctx, ms);
        if (!fast)
            JS_FreeValue(ctx, mv);
    }
    fflush(stdout);
}

static void test_assert_finalizer(JSRuntime* rt, JSValue val)
{
    dyn_test_assert_t* a = (dyn_test_assert_t*)JS_GetOpaque(val, dyn_test_assert_class_id);
    if (!a)
        return;
    JS_FreeValueRT(rt, a->msgs);
    free(a->case_name);
    free(a->target);
    free(a->skip_reason);
    free(a);
}

static void test_assert_gc_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark_func)
{
    dyn_test_assert_t* a = (dyn_test_assert_t*)JS_GetOpaque(val, dyn_test_assert_class_id);
    if (a)
        JS_MarkValue(rt, a->msgs, mark_func);
}

static const JSClassDef test_assert_class = {
    "TestAssert",
    .finalizer = test_assert_finalizer,
    .gc_mark = test_assert_gc_mark,
};

JSValue dyn_test_assert_new(JSContext* ctx, const char* target, const char* case_name)
{
    dyn_test_assert_t* a = (dyn_test_assert_t*)calloc(1, sizeof(*a));
    JSValue obj;
    if (!a)
        return JS_ThrowOutOfMemory(ctx);
    a->msgs = JS_NewArray(ctx);
    if (JS_IsException(a->msgs)) {
        free(a);
        return JS_EXCEPTION;
    }
    a->target = target ? strdup(target) : NULL;
    a->case_name = case_name ? strdup(case_name) : NULL;
    if ((target && !a->target) || (case_name && !a->case_name)) {
        JS_FreeValue(ctx, a->msgs);
        free(a->target);
        free(a->case_name);
        free(a);
        return JS_ThrowOutOfMemory(ctx);
    }
    obj = JS_NewObjectClass(ctx, (int)dyn_test_assert_class_id);
    if (JS_IsException(obj)) {
        JS_FreeValue(ctx, a->msgs);
        free(a->target);
        free(a->case_name);
        free(a);
        return JS_EXCEPTION;
    }
    JS_SetOpaque(obj, a);
    return obj;
}

dyn_test_assert_t* dyn_test_assert_get(JSValueConst v)
{
    return (dyn_test_assert_t*)JS_GetOpaque(v, dyn_test_assert_class_id);
}

static dyn_test_assert_t* assert_of(JSContext* ctx, JSValueConst v)
{
    return (dyn_test_assert_t*)JS_GetOpaque2(ctx, v, dyn_test_assert_class_id);
}

static const char* opt_msg(JSContext* ctx, int argc, JSValueConst* argv, int idx, const char** out_free)
{
    *out_free = NULL;
    if (argc > idx && !JS_IsUndefined(argv[idx]) && !JS_IsNull(argv[idx]) && !JS_IsSymbol(argv[idx])) {
        const char* s = JS_ToCString(ctx, argv[idx]);
        if (!s) {
            (void)dyn_test_clear_exc(ctx);
            return "";
        }
        *out_free = s;
        return s;
    }
    return "";
}

static JSValue assert_ok(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_test_assert_t* a = assert_of(ctx, this_val);
    int b;
    if (!a)
        return JS_EXCEPTION;
    b = argc >= 1 ? JS_ToBool(ctx, argv[0]) : 0;
    if (b < 0)
        return JS_EXCEPTION;
    if (b) {
        a->passed++;
    } else {
        const char* mf = NULL;
        const char* m = opt_msg(ctx, argc, argv, 1, &mf);
        dyn_test_assert_fail(ctx, a, m[0] ? m : "expected a truthy value");
        if (mf)
            JS_FreeCString(ctx, mf);
    }
    return JS_NewBool(ctx, b != 0);
}

static JSValue assert_must(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_test_assert_t* a = assert_of(ctx, this_val);
    int b;
    if (!a)
        return JS_EXCEPTION;
    b = argc >= 1 ? JS_ToBool(ctx, argv[0]) : 0;
    if (b < 0)
        return JS_EXCEPTION;
    if (b) {
        a->passed++;
        return JS_UNDEFINED;
    }
    {
        const char* mf = NULL;
        const char* m = opt_msg(ctx, argc, argv, 1, &mf);
        a->aborted = 1;
        dyn_test_assert_fail(ctx, a, m[0] ? m : "precondition failed");
        JS_ThrowInternalError(ctx, "__dyna_test_abort__:%s", m[0] ? m : "precondition failed");
        if (mf)
            JS_FreeCString(ctx, mf);
        return JS_EXCEPTION;
    }
}

static JSValue assert_eq(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_test_assert_t* a = assert_of(ctx, this_val);
    JSValueConst got = argc >= 1 ? argv[0] : JS_UNDEFINED;
    JSValueConst want = argc >= 2 ? argv[1] : JS_UNDEFINED;
    if (!a)
        return JS_EXCEPTION;
    if (dyn_test_is_strict_same(ctx, got, want)) {
        a->passed++;
        return JS_NewBool(ctx, 1);
    }
    {
        const char* mf = NULL;
        const char* m = opt_msg(ctx, argc, argv, 2, &mf);
        JSValue sg = dyn_test_show_val(ctx, got);
        JSValue sw = dyn_test_show_val(ctx, want);
        const char* cg = JS_IsException(sg) ? "?" : JS_ToCString(ctx, sg);
        const char* cw = JS_IsException(sw) ? "?" : JS_ToCString(ctx, sw);
        char buf[512];
        snprintf(buf, sizeof(buf), "%s%sgot %s, expected %s",
            m, m[0] ? ": " : "", cg ? cg : "?", cw ? cw : "?");
        dyn_test_assert_fail(ctx, a, buf);
        if (cg && !JS_IsException(sg))
            JS_FreeCString(ctx, cg);
        if (cw && !JS_IsException(sw))
            JS_FreeCString(ctx, cw);
        JS_FreeValue(ctx, sg);
        JS_FreeValue(ctx, sw);
        if (mf)
            JS_FreeCString(ctx, mf);
        return JS_NewBool(ctx, 0);
    }
}

static JSValue assert_ne(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_test_assert_t* a = assert_of(ctx, this_val);
    JSValueConst got = argc >= 1 ? argv[0] : JS_UNDEFINED;
    JSValueConst notw = argc >= 2 ? argv[1] : JS_UNDEFINED;
    if (!a)
        return JS_EXCEPTION;
    if (!dyn_test_is_strict_same(ctx, got, notw)) {
        a->passed++;
        return JS_NewBool(ctx, 1);
    }
    {
        const char* mf = NULL;
        const char* m = opt_msg(ctx, argc, argv, 2, &mf);
        JSValue sg = dyn_test_show_val(ctx, got);
        const char* cg = JS_IsException(sg) ? "?" : JS_ToCString(ctx, sg);
        char buf[512];
        snprintf(buf, sizeof(buf), "%s%sgot %s, which must not match",
            m, m[0] ? ": " : "", cg ? cg : "?");
        dyn_test_assert_fail(ctx, a, buf);
        if (cg && !JS_IsException(sg))
            JS_FreeCString(ctx, cg);
        JS_FreeValue(ctx, sg);
        if (mf)
            JS_FreeCString(ctx, mf);
        return JS_NewBool(ctx, 0);
    }
}

static JSValue assert_deep(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_test_assert_t* a = assert_of(ctx, this_val);
    JSValueConst got = argc >= 1 ? argv[0] : JS_UNDEFINED;
    JSValueConst want = argc >= 2 ? argv[1] : JS_UNDEFINED;
    char path[256] = "$";
    char diff[384] = "";
    if (!a)
        return JS_EXCEPTION;
    if (dyn_test_deep_eq(ctx, got, want, path, sizeof(path), diff, sizeof(diff))) {
        a->passed++;
        return JS_NewBool(ctx, 1);
    }
    {
        const char* mf = NULL;
        const char* m = opt_msg(ctx, argc, argv, 2, &mf);
        char buf[768];
        snprintf(buf, sizeof(buf), "%s%sat %s: %s",
            m, m[0] ? ": " : "", path, diff[0] ? diff : "values differ");
        dyn_test_assert_fail(ctx, a, buf);
        if (mf)
            JS_FreeCString(ctx, mf);
        return JS_NewBool(ctx, 0);
    }
}

static JSValue assert_near(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_test_assert_t* a = assert_of(ctx, this_val);
    double got = 0.0, want = 0.0, tol = 1e-9;
    int good;
    if (!a)
        return JS_EXCEPTION;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "assert.near: expected (got, want, tol?, msg?)");
    if (JS_ToFloat64(ctx, &got, argv[0]) < 0 || JS_ToFloat64(ctx, &want, argv[1]) < 0)
        return JS_EXCEPTION;
    if (argc >= 3 && !JS_IsUndefined(argv[2]) && JS_ToFloat64(ctx, &tol, argv[2]) < 0)
        return JS_EXCEPTION;
    good = (got == want && signbit(got) == signbit(want))
        || (isfinite(got) && isfinite(want) && fabs(got - want) <= tol * fmax(1.0, fabs(want)));
    if (good) {
        a->passed++;
        return JS_NewBool(ctx, 1);
    }
    {
        const char* mf = NULL;
        const char* m = opt_msg(ctx, argc, argv, 3, &mf);
        char buf[384];
        snprintf(buf, sizeof(buf), "%s%sgot %.17g, expected %.17g within %.6g",
            m, m[0] ? ": " : "", got, want, tol);
        dyn_test_assert_fail(ctx, a, buf);
        if (mf)
            JS_FreeCString(ctx, mf);
        return JS_NewBool(ctx, 0);
    }
}

static JSValue assert_cmp(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    dyn_test_assert_t* a = assert_of(ctx, this_val);
    double x = 0.0, y = 0.0;
    int good = 0;
    static const char* const ops[4] = { ">", ">=", "<", "<=" };
    if (!a)
        return JS_EXCEPTION;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "assert.cmp: expected (got, bound, msg?)");
    if (JS_ToFloat64(ctx, &x, argv[0]) < 0 || JS_ToFloat64(ctx, &y, argv[1]) < 0)
        return JS_EXCEPTION;
    if (magic == 0)
        good = x > y;
    else if (magic == 1)
        good = x >= y;
    else if (magic == 2)
        good = x < y;
    else
        good = x <= y;
    if (good) {
        a->passed++;
        return JS_NewBool(ctx, 1);
    }
    {
        const char* mf = NULL;
        const char* m = opt_msg(ctx, argc, argv, 2, &mf);
        char buf[384];
        snprintf(buf, sizeof(buf), "%s%sexpected %.17g %s %.17g",
            m, m[0] ? ": " : "", x, ops[magic & 3], y);
        dyn_test_assert_fail(ctx, a, buf);
        if (mf)
            JS_FreeCString(ctx, mf);
        return JS_NewBool(ctx, 0);
    }
}

static JSValue assert_match(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_test_assert_t* a = assert_of(ctx, this_val);
    JSValue test_fn, res;
    int ok;
    if (!a)
        return JS_EXCEPTION;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "assert.match: expected (str, regexp)");
    test_fn = JS_GetPropertyStr(ctx, argv[1], "test");
    if (JS_IsException(test_fn))
        return JS_EXCEPTION;
    res = JS_Call(ctx, test_fn, argv[1], 1, &argv[0]);
    JS_FreeValue(ctx, test_fn);
    if (JS_IsException(res))
        return JS_EXCEPTION;
    ok = JS_ToBool(ctx, res);
    JS_FreeValue(ctx, res);
    if (ok > 0) {
        a->passed++;
        return JS_NewBool(ctx, 1);
    }
    {
        const char* mf = NULL;
        const char* m = opt_msg(ctx, argc, argv, 2, &mf);
        char buf[384];
        snprintf(buf, sizeof(buf), "%s%sstring did not match regular expression", m, m[0] ? ": " : "");
        dyn_test_assert_fail(ctx, a, buf);
        if (mf)
            JS_FreeCString(ctx, mf);
        return JS_NewBool(ctx, 0);
    }
}

int dyn_test_err_matches(JSContext* ctx, JSValueConst err, JSValueConst want)
{
    if (JS_IsUndefined(want) || JS_IsNull(want))
        return 1;
    if (JS_IsFunction(ctx, want))
        return JS_IsInstanceOf(ctx, err, want) == 1;
    if (JS_IsString(want)) {
        JSValue msg = JS_GetPropertyStr(ctx, err, "message");
        JSValue src = JS_IsString(msg) ? msg : JS_ToString(ctx, err);
        const char* hay = JS_ToCString(ctx, src);
        const char* ned = NULL;
        int ok = 0;
        if (!hay) {
            if (!JS_HasUncatchableException(ctx))
                JS_FreeValue(ctx, JS_GetException(ctx));
        } else {
            ned = JS_ToCString(ctx, want);
            if (!ned) {
                if (!JS_HasUncatchableException(ctx))
                    JS_FreeValue(ctx, JS_GetException(ctx));
            } else {
                ok = (strstr(hay, ned) != NULL);
            }
        }
        if (hay)
            JS_FreeCString(ctx, hay);
        if (ned)
            JS_FreeCString(ctx, ned);
        if (!JS_IsString(msg))
            JS_FreeValue(ctx, src);
        JS_FreeValue(ctx, msg);
        return ok;
    }
    if (JS_IsObject(want)) {
        JSValue test_fn = JS_GetPropertyStr(ctx, want, "test");
        if (JS_IsFunction(ctx, test_fn)) {
            JSValue msg = JS_GetPropertyStr(ctx, err, "message");
            JSValue src = JS_IsString(msg) ? msg : JS_ToString(ctx, err);
            JSValue r = JS_Call(ctx, test_fn, want, 1, &src);
            int ok = !JS_IsException(r) && JS_ToBool(ctx, r) > 0;
            if (JS_IsException(r))
                (void)dyn_test_clear_exc(ctx);
            JS_FreeValue(ctx, r);
            if (!JS_IsString(msg))
                JS_FreeValue(ctx, src);
            JS_FreeValue(ctx, msg);
            JS_FreeValue(ctx, test_fn);
            return ok;
        }
        JS_FreeValue(ctx, test_fn);
        {
            JSValue wt = JS_GetPropertyStr(ctx, want, "type");
            JSValue wm = JS_GetPropertyStr(ctx, want, "message");
            int ok = 1;
            if (!JS_IsUndefined(wt) && !dyn_test_err_matches(ctx, err, wt))
                ok = 0;
            if (ok && !JS_IsUndefined(wm) && !dyn_test_err_matches(ctx, err, wm))
                ok = 0;
            JS_FreeValue(ctx, wt);
            JS_FreeValue(ctx, wm);
            return ok;
        }
    }
    return 0;
}

static JSValue assert_throws(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_test_assert_t* a = assert_of(ctx, this_val);
    JSValueConst want = argc >= 2 ? argv[1] : JS_UNDEFINED;
    JSValue r;
    if (!a)
        return JS_EXCEPTION;
    if (argc < 1 || !JS_IsFunction(ctx, argv[0]))
        return JS_ThrowTypeError(ctx, "assert.throws: expected function");
    r = JS_Call(ctx, argv[0], JS_UNDEFINED, 0, NULL);
    if (!JS_IsException(r)) {
        const char* mf = NULL;
        const char* m = opt_msg(ctx, argc, argv, 2, &mf);
        char buf[384];
        JS_FreeValue(ctx, r);
        snprintf(buf, sizeof(buf), "%s%sexpected function to throw", m, m[0] ? ": " : "");
        dyn_test_assert_fail(ctx, a, buf);
        if (mf)
            JS_FreeCString(ctx, mf);
        return JS_NewBool(ctx, 0);
    }
    {
        if (JS_HasUncatchableException(ctx))
            return JS_EXCEPTION;
        JSValue exc = JS_GetException(ctx);
        int ok = dyn_test_err_matches(ctx, exc, want);
        if (ok) {
            a->passed++;
            JS_FreeValue(ctx, exc);
            return JS_NewBool(ctx, 1);
        }
        {
            const char* mf = NULL;
            const char* m = opt_msg(ctx, argc, argv, 2, &mf);
            JSValue se = JS_ToString(ctx, exc);
            const char* ce = JS_IsException(se) ? "?" : JS_ToCString(ctx, se);
            char buf[512];
            snprintf(buf, sizeof(buf), "%s%sthrew unexpected error: %s",
                m, m[0] ? ": " : "", ce ? ce : "?");
            dyn_test_assert_fail(ctx, a, buf);
            if (ce && !JS_IsException(se))
                JS_FreeCString(ctx, ce);
            JS_FreeValue(ctx, se);
            if (mf)
                JS_FreeCString(ctx, mf);
        }
        JS_FreeValue(ctx, exc);
        return JS_NewBool(ctx, 0);
    }
}

static JSValue rejects_on_fulfill(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv,
    int magic, JSValue* func_data)
{
    dyn_test_assert_t* a = assert_of(ctx, func_data[0]);
    const char* m = JS_IsString(func_data[2]) ? JS_ToCString(ctx, func_data[2]) : NULL;
    char buf[384];
    (void)this_val;
    (void)argc;
    (void)argv;
    (void)magic;
    if (a) {
        snprintf(buf, sizeof(buf), "%s%sexpected promise to reject", m ? m : "", (m && m[0]) ? ": " : "");
        dyn_test_assert_fail(ctx, a, buf);
    }
    if (m)
        JS_FreeCString(ctx, m);
    return JS_NewBool(ctx, 0);
}

static JSValue rejects_on_reject(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv,
    int magic, JSValue* func_data)
{
    dyn_test_assert_t* a = assert_of(ctx, func_data[0]);
    JSValueConst err = argc >= 1 ? argv[0] : JS_UNDEFINED;
    (void)this_val;
    (void)magic;
    if (!a)
        return JS_NewBool(ctx, 0);
    if (dyn_test_err_matches(ctx, err, func_data[1])) {
        a->passed++;
        return JS_NewBool(ctx, 1);
    }
    {
        const char* m = JS_IsString(func_data[2]) ? JS_ToCString(ctx, func_data[2]) : NULL;
        JSValue se = JS_ToString(ctx, err);
        const char* ce = JS_IsException(se) ? "?" : JS_ToCString(ctx, se);
        char buf[512];
        snprintf(buf, sizeof(buf), "%s%srejected with unexpected error: %s",
            m ? m : "", (m && m[0]) ? ": " : "", ce ? ce : "?");
        dyn_test_assert_fail(ctx, a, buf);
        if (ce && !JS_IsException(se))
            JS_FreeCString(ctx, ce);
        JS_FreeValue(ctx, se);
        if (m)
            JS_FreeCString(ctx, m);
    }
    return JS_NewBool(ctx, 0);
}

static JSValue assert_rejects(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_test_assert_t* a = assert_of(ctx, this_val);
    JSValue prom = JS_UNDEFINED;
    JSValueConst want = argc >= 2 ? argv[1] : JS_UNDEFINED;
    JSValueConst msg = argc >= 3 ? argv[2] : JS_UNDEFINED;
    JSValue data[3], on_ok, on_err, then_fn, out;
    if (!a)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "assert.rejects: expected promise or async function");
    if (JS_IsFunction(ctx, argv[0])) {
        prom = JS_Call(ctx, argv[0], JS_UNDEFINED, 0, NULL);
        if (JS_IsException(prom)) {
            if (JS_HasUncatchableException(ctx))
                return JS_EXCEPTION;
            JSValue exc = JS_GetException(ctx);
            JSValue funcs[2], rp = JS_NewPromiseCapability(ctx, funcs);
            if (!JS_IsException(rp)) {
                int ok = dyn_test_err_matches(ctx, exc, want);
                JSValue res = JS_NewBool(ctx, ok);
                if (ok)
                    a->passed++;
                else
                    dyn_test_assert_fail(ctx, a, "threw unexpected synchronous error");
                JSValue c = JS_Call(ctx, funcs[0], JS_UNDEFINED, 1, (JSValueConst*)&res);
                JS_FreeValue(ctx, c);
                JS_FreeValue(ctx, res);
                JS_FreeValue(ctx, funcs[0]);
                JS_FreeValue(ctx, funcs[1]);
            }
            JS_FreeValue(ctx, exc);
            return rp;
        }
    } else {
        prom = JS_DupValue(ctx, argv[0]);
    }
    data[0] = (JSValue)this_val;
    data[1] = (JSValue)want;
    data[2] = (JSValue)msg;
    on_ok = JS_NewCFunctionData(ctx, rejects_on_fulfill, 1, 0, 3, data);
    on_err = JS_NewCFunctionData(ctx, rejects_on_reject, 1, 0, 3, data);
    then_fn = JS_GetPropertyStr(ctx, prom, "then");
    if (JS_IsException(on_ok) || JS_IsException(on_err) || !JS_IsFunction(ctx, then_fn)) {
        JS_FreeValue(ctx, on_ok);
        JS_FreeValue(ctx, on_err);
        JS_FreeValue(ctx, then_fn);
        JS_FreeValue(ctx, prom);
        return JS_ThrowTypeError(ctx, "assert.rejects: value is not thenable");
    }
    {
        JSValueConst targs[2] = { on_ok, on_err };
        out = JS_Call(ctx, then_fn, prom, 2, targs);
    }
    JS_FreeValue(ctx, on_ok);
    JS_FreeValue(ctx, on_err);
    JS_FreeValue(ctx, then_fn);
    JS_FreeValue(ctx, prom);
    return out;
}

static JSValue assert_skip(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_test_assert_t* a = assert_of(ctx, this_val);
    const char* mf = NULL;
    const char* why;
    if (!a)
        return JS_EXCEPTION;
    why = opt_msg(ctx, argc, argv, 0, &mf);
    a->skipped = 1;
    free(a->skip_reason);
    a->skip_reason = strdup(why[0] ? why : "skipped");
    JS_ThrowInternalError(ctx, "__dyna_test_skip__:%s", why[0] ? why : "skipped");
    if (mf)
        JS_FreeCString(ctx, mf);
    return JS_EXCEPTION;
}

static JSValue assert_checks_get(JSContext* ctx, JSValueConst this_val)
{
    dyn_test_assert_t* a = assert_of(ctx, this_val);
    return a ? JS_NewInt32(ctx, a->passed + a->failed) : JS_EXCEPTION;
}

static JSValue assert_failures_get(JSContext* ctx, JSValueConst this_val)
{
    dyn_test_assert_t* a = assert_of(ctx, this_val);
    return a ? JS_NewInt32(ctx, a->failed) : JS_EXCEPTION;
}

static JSValue assert_expect(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    JSValueConst actual = argc >= 1 ? argv[0] : JS_UNDEFINED;
    return dyn_test_expect_new(ctx, actual, this_val, 0);
}

static JSValue assert_soft_expect(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    JSValueConst actual = argc >= 1 ? argv[0] : JS_UNDEFINED;
    return dyn_test_expect_new(ctx, actual, this_val, 1);
}

static const JSCFunctionListEntry test_assert_proto[] = {
    JS_CFUNC_DEF("ok", 2, assert_ok),
    JS_CFUNC_DEF("must", 2, assert_must),
    JS_CFUNC_DEF("eq", 3, assert_eq),
    JS_CFUNC_DEF("ne", 3, assert_ne),
    JS_CFUNC_DEF("deep", 3, assert_deep),
    JS_CFUNC_DEF("near", 4, assert_near),
    JS_CFUNC_MAGIC_DEF("gt", 3, assert_cmp, 0),
    JS_CFUNC_MAGIC_DEF("gte", 3, assert_cmp, 1),
    JS_CFUNC_MAGIC_DEF("lt", 3, assert_cmp, 2),
    JS_CFUNC_MAGIC_DEF("lte", 3, assert_cmp, 3),
    JS_CFUNC_DEF("match", 3, assert_match),
    JS_CFUNC_DEF("throws", 3, assert_throws),
    JS_CFUNC_DEF("rejects", 3, assert_rejects),
    JS_CFUNC_DEF("skip", 1, assert_skip),
    JS_CFUNC_DEF("expect", 1, assert_expect),
    JS_CFUNC_DEF("soft", 1, assert_soft_expect),
    JS_CGETSET_DEF("checks", assert_checks_get, NULL),
    JS_CGETSET_DEF("failures", assert_failures_get, NULL),
};

static JSValue hostile_throw_cb(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    (void)argc;
    (void)argv;
    return JS_ThrowTypeError(ctx, "hostile coercion boom");
}

static JSValue verify_hostile_args(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_test_assert_t* a;
    JSValueConst fn;
    JSValue probes[12];
    int nprobes = 0, i;
    (void)this_val;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "verify.hostileArgs: expected (assert, fn)");
    a = assert_of(ctx, argv[0]);
    if (!a)
        return JS_EXCEPTION;
    fn = argv[1];
    if (!JS_IsFunction(ctx, fn))
        return JS_ThrowTypeError(ctx, "verify.hostileArgs: fn must be a function");

    probes[nprobes++] = JS_NULL;
    probes[nprobes++] = JS_UNDEFINED;
    probes[nprobes++] = JS_NewFloat64(ctx, (double)NAN);
    probes[nprobes++] = JS_NewFloat64(ctx, (double)INFINITY);
    probes[nprobes++] = JS_NewFloat64(ctx, -(double)INFINITY);
    probes[nprobes++] = JS_NewFloat64(ctx, -0.0);
    probes[nprobes++] = JS_NewStringLen(ctx, "", 0);
    probes[nprobes++] = JS_NewStringLen(ctx, "a\0b", 3);
    {
        JSValue o1 = JS_NewObject(ctx);
        JS_SetPropertyStr(ctx, o1, "valueOf", JS_NewCFunction(ctx, hostile_throw_cb, "valueOf", 0));
        probes[nprobes++] = o1;
    }
    {
        JSValue o2 = JS_NewObject(ctx);
        JS_SetPropertyStr(ctx, o2, "toString", JS_NewCFunction(ctx, hostile_throw_cb, "toString", 0));
        probes[nprobes++] = o2;
    }
    probes[nprobes++] = JS_NewObject(ctx);
    probes[nprobes++] = JS_NewArray(ctx);

    for (i = 0; i < nprobes; i++) {
        JSValue r = JS_Call(ctx, fn, JS_UNDEFINED, 1, (JSValueConst*)&probes[i]);
        if (JS_IsException(r)) {
            if (JS_HasUncatchableException(ctx)) {
                int j;
                for (j = 0; j < nprobes; j++)
                    JS_FreeValue(ctx, probes[j]);
                return JS_EXCEPTION;
            }
            JSValue exc = JS_GetException(ctx);
            if (!JS_IsError(ctx, exc)) {
                char buf[128];
                snprintf(buf, sizeof(buf), "hostile probe #%d threw a non-Error value", i);
                dyn_test_assert_fail(ctx, a, buf);
            } else {
                a->passed++;
            }
            JS_FreeValue(ctx, exc);
        } else {
            a->passed++;
            JS_FreeValue(ctx, r);
        }
    }
    for (i = 0; i < nprobes; i++)
        JS_FreeValue(ctx, probes[i]);
    return JS_UNDEFINED;
}

static JSValue verify_boundaries(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_test_assert_t* a;
    JSValueConst fn;
    int64_t len = 0, i;
    (void)this_val;
    if (argc < 3)
        return JS_ThrowTypeError(ctx, "verify.boundaries: expected (assert, edges, fn)");
    a = assert_of(ctx, argv[0]);
    if (!a)
        return JS_EXCEPTION;
    if (!JS_IsArray(ctx, argv[1]) || !JS_IsFunction(ctx, argv[2]))
        return JS_ThrowTypeError(ctx, "verify.boundaries: expected (assert, array, fn)");
    fn = argv[2];
    if (dyn_test_array_len(ctx, argv[1], &len) < 0)
        return JS_EXCEPTION;
    for (i = 0; i < len; i++) {
        JSValue* fe = NULL;
        uint32_t fc = 0;
        JSValue edge = (JS_GetFastArray(ctx, argv[1], &fe, &fc) && (uint64_t)i < (uint64_t)fc)
            ? JS_DupValue(ctx, fe[i])
            : JS_GetPropertyUint32(ctx, argv[1], (uint32_t)i);
        JSValueConst cargs[2];
        JSValue r;
        if (JS_IsException(edge))
            return JS_EXCEPTION;
        cargs[0] = edge;
        cargs[1] = JS_NewInt64(ctx, i);
        r = JS_Call(ctx, fn, JS_UNDEFINED, 2, cargs);
        JS_FreeValue(ctx, (JSValue)cargs[1]);
        if (JS_IsException(r)) {
            if (JS_HasUncatchableException(ctx)) {
                JS_FreeValue(ctx, edge);
                return JS_EXCEPTION;
            }
            JSValue exc = JS_GetException(ctx);
            JSValue se = dyn_test_show_val(ctx, exc);
            const char* ce = JS_IsException(se) ? "?" : JS_ToCString(ctx, se);
            char buf[512];
            snprintf(buf, sizeof(buf), "boundary #%lld failed: %s", (long long)i, ce ? ce : "?");
            dyn_test_assert_fail(ctx, a, buf);
            if (ce && !JS_IsException(se))
                JS_FreeCString(ctx, ce);
            JS_FreeValue(ctx, se);
            JS_FreeValue(ctx, exc);
        } else {
            JS_FreeValue(ctx, r);
        }
        JS_FreeValue(ctx, edge);
    }
    return JS_UNDEFINED;
}

static JSValue verify_differential(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_test_assert_t* a;
    JSValueConst opts;
    JSValue impl, oracle, gen_obj, cmp_fn, gfn, sfn, rng_obj;
    int64_t trials = 100, seed = 1, t;
    int do_shrink = 1;
    dyn_test_rng_t* r;
    (void)this_val;
    if (argc < 2 || !JS_IsObject(argv[1]))
        return JS_ThrowTypeError(ctx, "verify.differential: expected (assert, opts)");
    a = assert_of(ctx, argv[0]);
    if (!a)
        return JS_EXCEPTION;
    opts = argv[1];
    impl = JS_GetPropertyStr(ctx, opts, "impl");
    oracle = JS_GetPropertyStr(ctx, opts, "oracle");
    gen_obj = JS_GetPropertyStr(ctx, opts, "gen");
    cmp_fn = JS_GetPropertyStr(ctx, opts, "compare");
    if (!JS_IsFunction(ctx, impl) || !JS_IsFunction(ctx, oracle) || !JS_IsObject(gen_obj)) {
        JS_FreeValue(ctx, impl);
        JS_FreeValue(ctx, oracle);
        JS_FreeValue(ctx, gen_obj);
        JS_FreeValue(ctx, cmp_fn);
        return JS_ThrowTypeError(ctx, "verify.differential: opts requires impl, oracle, gen");
    }
    {
        JSValue tv = JS_GetPropertyStr(ctx, opts, "trials");
        JSValue sv = JS_GetPropertyStr(ctx, opts, "seed");
        JSValue shv = JS_GetPropertyStr(ctx, opts, "shrink");
        if (!JS_IsUndefined(tv) && JS_ToInt64(ctx, &trials, tv) < 0)
            (void)dyn_test_clear_exc(ctx);
        if (!JS_IsUndefined(sv) && JS_ToInt64(ctx, &seed, sv) < 0)
            (void)dyn_test_clear_exc(ctx);
        if (!JS_IsUndefined(shv))
            do_shrink = JS_ToBool(ctx, shv) > 0;
        JS_FreeValue(ctx, tv);
        JS_FreeValue(ctx, sv);
        JS_FreeValue(ctx, shv);
    }
    if (trials < 1)
        trials = 1;
    if (trials > 100000)
        trials = 100000;

    r = (dyn_test_rng_t*)malloc(sizeof(*r));
    if (!r) {
        JS_FreeValue(ctx, impl);
        JS_FreeValue(ctx, oracle);
        JS_FreeValue(ctx, gen_obj);
        JS_FreeValue(ctx, cmp_fn);
        return JS_ThrowOutOfMemory(ctx);
    }
    dyn_test_rng_seed(r, (uint64_t)seed);
    rng_obj = JS_NewObjectClass(ctx, (int)dyn_test_rng_class_id);
    if (JS_IsException(rng_obj)) {
        free(r);
        JS_FreeValue(ctx, impl);
        JS_FreeValue(ctx, oracle);
        JS_FreeValue(ctx, gen_obj);
        JS_FreeValue(ctx, cmp_fn);
        return JS_EXCEPTION;
    }
    JS_SetOpaque(rng_obj, r);

    gfn = JS_GetPropertyStr(ctx, gen_obj, "generate");
    sfn = JS_GetPropertyStr(ctx, gen_obj, "shrink");
    if (!JS_IsFunction(ctx, gfn)) {
        JS_FreeValue(ctx, gfn);
        JS_FreeValue(ctx, sfn);
        JS_FreeValue(ctx, rng_obj);
        JS_FreeValue(ctx, impl);
        JS_FreeValue(ctx, oracle);
        JS_FreeValue(ctx, gen_obj);
        JS_FreeValue(ctx, cmp_fn);
        return JS_ThrowTypeError(ctx, "verify.differential: gen.generate must be a function");
    }

    for (t = 0; t < trials; t++) {
        JSValue inp = JS_Call(ctx, gfn, gen_obj, 1, (JSValueConst*)&rng_obj);
        JSValue vi, vo;
        int ti = 0, to = 0, eq = 0;
        if (JS_IsException(inp)) {
            JS_FreeValue(ctx, gfn);
            JS_FreeValue(ctx, sfn);
            JS_FreeValue(ctx, rng_obj);
            JS_FreeValue(ctx, impl);
            JS_FreeValue(ctx, oracle);
            JS_FreeValue(ctx, gen_obj);
            JS_FreeValue(ctx, cmp_fn);
            return JS_EXCEPTION;
        }
        vi = JS_Call(ctx, impl, JS_UNDEFINED, 1, (JSValueConst*)&inp);
        if (JS_IsException(vi)) {
            if (JS_HasUncatchableException(ctx)) {
                JS_FreeValue(ctx, inp);
                goto done;
            }
            ti = 1;
            vi = JS_GetException(ctx);
        }
        vo = JS_Call(ctx, oracle, JS_UNDEFINED, 1, (JSValueConst*)&inp);
        if (JS_IsException(vo)) {
            if (JS_HasUncatchableException(ctx)) {
                JS_FreeValue(ctx, vi);
                JS_FreeValue(ctx, inp);
                goto done;
            }
            to = 1;
            vo = JS_GetException(ctx);
        }
        if (ti != to) {
            eq = 0;
        } else if (ti && to) {
            eq = 1;
        } else if (JS_IsFunction(ctx, cmp_fn)) {
            JSValueConst cargs[2] = { vi, vo };
            JSValue cr = JS_Call(ctx, cmp_fn, JS_UNDEFINED, 2, cargs);
            eq = !JS_IsException(cr) && JS_ToBool(ctx, cr) > 0;
            if (JS_IsException(cr) && dyn_test_clear_exc(ctx) < 0) {
                JS_FreeValue(ctx, vi);
                JS_FreeValue(ctx, vo);
                JS_FreeValue(ctx, inp);
                goto done;
            }
            JS_FreeValue(ctx, cr);
        } else {
            eq = dyn_test_deep_eq(ctx, vi, vo, NULL, 0, NULL, 0);
        }
        if (!eq) {
            JSValue best = inp;
            int shrinks = 0;
            inp = JS_UNDEFINED;
            if (do_shrink && JS_IsFunction(ctx, sfn)) {
                int round;
                for (round = 0; round < 24; round++) {
                    JSValue cands = JS_Call(ctx, sfn, gen_obj, 1, (JSValueConst*)&best);
                    int64_t clen = 0, ci;
                    int improved = 0;
                    if (JS_IsException(cands)) {
                        (void)dyn_test_clear_exc(ctx);
                        break;
                    }
                    if (!JS_IsArray(ctx, cands) || dyn_test_array_len(ctx, cands, &clen) < 0) {
                        JS_FreeValue(ctx, cands);
                        break;
                    }
                    for (ci = 0; ci < clen; ci++) {
                        JSValue* fe = NULL;
                        uint32_t fc = 0;
                        JSValue cand = (JS_GetFastArray(ctx, cands, &fe, &fc) && (uint64_t)ci < (uint64_t)fc)
                            ? JS_DupValue(ctx, fe[ci])
                            : JS_GetPropertyUint32(ctx, cands, (uint32_t)ci);
                        JSValue cvi = JS_Call(ctx, impl, JS_UNDEFINED, 1, (JSValueConst*)&cand);
                        JSValue cvo;
                        int cti = 0, cto = 0, ceq = 0;
                        if (JS_IsException(cvi)) {
                            if (JS_HasUncatchableException(ctx)) {
                                JS_FreeValue(ctx, cand);
                                JS_FreeValue(ctx, cands);
                                JS_FreeValue(ctx, best);
                                JS_FreeValue(ctx, vi);
                                JS_FreeValue(ctx, vo);
                                JS_FreeValue(ctx, inp);
                                goto done;
                            }
                            cti = 1;
                            cvi = JS_GetException(ctx);
                        }
                        cvo = JS_Call(ctx, oracle, JS_UNDEFINED, 1, (JSValueConst*)&cand);
                        if (JS_IsException(cvo)) {
                            if (JS_HasUncatchableException(ctx)) {
                                JS_FreeValue(ctx, cvi);
                                JS_FreeValue(ctx, cand);
                                JS_FreeValue(ctx, cands);
                                JS_FreeValue(ctx, best);
                                JS_FreeValue(ctx, vi);
                                JS_FreeValue(ctx, vo);
                                JS_FreeValue(ctx, inp);
                                goto done;
                            }
                            cto = 1;
                            cvo = JS_GetException(ctx);
                        }
                        if (cti != cto)
                            ceq = 0;
                        else if (cti && cto)
                            ceq = 1;
                        else if (JS_IsFunction(ctx, cmp_fn)) {
                            JSValueConst cargs[2] = { cvi, cvo };
                            JSValue cr = JS_Call(ctx, cmp_fn, JS_UNDEFINED, 2, cargs);
                            ceq = !JS_IsException(cr) && JS_ToBool(ctx, cr) > 0;
                            if (JS_IsException(cr))
                                (void)dyn_test_clear_exc(ctx);
                            JS_FreeValue(ctx, cr);
                        } else {
                            ceq = dyn_test_deep_eq(ctx, cvi, cvo, NULL, 0, NULL, 0);
                        }
                        if (!ceq) {
                            JS_FreeValue(ctx, best);
                            best = cand;
                            JS_FreeValue(ctx, vi);
                            JS_FreeValue(ctx, vo);
                            vi = cvi;
                            vo = cvo;
                            ti = cti;
                            to = cto;
                            shrinks++;
                            improved = 1;
                            break;
                        }
                        JS_FreeValue(ctx, cvi);
                        JS_FreeValue(ctx, cvo);
                        JS_FreeValue(ctx, cand);
                    }
                    JS_FreeValue(ctx, cands);
                    if (!improved)
                        break;
                }
            }
            {
                JSValue sb = dyn_test_show_val(ctx, best);
                JSValue svi = dyn_test_show_val(ctx, vi);
                JSValue svo = dyn_test_show_val(ctx, vo);
                const char* cb = JS_IsException(sb) ? "?" : JS_ToCString(ctx, sb);
                const char* cvi = JS_IsException(svi) ? "?" : JS_ToCString(ctx, svi);
                const char* cvo = JS_IsException(svo) ? "?" : JS_ToCString(ctx, svo);
                char buf[768];
                snprintf(buf, sizeof(buf),
                    "differential mismatch (seed=%lld, trial=%lld, shrinks=%d): input=%s, impl=%s%s, oracle=%s%s",
                    (long long)seed, (long long)t, shrinks, cb ? cb : "?",
                    ti ? "THREW " : "", cvi ? cvi : "?",
                    to ? "THREW " : "", cvo ? cvo : "?");
                dyn_test_assert_fail(ctx, a, buf);
                if (cb && !JS_IsException(sb))
                    JS_FreeCString(ctx, cb);
                if (cvi && !JS_IsException(svi))
                    JS_FreeCString(ctx, cvi);
                if (cvo && !JS_IsException(svo))
                    JS_FreeCString(ctx, cvo);
                JS_FreeValue(ctx, sb);
                JS_FreeValue(ctx, svi);
                JS_FreeValue(ctx, svo);
            }
            JS_FreeValue(ctx, best);
            JS_FreeValue(ctx, vi);
            JS_FreeValue(ctx, vo);
            JS_FreeValue(ctx, inp);
            goto done;
        }
        a->passed++;
        JS_FreeValue(ctx, vi);
        JS_FreeValue(ctx, vo);
        JS_FreeValue(ctx, inp);
    }

done:
    JS_FreeValue(ctx, gfn);
    JS_FreeValue(ctx, sfn);
    JS_FreeValue(ctx, rng_obj);
    JS_FreeValue(ctx, impl);
    JS_FreeValue(ctx, oracle);
    JS_FreeValue(ctx, gen_obj);
    JS_FreeValue(ctx, cmp_fn);
    return JS_UNDEFINED;
}

static JSValue verify_state_machine(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_test_assert_t* a;
    JSValueConst opts;
    JSValue create_fn, model_fn, cmds, inv_fn, rng_obj;
    int64_t trials = 20, steps = 40, seed = 1, ncmds = 0, t, s;
    dyn_test_rng_t* r;
    (void)this_val;
    if (argc < 2 || !JS_IsObject(argv[1]))
        return JS_ThrowTypeError(ctx, "verify.stateMachine: expected (assert, opts)");
    a = assert_of(ctx, argv[0]);
    if (!a)
        return JS_EXCEPTION;
    opts = argv[1];
    create_fn = JS_GetPropertyStr(ctx, opts, "create");
    model_fn = JS_GetPropertyStr(ctx, opts, "model");
    cmds = JS_GetPropertyStr(ctx, opts, "commands");
    inv_fn = JS_GetPropertyStr(ctx, opts, "invariant");
    if (!JS_IsFunction(ctx, create_fn) || !JS_IsFunction(ctx, model_fn)
        || !JS_IsArray(ctx, cmds) || dyn_test_array_len(ctx, cmds, &ncmds) < 0 || ncmds <= 0) {
        JS_FreeValue(ctx, create_fn);
        JS_FreeValue(ctx, model_fn);
        JS_FreeValue(ctx, cmds);
        JS_FreeValue(ctx, inv_fn);
        return JS_ThrowTypeError(ctx, "verify.stateMachine: opts requires create, model, non-empty commands");
    }
    {
        JSValue tv = JS_GetPropertyStr(ctx, opts, "trials");
        JSValue stv = JS_GetPropertyStr(ctx, opts, "steps");
        JSValue sv = JS_GetPropertyStr(ctx, opts, "seed");
        if (!JS_IsUndefined(tv) && JS_ToInt64(ctx, &trials, tv) < 0)
            (void)dyn_test_clear_exc(ctx);
        if (!JS_IsUndefined(stv) && JS_ToInt64(ctx, &steps, stv) < 0)
            (void)dyn_test_clear_exc(ctx);
        if (!JS_IsUndefined(sv) && JS_ToInt64(ctx, &seed, sv) < 0)
            (void)dyn_test_clear_exc(ctx);
        JS_FreeValue(ctx, tv);
        JS_FreeValue(ctx, stv);
        JS_FreeValue(ctx, sv);
    }
    if (trials < 1)
        trials = 1;
    if (steps < 1)
        steps = 1;

    r = (dyn_test_rng_t*)malloc(sizeof(*r));
    if (!r) {
        JS_FreeValue(ctx, create_fn);
        JS_FreeValue(ctx, model_fn);
        JS_FreeValue(ctx, cmds);
        JS_FreeValue(ctx, inv_fn);
        return JS_ThrowOutOfMemory(ctx);
    }
    dyn_test_rng_seed(r, (uint64_t)seed);
    rng_obj = JS_NewObjectClass(ctx, (int)dyn_test_rng_class_id);
    if (JS_IsException(rng_obj)) {
        free(r);
        JS_FreeValue(ctx, create_fn);
        JS_FreeValue(ctx, model_fn);
        JS_FreeValue(ctx, cmds);
        JS_FreeValue(ctx, inv_fn);
        return JS_EXCEPTION;
    }
    JS_SetOpaque(rng_obj, r);

    for (t = 0; t < trials; t++) {
        JSValue sut = JS_Call(ctx, create_fn, JS_UNDEFINED, 0, NULL);
        JSValue ref = JS_Call(ctx, model_fn, JS_UNDEFINED, 0, NULL);
        if (JS_IsException(sut) || JS_IsException(ref)) {
            JS_FreeValue(ctx, sut);
            JS_FreeValue(ctx, ref);
            JS_FreeValue(ctx, rng_obj);
            JS_FreeValue(ctx, create_fn);
            JS_FreeValue(ctx, model_fn);
            JS_FreeValue(ctx, cmds);
            JS_FreeValue(ctx, inv_fn);
            return JS_EXCEPTION;
        }
        for (s = 0; s < steps; s++) {
            uint32_t ci = (uint32_t)dyn_test_rng_range(r, 0, ncmds - 1);
            JSValue cmd = JS_GetPropertyUint32(ctx, cmds, ci);
            JSValue run_fn = JS_GetPropertyStr(ctx, cmd, "run");
            JSValue name_v = JS_GetPropertyStr(ctx, cmd, "name");
            JSValueConst cargs[4] = { sut, ref, rng_obj, argv[0] };
            int before_fail = a->failed;
            JSValue res = JS_Call(ctx, run_fn, cmd, 4, cargs);
            if (JS_IsException(res)) {
                if (JS_HasUncatchableException(ctx)) {
                    JS_FreeValue(ctx, name_v);
                    JS_FreeValue(ctx, run_fn);
                    JS_FreeValue(ctx, cmd);
                    JS_FreeValue(ctx, sut);
                    JS_FreeValue(ctx, ref);
                    goto sm_done;
                }
                JSValue exc = JS_GetException(ctx);
                const char* cname = JS_IsString(name_v) ? JS_ToCString(ctx, name_v) : NULL;
                JSValue se = dyn_test_show_val(ctx, exc);
                const char* ce = JS_IsException(se) ? "?" : JS_ToCString(ctx, se);
                char buf[512];
                snprintf(buf, sizeof(buf), "stateMachine (seed=%lld, trial=%lld, step=%lld, cmd=%s) threw: %s",
                    (long long)seed, (long long)t, (long long)s, cname ? cname : "?", ce ? ce : "?");
                dyn_test_assert_fail(ctx, a, buf);
                if (cname)
                    JS_FreeCString(ctx, cname);
                if (ce && !JS_IsException(se))
                    JS_FreeCString(ctx, ce);
                JS_FreeValue(ctx, se);
                JS_FreeValue(ctx, exc);
                JS_FreeValue(ctx, name_v);
                JS_FreeValue(ctx, run_fn);
                JS_FreeValue(ctx, cmd);
                JS_FreeValue(ctx, sut);
                JS_FreeValue(ctx, ref);
                goto sm_done;
            }
            JS_FreeValue(ctx, res);
            if (a->failed > before_fail) {
                JS_FreeValue(ctx, name_v);
                JS_FreeValue(ctx, run_fn);
                JS_FreeValue(ctx, cmd);
                JS_FreeValue(ctx, sut);
                JS_FreeValue(ctx, ref);
                goto sm_done;
            }
            if (JS_IsFunction(ctx, inv_fn)) {
                JSValueConst iargs[3] = { sut, ref, argv[0] };
                JSValue ir = JS_Call(ctx, inv_fn, JS_UNDEFINED, 3, iargs);
                if (JS_IsException(ir)) {
                    if (JS_HasUncatchableException(ctx)) {
                        JS_FreeValue(ctx, name_v);
                        JS_FreeValue(ctx, run_fn);
                        JS_FreeValue(ctx, cmd);
                        JS_FreeValue(ctx, sut);
                        JS_FreeValue(ctx, ref);
                        goto sm_done;
                    }
                    JSValue exc = JS_GetException(ctx);
                    JSValue se = dyn_test_show_val(ctx, exc);
                    const char* ce = JS_IsException(se) ? "?" : JS_ToCString(ctx, se);
                    char buf[512];
                    snprintf(buf, sizeof(buf), "stateMachine invariant failed (seed=%lld, trial=%lld, step=%lld): %s",
                        (long long)seed, (long long)t, (long long)s, ce ? ce : "?");
                    dyn_test_assert_fail(ctx, a, buf);
                    if (ce && !JS_IsException(se))
                        JS_FreeCString(ctx, ce);
                    JS_FreeValue(ctx, se);
                    JS_FreeValue(ctx, exc);
                    JS_FreeValue(ctx, name_v);
                    JS_FreeValue(ctx, run_fn);
                    JS_FreeValue(ctx, cmd);
                    JS_FreeValue(ctx, sut);
                    JS_FreeValue(ctx, ref);
                    goto sm_done;
                }
                JS_FreeValue(ctx, ir);
            }
            JS_FreeValue(ctx, name_v);
            JS_FreeValue(ctx, run_fn);
            JS_FreeValue(ctx, cmd);
            if (a->failed > before_fail) {
                JS_FreeValue(ctx, sut);
                JS_FreeValue(ctx, ref);
                goto sm_done;
            }
        }
        a->passed++;
        JS_FreeValue(ctx, sut);
        JS_FreeValue(ctx, ref);
    }

sm_done:
    JS_FreeValue(ctx, rng_obj);
    JS_FreeValue(ctx, create_fn);
    JS_FreeValue(ctx, model_fn);
    JS_FreeValue(ctx, cmds);
    JS_FreeValue(ctx, inv_fn);
    return JS_UNDEFINED;
}

static JSValue verify_prototype_integrity(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const ctors[7] = { "Object", "Array", "String", "Number", "Function", "Map", "Set" };
    dyn_test_assert_t* a;
    uint32_t before[7] = { 0 };
    JSValue global;
    int i;
    JSValue r;
    (void)this_val;
    if (argc < 2 || !JS_IsFunction(ctx, argv[1]))
        return JS_ThrowTypeError(ctx, "verify.prototypeIntegrity: expected (assert, fn)");
    a = assert_of(ctx, argv[0]);
    if (!a)
        return JS_EXCEPTION;
    global = JS_GetGlobalObject(ctx);
    for (i = 0; i < 7; i++) {
        JSValue c = JS_GetPropertyStr(ctx, global, ctors[i]);
        JSValue p = JS_GetPropertyStr(ctx, c, "prototype");
        JSPropertyEnum* ks = NULL;
        uint32_t n = 0, j;
        if (JS_IsObject(p) && JS_GetOwnPropertyNames(ctx, &ks, &n, p, JS_GPN_STRING_MASK | JS_GPN_SYMBOL_MASK) == 0) {
            before[i] = n;
            for (j = 0; j < n; j++)
                JS_FreeAtom(ctx, ks[j].atom);
            js_free(ctx, ks);
        }
        JS_FreeValue(ctx, p);
        JS_FreeValue(ctx, c);
    }
    r = JS_Call(ctx, argv[1], JS_UNDEFINED, 0, NULL);
    if (JS_IsException(r)) {
        JS_FreeValue(ctx, global);
        return JS_EXCEPTION;
    }
    JS_FreeValue(ctx, r);
    for (i = 0; i < 7; i++) {
        JSValue c = JS_GetPropertyStr(ctx, global, ctors[i]);
        JSValue p = JS_GetPropertyStr(ctx, c, "prototype");
        JSPropertyEnum* ks = NULL;
        uint32_t n = 0, j;
        if (JS_IsObject(p) && JS_GetOwnPropertyNames(ctx, &ks, &n, p, JS_GPN_STRING_MASK | JS_GPN_SYMBOL_MASK) == 0) {
            if (n != before[i]) {
                char buf[192];
                snprintf(buf, sizeof(buf), "%s.prototype own key count changed (%u -> %u)",
                    ctors[i], before[i], n);
                dyn_test_assert_fail(ctx, a, buf);
            } else {
                a->passed++;
            }
            for (j = 0; j < n; j++)
                JS_FreeAtom(ctx, ks[j].atom);
            js_free(ctx, ks);
        }
        JS_FreeValue(ctx, p);
        JS_FreeValue(ctx, c);
    }
    JS_FreeValue(ctx, global);
    return JS_UNDEFINED;
}

static JSValue verify_no_leak(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_test_assert_t* a;
    int64_t warmup = 20, iters = 200, max_growth = 8LL << 20, i;
    uint64_t r0, r1;
    (void)this_val;
    if (argc < 2 || !JS_IsFunction(ctx, argv[1]))
        return JS_ThrowTypeError(ctx, "verify.noLeak: expected (assert, fn, opts?)");
    a = assert_of(ctx, argv[0]);
    if (!a)
        return JS_EXCEPTION;
    if (argc >= 3 && JS_IsObject(argv[2])) {
        JSValue v;
        v = JS_GetPropertyStr(ctx, argv[2], "warmup");
        if (!JS_IsUndefined(v) && JS_ToInt64(ctx, &warmup, v) < 0) {
            JS_FreeValue(ctx, v);
            return JS_EXCEPTION;
        }
        JS_FreeValue(ctx, v);
        v = JS_GetPropertyStr(ctx, argv[2], "iters");
        if (!JS_IsUndefined(v) && JS_ToInt64(ctx, &iters, v) < 0) {
            JS_FreeValue(ctx, v);
            return JS_EXCEPTION;
        }
        JS_FreeValue(ctx, v);
        v = JS_GetPropertyStr(ctx, argv[2], "maxGrowthBytes");
        if (!JS_IsUndefined(v) && JS_ToInt64(ctx, &max_growth, v) < 0) {
            JS_FreeValue(ctx, v);
            return JS_EXCEPTION;
        }
        JS_FreeValue(ctx, v);
    }
    for (i = 0; i < warmup; i++) {
        JSValue r = JS_Call(ctx, argv[1], JS_UNDEFINED, 0, NULL);
        if (JS_IsException(r))
            return JS_EXCEPTION;
        JS_FreeValue(ctx, r);
    }
    JS_RunGC(JS_GetRuntime(ctx));
    r0 = dyn_test_rss_bytes();
    for (i = 0; i < iters; i++) {
        JSValue r = JS_Call(ctx, argv[1], JS_UNDEFINED, 0, NULL);
        if (JS_IsException(r))
            return JS_EXCEPTION;
        JS_FreeValue(ctx, r);
    }
    JS_RunGC(JS_GetRuntime(ctx));
    r1 = dyn_test_rss_bytes();
    if (r1 > r0 && (int64_t)(r1 - r0) > max_growth) {
        char buf[256];
        snprintf(buf, sizeof(buf), "RSS grew by %llu bytes over %lld iters (limit %lld bytes)",
            (unsigned long long)(r1 - r0), (long long)iters, (long long)max_growth);
        dyn_test_assert_fail(ctx, a, buf);
    } else {
        a->passed++;
    }
    return JS_UNDEFINED;
}

static JSValue make_seeded_rng(JSContext* ctx, int64_t seed)
{
    dyn_test_rng_t* r = (dyn_test_rng_t*)malloc(sizeof(*r));
    JSValue rng_obj;
    if (!r)
        return JS_ThrowOutOfMemory(ctx);
    dyn_test_rng_seed(r, (uint64_t)seed);
    rng_obj = JS_NewObjectClass(ctx, (int)dyn_test_rng_class_id);
    if (JS_IsException(rng_obj)) {
        free(r);
        return JS_EXCEPTION;
    }
    JS_SetOpaque(rng_obj, r);
    return rng_obj;
}

static JSValue verify_roundtrip(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_test_assert_t* a;
    JSValue enc, dec, gen_obj, cmp_fn, gfn, rng_obj;
    int64_t trials = 100, seed = 1, t;
    (void)this_val;
    if (argc < 2 || !JS_IsObject(argv[1]))
        return JS_ThrowTypeError(ctx, "verify.roundtrip: expected (assert, opts)");
    a = assert_of(ctx, argv[0]);
    if (!a)
        return JS_EXCEPTION;
    enc = JS_GetPropertyStr(ctx, argv[1], "encode");
    dec = JS_GetPropertyStr(ctx, argv[1], "decode");
    gen_obj = JS_GetPropertyStr(ctx, argv[1], "gen");
    cmp_fn = JS_GetPropertyStr(ctx, argv[1], "compare");
    if (!JS_IsFunction(ctx, enc) || !JS_IsFunction(ctx, dec) || !JS_IsObject(gen_obj)) {
        JS_FreeValue(ctx, enc);
        JS_FreeValue(ctx, dec);
        JS_FreeValue(ctx, gen_obj);
        JS_FreeValue(ctx, cmp_fn);
        return JS_ThrowTypeError(ctx, "verify.roundtrip: opts requires encode, decode, gen");
    }
    {
        JSValue tv = JS_GetPropertyStr(ctx, argv[1], "trials");
        JSValue sv = JS_GetPropertyStr(ctx, argv[1], "seed");
        if (!JS_IsUndefined(tv) && JS_ToInt64(ctx, &trials, tv) < 0)
            (void)dyn_test_clear_exc(ctx);
        if (!JS_IsUndefined(sv) && JS_ToInt64(ctx, &seed, sv) < 0)
            (void)dyn_test_clear_exc(ctx);
        JS_FreeValue(ctx, tv);
        JS_FreeValue(ctx, sv);
    }
    if (trials < 1)
        trials = 1;
    rng_obj = make_seeded_rng(ctx, seed);
    gfn = JS_GetPropertyStr(ctx, gen_obj, "generate");
    if (JS_IsException(rng_obj) || !JS_IsFunction(ctx, gfn)) {
        JS_FreeValue(ctx, gfn);
        JS_FreeValue(ctx, rng_obj);
        JS_FreeValue(ctx, enc);
        JS_FreeValue(ctx, dec);
        JS_FreeValue(ctx, gen_obj);
        JS_FreeValue(ctx, cmp_fn);
        return JS_IsException(rng_obj) ? JS_EXCEPTION : JS_ThrowTypeError(ctx, "verify.roundtrip: invalid gen");
    }
    for (t = 0; t < trials; t++) {
        JSValue inp = JS_Call(ctx, gfn, gen_obj, 1, (JSValueConst*)&rng_obj);
        JSValue mid, out;
        int eq;
        if (JS_IsException(inp))
            break;
        mid = JS_Call(ctx, enc, JS_UNDEFINED, 1, (JSValueConst*)&inp);
        if (JS_IsException(mid)) {
            if (JS_HasUncatchableException(ctx)) {
                JS_FreeValue(ctx, inp);
                break;
            }
            JSValue exc = JS_GetException(ctx);
            JSValue se = dyn_test_show_val(ctx, exc);
            const char* ce = JS_ToCString(ctx, se);
            char buf[384];
            snprintf(buf, sizeof(buf), "roundtrip encode threw (seed=%lld, trial=%lld): %s",
                (long long)seed, (long long)t, ce ? ce : "?");
            dyn_test_assert_fail(ctx, a, buf);
            if (ce)
                JS_FreeCString(ctx, ce);
            JS_FreeValue(ctx, se);
            JS_FreeValue(ctx, exc);
            JS_FreeValue(ctx, inp);
            break;
        }
        out = JS_Call(ctx, dec, JS_UNDEFINED, 1, (JSValueConst*)&mid);
        JS_FreeValue(ctx, mid);
        if (JS_IsException(out)) {
            if (JS_HasUncatchableException(ctx)) {
                JS_FreeValue(ctx, inp);
                break;
            }
            JSValue exc = JS_GetException(ctx);
            JSValue se = dyn_test_show_val(ctx, exc);
            const char* ce = JS_IsException(se) ? NULL : JS_ToCString(ctx, se);
            char buf[384];
            if (!ce && !JS_IsException(se))
                (void)dyn_test_clear_exc(ctx);
            snprintf(buf, sizeof(buf), "roundtrip decode threw (seed=%lld, trial=%lld): %s",
                (long long)seed, (long long)t, ce ? ce : "?");
            dyn_test_assert_fail(ctx, a, buf);
            if (ce)
                JS_FreeCString(ctx, ce);
            JS_FreeValue(ctx, se);
            JS_FreeValue(ctx, exc);
            JS_FreeValue(ctx, inp);
            break;
        }
        if (JS_IsFunction(ctx, cmp_fn)) {
            JSValueConst cargs[2] = { out, inp };
            JSValue cr = JS_Call(ctx, cmp_fn, JS_UNDEFINED, 2, cargs);
            eq = !JS_IsException(cr) && JS_ToBool(ctx, cr) > 0;
            if (JS_IsException(cr))
                (void)dyn_test_clear_exc(ctx);
            JS_FreeValue(ctx, cr);
        } else {
            eq = dyn_test_deep_eq(ctx, out, inp, NULL, 0, NULL, 0);
        }
        if (!eq) {
            JSValue si = dyn_test_show_val(ctx, inp);
            JSValue so = dyn_test_show_val(ctx, out);
            const char* ci = JS_IsException(si) ? NULL : JS_ToCString(ctx, si);
            const char* co = NULL;
            char buf[512];
            if (!ci && !JS_IsException(si))
                (void)dyn_test_clear_exc(ctx);
            co = JS_IsException(so) ? NULL : JS_ToCString(ctx, so);
            if (!co && !JS_IsException(so))
                (void)dyn_test_clear_exc(ctx);
            snprintf(buf, sizeof(buf), "roundtrip mismatch (seed=%lld, trial=%lld): got %s, expected %s",
                (long long)seed, (long long)t, co ? co : "?", ci ? ci : "?");
            dyn_test_assert_fail(ctx, a, buf);
            if (ci)
                JS_FreeCString(ctx, ci);
            if (co)
                JS_FreeCString(ctx, co);
            JS_FreeValue(ctx, si);
            JS_FreeValue(ctx, so);
            JS_FreeValue(ctx, out);
            JS_FreeValue(ctx, inp);
            break;
        }
        a->passed++;
        JS_FreeValue(ctx, out);
        JS_FreeValue(ctx, inp);
    }
    JS_FreeValue(ctx, gfn);
    JS_FreeValue(ctx, rng_obj);
    JS_FreeValue(ctx, enc);
    JS_FreeValue(ctx, dec);
    JS_FreeValue(ctx, gen_obj);
    JS_FreeValue(ctx, cmp_fn);
    return JS_HasUncatchableException(ctx) ? JS_EXCEPTION : JS_UNDEFINED;
}

static JSValue verify_idempotent(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_test_assert_t* a;
    JSValue fn, gen_obj, gfn, rng_obj;
    int64_t trials = 100, seed = 1, t;
    (void)this_val;
    if (argc < 2 || !JS_IsObject(argv[1]))
        return JS_ThrowTypeError(ctx, "verify.idempotent: expected (assert, opts)");
    a = assert_of(ctx, argv[0]);
    if (!a)
        return JS_EXCEPTION;
    fn = JS_GetPropertyStr(ctx, argv[1], "fn");
    gen_obj = JS_GetPropertyStr(ctx, argv[1], "gen");
    if (!JS_IsFunction(ctx, fn) || !JS_IsObject(gen_obj)) {
        JS_FreeValue(ctx, fn);
        JS_FreeValue(ctx, gen_obj);
        return JS_ThrowTypeError(ctx, "verify.idempotent: opts requires fn, gen");
    }
    {
        JSValue tv = JS_GetPropertyStr(ctx, argv[1], "trials");
        JSValue sv = JS_GetPropertyStr(ctx, argv[1], "seed");
        if (!JS_IsUndefined(tv) && JS_ToInt64(ctx, &trials, tv) < 0)
            (void)dyn_test_clear_exc(ctx);
        if (!JS_IsUndefined(sv) && JS_ToInt64(ctx, &seed, sv) < 0)
            (void)dyn_test_clear_exc(ctx);
        JS_FreeValue(ctx, tv);
        JS_FreeValue(ctx, sv);
    }
    if (trials < 1)
        trials = 1;
    rng_obj = make_seeded_rng(ctx, seed);
    gfn = JS_GetPropertyStr(ctx, gen_obj, "generate");
    if (JS_IsException(rng_obj) || !JS_IsFunction(ctx, gfn)) {
        JS_FreeValue(ctx, gfn);
        JS_FreeValue(ctx, rng_obj);
        JS_FreeValue(ctx, fn);
        JS_FreeValue(ctx, gen_obj);
        return JS_IsException(rng_obj) ? JS_EXCEPTION : JS_ThrowTypeError(ctx, "verify.idempotent: invalid gen");
    }
    for (t = 0; t < trials; t++) {
        JSValue x = JS_Call(ctx, gfn, gen_obj, 1, (JSValueConst*)&rng_obj);
        JSValue y1, y2;
        if (JS_IsException(x))
            break;
        y1 = JS_Call(ctx, fn, JS_UNDEFINED, 1, (JSValueConst*)&x);
        if (JS_IsException(y1)) {
            JS_FreeValue(ctx, x);
            break;
        }
        y2 = JS_Call(ctx, fn, JS_UNDEFINED, 1, (JSValueConst*)&y1);
        if (JS_IsException(y2)) {
            JS_FreeValue(ctx, y1);
            JS_FreeValue(ctx, x);
            break;
        }
        if (!dyn_test_deep_eq(ctx, y2, y1, NULL, 0, NULL, 0)) {
            char buf[256];
            snprintf(buf, sizeof(buf), "idempotence failed: fn(fn(x)) !== fn(x) (seed=%lld, trial=%lld)",
                (long long)seed, (long long)t);
            dyn_test_assert_fail(ctx, a, buf);
            JS_FreeValue(ctx, y2);
            JS_FreeValue(ctx, y1);
            JS_FreeValue(ctx, x);
            break;
        }
        a->passed++;
        JS_FreeValue(ctx, y2);
        JS_FreeValue(ctx, y1);
        JS_FreeValue(ctx, x);
    }
    JS_FreeValue(ctx, gfn);
    JS_FreeValue(ctx, rng_obj);
    JS_FreeValue(ctx, fn);
    JS_FreeValue(ctx, gen_obj);
    return JS_HasException(ctx) ? JS_EXCEPTION : JS_UNDEFINED;
}

static int call_cmp_sgn(JSContext* ctx, JSValueConst cmp, JSValueConst x, JSValueConst y, int* out_sgn)
{
    JSValueConst args[2] = { x, y };
    JSValue r = JS_Call(ctx, cmp, JS_UNDEFINED, 2, args);
    double d = 0.0;
    if (JS_IsException(r))
        return -1;
    if (JS_ToFloat64(ctx, &d, r) < 0) {
        JS_FreeValue(ctx, r);
        return -1;
    }
    JS_FreeValue(ctx, r);
    *out_sgn = (d < 0.0) ? -1 : (d > 0.0 ? 1 : 0);
    return 0;
}

static JSValue verify_order(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_test_assert_t* a;
    JSValue cmp, gen_obj, gfn, rng_obj;
    int64_t trials = 100, seed = 1, t;
    (void)this_val;
    if (argc < 2 || !JS_IsObject(argv[1]))
        return JS_ThrowTypeError(ctx, "verify.order: expected (assert, opts)");
    a = assert_of(ctx, argv[0]);
    if (!a)
        return JS_EXCEPTION;
    cmp = JS_GetPropertyStr(ctx, argv[1], "compare");
    gen_obj = JS_GetPropertyStr(ctx, argv[1], "gen");
    if (!JS_IsFunction(ctx, cmp) || !JS_IsObject(gen_obj)) {
        JS_FreeValue(ctx, cmp);
        JS_FreeValue(ctx, gen_obj);
        return JS_ThrowTypeError(ctx, "verify.order: opts requires compare, gen");
    }
    {
        JSValue tv = JS_GetPropertyStr(ctx, argv[1], "trials");
        JSValue sv = JS_GetPropertyStr(ctx, argv[1], "seed");
        if (!JS_IsUndefined(tv) && JS_ToInt64(ctx, &trials, tv) < 0)
            (void)dyn_test_clear_exc(ctx);
        if (!JS_IsUndefined(sv) && JS_ToInt64(ctx, &seed, sv) < 0)
            (void)dyn_test_clear_exc(ctx);
        JS_FreeValue(ctx, tv);
        JS_FreeValue(ctx, sv);
    }
    if (trials < 1)
        trials = 1;
    rng_obj = make_seeded_rng(ctx, seed);
    gfn = JS_GetPropertyStr(ctx, gen_obj, "generate");
    if (JS_IsException(rng_obj) || !JS_IsFunction(ctx, gfn)) {
        JS_FreeValue(ctx, gfn);
        JS_FreeValue(ctx, rng_obj);
        JS_FreeValue(ctx, cmp);
        JS_FreeValue(ctx, gen_obj);
        return JS_IsException(rng_obj) ? JS_EXCEPTION : JS_ThrowTypeError(ctx, "verify.order: invalid gen");
    }
    for (t = 0; t < trials; t++) {
        JSValue x = JS_Call(ctx, gfn, gen_obj, 1, (JSValueConst*)&rng_obj);
        JSValue y = JS_Call(ctx, gfn, gen_obj, 1, (JSValueConst*)&rng_obj);
        JSValue z = JS_Call(ctx, gfn, gen_obj, 1, (JSValueConst*)&rng_obj);
        int xx = 0, xy = 0, yx = 0, yz = 0, xz = 0;
        if (JS_IsException(x) || JS_IsException(y) || JS_IsException(z)
            || call_cmp_sgn(ctx, cmp, x, x, &xx) < 0
            || call_cmp_sgn(ctx, cmp, x, y, &xy) < 0
            || call_cmp_sgn(ctx, cmp, y, x, &yx) < 0
            || call_cmp_sgn(ctx, cmp, y, z, &yz) < 0
            || call_cmp_sgn(ctx, cmp, x, z, &xz) < 0) {
            JS_FreeValue(ctx, x);
            JS_FreeValue(ctx, y);
            JS_FreeValue(ctx, z);
            break;
        }
        if (xx != 0) {
            dyn_test_assert_fail(ctx, a, "order law failed: reflexivity compare(x, x) !== 0");
            JS_FreeValue(ctx, x);
            JS_FreeValue(ctx, y);
            JS_FreeValue(ctx, z);
            break;
        }
        if (xy != -yx) {
            dyn_test_assert_fail(ctx, a, "order law failed: antisymmetry sgn(compare(x, y)) !== -sgn(compare(y, x))");
            JS_FreeValue(ctx, x);
            JS_FreeValue(ctx, y);
            JS_FreeValue(ctx, z);
            break;
        }
        if (xy <= 0 && yz <= 0 && xz > 0) {
            dyn_test_assert_fail(ctx, a, "order law failed: transitivity x <= y <= z but x > z");
            JS_FreeValue(ctx, x);
            JS_FreeValue(ctx, y);
            JS_FreeValue(ctx, z);
            break;
        }
        a->passed++;
        JS_FreeValue(ctx, x);
        JS_FreeValue(ctx, y);
        JS_FreeValue(ctx, z);
    }
    JS_FreeValue(ctx, gfn);
    JS_FreeValue(ctx, rng_obj);
    JS_FreeValue(ctx, cmp);
    JS_FreeValue(ctx, gen_obj);
    return JS_HasException(ctx) ? JS_EXCEPTION : JS_UNDEFINED;
}

static JSValue verify_metamorphic(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_test_assert_t* a;
    JSValue fn, xform, relate, gen_obj, gfn, rng_obj;
    int64_t trials = 100, seed = 1, t;
    (void)this_val;
    if (argc < 2 || !JS_IsObject(argv[1]))
        return JS_ThrowTypeError(ctx, "verify.metamorphic: expected (assert, opts)");
    a = assert_of(ctx, argv[0]);
    if (!a)
        return JS_EXCEPTION;
    fn = JS_GetPropertyStr(ctx, argv[1], "fn");
    xform = JS_GetPropertyStr(ctx, argv[1], "transform");
    relate = JS_GetPropertyStr(ctx, argv[1], "relate");
    gen_obj = JS_GetPropertyStr(ctx, argv[1], "gen");
    if (!JS_IsFunction(ctx, fn) || !JS_IsFunction(ctx, xform) || !JS_IsFunction(ctx, relate) || !JS_IsObject(gen_obj)) {
        JS_FreeValue(ctx, fn);
        JS_FreeValue(ctx, xform);
        JS_FreeValue(ctx, relate);
        JS_FreeValue(ctx, gen_obj);
        return JS_ThrowTypeError(ctx, "verify.metamorphic: opts requires fn, transform, relate, gen");
    }
    {
        JSValue tv = JS_GetPropertyStr(ctx, argv[1], "trials");
        JSValue sv = JS_GetPropertyStr(ctx, argv[1], "seed");
        if (!JS_IsUndefined(tv) && JS_ToInt64(ctx, &trials, tv) < 0)
            (void)dyn_test_clear_exc(ctx);
        if (!JS_IsUndefined(sv) && JS_ToInt64(ctx, &seed, sv) < 0)
            (void)dyn_test_clear_exc(ctx);
        JS_FreeValue(ctx, tv);
        JS_FreeValue(ctx, sv);
    }
    if (trials < 1)
        trials = 1;
    rng_obj = make_seeded_rng(ctx, seed);
    gfn = JS_GetPropertyStr(ctx, gen_obj, "generate");
    if (JS_IsException(rng_obj) || !JS_IsFunction(ctx, gfn)) {
        JS_FreeValue(ctx, gfn);
        JS_FreeValue(ctx, rng_obj);
        JS_FreeValue(ctx, fn);
        JS_FreeValue(ctx, xform);
        JS_FreeValue(ctx, relate);
        JS_FreeValue(ctx, gen_obj);
        return JS_IsException(rng_obj) ? JS_EXCEPTION : JS_ThrowTypeError(ctx, "verify.metamorphic: invalid gen");
    }
    for (t = 0; t < trials; t++) {
        JSValue x = JS_Call(ctx, gfn, gen_obj, 1, (JSValueConst*)&rng_obj);
        JSValue tx, y1, y2, rv;
        int ok;
        if (JS_IsException(x))
            break;
        tx = JS_Call(ctx, xform, JS_UNDEFINED, 1, (JSValueConst*)&x);
        y1 = JS_Call(ctx, fn, JS_UNDEFINED, 1, (JSValueConst*)&x);
        y2 = JS_IsException(tx) ? JS_EXCEPTION : JS_Call(ctx, fn, JS_UNDEFINED, 1, (JSValueConst*)&tx);
        if (JS_IsException(tx) || JS_IsException(y1) || JS_IsException(y2)) {
            JS_FreeValue(ctx, tx);
            JS_FreeValue(ctx, y1);
            JS_FreeValue(ctx, y2);
            JS_FreeValue(ctx, x);
            break;
        }
        {
            JSValueConst rargs[4] = { y1, y2, x, tx };
            rv = JS_Call(ctx, relate, JS_UNDEFINED, 4, rargs);
        }
        ok = !JS_IsException(rv) && JS_ToBool(ctx, rv) > 0;
        if (JS_IsException(rv))
            (void)dyn_test_clear_exc(ctx);
        JS_FreeValue(ctx, rv);
        JS_FreeValue(ctx, tx);
        JS_FreeValue(ctx, y1);
        JS_FreeValue(ctx, y2);
        JS_FreeValue(ctx, x);
        if (!ok) {
            char buf[256];
            snprintf(buf, sizeof(buf), "metamorphic relation failed (seed=%lld, trial=%lld)",
                (long long)seed, (long long)t);
            dyn_test_assert_fail(ctx, a, buf);
            break;
        }
        a->passed++;
    }
    JS_FreeValue(ctx, gfn);
    JS_FreeValue(ctx, rng_obj);
    JS_FreeValue(ctx, fn);
    JS_FreeValue(ctx, xform);
    JS_FreeValue(ctx, relate);
    JS_FreeValue(ctx, gen_obj);
    return JS_HasException(ctx) ? JS_EXCEPTION : JS_UNDEFINED;
}

static JSValue verify_rejects_all(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dyn_test_assert_t* a;
    JSValueConst fn, want;
    int64_t len = 0, i;
    (void)this_val;
    if (argc < 3 || !JS_IsFunction(ctx, argv[1]) || !JS_IsArray(ctx, argv[2]))
        return JS_ThrowTypeError(ctx, "verify.rejectsAll: expected (assert, fn, badInputs, errMatcher?)");
    a = assert_of(ctx, argv[0]);
    if (!a)
        return JS_EXCEPTION;
    fn = argv[1];
    want = argc >= 4 ? argv[3] : JS_UNDEFINED;
    if (dyn_test_array_len(ctx, argv[2], &len) < 0)
        return JS_EXCEPTION;
    for (i = 0; i < len; i++) {
        JSValue* fe = NULL;
        uint32_t fc = 0;
        JSValue inp = (JS_GetFastArray(ctx, argv[2], &fe, &fc) && (uint64_t)i < (uint64_t)fc)
            ? JS_DupValue(ctx, fe[i])
            : JS_GetPropertyUint32(ctx, argv[2], (uint32_t)i);
        JSValue r = JS_Call(ctx, fn, JS_UNDEFINED, 1, (JSValueConst*)&inp);
        if (!JS_IsException(r)) {
            char buf[160];
            snprintf(buf, sizeof(buf), "rejectsAll: bad input #%lld did not throw", (long long)i);
            dyn_test_assert_fail(ctx, a, buf);
            JS_FreeValue(ctx, r);
        } else {
            if (JS_HasUncatchableException(ctx)) {
                JS_FreeValue(ctx, inp);
                return JS_EXCEPTION;
            }
            JSValue exc = JS_GetException(ctx);
            if (!dyn_test_err_matches(ctx, exc, want)) {
                char buf[160];
                snprintf(buf, sizeof(buf), "rejectsAll: bad input #%lld threw unexpected error", (long long)i);
                dyn_test_assert_fail(ctx, a, buf);
            } else {
                a->passed++;
            }
            JS_FreeValue(ctx, exc);
        }
        JS_FreeValue(ctx, inp);
    }
    return JS_UNDEFINED;
}

static const JSCFunctionListEntry verify_ns_funcs[] = {
    JS_CFUNC_DEF("hostileArgs", 2, verify_hostile_args),
    JS_CFUNC_DEF("boundaries", 3, verify_boundaries),
    JS_CFUNC_DEF("differential", 2, verify_differential),
    JS_CFUNC_DEF("stateMachine", 2, verify_state_machine),
    JS_CFUNC_DEF("prototypeIntegrity", 2, verify_prototype_integrity),
    JS_CFUNC_DEF("noLeak", 3, verify_no_leak),
    JS_CFUNC_DEF("roundtrip", 2, verify_roundtrip),
    JS_CFUNC_DEF("idempotent", 2, verify_idempotent),
    JS_CFUNC_DEF("order", 2, verify_order),
    JS_CFUNC_DEF("metamorphic", 2, verify_metamorphic),
    JS_CFUNC_DEF("rejectsAll", 4, verify_rejects_all),
};

int dyn_test_init_assert(JSContext* ctx, JSValue* out_deep_fn, JSValue* out_verify_ns)
{
    JSRuntime* rt = JS_GetRuntime(ctx);
    JSValue proto, deep_fn, vns;
    if (!dyn_test_assert_class_id) {
        if (!JS_NewClassID(&dyn_test_assert_class_id))
            return -1;
    }
    if (!JS_IsRegisteredClass(rt, dyn_test_assert_class_id)) {
        if (JS_NewClass(rt, dyn_test_assert_class_id, &test_assert_class) < 0)
            return -1;
    }
    proto = JS_NewObject(ctx);
    if (JS_IsException(proto))
        return -1;
    if (JS_SetPropertyFunctionList(ctx, proto, test_assert_proto, countof(test_assert_proto)) < 0) {
        JS_FreeValue(ctx, proto);
        return -1;
    }
    JS_SetClassProto(ctx, dyn_test_assert_class_id, proto);

    deep_fn = JS_NewCFunction(ctx, js_deep_equal, "deepEqual", 2);
    if (JS_IsException(deep_fn))
        return -1;
    vns = JS_NewObject(ctx);
    if (JS_IsException(vns)) {
        JS_FreeValue(ctx, deep_fn);
        return -1;
    }
    if (JS_SetPropertyFunctionList(ctx, vns, verify_ns_funcs, countof(verify_ns_funcs)) < 0) {
        JS_FreeValue(ctx, vns);
        JS_FreeValue(ctx, deep_fn);
        return -1;
    }
    *out_deep_fn = deep_fn;
    *out_verify_ns = vns;
    return 0;
}

#endif
