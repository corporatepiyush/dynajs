#include "csv-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_CSV)

typedef struct {
    char* path;
    int64_t offset;
    int64_t batch;
    uint8_t delim, quote;
    int strict;
    int done;
    int loaded;
    int loading;
    JSValue load_prom;
    CsvView* t;
} csv_rows_t;

static const char* const opts_rows_keys[] = { "batch", "delimiter", "quote", "strict" };

void csv_rows_gc_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark_func)
{
    csv_rows_t* it = (csv_rows_t*)JS_GetOpaque(val, csv_rows_class_id);
    if (it)
        JS_MarkValue(rt, it->load_prom, mark_func);
}

void csv_rows_finalizer(JSRuntime* rt, JSValue val)
{
    csv_rows_t* it = (csv_rows_t*)JS_GetOpaque(val, csv_rows_class_id);
    if (!it)
        return;
    JS_FreeValueRT(rt, it->load_prom);
    if (it->t) {
        csv_view_free(it->t);
        free(it->t);
    }
    free(it->path);
    free(it);
}

static void csv_rows_release(csv_rows_t* it)
{
    it->done = 1;
    if (it->t) {
        csv_view_free(it->t);
        free(it->t);
        it->t = NULL;
    }
    it->loaded = 0;
}

static JSValue csv_promise_resolved(JSContext* ctx, JSValue val)
{
    JSValue funcs[2], promise, r;
    promise = JS_NewPromiseCapability(ctx, funcs);
    if (JS_IsException(promise)) {
        JS_FreeValue(ctx, val);
        return promise;
    }
    r = JS_Call(ctx, funcs[0], JS_UNDEFINED, 1, (JSValueConst*)&val);
    JS_FreeValue(ctx, val);
    JS_FreeValue(ctx, r);
    JS_FreeValue(ctx, funcs[0]);
    JS_FreeValue(ctx, funcs[1]);
    return promise;
}

static JSValue csv_done_value(JSContext* ctx)
{
    JSValue o = JS_NewObject(ctx);
    if (JS_IsException(o))
        return o;
    JS_DefinePropertyValueStr(ctx, o, "value", JS_UNDEFINED, JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, o, "done", JS_TRUE, JS_PROP_C_W_E);
    return o;
}

static JSValue csv_rows_build_batch(JSContext* ctx, csv_rows_t* it)
{
    CsvView* t = it->t;
    JSValue hjs, rjs, val, res;
    size_t total, start, end;
    size_t c, ncols;
    if (it->done || !it->loaded || !t)
        return csv_done_value(ctx);
    if (csv_view_nrows(t) == 0) {
        csv_rows_release(it);
        return csv_done_value(ctx);
    }
    total = csv_view_nrows(t) - 1;
    ncols = csv_view_ncols(t);
    if ((uint64_t)it->offset >= (uint64_t)total) {
        csv_rows_release(it);
        return csv_done_value(ctx);
    }
    start = (size_t)it->offset;
    end = start + (size_t)it->batch;
    if (end > total)
        end = total;
    hjs = JS_NewArray(ctx);
    if (JS_IsException(hjs))
        return JS_EXCEPTION;
    for (c = 0; c < ncols; c++)
        JS_DefinePropertyValueUint32(ctx, hjs, (uint32_t)c, csv_view_cell(ctx, t, 0, c), JS_PROP_C_W_E);
    rjs = csv_view_rows(ctx, t, NULL, ncols, start + 1, end + 1);
    if (JS_IsException(rjs)) {
        JS_FreeValue(ctx, hjs);
        return JS_EXCEPTION;
    }
    val = JS_NewObject(ctx);
    if (JS_IsException(val)) {
        JS_FreeValue(ctx, hjs);
        JS_FreeValue(ctx, rjs);
        return val;
    }
    JS_DefinePropertyValueStr(ctx, val, "headers", hjs, JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, val, "rows", rjs, JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, val, "offset", JS_NewInt64(ctx, it->offset), JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, val, "totalRows", JS_NewInt64(ctx, (int64_t)total), JS_PROP_C_W_E);
    it->offset = (int64_t)end;
    if ((uint64_t)it->offset >= (uint64_t)total)
        csv_rows_release(it);
    res = JS_NewObject(ctx);
    if (JS_IsException(res)) {
        JS_FreeValue(ctx, val);
        return res;
    }
    JS_DefinePropertyValueStr(ctx, res, "value", val, JS_PROP_C_W_E);
    JS_DefinePropertyValueStr(ctx, res, "done", JS_FALSE, JS_PROP_C_W_E);
    return res;
}

typedef struct {
    JSValue self;
    csv_rows_t* it;
    char* path;
    uint8_t delim;
    uint8_t quote;
    int strict;
    CsvView* view;
    CsvLoadErr err;
} CsvRowsLoadJob;

static JSValue csv_rows_load_entry(JSContext* ctx, void* arg)
{
    CsvRowsLoadJob* j = (CsvRowsLoadJob*)arg;
    int rc = DYN_OFFLOAD_IO(csv_view_load_raw(j->path, j->view, j->strict, j->delim, j->quote, 0, &j->err));
    csv_rows_t* it = j->it;
    JSValue self = j->self;
    JSValue res;
    it->loading = 0;
    JS_FreeValue(ctx, it->load_prom);
    it->load_prom = JS_UNDEFINED;
    if (JS_HasUncatchableException(ctx)) {
        if (rc == 0)
            csv_view_free(j->view);
        free(j->view);
        free(j->path);
        free(j);
        JS_FreeValue(ctx, self);
        return JS_EXCEPTION;
    }
    if (rc != 0) {
        csv_view_throw_load_err(ctx, j->path, &j->err);
        free(j->view);
        free(j->path);
        free(j);
        JS_FreeValue(ctx, self);
        return JS_EXCEPTION;
    }
    free(j->path);
    if (it->done || it->loaded) {
        csv_view_free(j->view);
        free(j->view);
    } else {
        it->t = j->view;
        it->loaded = 1;
    }
    free(j);
    res = csv_rows_build_batch(ctx, it);
    JS_FreeValue(ctx, self);
    return res;
}

typedef struct {
    JSValue self;
    JSValue prom;
    csv_rows_t* it;
} CsvRowsWaitJob;

static JSValue csv_rows_wait_entry(JSContext* ctx, void* arg)
{
    CsvRowsWaitJob* w = (CsvRowsWaitJob*)arg;
    csv_rows_t* it = w->it;
    JSValue self = w->self;
    JSValue prom = w->prom;
    free(w);
    JSValue r = dyn_fiber_await(ctx, prom);
    JS_FreeValue(ctx, prom);
    if (JS_IsException(r)) {
        JS_FreeValue(ctx, self);
        return JS_EXCEPTION;
    }
    JS_FreeValue(ctx, r);
    if (JS_HasUncatchableException(ctx)) {
        JS_FreeValue(ctx, self);
        return JS_EXCEPTION;
    }
    JSValue res = csv_rows_build_batch(ctx, it);
    JS_FreeValue(ctx, self);
    return res;
}

static JSValue csv_rows_next(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    csv_rows_t* it = (csv_rows_t*)JS_GetOpaque2(ctx, this_val, csv_rows_class_id);
    (void)argc;
    (void)argv;
    if (!it)
        return JS_EXCEPTION;
    if (it->done)
        return csv_promise_resolved(ctx, csv_done_value(ctx));
    if (it->loading) {
        CsvRowsWaitJob* w = (CsvRowsWaitJob*)calloc(1, sizeof(*w));
        if (!w)
            return JS_ThrowOutOfMemory(ctx);
        w->self = JS_DupValue(ctx, this_val);
        w->prom = JS_DupValue(ctx, it->load_prom);
        w->it = it;
        JSValue prom = dyn_fiber_start(ctx, csv_rows_wait_entry, w);
        if (JS_IsException(prom)) {
            JS_FreeValue(ctx, w->self);
            JS_FreeValue(ctx, w->prom);
            free(w);
        }
        return prom;
    }
    if (!it->loaded) {
        size_t plen = strlen(it->path);
        CsvRowsLoadJob* j = (CsvRowsLoadJob*)calloc(1, sizeof(*j));
        if (!j)
            return JS_ThrowOutOfMemory(ctx);
        j->view = (CsvView*)calloc(1, sizeof(*j->view));
        j->path = (char*)malloc(plen + 1u);
        if (!j->view || !j->path) {
            free(j->view);
            free(j->path);
            free(j);
            return JS_ThrowOutOfMemory(ctx);
        }
        memcpy(j->path, it->path, plen + 1u);
        j->it = it;
        j->delim = it->delim;
        j->quote = it->quote;
        j->strict = it->strict;
        j->self = JS_DupValue(ctx, this_val);
        it->loading = 1;
        JSValue prom = dyn_fiber_start(ctx, csv_rows_load_entry, j);
        if (JS_IsException(prom)) {
            it->loading = 0;
            JS_FreeValue(ctx, j->self);
            free(j->view);
            free(j->path);
            free(j);
        } else if (it->loading) {
            it->load_prom = JS_DupValue(ctx, prom);
        }
        return prom;
    }
    {
        JSValue res = csv_rows_build_batch(ctx, it);
        if (JS_IsException(res))
            return res;
        return csv_promise_resolved(ctx, res);
    }
}

static JSValue csv_rows_return(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    csv_rows_t* it = (csv_rows_t*)JS_GetOpaque2(ctx, this_val, csv_rows_class_id);
    (void)argc;
    (void)argv;
    if (!it)
        return JS_EXCEPTION;
    csv_rows_release(it);
    return csv_promise_resolved(ctx, csv_done_value(ctx));
}

static JSValue csv_rows_async_iter(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    return JS_DupValue(ctx, this_val);
}

static const JSCFunctionListEntry csv_rows_proto[] = {
    JS_CFUNC_DEF("next", 0, csv_rows_next),
    JS_CFUNC_DEF("return", 0, csv_rows_return),
    JS_CFUNC_DEF("[Symbol.asyncIterator]", 0, csv_rows_async_iter),
};

JSValue js_csv_rows(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    char* path = csvfile_path(ctx, this_val);
    JSValueConst o;
    csv_rows_t* it;
    JSValue obj, proto;
    int64_t batch = 1000;
    uint8_t delim = ',', quote = '"';
    int strict = 0;
    if (!path)
        return JS_EXCEPTION;
    o = argc > 0 ? argv[0] : JS_UNDEFINED;
    if (JS_IsObject(o)) {
        JSValue v;
        if (opts_check(ctx, o, "csv.rows", opts_rows_keys, countof(opts_rows_keys))) {
            free(path);
            return JS_EXCEPTION;
        }
        if (opts_delim_quote(ctx, o, "csv.rows", &delim, &quote)) {
            free(path);
            return JS_EXCEPTION;
        }
        strict = opt_bool(ctx, o, "strict");
        v = JS_GetPropertyStr(ctx, o, "batch");
        if (JS_IsException(v)) {
            free(path);
            return JS_EXCEPTION;
        }
        if (!JS_IsUndefined(v) && !JS_IsNull(v)) {
            if (dyn_arg_int(ctx, v, "rows", "batch", DYN_ARG_SAFE_MIN, DYN_ARG_SAFE_MAX, &batch) < 0) {
                JS_FreeValue(ctx, v);
                free(path);
                return JS_EXCEPTION;
            }
        }
        JS_FreeValue(ctx, v);
    } else if (!JS_IsUndefined(o)) {
        free(path);
        return JS_ThrowTypeError(ctx, "csv.rows: opts must be an object");
    }
    if (batch < 1 || batch > 100000) {
        free(path);
        return JS_ThrowRangeError(ctx, "csv.rows: batch must be 1..100000");
    }
    it = (csv_rows_t*)calloc(1, sizeof *it);
    if (!it) {
        free(path);
        return JS_ThrowOutOfMemory(ctx);
    }
    it->path = path;
    it->offset = 0;
    it->batch = batch;
    it->delim = delim;
    it->quote = quote;
    it->strict = strict;
    it->load_prom = JS_UNDEFINED;
    proto = JS_NewObject(ctx);
    if (JS_IsException(proto)) {
        free(it->path);
        free(it);
        return proto;
    }
    if (JS_SetPropertyFunctionList(ctx, proto, csv_rows_proto, countof(csv_rows_proto)) < 0) {
        JS_FreeValue(ctx, proto);
        free(it->path);
        free(it);
        return JS_EXCEPTION;
    }
    obj = JS_NewObjectClass(ctx, (int)csv_rows_class_id);
    if (JS_IsException(obj)) {
        JS_FreeValue(ctx, proto);
        free(it->path);
        free(it);
        return obj;
    }
    JS_SetOpaque(obj, it);
    if (JS_SetPrototype(ctx, obj, proto) < 0) {
        JS_FreeValue(ctx, proto);
        JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    JS_FreeValue(ctx, proto);
    return obj;
}

#endif
