#include "structures-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_STRUCTURES)

static JSClassID ds_cursor_class_id;

typedef struct {
    JSValue owner;
    ds_cursor_step step;
    ds_cursor_emit emit;
    uint64_t hint;
    JSClassID cls;
    uint32_t last;
    uint8_t kind, rev, started, done;
} ds_cursor_t;

static void ds_cursor_finalizer(JSRuntime* rt, JSValue val)
{
    ds_cursor_t* c = JS_GetOpaque(val, ds_cursor_class_id);
    if (!c)
        return;
    JS_FreeValueRT(rt, c->owner);
    dyn_ds_free(c);
}

static void ds_cursor_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark_func)
{
    ds_cursor_t* c = JS_GetOpaque(val, ds_cursor_class_id);
    if (c)
        JS_MarkValue(rt, c->owner, mark_func);
}

static const JSClassDef ds_cursor_class = {
    "Structure Cursor",
    .finalizer = ds_cursor_finalizer,
    .gc_mark = ds_cursor_mark,
};

static int ds_cursor_advance(ds_cursor_t* c, uint32_t* out)
{
    void* native = JS_GetOpaque(c->owner, c->cls);
    uint32_t from;
    if (!native)
        return 0;
    if (!c->started)
        from = c->rev ? UINT32_MAX : 0;
    else if (c->rev ? c->last == 0 : c->last == UINT32_MAX)
        return 0;
    else
        from = c->rev ? c->last - 1 : c->last + 1;
    return c->step(native, c->rev, from, out, &c->hint);
}

static JSValue ds_cursor_next(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int* pdone, int magic)
{
    ds_cursor_t* c = JS_GetOpaque2(ctx, this_val, ds_cursor_class_id);
    JSValue x, pair[2];
    uint32_t v;
    (void)argc;
    (void)argv;
    (void)magic;
    *pdone = 0;
    if (!c)
        return JS_EXCEPTION;
    if (c->done || !ds_cursor_advance(c, &v)) {
        JSValue owner = c->owner;
        c->done = 1;
        c->owner = JS_UNDEFINED;
        JS_FreeValue(ctx, owner);
        *pdone = 1;
        return JS_UNDEFINED;
    }
    if (c->emit) {
        x = c->emit(ctx, JS_GetOpaque(c->owner, c->cls), v, c->kind);
        if (JS_IsException(x))
            return x;
        c->started = 1;
        c->last = v;
        return x;
    }
    x = JS_NewUint32(ctx, v);
    if (c->kind == DS_SNAP_ENTRIES) {
        pair[0] = x;
        pair[1] = x;
        x = JS_NewArrayFrom(ctx, 2, pair);
        if (JS_IsException(x))
            return x;
    }
    c->started = 1;
    c->last = v;
    return x;
}

static const JSCFunctionListEntry ds_cursor_funcs[] = {
    JS_ITERATOR_NEXT_DEF("next", 0, ds_cursor_next, 0),
};

int ds_cursor_install(JSContext* ctx)
{
    JSRuntime* rt = JS_GetRuntime(ctx);
    JSValue p1, p2, proto;
    JS_NewClassID(&ds_cursor_class_id);
    if (!JS_IsRegisteredClass(rt, ds_cursor_class_id) && JS_NewClass(rt, ds_cursor_class_id, &ds_cursor_class) < 0) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    p1 = JS_GetClassProto(ctx, ds_iter_class_id);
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
    if (JS_SetPropertyFunctionList(ctx, proto, ds_cursor_funcs, countof(ds_cursor_funcs)) < 0) {
        JS_FreeValue(ctx, proto);
        return -1;
    }
    JS_SetClassProto(ctx, ds_cursor_class_id, proto);
    return 0;
}

JSValue ds_cursor_new_emit(JSContext* ctx, JSValueConst owner, JSClassID cls, ds_cursor_step step, ds_cursor_emit emit, uint64_t hint, int magic)
{
    JSValue obj;
    ds_cursor_t* c;
    if (!dyn_plain_get(ctx, owner, cls))
        return JS_EXCEPTION;
    obj = JS_NewObjectClass(ctx, (int)ds_cursor_class_id);
    if (JS_IsException(obj))
        return obj;
    c = (ds_cursor_t*)dyn_ds_calloc(1, sizeof(*c));
    if (!c) {
        JS_FreeValue(ctx, obj);
        return JS_ThrowOutOfMemory(ctx);
    }
    c->owner = JS_DupValue(ctx, owner);
    c->cls = cls;
    c->step = step;
    c->emit = emit;
    c->hint = hint;
    c->kind = (uint8_t)(magic >> 1);
    c->rev = (uint8_t)(magic & 1);
    JS_SetOpaque(obj, c);
    return obj;
}

JSValue ds_cursor_new(JSContext* ctx, JSValueConst owner, JSClassID cls, ds_cursor_step step, int magic)
{
    return ds_cursor_new_emit(ctx, owner, cls, step, NULL, UINT64_MAX, magic);
}

#endif
