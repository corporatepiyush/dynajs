#include "mmapds-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_MMAPDS)

#include "core/mmapds/mds-ast.h"

MDS_DEFINE_STORE_OPS(mds_ast_ops, ast, MDS_OK);
static int mds_ast_ops_val_open(void* st) { return mds_ast_validate_open((ast_store_t*)st); }

#include <math.h>
#include <stdlib.h>

static JSClassID mds_ast_cid;

static const JSCFunctionListEntry mds_ast_proto[];
static const JSCFunctionListEntry mds_ast_static[];
static JSClassDef mds_ast_class = { "SyntaxTree", .finalizer = dyn_res_finalizer };

static JSValue mds_ast_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv);
static JSValue mds_ast_from_parents_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv);
static JSValue mds_ast_open_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv);

static const size_t mds_ast_proto_len = 31u;

static int mds_ast_ensure_class(JSContext* ctx)
{
    JSValue ctor = dyn_class_publish_full(ctx, &mds_ast_cid, &mds_ast_class, mds_ast_proto, (int)mds_ast_proto_len,
        mds_ast_static, 2, mds_ast_ctor, "SyntaxTree", -1, 1);
    if (JS_IsException(ctor))
        return -1;
    JS_FreeValue(ctx, ctor);
    return 0;
}

static int mds_ast_parse_node(JSContext* ctx, JSValueConst v, uint32_t n, int allow_none, uint32_t* out,
    const char* who)
{
    if (allow_none && JS_IsUndefined(v)) {
        *out = MDS_AST_NONE;
        return 0;
    }
    if (!JS_IsNumber(v)) {
        JS_ThrowTypeError(ctx, "%s: node must be a number", who);
        return -1;
    }
    double d = 0.0;
    if (JS_ToFloat64(ctx, &d, v) < 0)
        return -1;
    if (!isfinite(d) || d < 0.0 || d >= (double)n || d != floor(d)) {
        JS_ThrowRangeError(ctx, "%s: node out of range", who);
        return -1;
    }
    *out = (uint32_t)d;
    return 0;
}

static int mds_ast_parse_u32_opt(JSContext* ctx, JSValueConst v, const char* name, uint32_t* out, const char* who)
{
    if (!JS_IsNumber(v)) {
        JS_ThrowTypeError(ctx, "%s: %s must be a number", who, name);
        return -1;
    }
    double d = 0.0;
    if (JS_ToFloat64(ctx, &d, v) < 0)
        return -1;
    if (!isfinite(d) || d < 0.0 || d > 4294967295.0 || d != floor(d)) {
        JS_ThrowRangeError(ctx, "%s: %s must be an integer in [0, 2^32-1]", who, name);
        return -1;
    }
    *out = (uint32_t)d;
    return 0;
}

static int mds_ast_parse_kind(JSContext* ctx, ast_store_t* st, JSValueConst v, uint32_t* out, const char* who)
{
    const mds_ast_smeta_t* sm = (const mds_ast_smeta_t*)ast_store_smeta_const(st);
    if (JS_IsString(v)) {
        size_t slen = 0u;
        const char* s = JS_ToCStringLen(ctx, &slen, v);
        if (!s)
            return -1;
        uint32_t idx = 0u;
        int found = 0;
        int rc = mds_ast_find_name(st, 0, s, slen, &idx, &found);
        JS_FreeCString(ctx, s);
        if (rc != MDS_OK) {
            (void)mds_js_throw(ctx, rc, who);
            return -1;
        }
        if (!found) {
            JS_ThrowRangeError(ctx, "%s: unknown kind name", who);
            return -1;
        }
        *out = idx;
        return 0;
    }
    if (!JS_IsNumber(v)) {
        JS_ThrowTypeError(ctx, "%s: kind must be a number or string", who);
        return -1;
    }
    double d = 0.0;
    if (JS_ToFloat64(ctx, &d, v) < 0)
        return -1;
    if (!isfinite(d) || d < 0.0 || d >= (double)sm->nkinds || d != floor(d)) {
        JS_ThrowRangeError(ctx, "%s: kind out of range", who);
        return -1;
    }
    *out = (uint32_t)d;
    return 0;
}

static int mds_ast_parse_role(JSContext* ctx, ast_store_t* st, JSValueConst v, uint8_t* out, const char* who)
{
    const mds_ast_smeta_t* sm = (const mds_ast_smeta_t*)ast_store_smeta_const(st);
    if (JS_IsString(v)) {
        size_t slen = 0u;
        const char* s = JS_ToCStringLen(ctx, &slen, v);
        if (!s)
            return -1;
        uint32_t idx = 0u;
        int found = 0;
        int rc = mds_ast_find_name(st, 1, s, slen, &idx, &found);
        JS_FreeCString(ctx, s);
        if (rc != MDS_OK) {
            (void)mds_js_throw(ctx, rc, who);
            return -1;
        }
        if (!found) {
            JS_ThrowRangeError(ctx, "%s: unknown role name", who);
            return -1;
        }
        *out = (uint8_t)idx;
        return 0;
    }
    if (!JS_IsNumber(v)) {
        JS_ThrowTypeError(ctx, "%s: role must be a number or string", who);
        return -1;
    }
    double d = 0.0;
    if (JS_ToFloat64(ctx, &d, v) < 0)
        return -1;
    if (!isfinite(d) || d < 0.0 || d >= (double)sm->nroles || d != floor(d)) {
        JS_ThrowRangeError(ctx, "%s: role out of range", who);
        return -1;
    }
    *out = (uint8_t)d;
    return 0;
}

static int mds_ast_extract_names(JSContext* ctx, JSValueConst arr, uint32_t max_cnt, const char* what,
    const char*** out_strs, size_t** out_lens, uint32_t* out_n, const char* who)
{
    *out_strs = NULL;
    *out_lens = NULL;
    *out_n = 0u;
    if (!JS_IsArray(ctx, arr)) {
        JS_ThrowTypeError(ctx, "%s: %s must be an array of strings", who, what);
        return -1;
    }
    JSValue lv = JS_GetPropertyStr(ctx, arr, "length");
    uint32_t n = 0u;
    if (JS_IsException(lv) || JS_ToUint32(ctx, &n, lv) < 0) {
        JS_FreeValue(ctx, lv);
        return -1;
    }
    JS_FreeValue(ctx, lv);
    if (n > max_cnt) {
        JS_ThrowRangeError(ctx, "%s: at most %u %s", who, max_cnt, what);
        return -1;
    }
    const char** strs = (const char**)calloc(n ? (size_t)n : 1u, sizeof(char*));
    if (!strs) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    size_t* lens = (size_t*)calloc(n ? (size_t)n : 1u, sizeof(size_t));
    if (!lens) {
        free(strs);
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    JSValue* fast = NULL;
    uint32_t fast_n = 0u;
    int has_fast = JS_GetFastArray(ctx, arr, &fast, &fast_n);
    for (uint32_t i = 0; i < n; i++) {
        if (has_fast && i < fast_n && JS_IsString(fast[i])) {
            strs[i] = JS_ToCStringLen(ctx, &lens[i], fast[i]);
        } else {
            JSValue v = JS_GetPropertyUint32(ctx, arr, i);
            if (__builtin_expect(JS_IsException(v), 0))
                goto fail;
            if (__builtin_expect(!JS_IsString(v), 0)) {
                JS_FreeValue(ctx, v);
                JS_ThrowTypeError(ctx, "%s: %s[%u] must be a string", who, what, i);
                goto fail;
            }
            strs[i] = JS_ToCStringLen(ctx, &lens[i], v);
            JS_FreeValue(ctx, v);
            has_fast = JS_GetFastArray(ctx, arr, &fast, &fast_n);
        }
        if (__builtin_expect(!strs[i], 0))
            goto fail;
    }
    *out_strs = strs;
    *out_lens = lens;
    *out_n = n;
    return 0;

fail:
    for (uint32_t i = 0; i < n; i++) {
        if (strs[i])
            JS_FreeCString(ctx, strs[i]);
    }
    free(lens);
    free(strs);
    return -1;
}

static void mds_ast_free_names(JSContext* ctx, const char** strs, size_t* lens, uint32_t n)
{
    if (strs) {
        for (uint32_t i = 0; i < n; i++) {
            if (strs[i])
                JS_FreeCString(ctx, strs[i]);
        }
        free(strs);
    }
    free(lens);
}

static int mds_ast_parse_kind_set(JSContext* ctx, ast_store_t* st, JSValueConst v,
    uint64_t** out_bits, uint32_t* out_nwords, uint32_t* out_mode, uint16_t* out_single, const char* who)
{
    *out_bits = NULL;
    *out_nwords = 0u;
    *out_mode = 0u;
    *out_single = 0u;
    if (JS_IsUndefined(v))
        return 0;
    if (!JS_IsArray(ctx, v)) {
        uint32_t k = 0u;
        if (mds_ast_parse_kind(ctx, st, v, &k, who) < 0)
            return -1;
        *out_mode = 1u;
        *out_single = (uint16_t)k;
        return 0;
    }
    JSValue lv = JS_GetPropertyStr(ctx, v, "length");
    uint32_t len = 0u;
    if (JS_IsException(lv) || JS_ToUint32(ctx, &len, lv) < 0) {
        JS_FreeValue(ctx, lv);
        return -1;
    }
    JS_FreeValue(ctx, lv);
    if (len == 0u) {
        *out_mode = 3u;
        return 0;
    }
    if (len == 1u) {
        JSValue el = JS_GetPropertyUint32(ctx, v, 0u);
        if (JS_IsException(el))
            return -1;
        uint32_t k = 0u;
        int rc = mds_ast_parse_kind(ctx, st, el, &k, who);
        JS_FreeValue(ctx, el);
        if (rc < 0)
            return -1;
        *out_mode = 1u;
        *out_single = (uint16_t)k;
        return 0;
    }
    const mds_ast_smeta_t* sm = (const mds_ast_smeta_t*)ast_store_smeta_const(st);
    uint32_t nw = (sm->nkinds + 63u) >> 6;
    uint64_t* bits = (uint64_t*)calloc((size_t)(nw ? nw : 1u), sizeof(uint64_t));
    if (!bits) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    JSValue* fast = NULL;
    uint32_t fast_n = 0u;
    int has_fast = JS_GetFastArray(ctx, v, &fast, &fast_n);
    for (uint32_t i = 0; i < len; i++) {
        uint32_t k = 0u;
        int rc = 0;
        if (has_fast && i < fast_n && (JS_IsNumber(fast[i]) || JS_IsString(fast[i]))) {
            rc = mds_ast_parse_kind(ctx, st, fast[i], &k, who);
        } else {
            JSValue el = JS_GetPropertyUint32(ctx, v, i);
            if (__builtin_expect(JS_IsException(el), 0)) {
                free(bits);
                return -1;
            }
            rc = mds_ast_parse_kind(ctx, st, el, &k, who);
            JS_FreeValue(ctx, el);
            has_fast = JS_GetFastArray(ctx, v, &fast, &fast_n);
        }
        if (__builtin_expect(rc < 0, 0)) {
            free(bits);
            return -1;
        }
        bits[k >> 6] |= 1ull << (k & 63u);
    }
    *out_bits = bits;
    *out_nwords = nw;
    *out_mode = 2u;
    return 0;
}

static int mds_ast_parse_role_set(JSContext* ctx, ast_store_t* st, JSValueConst v,
    uint64_t role_bits[4], uint32_t* out_has_role, int* out_empty, const char* who)
{
    memset(role_bits, 0, 4u * sizeof(uint64_t));
    *out_has_role = 0u;
    *out_empty = 0;
    if (JS_IsUndefined(v))
        return 0;
    if (!JS_IsArray(ctx, v)) {
        uint8_t r = 0u;
        if (mds_ast_parse_role(ctx, st, v, &r, who) < 0)
            return -1;
        role_bits[r >> 6] |= 1ull << (r & 63u);
        *out_has_role = 1u;
        return 0;
    }
    JSValue lv = JS_GetPropertyStr(ctx, v, "length");
    uint32_t len = 0u;
    if (JS_IsException(lv) || JS_ToUint32(ctx, &len, lv) < 0) {
        JS_FreeValue(ctx, lv);
        return -1;
    }
    JS_FreeValue(ctx, lv);
    if (len == 0u) {
        *out_empty = 1;
        return 0;
    }
    JSValue* fast = NULL;
    uint32_t fast_n = 0u;
    int has_fast = JS_GetFastArray(ctx, v, &fast, &fast_n);
    for (uint32_t i = 0; i < len; i++) {
        uint8_t r = 0u;
        int rc = 0;
        if (has_fast && i < fast_n && (JS_IsNumber(fast[i]) || JS_IsString(fast[i]))) {
            rc = mds_ast_parse_role(ctx, st, fast[i], &r, who);
        } else {
            JSValue el = JS_GetPropertyUint32(ctx, v, i);
            if (__builtin_expect(JS_IsException(el), 0))
                return -1;
            rc = mds_ast_parse_role(ctx, st, el, &r, who);
            JS_FreeValue(ctx, el);
            has_fast = JS_GetFastArray(ctx, v, &fast, &fast_n);
        }
        if (__builtin_expect(rc < 0, 0))
            return -1;
        role_bits[r >> 6] |= 1ull << (r & 63u);
    }
    *out_has_role = 1u;
    return 0;
}

static JSValue mds_ast_build_js(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv, const char* who)
{
    if (argc != 1 || !JS_IsObject(argv[0]) || JS_IsNull(argv[0]) || JS_IsArray(ctx, argv[0]) || JS_IsFunction(ctx, argv[0]))
        return JS_ThrowTypeError(ctx, "%s: options object with columns and kinds is required", who);

    static const char* const col_keys[] = { "parent", "kind", "role", "order", "tok", "tokEnd", "value" };
    static const char* const opt_keys[] = { "columns", "path", "preload", "partitionSize",
        "metaPartitionSize", "maxResidentBytes", "kinds", "roles" };
    if (dyn_opts_strict(ctx, argv[0], opt_keys, (int)countof(opt_keys)) < 0)
        return JS_EXCEPTION;

    JSValue cols_obj = mds_js_get_own_prop(ctx, argv[0], "columns");
    if (JS_IsException(cols_obj))
        return JS_EXCEPTION;
    if (!JS_IsObject(cols_obj) || JS_IsNull(cols_obj) || JS_IsArray(ctx, cols_obj) || JS_IsFunction(ctx, cols_obj)) {
        JS_FreeValue(ctx, cols_obj);
        return JS_ThrowTypeError(ctx, "%s: options.columns must be an object", who);
    }
    if (dyn_opts_strict(ctx, cols_obj, col_keys, (int)countof(col_keys)) < 0) {
        JS_FreeValue(ctx, cols_obj);
        return JS_EXCEPTION;
    }

    mds_opts_t opts;
    const char* ph = NULL;
    JSValue pv = JS_UNDEFINED;
    if (mds_js_parse_opts(ctx, argv[0], NULL, &opts, &ph, &pv, who) < 0) {
        JS_FreeValue(ctx, cols_obj);
        return JS_EXCEPTION;
    }

    JSValue col[7];
    for (int i = 0; i < 7; i++)
        col[i] = JS_UNDEFINED;
    JSValue kv = JS_UNDEFINED;
    JSValue rv = JS_UNDEFINED;
    const char** knames = NULL;
    size_t* klens = NULL;
    uint32_t nkinds = 0u;
    const char** rnames = NULL;
    size_t* rlens = NULL;
    uint32_t nroles = 0u;
    ast_store_t* st = NULL;
    JSValue ret = JS_EXCEPTION;

    for (int i = 0; i < 7; i++) {
        col[i] = mds_js_get_own_prop(ctx, cols_obj, col_keys[i]);
        if (JS_IsException(col[i])) {
            JS_FreeValue(ctx, cols_obj);
            goto done;
        }
    }
    JS_FreeValue(ctx, cols_obj);
    kv = mds_js_get_own_prop(ctx, argv[0], "kinds");
    if (JS_IsException(kv))
        goto done;
    rv = mds_js_get_own_prop(ctx, argv[0], "roles");
    if (JS_IsException(rv))
        goto done;

    if (mds_ast_extract_names(ctx, kv, MDS_AST_MAX_KINDS, "kinds", &knames, &klens, &nkinds, who) < 0)
        goto done;
    if (nkinds == 0u) {
        JS_ThrowRangeError(ctx, "%s: kinds must not be empty", who);
        goto done;
    }
    if (!JS_IsUndefined(rv)
        && mds_ast_extract_names(ctx, rv, MDS_AST_MAX_ROLES, "roles", &rnames, &rlens, &nroles, who) < 0)
        goto done;

    DynTaView v_parent;
    DynTaView v_kind;
    DynTaView v_role;
    DynTaView v_order;
    DynTaView v_tok;
    DynTaView v_tok_end;
    DynTaView v_value;
    memset(&v_parent, 0, sizeof(v_parent));
    memset(&v_kind, 0, sizeof(v_kind));
    memset(&v_role, 0, sizeof(v_role));
    memset(&v_order, 0, sizeof(v_order));
    memset(&v_tok, 0, sizeof(v_tok));
    memset(&v_tok_end, 0, sizeof(v_tok_end));
    memset(&v_value, 0, sizeof(v_value));

    if (dyn_ta_view(ctx, col[0], DYN_TA_U32 | DYN_TA_NO_SAB, who, "parent", &v_parent) < 0)
        goto done;
    if (v_parent.n > MDS_AST_MAX_NODES) {
        JS_ThrowRangeError(ctx, "%s: at most %u nodes", who, MDS_AST_MAX_NODES);
        goto done;
    }
    uint32_t n = (uint32_t)v_parent.n;

    if (dyn_ta_view(ctx, col[1], DYN_TA_U16 | DYN_TA_NO_SAB, who, "kind", &v_kind) < 0)
        goto done;
    if (v_kind.n != (size_t)n) {
        JS_ThrowRangeError(ctx, "%s: column kind length must equal parent length", who);
        goto done;
    }
    int has_role = !JS_IsUndefined(col[2]);
    if (has_role) {
        if (dyn_ta_view(ctx, col[2], DYN_TA_U8 | DYN_TA_NO_SAB, who, "role", &v_role) < 0)
            goto done;
        if (v_role.n != (size_t)n) {
            JS_ThrowRangeError(ctx, "%s: column role length must equal parent length", who);
            goto done;
        }
    }
    int has_order = !JS_IsUndefined(col[3]);
    if (has_order) {
        if (dyn_ta_view(ctx, col[3], DYN_TA_U32 | DYN_TA_NO_SAB, who, "order", &v_order) < 0)
            goto done;
        if (v_order.n != (size_t)n) {
            JS_ThrowRangeError(ctx, "%s: column order length must equal parent length", who);
            goto done;
        }
    }
    int has_tok = !JS_IsUndefined(col[4]);
    int has_tok_end = !JS_IsUndefined(col[5]);
    if (has_tok != has_tok_end) {
        JS_ThrowRangeError(ctx, "%s: tok and tokEnd must be provided together", who);
        goto done;
    }
    if (has_tok) {
        if (dyn_ta_view(ctx, col[4], DYN_TA_U32 | DYN_TA_NO_SAB, who, "tok", &v_tok) < 0
            || dyn_ta_view(ctx, col[5], DYN_TA_U32 | DYN_TA_NO_SAB, who, "tokEnd", &v_tok_end) < 0)
            goto done;
        if (v_tok.n != (size_t)n || v_tok_end.n != (size_t)n) {
            JS_ThrowRangeError(ctx, "%s: column tok/tokEnd length must equal parent length", who);
            goto done;
        }
    }
    int has_value = !JS_IsUndefined(col[6]);
    if (has_value) {
        if (dyn_ta_view(ctx, col[6], DYN_TA_U32 | DYN_TA_NO_SAB, who, "value", &v_value) < 0)
            goto done;
        if (v_value.n != (size_t)n) {
            JS_ThrowRangeError(ctx, "%s: column value length must equal parent length", who);
            goto done;
        }
    }

    int rc = mds_ast_ops_create_st(MDS_KIND_SYNTAXTREE, &opts, &st);
    if (rc != MDS_OK) {
        (void)mds_js_throw(ctx, rc, who);
        goto done;
    }

    mds_ast_input_t in;
    memset(&in, 0, sizeof(in));
    in.n = n;
    in.nkinds = nkinds;
    in.nroles = nroles;
    in.parent = (const uint32_t*)v_parent.ptr;
    in.kind = (const uint16_t*)v_kind.ptr;
    in.role = has_role ? (const uint8_t*)v_role.ptr : NULL;
    in.order = has_order ? (const uint32_t*)v_order.ptr : NULL;
    in.tok = has_tok ? (const uint32_t*)v_tok.ptr : NULL;
    in.tok_end = has_tok ? (const uint32_t*)v_tok_end.ptr : NULL;
    in.value = has_value ? (const uint32_t*)v_value.ptr : NULL;
    in.kind_names = knames;
    in.kind_lens = klens;
    in.role_names = nroles ? rnames : NULL;
    in.role_lens = nroles ? rlens : NULL;

    rc = mds_ast_build(st, &in);
    if (rc != MDS_OK) {
        (void)mds_js_throw(ctx, rc, who);
        goto done;
    }

    mds_js_obj_t* obj = (mds_js_obj_t*)calloc(1, sizeof(*obj));
    if (!obj) {
        JS_ThrowOutOfMemory(ctx);
        goto done;
    }
    obj->st = st;
    obj->ops = &mds_ast_ops;
    obj->kind = MDS_KIND_SYNTAXTREE;
    st = NULL;
    ret = dyn_res_wrap(ctx, new_target, mds_ast_cid, obj, mds_js_common_dispose);

done:
    if (st)
        (void)ast_store_close(st);
    mds_ast_free_names(ctx, rnames, rlens, nroles);
    mds_ast_free_names(ctx, knames, klens, nkinds);
    JS_FreeValue(ctx, rv);
    JS_FreeValue(ctx, kv);
    for (int i = 0; i < 7; i++)
        JS_FreeValue(ctx, col[i]);
    mds_js_release_opts(ctx, ph, pv);
    return ret;
}

static JSValue mds_ast_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    return mds_ast_build_js(ctx, new_target, argc, argv, "SyntaxTree");
}

static JSValue mds_ast_from_parents_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)tv;
    return mds_ast_build_js(ctx, JS_UNDEFINED, argc, argv, "SyntaxTree.fromParents");
}

static JSValue mds_ast_open_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)tv;
    return mds_js_open_common(ctx, argc, argv, MDS_KIND_SYNTAXTREE, mds_ast_cid, &mds_ast_ops, mds_ast_ops_open_st, mds_ast_ops_val_open, "SyntaxTree.open");
}

// Native bridge for dyna:lexparse Parser.parse() to construct an in-memory mmapds SyntaxTree directly
JSValue mds_ast_from_native(JSContext* ctx, uint32_t n, const uint32_t* parent, const uint16_t* kind,
    const uint32_t* order, const uint32_t* tok, const uint32_t* tok_end,
    const char* const* names, const size_t* name_len, uint32_t nkinds)
{
    if (mds_ast_ensure_class(ctx) < 0)
        return JS_EXCEPTION;
    mds_opts_t opts;
    memset(&opts, 0, sizeof(opts));
    ast_store_t* st = NULL;
    int rc = mds_ast_ops_create_st(MDS_KIND_SYNTAXTREE, &opts, &st);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "SyntaxTree");
    mds_ast_input_t in;
    memset(&in, 0, sizeof(in));
    in.n = n;
    in.nkinds = nkinds;
    in.parent = parent;
    in.kind = kind;
    in.order = order;
    in.tok = tok;
    in.tok_end = tok_end;
    in.kind_names = names;
    in.kind_lens = name_len;
    rc = mds_ast_build(st, &in);
    if (rc != MDS_OK) {
        (void)ast_store_close(st);
        return mds_js_throw(ctx, rc, "SyntaxTree");
    }
    mds_js_obj_t* obj = (mds_js_obj_t*)calloc(1, sizeof(*obj));
    if (!obj) {
        (void)ast_store_close(st);
        return JS_ThrowOutOfMemory(ctx);
    }
    obj->st = st;
    obj->ops = &mds_ast_ops;
    obj->kind = MDS_KIND_SYNTAXTREE;
    return dyn_res_wrap(ctx, JS_UNDEFINED, mds_ast_cid, obj, mds_js_common_dispose);
}

static JSValue mds_ast_getter(JSContext* ctx, JSValueConst tv, int magic)
{
    MDS_GET_OBJ(o, ctx, tv, mds_ast_cid, 0, "SyntaxTree");
    if (!o)
        return JS_EXCEPTION;
    const mds_ast_smeta_t* sm = (const mds_ast_smeta_t*)ast_store_smeta_const(o->st);
    if (magic == 0)
        return JS_NewUint32(ctx, sm->n);
    if (magic == 1)
        return JS_NewUint32(ctx, sm->nroots);
    int is_role = (magic == 3);
    uint32_t cnt = is_role ? sm->nroles : sm->nkinds;
    JSValue arr = JS_NewArray(ctx);
    if (JS_IsException(arr))
        return arr;
    for (uint32_t i = 0; i < cnt; i++) {
        char* s = NULL;
        size_t slen = 0u;
        int rc = mds_ast_name_at(o->st, is_role, i, &s, &slen);
        if (rc != MDS_OK) {
            JS_FreeValue(ctx, arr);
            return mds_js_throw(ctx, rc, "SyntaxTree");
        }
        JSValue sv = JS_NewStringLenWtf8(ctx, s, slen);
        free(s);
        if (JS_IsException(sv) || JS_DefinePropertyValueUint32(ctx, arr, i, sv, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
    }
    return arr;
}

static JSValue mds_ast_at_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv, int magic)
{
    MDS_GET_OBJ(o, ctx, tv, mds_ast_cid, 0, "SyntaxTree");
    if (!o)
        return JS_EXCEPTION;
    const mds_ast_smeta_t* sm = (const mds_ast_smeta_t*)ast_store_smeta_const(o->st);
    uint32_t idx = 0u;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "SyntaxTree: node index required");
    if (mds_ast_parse_node(ctx, argv[0], sm->n, 0, &idx, "SyntaxTree") < 0)
        return JS_EXCEPTION;
    switch (magic) {
    case 0: {
        uint16_t k = 0u;
        int rc = mds_ast_get_u16(o->st, MDS_AST_COL_KIND, idx, &k);
        return (rc == MDS_OK) ? JS_NewUint32(ctx, k) : mds_js_throw(ctx, rc, "SyntaxTree.kind");
    }
    case 1: {
        uint32_t p = 0u;
        int rc = mds_ast_get_u32(o->st, MDS_AST_COL_PARENT, idx, &p);
        if (rc != MDS_OK)
            return mds_js_throw(ctx, rc, "SyntaxTree.parent");
        return (p == MDS_AST_NONE) ? JS_NewInt32(ctx, -1) : JS_NewUint32(ctx, p);
    }
    case 2: {
        uint32_t e = 0u;
        int rc = mds_ast_get_u32(o->st, MDS_AST_COL_END, idx, &e);
        return (rc == MDS_OK) ? JS_NewUint32(ctx, e) : mds_js_throw(ctx, rc, "SyntaxTree.end");
    }
    case 3: {
        uint32_t d = 0u;
        int rc = mds_ast_get_u32(o->st, MDS_AST_COL_DEPTH, idx, &d);
        return (rc == MDS_OK) ? JS_NewUint32(ctx, d) : mds_js_throw(ctx, rc, "SyntaxTree.depth");
    }
    case 4: {
        if ((sm->flags & MDS_AST_FLAG_ROLE) == 0u)
            return JS_UNDEFINED;
        uint8_t r = 0u;
        int rc = mds_ast_get_u8(o->st, MDS_AST_COL_ROLE, idx, &r);
        return (rc == MDS_OK) ? JS_NewUint32(ctx, r) : mds_js_throw(ctx, rc, "SyntaxTree.role");
    }
    case 5: {
        if ((sm->flags & MDS_AST_FLAG_VALUE) == 0u)
            return JS_UNDEFINED;
        uint32_t v = 0u;
        int rc = mds_ast_get_u32(o->st, MDS_AST_COL_VALUE, idx, &v);
        return (rc == MDS_OK) ? JS_NewUint32(ctx, v) : mds_js_throw(ctx, rc, "SyntaxTree.value");
    }
    case 6: {
        uint32_t orig = 0u;
        int rc = mds_ast_get_u32(o->st, MDS_AST_COL_ORIG, idx, &orig);
        return (rc == MDS_OK) ? JS_NewUint32(ctx, orig) : mds_js_throw(ctx, rc, "SyntaxTree.orig");
    }
    case 7: {
        uint16_t k = 0u;
        int rc = mds_ast_get_u16(o->st, MDS_AST_COL_KIND, idx, &k);
        if (rc != MDS_OK)
            return mds_js_throw(ctx, rc, "SyntaxTree.kindName");
        char* s = NULL;
        size_t slen = 0u;
        rc = mds_ast_name_at(o->st, 0, k, &s, &slen);
        if (rc != MDS_OK)
            return mds_js_throw(ctx, rc, "SyntaxTree.kindName");
        JSValue sv = JS_NewStringLenWtf8(ctx, s, slen);
        free(s);
        return sv;
    }
    default: {
        if ((sm->flags & MDS_AST_FLAG_TOK) == 0u)
            return JS_UNDEFINED;
        uint32_t t0 = 0u;
        uint32_t t1 = 0u;
        int rc = mds_ast_get_u32(o->st, MDS_AST_COL_TOK, idx, &t0);
        if (rc == MDS_OK)
            rc = mds_ast_get_u32(o->st, MDS_AST_COL_TOK_END, idx, &t1);
        if (rc != MDS_OK)
            return mds_js_throw(ctx, rc, "SyntaxTree.span");
        JSValue pair = JS_NewArray(ctx);
        if (JS_IsException(pair))
            return pair;
        if (JS_DefinePropertyValueUint32(ctx, pair, 0, JS_NewUint32(ctx, t0), JS_PROP_C_W_E) < 0
            || JS_DefinePropertyValueUint32(ctx, pair, 1, JS_NewUint32(ctx, t1), JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, pair);
            return JS_EXCEPTION;
        }
        return pair;
    }
    }
}

static JSValue mds_ast_column_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_ast_cid, 0, "SyntaxTree.column");
    if (!o)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "SyntaxTree.column: name required");
    const char* name = dyn_arg_cstr_nonul(ctx, argv[0], "SyntaxTree.column", "name");
    if (!name)
        return JS_EXCEPTION;
    size_t nlen = strlen(name);

    mds_ast_col_t col = MDS_AST_COL_KIND;
    const char* ta_ctor = "Uint32Array";
    int ok = 1;
    if (nlen == 4u && memcmp(name, "kind", 4u) == 0) {
        col = MDS_AST_COL_KIND;
        ta_ctor = "Uint16Array";
    } else if (nlen == 4u && memcmp(name, "role", 4u) == 0) {
        col = MDS_AST_COL_ROLE;
        ta_ctor = "Uint8Array";
    } else if (nlen == 6u && memcmp(name, "parent", 6u) == 0) {
        col = MDS_AST_COL_PARENT;
    } else if (nlen == 3u && memcmp(name, "end", 3u) == 0) {
        col = MDS_AST_COL_END;
    } else if (nlen == 5u && memcmp(name, "depth", 5u) == 0) {
        col = MDS_AST_COL_DEPTH;
    } else if (nlen == 3u && memcmp(name, "tok", 3u) == 0) {
        col = MDS_AST_COL_TOK;
    } else if (nlen == 6u && memcmp(name, "tokEnd", 6u) == 0) {
        col = MDS_AST_COL_TOK_END;
    } else if (nlen == 5u && memcmp(name, "value", 5u) == 0) {
        col = MDS_AST_COL_VALUE;
    } else if (nlen == 4u && memcmp(name, "orig", 4u) == 0) {
        col = MDS_AST_COL_ORIG;
    } else {
        ok = 0;
    }
    JS_FreeCString(ctx, name);
    if (!ok)
        return JS_ThrowRangeError(ctx, "SyntaxTree.column: unknown column");

    void* buf = NULL;
    size_t bytes = 0u;
    int rc = mds_ast_copy_column(o->st, col, &buf, &bytes);
    if (rc == MDS_ERR_NOTFOUND)
        return JS_UNDEFINED;
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "SyntaxTree.column");
    return mds_js_take_ta(ctx, buf, bytes, ta_ctor);
}

static JSValue mds_ast_children_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_ast_cid, 0, "SyntaxTree.children");
    if (!o)
        return JS_EXCEPTION;
    const mds_ast_smeta_t* sm = (const mds_ast_smeta_t*)ast_store_smeta_const(o->st);
    uint32_t node = MDS_AST_NONE;
    if (mds_ast_parse_node(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, sm->n, 1, &node, "SyntaxTree.children") < 0)
        return JS_EXCEPTION;
    uint32_t* ids = NULL;
    uint32_t cnt = 0u;
    int rc = mds_ast_children(o->st, node, &ids, &cnt);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "SyntaxTree.children");
    return mds_js_take_ta(ctx, ids, (size_t)cnt * sizeof(uint32_t), "Uint32Array");
}

static JSValue mds_ast_of_kind_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_ast_cid, 0, "SyntaxTree.ofKind");
    if (!o)
        return JS_EXCEPTION;
    const mds_ast_smeta_t* sm = (const mds_ast_smeta_t*)ast_store_smeta_const(o->st);
    uint32_t k = 0u;
    uint32_t root = MDS_AST_NONE;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "SyntaxTree.ofKind: kind required");
    if (mds_ast_parse_kind(ctx, o->st, argv[0], &k, "SyntaxTree.ofKind") < 0
        || mds_ast_parse_node(ctx, argc > 1 ? argv[1] : JS_UNDEFINED, sm->n, 1, &root, "SyntaxTree.ofKind") < 0)
        return JS_EXCEPTION;
    uint32_t* ids = NULL;
    uint32_t cnt = 0u;
    int rc = mds_ast_of_kind(o->st, root, k, &ids, &cnt);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "SyntaxTree.ofKind");
    return mds_js_take_ta(ctx, ids, (size_t)cnt * sizeof(uint32_t), "Uint32Array");
}

static JSValue mds_ast_ancestor_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_ast_cid, 0, "SyntaxTree.ancestorOfKind");
    if (!o)
        return JS_EXCEPTION;
    const mds_ast_smeta_t* sm = (const mds_ast_smeta_t*)ast_store_smeta_const(o->st);
    uint32_t idx = 0u;
    uint32_t k = 0u;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "SyntaxTree.ancestorOfKind: node and kind required");
    if (mds_ast_parse_node(ctx, argv[0], sm->n, 0, &idx, "SyntaxTree.ancestorOfKind") < 0
        || mds_ast_parse_kind(ctx, o->st, argv[1], &k, "SyntaxTree.ancestorOfKind") < 0)
        return JS_EXCEPTION;
    uint32_t anc = MDS_AST_NONE;
    int rc = mds_ast_ancestor_of_kind(o->st, idx, k, &anc);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "SyntaxTree.ancestorOfKind");
    return (anc == MDS_AST_NONE) ? JS_NewInt32(ctx, -1) : JS_NewUint32(ctx, anc);
}

static JSValue mds_ast_is_ancestor_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_ast_cid, 0, "SyntaxTree.isAncestor");
    if (!o)
        return JS_EXCEPTION;
    const mds_ast_smeta_t* sm = (const mds_ast_smeta_t*)ast_store_smeta_const(o->st);
    uint32_t a = 0u;
    uint32_t b = 0u;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "SyntaxTree.isAncestor: two node indices required");
    if (mds_ast_parse_node(ctx, argv[0], sm->n, 0, &a, "SyntaxTree.isAncestor") < 0
        || mds_ast_parse_node(ctx, argv[1], sm->n, 0, &b, "SyntaxTree.isAncestor") < 0)
        return JS_EXCEPTION;
    int yes = 0;
    int rc = mds_ast_is_ancestor(o->st, a, b, &yes);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "SyntaxTree.isAncestor");
    return JS_NewBool(ctx, yes);
}

static JSValue mds_ast_children_of_kind_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_ast_cid, 0, "SyntaxTree.childrenOfKind");
    if (!o)
        return JS_EXCEPTION;
    const mds_ast_smeta_t* sm = (const mds_ast_smeta_t*)ast_store_smeta_const(o->st);
    uint32_t idx = 0u;
    uint32_t k = 0u;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "SyntaxTree.childrenOfKind: node and kind required");
    if (mds_ast_parse_node(ctx, argv[0], sm->n, 0, &idx, "SyntaxTree.childrenOfKind") < 0
        || mds_ast_parse_kind(ctx, o->st, argv[1], &k, "SyntaxTree.childrenOfKind") < 0)
        return JS_EXCEPTION;
    uint32_t* ids = NULL;
    uint32_t cnt = 0u;
    int rc = mds_ast_children_of_kind(o->st, idx, k, &ids, &cnt);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "SyntaxTree.childrenOfKind");
    return mds_js_take_ta(ctx, ids, (size_t)cnt * sizeof(uint32_t), "Uint32Array");
}

static JSValue mds_ast_child_by_role_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_ast_cid, 0, "SyntaxTree.childByRole");
    if (!o)
        return JS_EXCEPTION;
    const mds_ast_smeta_t* sm = (const mds_ast_smeta_t*)ast_store_smeta_const(o->st);
    uint32_t idx = 0u;
    uint8_t r = 0u;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "SyntaxTree.childByRole: node and role required");
    if (mds_ast_parse_node(ctx, argv[0], sm->n, 0, &idx, "SyntaxTree.childByRole") < 0
        || mds_ast_parse_role(ctx, o->st, argv[1], &r, "SyntaxTree.childByRole") < 0)
        return JS_EXCEPTION;
    uint32_t ch = MDS_AST_NONE;
    int rc = mds_ast_child_by_role(o->st, idx, r, &ch);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "SyntaxTree.childByRole");
    return (ch == MDS_AST_NONE) ? JS_NewInt32(ctx, -1) : JS_NewUint32(ctx, ch);
}

static JSValue mds_ast_nearest_anc_any_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_ast_cid, 0, "SyntaxTree.nearestAncestorAny");
    if (!o)
        return JS_EXCEPTION;
    const mds_ast_smeta_t* sm = (const mds_ast_smeta_t*)ast_store_smeta_const(o->st);
    uint32_t idx = 0u;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "SyntaxTree.nearestAncestorAny: node and kinds required");
    if (mds_ast_parse_node(ctx, argv[0], sm->n, 0, &idx, "SyntaxTree.nearestAncestorAny") < 0)
        return JS_EXCEPTION;
    if (!JS_IsArray(ctx, argv[1]))
        return JS_ThrowTypeError(ctx, "SyntaxTree.nearestAncestorAny: kinds must be an array");
    uint64_t* bits = NULL;
    uint32_t nw = 0u;
    uint32_t mode = 0u;
    uint16_t single = 0u;
    if (mds_ast_parse_kind_set(ctx, o->st, argv[1], &bits, &nw, &mode, &single, "SyntaxTree.nearestAncestorAny") < 0)
        return JS_EXCEPTION;
    if (mode == 3u)
        return JS_NewInt32(ctx, -1);
    uint32_t anc = MDS_AST_NONE;
    int rc = (mode == 1u) ? mds_ast_ancestor_of_kind(o->st, idx, single, &anc)
                          : mds_ast_ancestor_any(o->st, idx, bits, nw, &anc);
    free(bits);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "SyntaxTree.nearestAncestorAny");
    return (anc == MDS_AST_NONE) ? JS_NewInt32(ctx, -1) : JS_NewUint32(ctx, anc);
}

// Async offloaded findInSubtree
typedef struct {
    mds_ast_find_spec_t spec;
    uint64_t* k_bits;
    uint64_t* nu_bits;
    uint32_t* out_ids;
    uint32_t root;
    uint32_t out_n;
    int role_empty;
    uint32_t pad0;
} mds_ast_find_ud_t;

static void mds_ast_find_work(mds_async_job_t* j)
{
    mds_ast_find_ud_t* u = (mds_ast_find_ud_t*)j->udata;
    if (u->role_empty) {
        j->err = MDS_OK;
        return;
    }
    j->err = mds_ast_find_in_subtree(j->obj->st, u->root, &u->spec, &u->out_ids, &u->out_n);
}

static JSValue mds_ast_find_finish(JSContext* ctx, mds_async_job_t* j)
{
    mds_ast_find_ud_t* u = (mds_ast_find_ud_t*)j->udata;
    uint32_t* p = u->out_ids;
    u->out_ids = NULL;
    return mds_js_take_ta(ctx, p, (size_t)u->out_n * sizeof(uint32_t), "Uint32Array");
}

static void mds_ast_find_free(mds_async_job_t* j)
{
    mds_ast_find_ud_t* u = (mds_ast_find_ud_t*)j->udata;
    if (!u)
        return;
    free(u->k_bits);
    free(u->nu_bits);
    free(u->out_ids);
    free(u);
}

static JSValue mds_ast_find_in_subtree_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    static const char* const spec_keys[] = { "kind", "role", "value", "minDepth", "maxDepth", "notUnderKind", "limit" };
    MDS_GET_OBJ(o, ctx, tv, mds_ast_cid, 0, "SyntaxTree.findInSubtree");
    if (!o)
        return JS_EXCEPTION;
    const mds_ast_smeta_t* sm = (const mds_ast_smeta_t*)ast_store_smeta_const(o->st);
    uint32_t root = 0u;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "SyntaxTree.findInSubtree: root node required");
    if (mds_ast_parse_node(ctx, argv[0], sm->n, 0, &root, "SyntaxTree.findInSubtree") < 0)
        return JS_EXCEPTION;
    if (argc < 2 || !JS_IsObject(argv[1]) || JS_IsNull(argv[1]) || JS_IsArray(ctx, argv[1]) || JS_IsFunction(ctx, argv[1]))
        return JS_ThrowTypeError(ctx, "SyntaxTree.findInSubtree: spec must be an object");
    if (dyn_opts_strict(ctx, argv[1], spec_keys, (int)countof(spec_keys)) < 0)
        return JS_EXCEPTION;

    mds_ast_find_ud_t* u = (mds_ast_find_ud_t*)calloc(1, sizeof(*u));
    if (!u)
        return JS_ThrowOutOfMemory(ctx);
    u->root = root;
    u->spec.max_depth = UINT32_MAX;
    u->spec.limit = UINT32_MAX;

    JSValue kv = JS_UNDEFINED;
    JSValue rv = JS_UNDEFINED;
    JSValue vv = JS_UNDEFINED;
    JSValue minv = JS_UNDEFINED;
    JSValue maxv = JS_UNDEFINED;
    JSValue nuv = JS_UNDEFINED;
    JSValue limv = JS_UNDEFINED;

    kv = mds_js_get_own_prop(ctx, argv[1], "kind");
    if (JS_IsException(kv))
        goto fail;
    rv = mds_js_get_own_prop(ctx, argv[1], "role");
    if (JS_IsException(rv))
        goto fail;
    vv = mds_js_get_own_prop(ctx, argv[1], "value");
    if (JS_IsException(vv))
        goto fail;
    minv = mds_js_get_own_prop(ctx, argv[1], "minDepth");
    if (JS_IsException(minv))
        goto fail;
    maxv = mds_js_get_own_prop(ctx, argv[1], "maxDepth");
    if (JS_IsException(maxv))
        goto fail;
    nuv = mds_js_get_own_prop(ctx, argv[1], "notUnderKind");
    if (JS_IsException(nuv))
        goto fail;
    limv = mds_js_get_own_prop(ctx, argv[1], "limit");
    if (JS_IsException(limv))
        goto fail;

    if (mds_ast_parse_kind_set(ctx, o->st, kv, &u->k_bits, &u->spec.kind_nwords, &u->spec.has_kind,
            &u->spec.single_kind, "SyntaxTree.findInSubtree") < 0)
        goto fail;
    u->spec.kind_bits = u->k_bits;
    if (mds_ast_parse_role_set(ctx, o->st, rv, u->spec.role_bits, &u->spec.has_role, &u->role_empty,
            "SyntaxTree.findInSubtree") < 0)
        goto fail;
    if (!JS_IsUndefined(vv)) {
        if (mds_ast_parse_u32_opt(ctx, vv, "value", &u->spec.value, "SyntaxTree.findInSubtree") < 0)
            goto fail;
        u->spec.has_value = 1u;
    }
    if (!JS_IsUndefined(minv)
        && mds_ast_parse_u32_opt(ctx, minv, "minDepth", &u->spec.min_depth, "SyntaxTree.findInSubtree") < 0)
        goto fail;
    if (!JS_IsUndefined(maxv)
        && mds_ast_parse_u32_opt(ctx, maxv, "maxDepth", &u->spec.max_depth, "SyntaxTree.findInSubtree") < 0)
        goto fail;
    if (mds_ast_parse_kind_set(ctx, o->st, nuv, &u->nu_bits, &u->spec.not_under_nwords, &u->spec.has_not_under,
            &u->spec.single_not_under, "SyntaxTree.findInSubtree") < 0)
        goto fail;
    if (u->spec.has_not_under == 3u)
        u->spec.has_not_under = 0u;
    u->spec.not_under_bits = u->nu_bits;
    if (!JS_IsUndefined(limv)
        && mds_ast_parse_u32_opt(ctx, limv, "limit", &u->spec.limit, "SyntaxTree.findInSubtree") < 0)
        goto fail;

    JS_FreeValue(ctx, limv);
    JS_FreeValue(ctx, nuv);
    JS_FreeValue(ctx, maxv);
    JS_FreeValue(ctx, minv);
    JS_FreeValue(ctx, vv);
    JS_FreeValue(ctx, rv);
    JS_FreeValue(ctx, kv);
    return mds_js_submit_job(ctx, tv, mds_ast_cid, 0, mds_ast_find_work, mds_ast_find_finish, mds_ast_find_free, u,
        "SyntaxTree.findInSubtree");

fail:
    JS_FreeValue(ctx, limv);
    JS_FreeValue(ctx, nuv);
    JS_FreeValue(ctx, maxv);
    JS_FreeValue(ctx, minv);
    JS_FreeValue(ctx, vv);
    JS_FreeValue(ctx, rv);
    JS_FreeValue(ctx, kv);
    free(u->k_bits);
    free(u->nu_bits);
    free(u);
    return JS_EXCEPTION;
}

// Async offloaded subtreesJoin
typedef struct {
    uint32_t* pairs;
    uint32_t outer_k;
    uint32_t inner_k;
    uint32_t limit;
    uint32_t npairs;
    int direct_only;
    uint32_t pad0;
} mds_ast_join_ud_t;

static void mds_ast_join_work(mds_async_job_t* j)
{
    mds_ast_join_ud_t* u = (mds_ast_join_ud_t*)j->udata;
    j->err = mds_ast_subtrees_join(j->obj->st, u->outer_k, u->inner_k, u->direct_only, u->limit, &u->pairs, &u->npairs);
}

static JSValue mds_ast_join_finish(JSContext* ctx, mds_async_job_t* j)
{
    mds_ast_join_ud_t* u = (mds_ast_join_ud_t*)j->udata;
    uint32_t* p = u->pairs;
    u->pairs = NULL;
    return mds_js_take_ta(ctx, p, (size_t)u->npairs * 2u * sizeof(uint32_t), "Uint32Array");
}

static void mds_ast_join_free(mds_async_job_t* j)
{
    mds_ast_join_ud_t* u = (mds_ast_join_ud_t*)j->udata;
    if (!u)
        return;
    free(u->pairs);
    free(u);
}

static JSValue mds_ast_subtrees_join_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "directOnly", "limit" };
    MDS_GET_OBJ(o, ctx, tv, mds_ast_cid, 0, "SyntaxTree.subtreesJoin");
    if (!o)
        return JS_EXCEPTION;
    uint32_t ok = 0u;
    uint32_t ik = 0u;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "SyntaxTree.subtreesJoin: outerKind and innerKind required");
    if (mds_ast_parse_kind(ctx, o->st, argv[0], &ok, "SyntaxTree.subtreesJoin") < 0
        || mds_ast_parse_kind(ctx, o->st, argv[1], &ik, "SyntaxTree.subtreesJoin") < 0)
        return JS_EXCEPTION;
    int direct_only = 0;
    uint32_t limit = UINT32_MAX;
    if (argc >= 3 && !JS_IsUndefined(argv[2])) {
        if (!JS_IsObject(argv[2]) || JS_IsNull(argv[2]) || JS_IsArray(ctx, argv[2]) || JS_IsFunction(ctx, argv[2]))
            return JS_ThrowTypeError(ctx, "SyntaxTree.subtreesJoin: opts must be an object");
        if (dyn_opts_strict(ctx, argv[2], keys, (int)countof(keys)) < 0)
            return JS_EXCEPTION;
        JSValue dv = mds_js_get_own_prop(ctx, argv[2], "directOnly");
        if (JS_IsException(dv))
            return JS_EXCEPTION;
        if (!JS_IsUndefined(dv)) {
            if (!JS_IsBool(dv)) {
                JS_FreeValue(ctx, dv);
                return JS_ThrowTypeError(ctx, "SyntaxTree.subtreesJoin: directOnly must be a boolean");
            }
            direct_only = JS_ToBool(ctx, dv);
        }
        JS_FreeValue(ctx, dv);
        JSValue lv = mds_js_get_own_prop(ctx, argv[2], "limit");
        if (JS_IsException(lv))
            return JS_EXCEPTION;
        if (!JS_IsUndefined(lv)) {
            int lrc = mds_ast_parse_u32_opt(ctx, lv, "limit", &limit, "SyntaxTree.subtreesJoin");
            JS_FreeValue(ctx, lv);
            if (lrc < 0)
                return JS_EXCEPTION;
        }
    }
    mds_ast_join_ud_t* u = (mds_ast_join_ud_t*)calloc(1, sizeof(*u));
    if (!u)
        return JS_ThrowOutOfMemory(ctx);
    u->outer_k = ok;
    u->inner_k = ik;
    u->direct_only = direct_only;
    u->limit = limit;
    return mds_js_submit_job(ctx, tv, mds_ast_cid, 0, mds_ast_join_work, mds_ast_join_finish, mds_ast_join_free, u,
        "SyntaxTree.subtreesJoin");
}

// Async offloaded equals
typedef struct {
    ast_store_t* other;
    DynResLock other_lock;
    int has_other_lock;
    int eq;
} mds_ast_eq_ud_t;

static void mds_ast_eq_work(mds_async_job_t* j)
{
    mds_ast_eq_ud_t* u = (mds_ast_eq_ud_t*)j->udata;
    if (!u->other) {
        u->eq = 0;
        j->err = MDS_OK;
        return;
    }
    j->err = mds_ast_equals(j->obj->st, u->other, &u->eq);
}

static JSValue mds_ast_eq_finish(JSContext* ctx, mds_async_job_t* j)
{
    mds_ast_eq_ud_t* u = (mds_ast_eq_ud_t*)j->udata;
    if (u->has_other_lock) {
        dyn_res_unlock(ctx, &u->other_lock);
        u->has_other_lock = 0;
    }
    return JS_NewBool(ctx, u->eq);
}

static void mds_ast_eq_free(mds_async_job_t* j)
{
    mds_ast_eq_ud_t* u = (mds_ast_eq_ud_t*)j->udata;
    if (!u)
        return;
    if (u->has_other_lock) {
        if (j->ctx)
            dyn_res_unlock(j->ctx, &u->other_lock);
        else if (j->rt)
            dyn_res_unlock_rt(j->rt, &u->other_lock);
        u->has_other_lock = 0;
    }
    free(u);
}

static JSValue mds_ast_reject_current_exc(JSContext* ctx)
{
    if (JS_HasUncatchableException(ctx))
        return JS_EXCEPTION;
    JSValue err = JS_GetException(ctx);
    JSValue funcs[2];
    JSValue p = JS_NewPromiseCapability(ctx, funcs);
    if (JS_IsException(p)) {
        JS_FreeValue(ctx, err);
        return p;
    }
    JSValue r = JS_Call(ctx, funcs[1], JS_UNDEFINED, 1, &err);
    JS_FreeValue(ctx, r);
    JS_FreeValue(ctx, err);
    JS_FreeValue(ctx, funcs[0]);
    JS_FreeValue(ctx, funcs[1]);
    return p;
}

static JSValue mds_ast_equals_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_ast_cid, 0, "SyntaxTree.equals");
    if (!o)
        return mds_ast_reject_current_exc(ctx);
    mds_ast_eq_ud_t* u = (mds_ast_eq_ud_t*)calloc(1, sizeof(*u));
    if (!u)
        return JS_ThrowOutOfMemory(ctx);
    mds_js_obj_t* src_obj = NULL;
    if (argc >= 1 && JS_IsObject(argv[0]) && JS_GetClassID(argv[0]) == mds_ast_cid) {
        if (JS_SameValue(ctx, tv, argv[0])) {
            u->other = o->st;
        } else {
            DynResource* r = dyn_res_get(ctx, argv[0], mds_ast_cid);
            if (!r) {
                free(u);
                return mds_ast_reject_current_exc(ctx);
            }
            mds_js_obj_t* oo = (mds_js_obj_t*)r->native;
            if (!oo || !oo->st) {
                free(u);
                (void)mds_js_throw(ctx, MDS_ERR_CLOSED, "SyntaxTree.equals");
                return mds_ast_reject_current_exc(ctx);
            }
            if (dyn_res_lock(ctx, argv[0], mds_ast_cid, 0, &u->other_lock) < 0) {
                free(u);
                return mds_ast_reject_current_exc(ctx);
            }
            u->has_other_lock = 1;
            u->other = oo->st;
            src_obj = oo;
        }
    }
    return mds_js_submit_job2(ctx, tv, mds_ast_cid, 0, src_obj, mds_ast_eq_work, mds_ast_eq_finish, mds_ast_eq_free, u,
        "SyntaxTree.equals");
}

// Async offloaded clone (supports cloning memory <-> disk or changing partitionSize)
typedef struct {
    ast_store_t* dst;
} mds_ast_clone_ud_t;

static void mds_ast_clone_work(mds_async_job_t* j)
{
    mds_ast_clone_ud_t* u = (mds_ast_clone_ud_t*)j->udata;
    j->err = mds_ast_clone(u->dst, j->obj->st);
}

static JSValue mds_ast_clone_finish(JSContext* ctx, mds_async_job_t* j)
{
    mds_ast_clone_ud_t* u = (mds_ast_clone_ud_t*)j->udata;
    mds_js_obj_t* obj = (mds_js_obj_t*)calloc(1, sizeof(*obj));
    if (!obj)
        return JS_ThrowOutOfMemory(ctx);
    obj->st = u->dst;
    obj->ops = &mds_ast_ops;
    obj->kind = MDS_KIND_SYNTAXTREE;
    u->dst = NULL;
    return dyn_res_wrap(ctx, JS_UNDEFINED, mds_ast_cid, obj, mds_js_common_dispose);
}

static void mds_ast_clone_free(mds_async_job_t* j)
{
    mds_ast_clone_ud_t* u = (mds_ast_clone_ud_t*)j->udata;
    if (!u)
        return;
    if (u->dst)
        (void)ast_store_close(u->dst);
    free(u);
}

static JSValue mds_ast_clone_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    MDS_GET_OBJ(o, ctx, tv, mds_ast_cid, 0, "SyntaxTree.clone");
    if (!o)
        return JS_EXCEPTION;
    mds_opts_t opts;
    const char* ph = NULL;
    JSValue pv = JS_UNDEFINED;
    if (argc > 1)
        return JS_ThrowTypeError(ctx, "SyntaxTree.clone: expected a single options object");
    if (argc == 1 && !JS_IsUndefined(argv[0]) && !JS_IsNull(argv[0])) {
        static const char* const clone_keys[] = { "path", "preload", "partitionSize", "metaPartitionSize", "maxResidentBytes" };
        if (dyn_opts_strict(ctx, argv[0], clone_keys, (int)countof(clone_keys)) < 0)
            return JS_EXCEPTION;
    }
    if (argc >= 1 && mds_js_parse_opts(ctx, argv[0], NULL, &opts, &ph, &pv, "SyntaxTree.clone") < 0)
        return JS_EXCEPTION;
    if (argc == 0)
        memset(&opts, 0, sizeof(opts));
    ast_store_t* dst = NULL;
    int rc = mds_ast_ops_create_st(MDS_KIND_SYNTAXTREE, &opts, &dst);
    mds_js_release_opts(ctx, ph, pv);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "SyntaxTree.clone");
    mds_ast_clone_ud_t* u = (mds_ast_clone_ud_t*)calloc(1, sizeof(*u));
    if (!u) {
        (void)ast_store_close(dst);
        return JS_ThrowOutOfMemory(ctx);
    }
    u->dst = dst;
    return mds_js_submit_job(ctx, tv, mds_ast_cid, 0, mds_ast_clone_work, mds_ast_clone_finish, mds_ast_clone_free, u,
        "SyntaxTree.clone");
}

static JSValue mds_ast_persist_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    return mds_js_common_persist(ctx, tv, argc, argv, mds_ast_cid, "SyntaxTree.persist");
}

static JSValue mds_ast_verify_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_verify(ctx, tv, mds_ast_cid, "SyntaxTree.verify");
}

static JSValue mds_ast_evict_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_evict_cold(ctx, tv, mds_ast_cid, "SyntaxTree.evictCold");
}

static JSValue mds_ast_compact_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_compact(ctx, tv, mds_ast_cid, "SyntaxTree.compact");
}

static JSValue mds_ast_stats_js(JSContext* ctx, JSValueConst tv, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return mds_js_common_stats(ctx, tv, mds_ast_cid, "SyntaxTree.mmapStats");
}

static const JSCFunctionListEntry mds_ast_proto[] = {
    JS_CGETSET_MAGIC_DEF("size", mds_ast_getter, NULL, 0),
    JS_CGETSET_MAGIC_DEF("roots", mds_ast_getter, NULL, 1),
    JS_CGETSET_MAGIC_DEF("kinds", mds_ast_getter, NULL, 2),
    JS_CGETSET_MAGIC_DEF("roles", mds_ast_getter, NULL, 3),
    JS_CFUNC_MAGIC_DEF("kind", 1, mds_ast_at_js, 0),
    JS_CFUNC_MAGIC_DEF("parent", 1, mds_ast_at_js, 1),
    JS_CFUNC_MAGIC_DEF("end", 1, mds_ast_at_js, 2),
    JS_CFUNC_MAGIC_DEF("depth", 1, mds_ast_at_js, 3),
    JS_CFUNC_MAGIC_DEF("role", 1, mds_ast_at_js, 4),
    JS_CFUNC_MAGIC_DEF("value", 1, mds_ast_at_js, 5),
    JS_CFUNC_MAGIC_DEF("orig", 1, mds_ast_at_js, 6),
    JS_CFUNC_MAGIC_DEF("kindName", 1, mds_ast_at_js, 7),
    JS_CFUNC_MAGIC_DEF("span", 1, mds_ast_at_js, 8),
    JS_CFUNC_DEF("column", 1, mds_ast_column_js),
    JS_CFUNC_DEF("children", 1, mds_ast_children_js),
    JS_CFUNC_DEF("ofKind", 2, mds_ast_of_kind_js),
    JS_CFUNC_DEF("ancestorOfKind", 2, mds_ast_ancestor_js),
    JS_CFUNC_DEF("isAncestor", 2, mds_ast_is_ancestor_js),
    JS_CFUNC_DEF("childrenOfKind", 2, mds_ast_children_of_kind_js),
    JS_CFUNC_DEF("childByRole", 2, mds_ast_child_by_role_js),
    JS_CFUNC_DEF("nearestAncestorAny", 2, mds_ast_nearest_anc_any_js),
    JS_CFUNC_DEF("findInSubtree", 2, mds_ast_find_in_subtree_js),
    JS_CFUNC_DEF("subtreesJoin", 3, mds_ast_subtrees_join_js),
    JS_CFUNC_DEF("equals", 1, mds_ast_equals_js),
    JS_CFUNC_DEF("clone", 1, mds_ast_clone_js),
    JS_CFUNC_DEF("persist", 1, mds_ast_persist_js),
    JS_CFUNC_DEF("verify", 0, mds_ast_verify_js),
    JS_CFUNC_DEF("evictCold", 0, mds_ast_evict_js),
    JS_CFUNC_DEF("compact", 0, mds_ast_compact_js),
    JS_CFUNC_DEF("mmapStats", 0, mds_ast_stats_js),
    JS_PROP_STRING_DEF("[Symbol.toStringTag]", "MmapSyntaxTree", JS_PROP_CONFIGURABLE),
};

_Static_assert(sizeof(mds_ast_proto) / sizeof(mds_ast_proto[0]) == 31u, "mds_ast_proto count");

static const JSCFunctionListEntry mds_ast_static[] = {
    JS_CFUNC_DEF("fromParents", 1, mds_ast_from_parents_js),
    JS_CFUNC_DEF("open", 1, mds_ast_open_js),
};

int mds_ast_register(JSContext* ctx, JSModuleDef* m)
{
    return dyn_register_class_static(ctx, m, &mds_ast_cid, &mds_ast_class,
        mds_ast_proto, (int)countof(mds_ast_proto), mds_ast_static, (int)countof(mds_ast_static),
        mds_ast_ctor, "SyntaxTree");
}

#endif
