#include "structures-internal.h"
#include "core/ds/ds-ast.h"
#include "core/dyn-par.h"
#include <string.h>

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_STRUCTURES)

typedef struct {
    dyn_ast_par_fn fn;
    void* arg;
} dsx_par_job;

static void dsx_par_worker(void* arg, unsigned w, unsigned nw, dyn_par_t* par)
{
    dsx_par_job* j = (dsx_par_job*)arg;
    j->fn(j->arg, w, nw, par);
}

static unsigned dsx_par_plan(void* ud, size_t units, size_t min_units, unsigned cap)
{
    (void)ud;
    return dyn_par_plan(units, min_units, cap);
}

static unsigned dsx_par_run(void* ud, unsigned nw, dyn_ast_par_fn fn, void* arg)
{
    dsx_par_job j;
    (void)ud;
    j.fn = fn;
    j.arg = arg;
    return dyn_par_run(nw, dsx_par_worker, &j);
}

static void dsx_par_barrier(void* par)
{
    dyn_par_barrier((dyn_par_t*)par);
}

static const dyn_ast_par dsx_par = { dsx_par_plan, dsx_par_run, dsx_par_barrier, NULL };

typedef struct {
    char* blob;
    uint32_t* off;
    uint32_t count;
} dsx_names_t;

typedef struct {
    dyn_ast_t* t;
    dsx_names_t kinds, roles;
} dsx_st_t;

static void dsx_names_free(dsx_names_t* nm)
{
    dyn_ds_free(nm->blob);
    dyn_ds_free(nm->off);
    nm->blob = NULL;
    nm->off = NULL;
    nm->count = 0;
}

static void dsx_st_free(void* native)
{
    dsx_st_t* s = (dsx_st_t*)native;
    if (!s)
        return;
    dyn_ast_free(s->t);
    dsx_names_free(&s->kinds);
    dsx_names_free(&s->roles);
    dyn_ds_free(s);
}

JSClassID dsx_st_class_id;

DYN_FINALIZER(dsx_st)

const JSClassDef dsx_st_class = { "SyntaxTree", .finalizer = dsx_st_finalizer };

static int dsx_names_set(dsx_names_t* nm, const char* const* s, const size_t* len, uint32_t count)
{
    size_t total = 0, at = 0;
    uint32_t i;
    for (i = 0; i < count; i++) {
        total += len[i];
        if (total > 0x7FFFFFFFu)
            return -1;
    }
    nm->blob = (char*)dyn_ds_malloc(total ? total : 1);
    nm->off = (uint32_t*)dyn_ds_malloc(sizeof(uint32_t) * ((size_t)count + 1));
    if (!nm->blob || !nm->off) {
        dsx_names_free(nm);
        return -1;
    }
    for (i = 0; i < count; i++) {
        nm->off[i] = (uint32_t)at;
        if (len[i])
            memcpy(nm->blob + at, s[i], len[i]);
        at += len[i];
    }
    nm->off[count] = (uint32_t)at;
    nm->count = count;
    return 0;
}

static int dsx_names_from_js(JSContext* ctx, JSValueConst arr, uint32_t max, const char* what, dsx_names_t* nm)
{
    JSValue lv;
    uint32_t n, i;
    const char** s = NULL;
    size_t* len = NULL;
    int rc = -1;
    memset(nm, 0, sizeof(*nm));
    if (!JS_IsArray(ctx, arr)) {
        JS_ThrowTypeError(ctx, "SyntaxTree: %s must be an array of strings", what);
        return -1;
    }
    lv = JS_GetPropertyStr(ctx, arr, "length");
    if (JS_ToUint32(ctx, &n, lv)) {
        JS_FreeValue(ctx, lv);
        return -1;
    }
    JS_FreeValue(ctx, lv);
    if (n > max) {
        JS_ThrowRangeError(ctx, "SyntaxTree: at most %u %s", max, what);
        return -1;
    }
    s = (const char**)dyn_ds_calloc(n ? n : 1, sizeof(*s));
    len = (size_t*)dyn_ds_calloc(n ? n : 1, sizeof(*len));
    if (!s || !len) {
        JS_ThrowOutOfMemory(ctx);
        goto done;
    }
    for (i = 0; i < n; i++) {
        JSValue v = JS_GetPropertyUint32(ctx, arr, i);
        if (JS_IsException(v))
            goto done;
        if (!JS_IsString(v)) {
            JS_FreeValue(ctx, v);
            JS_ThrowTypeError(ctx, "SyntaxTree: %s[%u] is not a string", what, i);
            goto done;
        }
        s[i] = JS_ToCStringLen(ctx, &len[i], v);
        JS_FreeValue(ctx, v);
        if (!s[i])
            goto done;
    }
    if (dsx_names_set(nm, s, len, n) < 0) {
        JS_ThrowOutOfMemory(ctx);
        goto done;
    }
    rc = 0;
done:
    if (s)
        for (i = 0; i < n; i++)
            if (s[i])
                JS_FreeCString(ctx, s[i]);
    dyn_ds_free(s);
    dyn_ds_free(len);
    return rc;
}

static JSValue dsx_name_at(JSContext* ctx, const dsx_names_t* nm, uint32_t i)
{
    return JS_NewStringLenWtf8(ctx, nm->blob + nm->off[i], nm->off[i + 1] - nm->off[i]);
}

static const char* const dsx_st_cols[] = { "parent", "kind", "role", "order", "tok", "tokEnd", "value" };

static int dsx_st_shared(JSContext* ctx, JSValueConst v)
{
    size_t off, len, bpe;
    int sh;
    JSValue buf = JS_GetTypedArrayBuffer(ctx, v, &off, &len, &bpe);
    if (JS_IsException(buf))
        return -1;
    sh = JS_IsSharedArrayBuffer(buf);
    JS_FreeValue(ctx, buf);
    if (sh) {
        JS_ThrowTypeError(ctx, "SyntaxTree: columns must not be backed by a SharedArrayBuffer");
        return -1;
    }
    return 0;
}

static const void* dsx_st_column(JSContext* ctx, JSValueConst v, const char* name, int want, size_t esz, uint32_t n, int required)
{
    size_t bytes;
    const uint8_t* p;
    if (JS_IsUndefined(v)) {
        if (required)
            JS_ThrowTypeError(ctx, "SyntaxTree: column %s is required", name);
        return NULL;
    }
    if (sdb_typed_kind_pub(v) != want) {
        JS_ThrowTypeError(ctx, "SyntaxTree: column %s has the wrong typed array type", name);
        return NULL;
    }
    if (dsx_st_shared(ctx, v) < 0)
        return NULL;
    p = sdb_typed_bytes_pub(ctx, v, &bytes);
    if (!p)
        return NULL;
    if (bytes != (size_t)n * esz) {
        JS_ThrowRangeError(ctx, "SyntaxTree: column %s length must equal parent length", name);
        return NULL;
    }
    return p ? p : (const void*)"";
}

static JSValue dsx_st_throw(JSContext* ctx, int rc)
{
    switch (rc) {
    case DYN_AST_ENOMEM:
        return JS_ThrowOutOfMemory(ctx);
    case DYN_AST_ELIMIT:
        return JS_ThrowRangeError(ctx, "SyntaxTree: size limit exceeded");
    case DYN_AST_EPARENT:
        return JS_ThrowRangeError(ctx, "SyntaxTree: parent out of range");
    case DYN_AST_ECYCLE:
        return JS_ThrowRangeError(ctx, "SyntaxTree: parent links form a cycle");
    case DYN_AST_ENEST:
        return JS_ThrowRangeError(ctx, "SyntaxTree: subtree ends do not nest");
    case DYN_AST_EKIND:
        return JS_ThrowRangeError(ctx, "SyntaxTree: kind out of range");
    case DYN_AST_EROLE:
        return JS_ThrowRangeError(ctx, "SyntaxTree: role out of range");
    case DYN_AST_ESPAN:
        return JS_ThrowRangeError(ctx, "SyntaxTree: tok > tokEnd or only one of tok/tokEnd given");
    default:
        return JS_ThrowRangeError(ctx, "SyntaxTree: orig is not a permutation");
    }
}

static JSValue dsx_st_wrap(JSContext* ctx, dsx_st_t* s)
{
    return dyn_plain_wrap(ctx, JS_UNDEFINED, dsx_st_class_id, s, dsx_st_free);
}

JSValue dsx_st_from_parents(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    JSValue col[7], kv = JS_UNDEFINED, rv = JS_UNDEFINED, pv;
    const int types[7] = { JS_TYPED_ARRAY_UINT32, JS_TYPED_ARRAY_UINT16, JS_TYPED_ARRAY_UINT8, JS_TYPED_ARRAY_UINT32,
        JS_TYPED_ARRAY_UINT32, JS_TYPED_ARRAY_UINT32, JS_TYPED_ARRAY_UINT32 };
    const size_t esz[7] = { 4, 2, 1, 4, 4, 4, 4 };
    const void* p[7] = { 0 };
    dsx_st_t* s = NULL;
    dyn_ast_input in;
    size_t bytes;
    int i, rc;
    JSValue ret = JS_EXCEPTION;
    (void)this_val;
    for (i = 0; i < 7; i++)
        col[i] = JS_UNDEFINED;
    if (argc < 1 || !JS_IsObject(argv[0]))
        return JS_ThrowTypeError(ctx, "SyntaxTree.fromParents: columns must be an object");
    for (i = 0; i < 7; i++) {
        col[i] = JS_GetPropertyStr(ctx, argv[0], dsx_st_cols[i]);
        if (JS_IsException(col[i]))
            goto done;
    }
    if (argc < 2 || !JS_IsObject(argv[1])) {
        JS_ThrowTypeError(ctx, "SyntaxTree.fromParents: options with kinds are required");
        goto done;
    }
    kv = JS_GetPropertyStr(ctx, argv[1], "kinds");
    if (JS_IsException(kv))
        goto done;
    rv = JS_GetPropertyStr(ctx, argv[1], "roles");
    if (JS_IsException(rv))
        goto done;
    s = (dsx_st_t*)dyn_ds_calloc(1, sizeof(*s));
    if (!s) {
        JS_ThrowOutOfMemory(ctx);
        goto done;
    }
    if (dsx_names_from_js(ctx, kv, DYN_AST_MAX_KINDS, "kinds", &s->kinds) < 0)
        goto done;
    if (s->kinds.count == 0) {
        JS_ThrowRangeError(ctx, "SyntaxTree: kinds must not be empty");
        goto done;
    }
    if (!JS_IsUndefined(rv) && dsx_names_from_js(ctx, rv, DYN_AST_MAX_ROLES, "roles", &s->roles) < 0)
        goto done;
    pv = col[0];
    if (sdb_typed_kind_pub(pv) != JS_TYPED_ARRAY_UINT32) {
        JS_ThrowTypeError(ctx, "SyntaxTree: column parent must be a Uint32Array");
        goto done;
    }
    if (!sdb_typed_bytes_pub(ctx, pv, &bytes))
        goto done;
    if (bytes / 4 > DYN_AST_MAX_NODES) {
        JS_ThrowRangeError(ctx, "SyntaxTree: at most %u nodes", DYN_AST_MAX_NODES);
        goto done;
    }
    memset(&in, 0, sizeof(in));
    in.n = (uint32_t)(bytes / 4);
    for (i = 0; i < 7; i++) {
        p[i] = dsx_st_column(ctx, col[i], dsx_st_cols[i], types[i], esz[i], in.n, i < 2);
        if (!p[i] && (i < 2 || !JS_IsUndefined(col[i])))
            goto done;
    }
    if (!p[2])
        dsx_names_free(&s->roles);
    in.nkinds = s->kinds.count;
    in.nroles = s->roles.count;
    in.parent = (const uint32_t*)p[0];
    in.kind = (const uint16_t*)p[1];
    in.role = (const uint8_t*)p[2];
    in.order = (const uint32_t*)p[3];
    in.tok = (const uint32_t*)p[4];
    in.tok_end = (const uint32_t*)p[5];
    in.value = (const uint32_t*)p[6];
    in.par = &dsx_par;
    rc = dyn_ast_from_parents(&in, &s->t);
    if (rc != DYN_AST_OK) {
        dsx_st_throw(ctx, rc);
        goto done;
    }
    ret = dsx_st_wrap(ctx, s);
    s = NULL;
done:
    dsx_st_free(s);
    for (i = 0; i < 7; i++)
        JS_FreeValue(ctx, col[i]);
    JS_FreeValue(ctx, kv);
    JS_FreeValue(ctx, rv);
    return ret;
}

JSValue dsx_st_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    (void)new_target;
    (void)argc;
    (void)argv;
    return JS_ThrowTypeError(ctx, "SyntaxTree: use SyntaxTree.fromParents() or SyntaxTree.load()");
}

static dsx_st_t* dsx_st_this(JSContext* ctx, JSValueConst this_val)
{
    return (dsx_st_t*)dyn_plain_get(ctx, this_val, dsx_st_class_id);
}

static int dsx_st_node(JSContext* ctx, JSValueConst v, uint32_t n, int allow_none, uint32_t* out)
{
    double d;
    if (allow_none && JS_IsUndefined(v)) {
        *out = DYN_AST_NONE;
        return 0;
    }
    if (JS_ToFloat64(ctx, &d, v))
        return -1;
    if (!(d >= 0) || d >= (double)n || d != (double)(uint32_t)d) {
        JS_ThrowRangeError(ctx, "SyntaxTree: node out of range");
        return -1;
    }
    *out = (uint32_t)d;
    return 0;
}

static int dsx_st_kind(JSContext* ctx, const dsx_st_t* s, JSValueConst v, uint32_t* out)
{
    if (JS_IsString(v)) {
        size_t len;
        uint32_t k;
        const char* str = JS_ToCStringLen(ctx, &len, v);
        if (!str)
            return -1;
        for (k = 0; k < s->kinds.count; k++)
            if (s->kinds.off[k + 1] - s->kinds.off[k] == len && memcmp(s->kinds.blob + s->kinds.off[k], str, len) == 0)
                break;
        JS_FreeCString(ctx, str);
        if (k == s->kinds.count) {
            JS_ThrowRangeError(ctx, "SyntaxTree: unknown kind name");
            return -1;
        }
        *out = k;
        return 0;
    }
    {
        double d;
        if (JS_ToFloat64(ctx, &d, v))
            return -1;
        if (!(d >= 0) || d >= (double)s->kinds.count || d != (double)(uint32_t)d) {
            JS_ThrowRangeError(ctx, "SyntaxTree: kind out of range");
            return -1;
        }
        *out = (uint32_t)d;
    }
    return 0;
}

static JSValue dsx_st_get(JSContext* ctx, JSValueConst this_val, int magic)
{
    dsx_st_t* s = dsx_st_this(ctx, this_val);
    JSValue arr;
    const dsx_names_t* nm;
    uint32_t i;
    if (!s)
        return JS_EXCEPTION;
    if (magic == 0)
        return JS_NewInt64(ctx, s->t->n);
    if (magic == 1)
        return JS_NewInt64(ctx, s->t->nroots);
    if (magic == 4)
        return JS_NewInt64(ctx, (int64_t)dyn_ast_memory(s->t) + s->kinds.off[s->kinds.count] + 4 * ((int64_t)s->kinds.count + 1)
            + (s->roles.off ? s->roles.off[s->roles.count] + 4 * ((int64_t)s->roles.count + 1) : 0));
    nm = magic == 2 ? &s->kinds : &s->roles;
    arr = JS_NewArray(ctx);
    if (JS_IsException(arr))
        return arr;
    for (i = 0; i < nm->count; i++) {
        JSValue v = dsx_name_at(ctx, nm, i);
        if (JS_IsException(v) || JS_SetPropertyUint32(ctx, arr, i, v) < 0) {
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
    }
    return arr;
}

static JSValue dsx_st_at(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    uint32_t i, v;
    const dyn_ast_t* t;
    dsx_st_t* s = dsx_st_this(ctx, this_val);
    (void)argc;
    if (!s || dsx_st_node(ctx, argv[0], s->t->n, 0, &i))
        return JS_EXCEPTION;
    t = s->t;
    switch (magic) {
    case 0:
        return JS_NewInt32(ctx, t->kind[i]);
    case 1:
        v = t->parent[i];
        return v == DYN_AST_NONE ? JS_NewInt32(ctx, -1) : JS_NewInt64(ctx, v);
    case 2:
        return JS_NewInt64(ctx, t->end[i]);
    case 3:
        return JS_NewInt64(ctx, t->depth[i]);
    case 4:
        return t->role ? JS_NewInt32(ctx, t->role[i]) : JS_UNDEFINED;
    case 5:
        return t->value ? JS_NewInt64(ctx, t->value[i]) : JS_UNDEFINED;
    case 6:
        return JS_NewInt64(ctx, t->orig[i]);
    case 7:
        return dsx_name_at(ctx, &s->kinds, t->kind[i]);
    default: {
        JSValue a;
        if (!t->tok)
            return JS_UNDEFINED;
        a = JS_NewArray(ctx);
        if (JS_IsException(a))
            return a;
        if (JS_SetPropertyUint32(ctx, a, 0, JS_NewInt64(ctx, t->tok[i])) < 0
            || JS_SetPropertyUint32(ctx, a, 1, JS_NewInt64(ctx, t->tok_end[i])) < 0) {
            JS_FreeValue(ctx, a);
            return JS_EXCEPTION;
        }
        return a;
    }
    }
}

static const char* const dsx_st_outcols[] = { "kind", "role", "parent", "end", "depth", "tok", "tokEnd", "value", "orig" };

static JSValue dsx_st_column_get(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dsx_st_t* s = dsx_st_this(ctx, this_val);
    const dyn_ast_t* t;
    const char* name;
    size_t len;
    int c;
    (void)argc;
    if (!s)
        return JS_EXCEPTION;
    if (!JS_IsString(argv[0]))
        return JS_ThrowTypeError(ctx, "SyntaxTree.column: name must be a string");
    name = JS_ToCStringLen(ctx, &len, argv[0]);
    if (!name)
        return JS_EXCEPTION;
    for (c = 0; c < 9; c++)
        if (strlen(dsx_st_outcols[c]) == len && memcmp(dsx_st_outcols[c], name, len) == 0)
            break;
    JS_FreeCString(ctx, name);
    t = s->t;
    switch (c) {
    case 0:
        return dsx_typed_copy(ctx, t->kind, t->n, 2, JS_TYPED_ARRAY_UINT16);
    case 1:
        return t->role ? dsx_typed_copy(ctx, t->role, t->n, 1, JS_TYPED_ARRAY_UINT8) : JS_UNDEFINED;
    case 2:
        return dsx_typed_copy(ctx, t->parent, t->n, 4, JS_TYPED_ARRAY_UINT32);
    case 3:
        return dsx_typed_copy(ctx, t->end, t->n, 4, JS_TYPED_ARRAY_UINT32);
    case 4:
        return dsx_typed_copy(ctx, t->depth, t->n, 4, JS_TYPED_ARRAY_UINT32);
    case 5:
        return t->tok ? dsx_typed_copy(ctx, t->tok, t->n, 4, JS_TYPED_ARRAY_UINT32) : JS_UNDEFINED;
    case 6:
        return t->tok ? dsx_typed_copy(ctx, t->tok_end, t->n, 4, JS_TYPED_ARRAY_UINT32) : JS_UNDEFINED;
    case 7:
        return t->value ? dsx_typed_copy(ctx, t->value, t->n, 4, JS_TYPED_ARRAY_UINT32) : JS_UNDEFINED;
    case 8:
        return dsx_typed_copy(ctx, t->orig, t->n, 4, JS_TYPED_ARRAY_UINT32);
    default:
        return JS_ThrowRangeError(ctx, "SyntaxTree.column: unknown column");
    }
}

static JSValue dsx_st_children(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dsx_st_t* s = dsx_st_this(ctx, this_val);
    uint32_t i, cnt, *buf;
    JSValue out;
    if (!s || dsx_st_node(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, s->t->n, 1, &i))
        return JS_EXCEPTION;
    cnt = dyn_ast_children(s->t, i, NULL, 0);
    buf = (uint32_t*)dyn_ds_malloc(sizeof(uint32_t) * (cnt ? cnt : 1));
    if (!buf)
        return JS_ThrowOutOfMemory(ctx);
    dyn_ast_children(s->t, i, buf, cnt);
    out = dsx_typed_copy(ctx, buf, cnt, 4, JS_TYPED_ARRAY_UINT32);
    dyn_ds_free(buf);
    return out;
}

static JSValue dsx_st_of_kind(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dsx_st_t* s = dsx_st_this(ctx, this_val);
    uint32_t k, i, cnt;
    const uint32_t* ids;
    if (!s || dsx_st_kind(ctx, s, argv[0], &k) || dsx_st_node(ctx, argc > 1 ? argv[1] : JS_UNDEFINED, s->t->n, 1, &i))
        return JS_EXCEPTION;
    ids = dyn_ast_of_kind(s->t, i, k, &cnt);
    return dsx_typed_copy(ctx, ids, cnt, 4, JS_TYPED_ARRAY_UINT32);
}

static JSValue dsx_st_ancestor(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dsx_st_t* s = dsx_st_this(ctx, this_val);
    uint32_t i, k, a;
    (void)argc;
    if (!s || dsx_st_node(ctx, argv[0], s->t->n, 0, &i) || dsx_st_kind(ctx, s, argv[1], &k))
        return JS_EXCEPTION;
    a = dyn_ast_ancestor_of_kind(s->t, i, k);
    return a == DYN_AST_NONE ? JS_NewInt32(ctx, -1) : JS_NewInt64(ctx, a);
}

static JSValue dsx_st_is_ancestor(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dsx_st_t* s = dsx_st_this(ctx, this_val);
    uint32_t a, b;
    (void)argc;
    if (!s || dsx_st_node(ctx, argv[0], s->t->n, 0, &a) || dsx_st_node(ctx, argv[1], s->t->n, 0, &b))
        return JS_EXCEPTION;
    return JS_NewBool(ctx, dyn_ast_is_ancestor(s->t, a, b));
}

static int dsx_names_copy(dsx_names_t* dst, const dsx_names_t* src)
{
    memset(dst, 0, sizeof(*dst));
    if (!src->off)
        return 0;
    dst->blob = (char*)dyn_ds_malloc(src->off[src->count] ? src->off[src->count] : 1);
    dst->off = (uint32_t*)dyn_ds_malloc(sizeof(uint32_t) * ((size_t)src->count + 1));
    if (!dst->blob || !dst->off) {
        dsx_names_free(dst);
        return -1;
    }
    memcpy(dst->blob, src->blob, src->off[src->count]);
    memcpy(dst->off, src->off, sizeof(uint32_t) * ((size_t)src->count + 1));
    dst->count = src->count;
    return 0;
}

static JSValue dsx_st_clone(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dsx_st_t* s = dsx_st_this(ctx, this_val);
    dsx_st_t* c;
    (void)argc;
    (void)argv;
    if (!s)
        return JS_EXCEPTION;
    c = (dsx_st_t*)dyn_ds_calloc(1, sizeof(*c));
    if (!c || !(c->t = dyn_ast_clone(s->t)) || dsx_names_copy(&c->kinds, &s->kinds) < 0 || dsx_names_copy(&c->roles, &s->roles) < 0) {
        dsx_st_free(c);
        return JS_ThrowOutOfMemory(ctx);
    }
    return dsx_st_wrap(ctx, c);
}

static int dsx_names_eq(const dsx_names_t* a, const dsx_names_t* b)
{
    if (a->count != b->count)
        return 0;
    if (!a->count)
        return 1;
    return memcmp(a->off, b->off, sizeof(uint32_t) * ((size_t)a->count + 1)) == 0
        && memcmp(a->blob, b->blob, a->off[a->count]) == 0;
}

static JSValue dsx_st_equals(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    dsx_st_t* s = dsx_st_this(ctx, this_val);
    dsx_st_t* o;
    (void)argc;
    if (!s)
        return JS_EXCEPTION;
    if (!JS_IsObject(argv[0]) || JS_GetClassID(argv[0]) != dsx_st_class_id)
        return JS_FALSE;
    o = (dsx_st_t*)JS_GetOpaque(argv[0], dsx_st_class_id);
    if (!o)
        return JS_FALSE;
    return JS_NewBool(ctx, dyn_ast_equals(s->t, o->t) && dsx_names_eq(&s->kinds, &o->kinds) && dsx_names_eq(&s->roles, &o->roles));
}

const JSCFunctionListEntry dsx_st_proto[] = {
    JS_CGETSET_MAGIC_DEF("size", dsx_st_get, NULL, 0),
    JS_CGETSET_MAGIC_DEF("roots", dsx_st_get, NULL, 1),
    JS_CGETSET_MAGIC_DEF("kinds", dsx_st_get, NULL, 2),
    JS_CGETSET_MAGIC_DEF("roles", dsx_st_get, NULL, 3),
    JS_CGETSET_MAGIC_DEF("memoryUsage", dsx_st_get, NULL, 4),
    JS_CFUNC_MAGIC_DEF("kind", 1, dsx_st_at, 0),
    JS_CFUNC_MAGIC_DEF("parent", 1, dsx_st_at, 1),
    JS_CFUNC_MAGIC_DEF("end", 1, dsx_st_at, 2),
    JS_CFUNC_MAGIC_DEF("depth", 1, dsx_st_at, 3),
    JS_CFUNC_MAGIC_DEF("role", 1, dsx_st_at, 4),
    JS_CFUNC_MAGIC_DEF("value", 1, dsx_st_at, 5),
    JS_CFUNC_MAGIC_DEF("orig", 1, dsx_st_at, 6),
    JS_CFUNC_MAGIC_DEF("kindName", 1, dsx_st_at, 7),
    JS_CFUNC_MAGIC_DEF("span", 1, dsx_st_at, 8),
    JS_CFUNC_DEF("column", 1, dsx_st_column_get),
    JS_CFUNC_DEF("children", 1, dsx_st_children),
    JS_CFUNC_DEF("ofKind", 2, dsx_st_of_kind),
    JS_CFUNC_DEF("ancestorOfKind", 2, dsx_st_ancestor),
    JS_CFUNC_DEF("isAncestor", 2, dsx_st_is_ancestor),
    JS_CFUNC_DEF("clone", 0, dsx_st_clone),
    JS_CFUNC_DEF("equals", 1, dsx_st_equals),
};

static int dsx_names_write(dyn_ser_t* w, const dsx_names_t* nm)
{
    uint32_t i;
    if (dyn_ser_u32(w, nm->count) < 0)
        return -1;
    for (i = 0; i < nm->count; i++)
        if (dyn_ser_blob(w, nm->blob + nm->off[i], nm->off[i + 1] - nm->off[i]) < 0)
            return -1;
    return 0;
}

int dsx_st_write(JSContext* ctx, dyn_ser_t* w, JSValueConst obj)
{
    dsx_st_t* s = JS_GetOpaque(obj, dsx_st_class_id);
    const dyn_ast_t* t;
    uint32_t flags, i;
    if (!s)
        return -1;
    t = s->t;
    flags = (t->role ? 1u : 0) | (t->tok ? 2u : 0) | (t->value ? 4u : 0);
    if (dyn_ser_u32(w, t->n) < 0 || dyn_ser_u32(w, flags) < 0 || dsx_names_write(w, &s->kinds) < 0
        || dsx_names_write(w, &s->roles) < 0 || dyn_ser_u32s(w, t->end, t->n) < 0 || dyn_ser_u32s(w, t->orig, t->n) < 0)
        goto oom;
    for (i = 0; i < t->n; i++)
        if (dyn_ser_u16(w, t->kind[i]) < 0)
            goto oom;
    if ((t->role && dyn_ser_raw(w, t->role, t->n) < 0)
        || (t->tok && (dyn_ser_u32s(w, t->tok, t->n) < 0 || dyn_ser_u32s(w, t->tok_end, t->n) < 0))
        || (t->value && dyn_ser_u32s(w, t->value, t->n) < 0))
        goto oom;
    return 0;
oom:
    JS_ThrowOutOfMemory(ctx);
    return -1;
}

static int dsx_names_read(dyn_de_t* r, uint32_t max, dsx_names_t* nm)
{
    uint32_t n, i;
    const char** s = NULL;
    size_t* len = NULL;
    int rc = -1;
    memset(nm, 0, sizeof(*nm));
    if (dyn_de_count(r, &n, 4) < 0 || n > max)
        return -1;
    s = (const char**)dyn_ds_calloc(n ? n : 1, sizeof(*s));
    len = (size_t*)dyn_ds_calloc(n ? n : 1, sizeof(*len));
    if (!s || !len)
        goto done;
    for (i = 0; i < n; i++) {
        s[i] = dyn_de_blob(r, &len[i]);
        if (!s[i] || !dyn_de_ok(r))
            goto done;
    }
    rc = dsx_names_set(nm, s, len, n);
done:
    dyn_ds_free(s);
    dyn_ds_free(len);
    return rc;
}

static void* dsx_de_words(dyn_de_t* r, uint32_t n, size_t esz)
{
    const uint8_t* src = dyn_de_raw(r, (size_t)n * esz);
    uint8_t* d;
    size_t i;
    if (!src || !dyn_de_ok(r))
        return NULL;
    d = (uint8_t*)dyn_ds_malloc(n ? (size_t)n * esz : 1);
    if (!d)
        return NULL;
    if (esz == 1)
        memcpy(d, src, n);
    else if (esz == 2)
        for (i = 0; i < n; i++) {
            uint16_t v = (uint16_t)(src[2 * i] | (src[2 * i + 1] << 8));
            memcpy(d + 2 * i, &v, 2);
        }
    else
        for (i = 0; i < n; i++) {
            uint32_t v = (uint32_t)src[4 * i] | ((uint32_t)src[4 * i + 1] << 8) | ((uint32_t)src[4 * i + 2] << 16) | ((uint32_t)src[4 * i + 3] << 24);
            memcpy(d + 4 * i, &v, 4);
        }
    return d;
}

JSValue dsx_st_read(JSContext* ctx, dyn_de_t* r, JSValueConst opts)
{
    uint32_t n, flags;
    uint32_t *end = NULL, *orig = NULL, *tok = NULL, *tok_end = NULL, *value = NULL;
    uint16_t* kind = NULL;
    uint8_t* role = NULL;
    dsx_st_t* s;
    dyn_ast_input in;
    int rc;
    JSValue ret = JS_EXCEPTION;
    (void)opts;
    s = (dsx_st_t*)dyn_ds_calloc(1, sizeof(*s));
    if (!s)
        return JS_ThrowOutOfMemory(ctx);
    if (dyn_de_count(r, &n, 2) < 0 || n > DYN_AST_MAX_NODES)
        goto bad;
    flags = dyn_de_u32(r);
    if (!dyn_de_ok(r) || flags > 7 || dsx_names_read(r, DYN_AST_MAX_KINDS, &s->kinds) < 0
        || dsx_names_read(r, DYN_AST_MAX_ROLES, &s->roles) < 0 || !s->kinds.count || (!(flags & 1) && s->roles.count))
        goto bad;
    if (!(end = (uint32_t*)dsx_de_words(r, n, 4)) || !(orig = (uint32_t*)dsx_de_words(r, n, 4))
        || !(kind = (uint16_t*)dsx_de_words(r, n, 2)))
        goto bad;
    if ((flags & 1) && !(role = (uint8_t*)dsx_de_words(r, n, 1)))
        goto bad;
    if ((flags & 2) && (!(tok = (uint32_t*)dsx_de_words(r, n, 4)) || !(tok_end = (uint32_t*)dsx_de_words(r, n, 4))))
        goto bad;
    if ((flags & 4) && !(value = (uint32_t*)dsx_de_words(r, n, 4)))
        goto bad;
    memset(&in, 0, sizeof(in));
    in.n = n;
    in.nkinds = s->kinds.count;
    in.nroles = s->roles.count;
    in.kind = kind;
    in.role = role;
    in.tok = tok;
    in.tok_end = tok_end;
    in.value = value;
    in.par = &dsx_par;
    rc = dyn_ast_from_preorder(&in, end, orig, &s->t);
    if (rc == DYN_AST_ENOMEM) {
        JS_ThrowOutOfMemory(ctx);
        goto done;
    }
    if (rc != DYN_AST_OK)
        goto bad;
    ret = dsx_st_wrap(ctx, s);
    s = NULL;
    goto done;
bad:
    ret = dyn_codec_throw(ctx, DYN_DE_TRUNCATED);
done:
    dsx_st_free(s);
    dyn_ds_free(end);
    dyn_ds_free(orig);
    dyn_ds_free(kind);
    dyn_ds_free(role);
    dyn_ds_free(tok);
    dyn_ds_free(tok_end);
    dyn_ds_free(value);
    return ret;
}

#endif
