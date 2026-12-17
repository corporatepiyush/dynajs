#include "structures-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_STRUCTURES)

JSClassID ds_iter_class_id;

static JSAtom ds_sym_iter_atom;

typedef struct {
    JSValue* v;
    uint32_t n, i;
} ds_iter_t;

static void ds_iter_finalizer(JSRuntime* rt, JSValue val)
{
    ds_iter_t* it = JS_GetOpaque(val, ds_iter_class_id);
    uint32_t i;
    if (!it)
        return;
    for (i = it->i; i < it->n; i++)
        JS_FreeValueRT(rt, it->v[i]);
    dyn_ds_free(it->v);
    dyn_ds_free(it);
}

static void ds_iter_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark_func)
{
    ds_iter_t* it = JS_GetOpaque(val, ds_iter_class_id);
    uint32_t i;
    if (!it)
        return;
    for (i = it->i; i < it->n; i++)
        JS_MarkValue(rt, it->v[i], mark_func);
}

static const JSClassDef ds_iter_class = {
    "Structure Iterator",
    .finalizer = ds_iter_finalizer,
    .gc_mark = ds_iter_mark,
};

static JSValue ds_iter_next(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int* pdone, int magic)
{
    ds_iter_t* it = JS_GetOpaque2(ctx, this_val, ds_iter_class_id);
    JSValue v;
    (void)argc;
    (void)argv;
    (void)magic;
    *pdone = 0;
    if (!it)
        return JS_EXCEPTION;
    if (it->i >= it->n) {
        *pdone = 1;
        return JS_UNDEFINED;
    }
    v = it->v[it->i];
    it->v[it->i++] = JS_UNDEFINED;
    if (it->i == it->n) {
        dyn_ds_free(it->v);
        it->v = NULL;
        it->n = it->i = 0;
    }
    return v;
}

static const JSCFunctionListEntry ds_iter_funcs[] = {
    JS_ITERATOR_NEXT_DEF("next", 0, ds_iter_next, 0),
};

int ds_iter_install(JSContext* ctx)
{
    JSRuntime* rt = JS_GetRuntime(ctx);
    JSValue g, sy, key, arr, fn, it, p1, p2, proto;
    JS_NewClassID(&ds_iter_class_id);
    if (!JS_IsRegisteredClass(rt, ds_iter_class_id) && JS_NewClass(rt, ds_iter_class_id, &ds_iter_class) < 0) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    g = JS_GetGlobalObject(ctx);
    sy = JS_GetPropertyStr(ctx, g, "Symbol");
    JS_FreeValue(ctx, g);
    if (JS_IsException(sy))
        return -1;
    key = JS_GetPropertyStr(ctx, sy, "iterator");
    JS_FreeValue(ctx, sy);
    if (JS_IsException(key))
        return -1;
    if (ds_sym_iter_atom == JS_ATOM_NULL)
        ds_sym_iter_atom = JS_ValueToAtom(ctx, key);
    JS_FreeValue(ctx, key);
    if (ds_sym_iter_atom == JS_ATOM_NULL)
        return -1;
    arr = JS_NewArray(ctx);
    if (JS_IsException(arr))
        return -1;
    fn = JS_GetProperty(ctx, arr, ds_sym_iter_atom);
    it = JS_IsException(fn) ? JS_EXCEPTION : JS_Call(ctx, fn, arr, 0, NULL);
    JS_FreeValue(ctx, fn);
    JS_FreeValue(ctx, arr);
    if (JS_IsException(it))
        return -1;
    p1 = JS_GetPrototype(ctx, it);
    JS_FreeValue(ctx, it);
    if (JS_IsException(p1))
        return -1;
    p2 = JS_GetPrototype(ctx, p1);
    JS_FreeValue(ctx, p1);
    if (JS_IsException(p2))
        return -1;
    proto = JS_NewObjectProto(ctx, p2);
    JS_FreeValue(ctx, p2);
    if (JS_IsException(proto))
        return -1;
    if (JS_SetPropertyFunctionList(ctx, proto, ds_iter_funcs, countof(ds_iter_funcs)) < 0) {
        JS_FreeValue(ctx, proto);
        return -1;
    }
    JS_SetClassProto(ctx, ds_iter_class_id, proto);
    return 0;
}

JSValue ds_iter_take(JSContext* ctx, JSValue* vals, uint32_t n)
{
    JSValue obj = JS_NewObjectClass(ctx, (int)ds_iter_class_id);
    ds_iter_t* it;
    if (JS_IsException(obj)) {
        ds_vals_free(ctx, vals, n);
        return obj;
    }
    it = (ds_iter_t*)dyn_ds_malloc(sizeof(*it));
    if (!it) {
        ds_vals_free(ctx, vals, n);
        JS_FreeValue(ctx, obj);
        return JS_ThrowOutOfMemory(ctx);
    }
    it->v = vals;
    it->n = n;
    it->i = 0;
    JS_SetOpaque(obj, it);
    return obj;
}

void ds_vals_free(JSContext* ctx, JSValue* vals, uint32_t n)
{
    uint32_t i;
    if (!vals)
        return;
    for (i = 0; i < n; i++)
        JS_FreeValue(ctx, vals[i]);
    dyn_ds_free(vals);
}

JSValue ds_arr_take(JSContext* ctx, JSValue* vals, uint32_t n)
{
    JSValue a;
    if (n > INT32_MAX) {
        ds_vals_free(ctx, vals, n);
        return JS_ThrowRangeError(ctx, "result has more than 2^31-1 elements");
    }
    a = JS_NewArrayFrom(ctx, (int)n, vals);
    dyn_ds_free(vals);
    return a;
}

JSValue* ds_vals_alloc(JSContext* ctx, uint32_t n)
{
    JSValue* v = (JSValue*)dyn_ds_malloc(sizeof(JSValue) * ((size_t)n + 1));
    if (!v)
        JS_ThrowOutOfMemory(ctx);
    return v;
}

static dyn_elem_kind ds_elem_of(int kind)
{
    switch (kind) {
    case JS_TYPED_ARRAY_INT8:
        return DYN_ELEM_I8;
    case JS_TYPED_ARRAY_UINT8:
        return DYN_ELEM_U8;
    case JS_TYPED_ARRAY_UINT8C:
        return DYN_ELEM_U8C;
    case JS_TYPED_ARRAY_INT16:
        return DYN_ELEM_I16;
    case JS_TYPED_ARRAY_UINT16:
        return DYN_ELEM_U16;
    case JS_TYPED_ARRAY_INT32:
        return DYN_ELEM_I32;
    case JS_TYPED_ARRAY_UINT32:
        return DYN_ELEM_U32;
    case JS_TYPED_ARRAY_FLOAT32:
        return DYN_ELEM_F32;
    case JS_TYPED_ARRAY_BIG_INT64:
        return DYN_ELEM_I64;
    case JS_TYPED_ARRAY_BIG_UINT64:
        return DYN_ELEM_U64;
    default:
        return DYN_ELEM_F64;
    }
}

static double ds_typed_get(const uint8_t* p, int kind, size_t i)
{
    dyn_tview_t t;
    t.p = (uint8_t*)(uintptr_t)p;
    t.n = i + 1;
    t.kind = ds_elem_of(kind);
    return dyn_tview_get(&t, i);
}

static size_t ds_bpe(int kind)
{
    switch (kind) {
    case JS_TYPED_ARRAY_INT8:
    case JS_TYPED_ARRAY_UINT8:
    case JS_TYPED_ARRAY_UINT8C:
        return 1;
    case JS_TYPED_ARRAY_INT16:
    case JS_TYPED_ARRAY_UINT16:
    case JS_TYPED_ARRAY_FLOAT16:
        return 2;
    case JS_TYPED_ARRAY_FLOAT64:
    case JS_TYPED_ARRAY_BIG_INT64:
    case JS_TYPED_ARRAY_BIG_UINT64:
        return 8;
    default:
        return 4;
    }
}

static int ds_vals_push(JSContext* ctx, JSValue** vals, uint32_t* n, uint32_t* cap, uint32_t max, const char* what, JSValue v)
{
    if (*n >= max) {
        JS_FreeValue(ctx, v);
        JS_ThrowRangeError(ctx, "%s: more than %u values", what, (unsigned)max);
        return -1;
    }
    if (*n == *cap) {
        uint32_t nc = *cap ? *cap * 2 : 16;
        JSValue* nv;
        if (nc > max)
            nc = max;
        nv = (JSValue*)dyn_ds_realloc(*vals, sizeof(JSValue) * ((size_t)nc + 1));
        if (!nv) {
            JS_FreeValue(ctx, v);
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        *vals = nv;
        *cap = nc;
    }
    (*vals)[(*n)++] = v;
    return 0;
}

static int ds_iter_close(JSContext* ctx, JSValueConst it)
{
    JSValue ex, ret, r;
    if (JS_HasUncatchableException(ctx))
        return -1;
    ex = JS_GetException(ctx);
    ret = JS_GetPropertyStr(ctx, it, "return");
    if (!JS_IsException(ret) && JS_IsFunction(ctx, ret)) {
        r = JS_Call(ctx, ret, it, 0, NULL);
        JS_FreeValue(ctx, r);
    }
    JS_FreeValue(ctx, ret);
    if (JS_HasUncatchableException(ctx)) {
        JS_FreeValue(ctx, ex);
        return -1;
    }
    if (JS_HasException(ctx))
        JS_FreeValue(ctx, JS_GetException(ctx));
    JS_Throw(ctx, ex);
    return -1;
}

static int ds_vals_arraylike(JSContext* ctx, JSValueConst src, const char* what, uint32_t max, JSValue** out, uint32_t* pn)
{
    JSValue lv = JS_GetPropertyStr(ctx, src, "length");
    JSValue* vals = NULL;
    uint32_t n = 0, cap = 0, i;
    double d;
    int bad;
    if (JS_IsException(lv))
        return -1;
    bad = JS_ToFloat64(ctx, &d, lv);
    JS_FreeValue(ctx, lv);
    if (bad)
        return -1;
    d = d > 0 ? trunc(d) : 0;
    if (d > (double)max) {
        JS_ThrowRangeError(ctx, "%s: more than %u values", what, (unsigned)max);
        return -1;
    }
    for (i = 0; i < (uint32_t)d; i++) {
        JSValue e = JS_GetPropertyUint32(ctx, src, i);
        if (JS_IsException(e) || ds_vals_push(ctx, &vals, &n, &cap, max, what, e) < 0) {
            ds_vals_free(ctx, vals, n);
            return -1;
        }
    }
    *out = vals;
    *pn = n;
    return 0;
}

int ds_vals_collect(JSContext* ctx, JSValueConst src, const char* what, uint32_t max, JSValue** out, uint32_t* pn)
{
    int kind = sdb_typed_kind_pub(src);
    JSValue* vals = NULL;
    uint32_t n = 0, cap = 0, i;
    *out = NULL;
    *pn = 0;
    if (kind >= 0) {
        size_t len, bpe = ds_bpe(kind), cnt;
        const uint8_t* p = sdb_typed_bytes_pub(ctx, src, &len);
        if (!p)
            return -1;
        if (kind == JS_TYPED_ARRAY_FLOAT16) {
            JS_ThrowTypeError(ctx, "%s: Float16Array is not accepted", what);
            return -1;
        }
        cnt = len / bpe;
        if (cnt > max) {
            JS_ThrowRangeError(ctx, "%s: more than %u values", what, (unsigned)max);
            return -1;
        }
        vals = ds_vals_alloc(ctx, (uint32_t)cnt);
        if (!vals)
            return -1;
        for (i = 0; i < cnt; i++) {
            if (kind == JS_TYPED_ARRAY_BIG_INT64 || kind == JS_TYPED_ARRAY_BIG_UINT64) {
                uint64_t u;
                memcpy(&u, p + (size_t)i * 8, 8);
                vals[i] = kind == JS_TYPED_ARRAY_BIG_INT64 ? JS_NewBigInt64(ctx, (int64_t)u) : JS_NewBigUint64(ctx, u);
                if (JS_IsException(vals[i])) {
                    ds_vals_free(ctx, vals, i);
                    return -1;
                }
            } else {
                vals[i] = JS_NewFloat64(ctx, ds_typed_get(p, kind, i));
            }
        }
        *out = vals;
        *pn = (uint32_t)cnt;
        return 0;
    }
    if (JS_IsArray(ctx, src) > 0) {
        JSValue* fa;
        uint32_t fc;
        if (JS_GetFastArray(ctx, src, &fa, &fc)) {
            if (fc > max) {
                JS_ThrowRangeError(ctx, "%s: more than %u values", what, (unsigned)max);
                return -1;
            }
            vals = ds_vals_alloc(ctx, fc);
            if (!vals)
                return -1;
            for (i = 0; i < fc; i++)
                vals[i] = JS_DupValue(ctx, fa[i]);
            *out = vals;
            *pn = fc;
            return 0;
        }
        return ds_vals_arraylike(ctx, src, what, max, out, pn);
    }
    if (JS_IsObject(src) && ds_sym_iter_atom != JS_ATOM_NULL) {
        JSValue m = JS_GetProperty(ctx, src, ds_sym_iter_atom), it, next;
        if (JS_IsException(m))
            return -1;
        if (JS_IsFunction(ctx, m)) {
            it = JS_Call(ctx, m, src, 0, NULL);
            JS_FreeValue(ctx, m);
            if (JS_IsException(it))
                return -1;
            if (!JS_IsObject(it)) {
                JS_FreeValue(ctx, it);
                JS_ThrowTypeError(ctx, "%s: iterator is not an object", what);
                return -1;
            }
            next = JS_GetPropertyStr(ctx, it, "next");
            if (JS_IsException(next)) {
                JS_FreeValue(ctx, it);
                return -1;
            }
            for (;;) {
                JSValue r = JS_Call(ctx, next, it, 0, NULL), d, v;
                int done;
                if (JS_IsException(r))
                    goto iter_fail_noclose;
                if (!JS_IsObject(r)) {
                    JS_FreeValue(ctx, r);
                    JS_ThrowTypeError(ctx, "%s: iterator result is not an object", what);
                    goto iter_fail_noclose;
                }
                d = JS_GetPropertyStr(ctx, r, "done");
                if (JS_IsException(d)) {
                    JS_FreeValue(ctx, r);
                    goto iter_fail_noclose;
                }
                done = JS_ToBool(ctx, d);
                JS_FreeValue(ctx, d);
                if (done) {
                    JS_FreeValue(ctx, r);
                    break;
                }
                v = JS_GetPropertyStr(ctx, r, "value");
                JS_FreeValue(ctx, r);
                if (JS_IsException(v))
                    goto iter_fail_noclose;
                if (ds_vals_push(ctx, &vals, &n, &cap, max, what, v) < 0) {
                    ds_iter_close(ctx, it);
                    goto iter_fail_noclose;
                }
            }
            JS_FreeValue(ctx, next);
            JS_FreeValue(ctx, it);
            *out = vals;
            *pn = n;
            return 0;
        iter_fail_noclose:
            JS_FreeValue(ctx, next);
            JS_FreeValue(ctx, it);
            ds_vals_free(ctx, vals, n);
            return -1;
        }
        if (JS_IsUndefined(m) || JS_IsNull(m))
            return ds_vals_arraylike(ctx, src, what, max, out, pn);
        JS_FreeValue(ctx, m);
    }
    JS_ThrowTypeError(ctx, "%s: expected an array, a typed array, an iterable or an array-like", what);
    return -1;
}

int ds_count_arg(JSContext* ctx, int argc, JSValueConst* argv, int i, const char* what, uint32_t* out)
{
    double d;
    *out = UINT32_MAX;
    if (argc <= i || JS_IsUndefined(argv[i]))
        return 0;
    if (JS_ToFloat64(ctx, &d, argv[i]))
        return -1;
    if (d != d)
        d = 0;
    if (d < 0) {
        JS_ThrowRangeError(ctx, "%s must be >= 0", what);
        return -1;
    }
    *out = d >= 4294967295.0 ? UINT32_MAX : (uint32_t)d;
    return 0;
}

int ds_int_arg(JSContext* ctx, JSValueConst v, int64_t* out)
{
    double d;
    if (JS_ToFloat64(ctx, &d, v))
        return -1;
    if (d != d)
        d = 0;
    if (d > 9007199254740991.0)
        d = 9007199254740991.0;
    if (d < -9007199254740991.0)
        d = -9007199254740991.0;
    *out = (int64_t)d;
    return 0;
}

int ds_tdest_open(JSContext* ctx, JSValueConst v, const char* what, int allow_big, dyn_tview_t* d)
{
    int kind = sdb_typed_kind_pub(v);
    size_t len;
    const uint8_t* p;
    if (kind < 0 || kind == JS_TYPED_ARRAY_FLOAT16 || (!allow_big && (kind == JS_TYPED_ARRAY_BIG_INT64 || kind == JS_TYPED_ARRAY_BIG_UINT64))) {
        JS_ThrowTypeError(ctx, "%s: expected a numeric typed array", what);
        return -1;
    }
    if (JS_CheckWritableBuffer(ctx, v) < 0)
        return -1;
    p = sdb_typed_bytes_pub(ctx, v, &len);
    if (!p)
        return -1;
    d->p = (uint8_t*)(uintptr_t)p;
    d->kind = ds_elem_of(kind);
    d->n = len / ds_bpe(kind);
    return 0;
}

int ds_cell_num(void* ud, const dyn_cell_t* c, double* out)
{
    (void)ud;
    return ds_num_of(ds_cell_val(c), out);
}

void ds_cell_dup(void* ud, const dyn_cell_t* in, dyn_cell_t* out)
{
    *out = ds_val_cell(JS_DupValueRT((JSRuntime*)ud, ds_cell_val(in)));
}

int ds_cell_same(void* ud, const dyn_cell_t* a, const dyn_cell_t* b)
{
    return JS_SameValueZero((JSContext*)ud, ds_cell_val(a), ds_cell_val(b)) ? 1 : 0;
}

void ds_cell_mark(void* ud, const dyn_cell_t* c)
{
    ds_marker* m = (ds_marker*)ud;
    JS_MarkValue(m->rt, ds_cell_val(c), m->fn);
}

dyn_cell_t* ds_cells_alloc(JSContext* ctx, uint32_t n)
{
    dyn_cell_t* c = (dyn_cell_t*)dyn_ds_malloc(sizeof(dyn_cell_t) * ((size_t)n + 1));
    if (!c)
        JS_ThrowOutOfMemory(ctx);
    return c;
}

JSValue ds_cells_take(JSContext* ctx, dyn_cell_t* cells, uint32_t n, int as_iter)
{
    JSValue* vals = (JSValue*)(void*)cells;
    uint32_t i;
    for (i = 0; i < n; i++) {
        dyn_cell_t c = cells[i];
        vals[i] = ds_cell_val(&c);
    }
    return as_iter ? ds_iter_take(ctx, vals, n) : ds_arr_take(ctx, vals, n);
}

int ds_cells_collect(JSContext* ctx, JSValueConst src, const char* what, uint32_t max, dyn_cell_t** out, uint32_t* pn)
{
    JSValue* vals;
    dyn_cell_t* cells;
    uint32_t i;
    *out = NULL;
    if (ds_vals_collect(ctx, src, what, max, &vals, pn) < 0)
        return -1;
    cells = (dyn_cell_t*)dyn_ds_realloc(vals, sizeof(dyn_cell_t) * ((size_t)*pn + 1));
    if (!cells) {
        ds_vals_free(ctx, vals, *pn);
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    for (i = *pn; i-- > 0;) {
        JSValue v;
        memcpy(&v, (char*)cells + (size_t)i * sizeof(JSValue), sizeof(v));
        cells[i] = ds_val_cell(v);
    }
    *out = cells;
    return 0;
}

void ds_cells_free(JSContext* ctx, dyn_cell_t* cells, uint32_t n)
{
    if (cells)
        dyn_cells_release(cells, n, ds_cell_release, JS_GetRuntime(ctx));
    dyn_ds_free(cells);
}

int ds_num_of(JSValueConst v, double* out)
{
    int tag = JS_VALUE_GET_TAG(v);
    if (tag == JS_TAG_INT) {
        *out = (double)JS_VALUE_GET_INT(v);
        return 1;
    }
    if (JS_TAG_IS_FLOAT64(tag)) {
        *out = JS_VALUE_GET_FLOAT64(v);
        return 1;
    }
    return 0;
}

int ds_same_class(JSContext* ctx, JSValueConst other, JSClassID id, void** out)
{
    *out = JS_IsObject(other) ? JS_GetOpaque(other, id) : NULL;
    (void)ctx;
    return *out != NULL;
}

int ds_cap_opt(JSContext* ctx, JSValueConst opts, uint32_t max, uint32_t* out)
{
    static const char* const keys[] = { "capacity" };
    JSValue v;
    int rc = 0;
    *out = 0;
    if (!JS_IsObject(opts) || JS_IsFunction(ctx, opts))
        return 0;
    if (dyn_opts_strict(ctx, opts, keys, 1))
        return -1;
    v = JS_GetPropertyStr(ctx, opts, "capacity");
    if (JS_IsException(v))
        return -1;
    if (!JS_IsUndefined(v))
        rc = dyn_size_arg(ctx, v, max, out);
    JS_FreeValue(ctx, v);
    return rc;
}

static int ds_src_array(JSContext* ctx, JSValueConst v, const char* what, JSValue* arr)
{
    JSValue* vals;
    uint32_t n;
    *arr = JS_UNDEFINED;
    if (sdb_typed_kind_pub(v) >= 0 || JS_IsArray(ctx, v) > 0 || !JS_IsObject(v))
        return 0;
    if (ds_vals_collect(ctx, v, what, DYN_DS_MAX_ITEMS, &vals, &n) < 0)
        return -1;
    *arr = ds_arr_take(ctx, vals, n);
    return JS_IsException(*arr) ? -1 : 1;
}

int ds_f64_source(JSContext* ctx, JSValueConst v, const char* what, double** out, uint32_t* pn)
{
    JSValue arr;
    int r = ds_src_array(ctx, v, what, &arr), rc;
    if (r < 0)
        return -1;
    rc = sdb_f64_list(ctx, r ? arr : v, what, out, pn);
    JS_FreeValue(ctx, arr);
    return rc;
}

int ds_u32_source(JSContext* ctx, JSValueConst v, const char* what, uint32_t** out, uint32_t* pn)
{
    JSValue arr;
    int r = ds_src_array(ctx, v, what, &arr), rc;
    if (r < 0)
        return -1;
    rc = sdb_u32_list(ctx, r ? arr : v, what, out, pn);
    JS_FreeValue(ctx, arr);
    return rc;
}

int ds_idx_check(JSContext* ctx, const uint32_t* v, uint32_t k, uint32_t limit, const char* what)
{
    int64_t bad = dyn_u32_find_ge(v, k, limit);
    if (bad < 0)
        return 0;
    JS_ThrowRangeError(ctx, "%s: element %u is out of range", what, (unsigned)bad);
    return -1;
}

int ds_u32_pair(JSContext* ctx, JSValueConst a, JSValueConst b, const char* what, uint32_t** x, uint32_t** y, uint32_t* n)
{
    uint32_t m;
    *y = NULL;
    if (ds_u32_source(ctx, a, what, x, n) < 0)
        return -1;
    if (ds_u32_source(ctx, b, what, y, &m) < 0 || m != *n) {
        if (*y)
            JS_ThrowRangeError(ctx, "%s: the two lists differ in length", what);
        dyn_ds_free(*x);
        dyn_ds_free(*y);
        return -1;
    }
    return 0;
}

int ds_u32_f64_pair(JSContext* ctx, JSValueConst a, JSValueConst b, const char* what, uint32_t** x, double** y, uint32_t* n)
{
    uint32_t m;
    *y = NULL;
    if (ds_u32_source(ctx, a, what, x, n) < 0)
        return -1;
    if (ds_f64_source(ctx, b, what, y, &m) < 0 || m != *n) {
        if (*y)
            JS_ThrowRangeError(ctx, "%s: the two lists differ in length", what);
        dyn_ds_free(*x);
        dyn_ds_free(*y);
        return -1;
    }
    return 0;
}

JSValue ds_num_snapshot(JSContext* ctx, ds_num_at at, void* native, uint32_t n, int magic)
{
    int kind = magic >> 1;
    JSValue* vals = ds_vals_alloc(ctx, n);
    uint32_t i;
    if (!vals)
        return JS_EXCEPTION;
    for (i = 0; i < n; i++) {
        uint32_t j = (magic & 1) ? n - 1 - i : i;
        JSValue v = kind == DS_SNAP_KEYS ? JS_NewInt64(ctx, j) : JS_NewFloat64(ctx, at(native, j));
        if (kind == DS_SNAP_ENTRIES) {
            JSValue pair[2];
            pair[0] = JS_NewInt64(ctx, j);
            pair[1] = v;
            v = JS_NewArrayFrom(ctx, 2, pair);
        }
        if (JS_IsException(v)) {
            ds_vals_free(ctx, vals, i);
            return JS_EXCEPTION;
        }
        vals[i] = v;
    }
    return kind == DS_SNAP_ARRAY ? ds_arr_take(ctx, vals, n) : ds_iter_take(ctx, vals, n);
}

JSValue ds_u32_set_snapshot(JSContext* ctx, const uint32_t* v, uint32_t n)
{
    JSValue* vals = ds_vals_alloc(ctx, n);
    uint32_t i;
    if (!vals)
        return JS_EXCEPTION;
    for (i = 0; i < n; i++)
        vals[i] = JS_NewUint32(ctx, v[i]);
    return ds_arr_take(ctx, vals, n);
}

int ds_ser_put(void* ud, const uint8_t* p, size_t n)
{
    return dyn_ser_raw((dyn_ser_t*)ud, p, n);
}

int ds_de_get(void* ud, uint8_t* p, size_t n)
{
    const uint8_t* q = n ? dyn_de_raw((dyn_de_t*)ud, n) : NULL;
    if (n && !q)
        return -1;
    if (n)
        memcpy(p, q, n);
    return 0;
}

size_t ds_de_left(void* ud)
{
    return dyn_de_left((dyn_de_t*)ud);
}

int ds_de_charge(void* ud, uint64_t n)
{
    return dyn_de_charge((dyn_de_t*)ud, n);
}

int ds_copy_args(JSContext* ctx, int argc, JSValueConst* argv, uint32_t* start, dyn_tview_t* dest)
{
    *start = 0;
    if (argc > 1 && !JS_IsUndefined(argv[1]) && ds_count_arg(ctx, argc, argv, 1, "start", start) < 0)
        return -1;
    return ds_tdest_open(ctx, argv[0], "copyInto", 0, dest);
}

static int ds_count_double(double d, uint64_t* out)
{
    if (!(d >= 0 && d < 18446744073709551616.0))
        return -1;
    *out = (uint64_t)d;
    return 0;
}

static int ds_u64_value(JSContext* ctx, JSValueConst v, const char* what, int trunc, uint64_t* out)
{
    double d;
    if (JS_IsBigInt(ctx, v)) {
        int64_t i;
        JSValue back;
        int ok;
        if (JS_ToBigInt64(ctx, &i, v))
            return -1;
        back = JS_NewBigUint64(ctx, (uint64_t)i);
        if (JS_IsException(back))
            return -1;
        ok = JS_StrictEq(ctx, back, v);
        JS_FreeValue(ctx, back);
        if (!ok) {
            JS_ThrowRangeError(ctx, "%s must be in 0..2^64-1", what);
            return -1;
        }
        *out = (uint64_t)i;
        return 0;
    }
    if (JS_ToFloat64(ctx, &d, v))
        return -1;
    if (trunc && ds_count_double(d, out) == 0)
        return 0;
    if (trunc) {
        JS_ThrowRangeError(ctx, "%s must be a finite number in 0..2^64 (fractions truncate) or a bigint below 2^64", what);
        return -1;
    }
    if (!(d >= 0 && d <= 9007199254740991.0) || d != floor(d)) {
        JS_ThrowRangeError(ctx, "%s must be an integer in 0..2^53-1 (or a bigint below 2^64)", what);
        return -1;
    }
    *out = (uint64_t)d;
    return 0;
}

int ds_sketch_count(JSContext* ctx, JSValueConst v, uint64_t* out)
{
    *out = 1;
    if (JS_IsUndefined(v))
        return 0;
    return ds_u64_value(ctx, v, "count", 1, out);
}

int ds_sketch_default_seed(JSContext* ctx, const char* cls, uint64_t* seed)
{
    if (dyn_os_entropy(seed, sizeof(*seed)) < 0) {
        JS_ThrowInternalError(ctx, "%s: no entropy for the hash seed", cls);
        return -1;
    }
    return 0;
}

int ds_seed_opt(JSContext* ctx, JSValueConst opts, uint64_t* seed)
{
    JSValue v;
    int rc;
    if (!JS_IsObject(opts))
        return 0;
    v = JS_GetPropertyStr(ctx, opts, "seed");
    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v))
        return 0;
    if (!JS_IsBigInt(ctx, v) && !JS_IsNumber(v)) {
        JS_FreeValue(ctx, v);
        JS_ThrowTypeError(ctx, "seed must be a number or a bigint");
        return -1;
    }
    rc = ds_u64_value(ctx, v, "seed", 0, seed);
    JS_FreeValue(ctx, v);
    return rc;
}

int ds_sketch_seed(JSContext* ctx, JSValueConst opts, const char* cls, uint64_t* seed)
{
    JSValue v;
    int rc;
    if (!JS_IsUndefined(opts)) {
        if (!JS_IsObject(opts)) {
            JS_ThrowTypeError(ctx, "%s: the options must be an object", cls);
            return -1;
        }
        if (!dsx_opt_keys_ok(ctx, opts, "seed", cls, "constructor"))
            return -1;
        v = JS_GetPropertyStr(ctx, opts, "seed");
        if (JS_IsException(v))
            return -1;
        if (!JS_IsUndefined(v)) {
            if (!JS_IsBigInt(ctx, v) && !JS_IsNumber(v)) {
                JS_FreeValue(ctx, v);
                JS_ThrowTypeError(ctx, "%s: seed must be a number or a bigint", cls);
                return -1;
            }
            rc = ds_u64_value(ctx, v, "seed", 0, seed);
            JS_FreeValue(ctx, v);
            return rc;
        }
    }
    return ds_sketch_default_seed(ctx, cls, seed);
}

int ds_keys_collect(JSContext* ctx, JSValueConst src, const char* what, dyn_ds_keybuf* kb)
{
    int kind = sdb_typed_kind_pub(src), rc = 0;
    JSValue* vals;
    uint32_t n, i;
    memset(kb, 0, sizeof(*kb));
    if (JS_IsString(src)) {
        JS_ThrowTypeError(ctx, "%s: expected an iterable or array of keys, not a string", what);
        return -1;
    }
    if (kind >= 0 && kind != JS_TYPED_ARRAY_FLOAT16 && kind != JS_TYPED_ARRAY_FLOAT32 && kind != JS_TYPED_ARRAY_FLOAT64) {
        size_t len;
        dyn_tview_t t;
        const uint8_t* p = sdb_typed_bytes_pub(ctx, src, &len);
        if (!p)
            return -1;
        t.p = (uint8_t*)(uintptr_t)p;
        t.n = len / ds_bpe(kind);
        t.kind = ds_elem_of(kind);
        rc = dyn_ds_keybuf_ints(kb, &t);
    } else {
        if (ds_vals_collect(ctx, src, what, DYN_DS_MAX_ITEMS, &vals, &n) < 0)
            return -1;
        for (i = 0; i < n && !rc; i++) {
            size_t len;
            const char* s = JS_ToCStringLen(ctx, &len, vals[i]);
            if (!s) {
                ds_vals_free(ctx, vals, n);
                dyn_ds_keybuf_free(kb);
                return -1;
            }
            rc = dyn_ds_keybuf_push(kb, s, len);
            JS_FreeCString(ctx, s);
        }
        ds_vals_free(ctx, vals, n);
    }
    if (!rc)
        return 0;
    dyn_ds_keybuf_free(kb);
    if (rc == -1)
        JS_ThrowOutOfMemory(ctx);
    else if (rc == -2)
        JS_ThrowRangeError(ctx, "%s: more than 2^28 keys or 4 GiB of key bytes", what);
    return -1;
}

int ds_sketch_counts(JSContext* ctx, JSValueConst v, uint32_t n, uint64_t** out)
{
    double* d = NULL;
    uint32_t m = 0, i;
    *out = NULL;
    if (JS_IsUndefined(v))
        return 0;
    if (ds_f64_source(ctx, v, "addMany counts", &d, &m) < 0)
        return -1;
    if (m != n) {
        dyn_ds_free(d);
        JS_ThrowRangeError(ctx, "addMany: %u keys but %u counts", (unsigned)n, (unsigned)m);
        return -1;
    }
    *out = (uint64_t*)dyn_ds_malloc(sizeof(uint64_t) * ((size_t)n + 1));
    if (!*out) {
        dyn_ds_free(d);
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    for (i = 0; i < n; i++) {
        if (ds_count_double(d[i], &(*out)[i]) < 0) {
            dyn_ds_free(d);
            dyn_ds_free(*out);
            *out = NULL;
            JS_ThrowRangeError(ctx, "addMany: counts[%u] must be a finite number in 0..2^64", (unsigned)i);
            return -1;
        }
    }
    dyn_ds_free(d);
    return 0;
}

JSValue ds_sketch_copy_into(JSContext* ctx, int argc, JSValueConst* argv, JSValueConst this_val, JSClassID id,
    uint32_t (*copy)(const void* native, uint64_t start, const dyn_tview_t* t))
{
    uint32_t start;
    dyn_tview_t d;
    void* w;
    if (ds_copy_args(ctx, argc, argv, &start, &d) < 0)
        return JS_EXCEPTION;
    w = dyn_plain_get(ctx, this_val, id);
    if (!w)
        return JS_EXCEPTION;
    return JS_NewInt64(ctx, copy(w, start, &d));
}

#endif
