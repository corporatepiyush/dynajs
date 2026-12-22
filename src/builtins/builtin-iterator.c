#include "engine-shared.h"

typedef struct JSIteratorConcatData {
    int index, count;
    BOOL running;
    JSValue iter, next, values[];
} JSIteratorConcatData;

typedef struct JSIteratorZipData {
    int count;
    int mode;
    int state;
    JSAtom* keys;
    uint8_t* open;
    JSValue* scratch;
    JSValue slots[];
} JSIteratorZipData;

#define ZIP_ITER(it, i) ((it)->slots[(i) * 3])
#define ZIP_NEXT(it, i) ((it)->slots[(i) * 3 + 1])
#define ZIP_PAD(it, i) ((it)->slots[(i) * 3 + 2])

typedef struct {
    JSValue* iters;
    JSValue* nexts;
    JSAtom* keys;
    int count, size;
} JSZipList;

#define JS_ITERATOR_HELPER_KIND_LAZY_FIRST JS_ITERATOR_HELPER_KIND_TAKE_WHILE

typedef struct JSIteratorRangeData {
    double start;
    double step;
    double end;
    double count;
    JSValue bcur;
    JSValue bstep;
    JSValue bend;
    uint8_t is_bigint;
    uint8_t inclusive;
    uint8_t increasing;
    uint8_t end_infinite;
    uint8_t hits_end;
    uint8_t done;
} JSIteratorRangeData;

JSValue js_iterator_constructor_getset(JSContext* ctx,
    JSValueConst this_val,
    int argc, JSValueConst* argv,
    int magic,
    JSValue* func_data)
{
    int ret;

    if (argc > 0) {
        if (!JS_IsObject(argv[0]))
            return JS_ThrowTypeErrorNotAnObject(ctx);
        ret = JS_DefinePropertyValue(ctx, this_val, JS_ATOM_constructor,
            JS_DupValue(ctx, argv[0]),
            JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
        if (ret < 0)
            return JS_EXCEPTION;
        return JS_UNDEFINED;
    } else {
        return JS_DupValue(ctx, func_data[0]);
    }
}

JSValue js_iterator_constructor(JSContext* ctx, JSValueConst new_target,
    int argc, JSValueConst* argv)
{
    JSObject* p;

    if (JS_TAG_OBJECT != JS_VALUE_GET_TAG(new_target))
        return JS_ThrowTypeError(ctx, "constructor requires 'new'");
    p = JS_VALUE_GET_OBJ(new_target);
    if (p->class_id == JS_CLASS_C_FUNCTION && p->u.cfunc.c_function.generic == js_iterator_constructor) {
        return JS_ThrowTypeError(ctx, "abstract class not constructable");
    }
    return js_create_from_ctor(ctx, new_target, JS_CLASS_ITERATOR);
}

void js_iterator_concat_finalizer(JSRuntime* rt, JSValue val)
{
    JSObject* p = JS_VALUE_GET_OBJ(val);
    JSIteratorConcatData* it = p->u.iterator_concat_data;
    if (it) {
        JS_FreeValueRT(rt, it->iter);
        JS_FreeValueRT(rt, it->next);
        for (int i = it->index; i < it->count; i++)
            JS_FreeValueRT(rt, it->values[i]);
        js_free_rt(rt, it);
    }
}

void js_iterator_concat_mark(JSRuntime* rt, JSValueConst val,
    JS_MarkFunc* mark_func)
{
    JSObject* p = JS_VALUE_GET_OBJ(val);
    JSIteratorConcatData* it = p->u.iterator_concat_data;
    if (it) {
        JS_MarkValue(rt, it->iter, mark_func);
        JS_MarkValue(rt, it->next, mark_func);
        for (int i = it->index; i < it->count; i++)
            JS_MarkValue(rt, it->values[i], mark_func);
    }
}

static JSValue js_iterator_concat_next(JSContext* ctx, JSIteratorConcatData* it, int* pdone)
{
    JSValue iter, item, next, *obj, *meth, ret;
    BOOL done;

    *pdone = FALSE;
    if (it->running)
        return JS_ThrowTypeError(ctx, "already running");

    it->running = TRUE;
    for (;;) {
        if (it->index >= it->count) {
            *pdone = TRUE;
            ret = JS_UNDEFINED;
            break;
        }
        obj = &it->values[it->index + 0];
        meth = &it->values[it->index + 1];
        iter = it->iter;
        if (JS_IsUndefined(iter)) {
            iter = JS_GetIterator2(ctx, *obj, *meth);
            if (JS_IsException(iter))
                goto fail;
            it->iter = iter;
        }
        next = it->next;
        if (JS_IsUndefined(next)) {
            next = JS_GetProperty(ctx, iter, JS_ATOM_next);
            if (JS_IsException(next))
                goto fail;
            it->next = next;
        }
        item = js_iterator_step(ctx, iter, next, &done);
        if (JS_IsException(item)) {
        fail:
            JS_FreeValue(ctx, it->iter);
            JS_FreeValue(ctx, it->next);
            it->iter = JS_UNDEFINED;
            it->next = JS_UNDEFINED;
            while (it->index < it->count)
                JS_FreeValue(ctx, it->values[it->index++]);
            ret = JS_EXCEPTION;
            break;
        }
        if (!done) {
            ret = item;
            break;
        } else {
            JS_FreeValue(ctx, iter);
            JS_FreeValue(ctx, next);
            it->iter = JS_UNDEFINED;
            it->next = JS_UNDEFINED;
            JS_FreeValue(ctx, *meth);
            JS_FreeValue(ctx, *obj);
            it->index += 2;
        }
    }
    it->running = FALSE;
    return ret;
}

static JSValue js_iterator_concat_return(JSContext* ctx, JSIteratorConcatData* it, int* pdone)
{
    JSValue ret;

    *pdone = TRUE;
    if (it->running)
        return JS_ThrowTypeError(ctx, "already running");
    ret = JS_UNDEFINED;
    if (!JS_IsUndefined(it->iter)) {
        it->running = TRUE;
        if (JS_IteratorClose(ctx, it->iter, FALSE) < 0)
            ret = JS_EXCEPTION;
        it->running = FALSE;
    }
    while (it->index < it->count)
        JS_FreeValue(ctx, it->values[it->index++]);
    JS_FreeValue(ctx, it->iter);
    JS_FreeValue(ctx, it->next);
    it->iter = JS_UNDEFINED;
    it->next = JS_UNDEFINED;
    return ret;
}

static JSValue js_iterator_concat(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSIteratorConcatData* it;
    JSValue obj, method;

    it = js_malloc(ctx, sizeof(*it) + 2 * argc * sizeof(it->values[0]));
    if (!it)
        return JS_EXCEPTION;
    it->running = FALSE;
    it->index = 0;
    it->count = 0;
    it->iter = JS_UNDEFINED;
    it->next = JS_UNDEFINED;
    for (int i = 0; i < argc; i++) {
        JSValueConst elt = argv[i];
        if (!JS_IsObject(elt)) {
            JS_ThrowTypeErrorNotAnObject(ctx);
            goto fail;
        }
        method = JS_GetProperty(ctx, elt, JS_ATOM_Symbol_iterator);
        if (JS_IsException(method))
            goto fail;
        if (!JS_IsFunction(ctx, method)) {
            JS_ThrowTypeError(ctx, "not a function");
            JS_FreeValue(ctx, method);
            goto fail;
        }
        it->values[it->count++] = JS_DupValue(ctx, elt);
        it->values[it->count++] = method;
    }
    obj = JS_NewObjectClass(ctx, JS_CLASS_ITERATOR_CONCAT);
    if (JS_IsException(obj))
        goto fail;
    JS_SetOpaque(obj, it);
    return obj;
fail:
    for (int i = 0; i < it->count; i++)
        JS_FreeValue(ctx, it->values[i]);
    js_free(ctx, it);
    return JS_EXCEPTION;
}

void js_iterator_zip_finalizer(JSRuntime* rt, JSValue val)
{
    JSObject* p = JS_VALUE_GET_OBJ(val);
    JSIteratorZipData* it = p->u.iterator_zip_data;
    if (it) {
        int n = it->count * 3;
        for (int i = 0; i < n; i++)
            JS_FreeValueRT(rt, it->slots[i]);
        if (it->keys) {
            for (int i = 0; i < it->count; i++)
                JS_FreeAtomRT(rt, it->keys[i]);
            js_free_rt(rt, it->keys);
        }
        if (it->scratch) {
            for (int i = 0; i < it->count; i++)
                JS_FreeValueRT(rt, it->scratch[i]);
            js_free_rt(rt, it->scratch);
        }
        js_free_rt(rt, it->open);
        js_free_rt(rt, it);
    }
}

void js_iterator_zip_mark(JSRuntime* rt, JSValueConst val,
    JS_MarkFunc* mark_func)
{
    JSObject* p = JS_VALUE_GET_OBJ(val);
    JSIteratorZipData* it = p->u.iterator_zip_data;
    if (it) {
        int n = it->count * 3;
        for (int i = 0; i < n; i++)
            JS_MarkValue(rt, it->slots[i], mark_func);
        if (it->scratch) {
            for (int i = 0; i < it->count; i++)
                JS_MarkValue(rt, it->scratch[i], mark_func);
        }
    }
}

static void js_zip_data_free(JSContext* ctx, JSIteratorZipData* it)
{
    for (int i = 0; i < it->count * 3; i++)
        JS_FreeValue(ctx, it->slots[i]);
    if (it->keys) {
        for (int i = 0; i < it->count; i++)
            JS_FreeAtom(ctx, it->keys[i]);
        js_free(ctx, it->keys);
    }
    if (it->scratch) {
        for (int i = 0; i < it->count; i++)
            JS_FreeValue(ctx, it->scratch[i]);
        js_free(ctx, it->scratch);
    }
    js_free(ctx, it->open);
    js_free(ctx, it);
}

static int js_zip_close_list(JSContext* ctx, JSValue* iters, int n, BOOL is_throw)
{
    for (int i = n - 1; i >= 0; i--) {
        if (JS_IsUndefined(iters[i]) || JS_IsNull(iters[i]))
            continue;
        if (is_throw)
            JS_IteratorClose(ctx, iters[i], TRUE);
        else if (JS_IteratorClose(ctx, iters[i], FALSE) < 0)
            is_throw = TRUE;
    }
    return is_throw ? -1 : 0;
}

static int js_zip_close_open(JSContext* ctx, JSIteratorZipData* it, BOOL is_throw)
{
    for (int i = it->count - 1; i >= 0; i--) {
        if (!it->open[i])
            continue;
        it->open[i] = 0;
        if (is_throw)
            JS_IteratorClose(ctx, ZIP_ITER(it, i), TRUE);
        else if (JS_IteratorClose(ctx, ZIP_ITER(it, i), FALSE) < 0)
            is_throw = TRUE;
    }
    return is_throw ? -1 : 0;
}

static JSValue js_zip_finish(JSContext* ctx, JSIteratorZipData* it, JSValue* results)
{
    JSValue obj;
    int i;

    if (it->keys) {
        obj = JS_NewObjectProto(ctx, JS_NULL);
        if (JS_IsException(obj))
            goto fail;
        for (i = 0; i < it->count; i++) {
            if (JS_DefinePropertyValue(ctx, obj, it->keys[i], results[i], JS_PROP_C_W_E | JS_PROP_THROW) < 0) {
                results[i] = JS_UNDEFINED;
                JS_FreeValue(ctx, obj);
                goto fail;
            }
            results[i] = JS_UNDEFINED;
        }
        return obj;
    }
    obj = JS_NewArrayFrom(ctx, it->count, results);
    for (i = 0; i < it->count; i++)
        results[i] = JS_UNDEFINED;
    return obj;
fail:
    for (i = 0; i < it->count; i++) {
        JS_FreeValue(ctx, results[i]);
        results[i] = JS_UNDEFINED;
    }
    return JS_EXCEPTION;
}

static JSValue js_iterator_zip_step(JSContext* ctx, JSValueConst this_val,
    JSIteratorZipData* it, int* pdone, int magic)
{
    JSValue* results = NULL;
    JSValue ret;
    int i, k, done, open_left;

    *pdone = FALSE;
    if (it->state == ZIP_RUNNING)
        return JS_ThrowTypeError(ctx, "cannot invoke a running iterator");
    if (magic == GEN_MAGIC_RETURN) {
        int r = 0;
        if (it->state == ZIP_SUSPENDED_START) {
            it->state = ZIP_COMPLETED;
            r = js_zip_close_open(ctx, it, FALSE);
        } else if (it->state == ZIP_SUSPENDED_YIELD) {
            it->state = ZIP_RUNNING;
            r = js_zip_close_open(ctx, it, FALSE);
            it->state = ZIP_COMPLETED;
        }
        if (r < 0)
            return JS_EXCEPTION;
        *pdone = TRUE;
        return JS_UNDEFINED;
    }
    if (it->state == ZIP_COMPLETED || it->count == 0) {
        it->state = ZIP_COMPLETED;
        *pdone = TRUE;
        return JS_UNDEFINED;
    }
    it->state = ZIP_RUNNING;
    results = it->scratch;
    for (i = 0; i < it->count; i++) {
        JSValue v;
        if (JS_IsNull(ZIP_ITER(it, i))) {
            results[i] = JS_DupValue(ctx, ZIP_PAD(it, i));
            continue;
        }
        v = js_iterator_step(ctx, ZIP_ITER(it, i), ZIP_NEXT(it, i), &done);
        if (JS_IsException(v)) {
            it->open[i] = 0;
            goto fail_throw;
        }
        if (!done) {
            results[i] = v;
            continue;
        }
        it->open[i] = 0;
        if (it->mode == 0) {
            it->state = ZIP_COMPLETED;
            if (js_zip_close_open(ctx, it, FALSE) < 0)
                goto fail_done;
            goto finished;
        } else if (it->mode == 2) {
            if (i != 0) {
                JS_ThrowTypeError(ctx, "Iterator.zip: inputs have different lengths");
                goto fail_throw;
            }
            for (k = 1; k < it->count; k++) {
                JSValue r = JS_IteratorNext2(ctx, ZIP_ITER(it, k), ZIP_NEXT(it, k), 0, NULL, &done);
                if (JS_IsException(r)) {
                    it->open[k] = 0;
                    goto fail_throw;
                }
                if (done == 2) {
                    JSValue dv = JS_GetProperty(ctx, r, JS_ATOM_done);
                    JS_FreeValue(ctx, r);
                    if (JS_IsException(dv)) {
                        it->open[k] = 0;
                        goto fail_throw;
                    }
                    done = JS_ToBoolFree(ctx, dv);
                } else {
                    JS_FreeValue(ctx, r);
                }
                if (done) {
                    it->open[k] = 0;
                } else {
                    JS_ThrowTypeError(ctx, "Iterator.zip: inputs have different lengths");
                    goto fail_throw;
                }
            }
            it->state = ZIP_COMPLETED;
            goto finished;
        } else {
            open_left = 0;
            for (k = 0; k < it->count; k++)
                open_left |= it->open[k];
            if (!open_left) {
                it->state = ZIP_COMPLETED;
                goto finished;
            }
            JS_FreeValue(ctx, ZIP_ITER(it, i));
            ZIP_ITER(it, i) = JS_NULL;
            results[i] = JS_DupValue(ctx, ZIP_PAD(it, i));
        }
    }
    ret = js_zip_finish(ctx, it, results);
    if (JS_IsException(ret)) {
        it->state = ZIP_COMPLETED;
        js_zip_close_open(ctx, it, TRUE);
        return JS_EXCEPTION;
    }
    it->state = ZIP_SUSPENDED_YIELD;
    return ret;
finished:
    for (i = 0; i < it->count; i++) {
        JS_FreeValue(ctx, results[i]);
        results[i] = JS_UNDEFINED;
    }
    *pdone = TRUE;
    return JS_UNDEFINED;
fail_throw:
    it->state = ZIP_COMPLETED;
    js_zip_close_open(ctx, it, TRUE);
fail_done:
    for (i = 0; i < it->count; i++) {
        JS_FreeValue(ctx, results[i]);
        results[i] = JS_UNDEFINED;
    }
    return JS_EXCEPTION;
}

static JSValue js_zip_flattenable(JSContext* ctx, JSValueConst obj, JSValue* pnext)
{
    JSValue method, iter, next;

    if (!JS_IsObject(obj))
        return JS_ThrowTypeError(ctx, "Iterator.zip: an input is not an object");
    method = JS_GetProperty(ctx, obj, JS_ATOM_Symbol_iterator);
    if (JS_IsException(method))
        return JS_EXCEPTION;
    if (JS_IsUndefined(method) || JS_IsNull(method)) {
        iter = JS_DupValue(ctx, obj);
    } else {
        if (!JS_IsFunction(ctx, method)) {
            JS_FreeValue(ctx, method);
            return JS_ThrowTypeError(ctx, "Iterator.zip: Symbol.iterator is not a function");
        }
        iter = JS_GetIterator2(ctx, obj, method);
        JS_FreeValue(ctx, method);
        if (JS_IsException(iter))
            return JS_EXCEPTION;
    }
    if (!JS_IsObject(iter)) {
        JS_FreeValue(ctx, iter);
        return JS_ThrowTypeErrorNotAnObject(ctx);
    }
    next = JS_GetProperty(ctx, iter, JS_ATOM_next);
    if (JS_IsException(next)) {
        JS_FreeValue(ctx, iter);
        return JS_EXCEPTION;
    }
    *pnext = next;
    return iter;
}

static int js_zip_list_push(JSContext* ctx, JSZipList* l, JSValue iter, JSValue next, JSAtom key)
{
    if (l->count >= l->size) {
        int ns = l->size ? l->size * 2 : 8;
        JSValue* a = js_realloc(ctx, l->iters, sizeof(JSValue) * ns);
        JSValue* b;
        JSAtom* c;
        if (!a)
            return -1;
        l->iters = a;
        b = js_realloc(ctx, l->nexts, sizeof(JSValue) * ns);
        if (!b)
            return -1;
        l->nexts = b;
        c = js_realloc(ctx, l->keys, sizeof(JSAtom) * ns);
        if (!c)
            return -1;
        l->keys = c;
        l->size = ns;
    }
    l->iters[l->count] = iter;
    l->nexts[l->count] = next;
    l->keys[l->count] = key;
    l->count++;
    return 0;
}

static void js_zip_list_free(JSContext* ctx, JSZipList* l, BOOL with_keys)
{
    for (int i = 0; i < l->count; i++) {
        JS_FreeValue(ctx, l->iters[i]);
        JS_FreeValue(ctx, l->nexts[i]);
        if (with_keys)
            JS_FreeAtom(ctx, l->keys[i]);
    }
    js_free(ctx, l->iters);
    js_free(ctx, l->nexts);
    js_free(ctx, l->keys);
}

static JSValue js_iterator_zip(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    JSValueConst iterables = argv[0];
    JSValueConst options = argc > 1 ? argv[1] : JS_UNDEFINED;
    JSValue mode_v = JS_UNDEFINED, pad_opt = JS_UNDEFINED, obj;
    JSZipList l = { 0 };
    JSIteratorZipData* it = NULL;
    JSValue* pad = NULL;
    int mode = 0, i;

    if (!JS_IsObject(iterables))
        return JS_ThrowTypeError(ctx, "Iterator.zip: iterables must be an object");
    if (!JS_IsUndefined(options)) {
        if (!JS_IsObject(options))
            return JS_ThrowTypeError(ctx, "Iterator.zip: options must be an object");
        mode_v = JS_GetPropertyStr(ctx, options, "mode");
        if (JS_IsException(mode_v))
            return JS_EXCEPTION;
    }
    if (!JS_IsUndefined(mode_v)) {
        const char* m;
        size_t n;
        if (!JS_IsString(mode_v)) {
            JS_FreeValue(ctx, mode_v);
            return JS_ThrowTypeError(ctx, "Iterator.zip: mode must be \"shortest\", \"longest\" or \"strict\"");
        }
        m = JS_ToCStringLen(ctx, &n, mode_v);
        JS_FreeValue(ctx, mode_v);
        if (!m)
            return JS_EXCEPTION;
        if (strlen(m) != n)
            mode = -1;
        else if (!strcmp(m, "shortest"))
            mode = 0;
        else if (!strcmp(m, "longest"))
            mode = 1;
        else if (!strcmp(m, "strict"))
            mode = 2;
        else
            mode = -1;
        JS_FreeCString(ctx, m);
        if (mode < 0)
            return JS_ThrowTypeError(ctx, "Iterator.zip: mode must be \"shortest\", \"longest\" or \"strict\"");
    }
    if (mode == 1 && !JS_IsUndefined(options)) {
        pad_opt = JS_GetPropertyStr(ctx, options, "padding");
        if (JS_IsException(pad_opt))
            return JS_EXCEPTION;
        if (!JS_IsUndefined(pad_opt) && !JS_IsObject(pad_opt)) {
            JS_FreeValue(ctx, pad_opt);
            return JS_ThrowTypeError(ctx, "Iterator.zip: padding must be an object");
        }
    }

    if (magic == 0) {
        JSValue input, input_next;
        input = JS_GetIterator(ctx, iterables, FALSE);
        if (JS_IsException(input))
            goto fail;
        input_next = JS_GetProperty(ctx, input, JS_ATOM_next);
        if (JS_IsException(input_next)) {
            JS_FreeValue(ctx, input);
            goto fail;
        }
        for (;;) {
            JSValue v, iter, next = JS_UNDEFINED;
            int done;
            v = js_iterator_step(ctx, input, input_next, &done);
            if (JS_IsException(v)) {
                JS_FreeValue(ctx, input);
                JS_FreeValue(ctx, input_next);
                js_zip_close_list(ctx, l.iters, l.count, TRUE);
                goto fail;
            }
            if (done)
                break;
            iter = js_zip_flattenable(ctx, v, &next);
            JS_FreeValue(ctx, v);
            if (JS_IsException(iter) || js_zip_list_push(ctx, &l, iter, next, JS_ATOM_NULL) < 0) {
                if (!JS_IsException(iter)) {
                    JS_FreeValue(ctx, iter);
                    JS_FreeValue(ctx, next);
                }
                js_zip_close_list(ctx, l.iters, l.count, TRUE);
                JS_IteratorClose(ctx, input, TRUE);
                JS_FreeValue(ctx, input);
                JS_FreeValue(ctx, input_next);
                goto fail;
            }
        }
        JS_FreeValue(ctx, input);
        JS_FreeValue(ctx, input_next);
    } else {
        JSPropertyEnum* tab = NULL;
        uint32_t len = 0, k;
        if (JS_GetOwnPropertyNames(ctx, &tab, &len, iterables, JS_GPN_STRING_MASK | JS_GPN_SYMBOL_MASK) < 0)
            goto fail;
        for (k = 0; k < len; k++) {
            JSPropertyDescriptor desc;
            JSValue v, iter, next = JS_UNDEFINED;
            int r = JS_GetOwnProperty(ctx, &desc, iterables, tab[k].atom);
            if (r < 0)
                goto fail_keys;
            if (!r)
                continue;
            js_free_desc(ctx, &desc);
            if (!(desc.flags & JS_PROP_ENUMERABLE))
                continue;
            v = JS_GetProperty(ctx, iterables, tab[k].atom);
            if (JS_IsException(v))
                goto fail_keys;
            if (JS_IsUndefined(v))
                continue;
            iter = js_zip_flattenable(ctx, v, &next);
            JS_FreeValue(ctx, v);
            if (JS_IsException(iter))
                goto fail_keys;
            JSAtom zkey = JS_DupAtom(ctx, tab[k].atom);
            if (js_zip_list_push(ctx, &l, iter, next, zkey) < 0) {
                JS_FreeAtom(ctx, zkey);
                JS_FreeValue(ctx, iter);
                JS_FreeValue(ctx, next);
                goto fail_keys;
            }
        }
        JS_FreePropertyEnum(ctx, tab, len);
        goto keys_done;
    fail_keys:
        JS_FreePropertyEnum(ctx, tab, len);
        js_zip_close_list(ctx, l.iters, l.count, TRUE);
        goto fail;
    keys_done:;
    }

    pad = js_mallocz(ctx, sizeof(JSValue) * (l.count ? l.count : 1));
    if (!pad)
        goto fail_close;
    for (i = 0; i < l.count; i++)
        pad[i] = JS_UNDEFINED;
    if (mode == 1 && !JS_IsUndefined(pad_opt)) {
        if (magic == 0) {
            JSValue piter, pnext;
            BOOL using_iter = TRUE;
            piter = JS_GetIterator(ctx, pad_opt, FALSE);
            if (JS_IsException(piter))
                goto fail_close;
            pnext = JS_GetProperty(ctx, piter, JS_ATOM_next);
            if (JS_IsException(pnext)) {
                JS_FreeValue(ctx, piter);
                goto fail_close;
            }
            for (i = 0; i < l.count && using_iter; i++) {
                int done;
                JSValue v = js_iterator_step(ctx, piter, pnext, &done);
                if (JS_IsException(v)) {
                    JS_FreeValue(ctx, piter);
                    JS_FreeValue(ctx, pnext);
                    goto fail_close;
                }
                if (done)
                    using_iter = FALSE;
                else
                    pad[i] = v;
            }
            if (using_iter && JS_IteratorClose(ctx, piter, FALSE) < 0) {
                JS_FreeValue(ctx, piter);
                JS_FreeValue(ctx, pnext);
                goto fail_close;
            }
            JS_FreeValue(ctx, piter);
            JS_FreeValue(ctx, pnext);
        } else {
            for (i = 0; i < l.count; i++) {
                JSValue v = JS_GetProperty(ctx, pad_opt, l.keys[i]);
                if (JS_IsException(v))
                    goto fail_close;
                pad[i] = v;
            }
        }
    }

    it = js_mallocz(ctx, sizeof(*it) + 3 * (size_t)l.count * sizeof(JSValue));
    if (!it)
        goto fail_close;
    it->open = js_mallocz(ctx, l.count ? l.count : 1);
    if (!it->open)
        goto fail_close;
    it->scratch = js_malloc(ctx, sizeof(JSValue) * (l.count ? l.count : 1));
    if (!it->scratch)
        goto fail_close;
    for (i = 0; i < l.count; i++)
        it->scratch[i] = JS_UNDEFINED;
    it->count = l.count;
    it->mode = mode;
    it->state = ZIP_SUSPENDED_START;
    for (i = 0; i < l.count; i++) {
        ZIP_ITER(it, i) = l.iters[i];
        ZIP_NEXT(it, i) = l.nexts[i];
        ZIP_PAD(it, i) = pad[i];
        it->open[i] = 1;
    }
    if (magic == 1) {
        it->keys = l.keys;
        l.keys = NULL;
    }
    js_free(ctx, l.iters);
    js_free(ctx, l.nexts);
    js_free(ctx, l.keys);
    js_free(ctx, pad);
    JS_FreeValue(ctx, pad_opt);

    obj = JS_NewObjectClass(ctx, JS_CLASS_ITERATOR_ZIP);
    if (JS_IsException(obj)) {
        js_zip_close_open(ctx, it, TRUE);
        js_zip_data_free(ctx, it);
        return JS_EXCEPTION;
    }
    JS_SetOpaque(obj, it);
    return obj;

fail_close:
    js_zip_close_list(ctx, l.iters, l.count, TRUE);
fail:
    if (it) {
        js_free(ctx, it->scratch);
        js_free(ctx, it->open);
        js_free(ctx, it);
    }
    if (pad) {
        for (i = 0; i < l.count; i++)
            JS_FreeValue(ctx, pad[i]);
        js_free(ctx, pad);
    }
    js_zip_list_free(ctx, &l, magic == 1);
    JS_FreeValue(ctx, pad_opt);
    return JS_EXCEPTION;
}

static JSValue js_iterator_from(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSValueConst obj = argv[0];
    JSValue method, iter, wrapper;
    JSIteratorWrapData* it;
    int ret;

    if (!JS_IsObject(obj)) {
        if (!JS_IsString(obj))
            return JS_ThrowTypeError(ctx, "Iterator.from called on non-object");
    }
    method = JS_GetProperty(ctx, obj, JS_ATOM_Symbol_iterator);
    if (JS_IsException(method))
        return JS_EXCEPTION;
    if (JS_IsNull(method) || JS_IsUndefined(method)) {
        iter = JS_DupValue(ctx, obj);
    } else {
        iter = JS_GetIterator2(ctx, obj, method);
        JS_FreeValue(ctx, method);
        if (JS_IsException(iter))
            return JS_EXCEPTION;
    }

    wrapper = JS_UNDEFINED;
    method = JS_GetProperty(ctx, iter, JS_ATOM_next);
    if (JS_IsException(method))
        goto fail;

    ret = JS_OrdinaryIsInstanceOf(ctx, iter, ctx->iterator_ctor);
    if (ret < 0)
        goto fail;
    if (ret) {
        JS_FreeValue(ctx, method);
        return iter;
    }

    wrapper = JS_NewObjectClass(ctx, JS_CLASS_ITERATOR_WRAP);
    if (JS_IsException(wrapper))
        goto fail;
    it = js_malloc(ctx, sizeof(*it));
    if (!it)
        goto fail;
    it->wrapped_iter = iter;
    it->wrapped_next = method;
    JS_SetOpaque(wrapper, it);
    return wrapper;

fail:
    JS_FreeValue(ctx, method);
    JS_FreeValue(ctx, iter);
    JS_FreeValue(ctx, wrapper);
    return JS_EXCEPTION;
}

static void js_iter_buf_free(JSRuntime* rt, JSIteratorHelperData* it)
{
    uint32_t i;
    for (i = 0; i < it->buf_len; i++)
        JS_FreeValueRT(rt, it->buf[i]);
    js_free_rt(rt, it->buf);
    it->buf = NULL;
    it->buf_len = it->buf_cap = it->buf_head = 0;
}

int js_iter_buf_push(JSContext* ctx, JSIteratorHelperData* it, JSValue v)
{
    if (unlikely(it->buf_len == it->buf_cap)) {
        uint32_t ncap;
        JSValue* nb;
        if (it->buf_cap >= UINT32_MAX / 2) {
            JS_FreeValue(ctx, v);
            JS_ThrowRangeError(ctx, "iterator buffer too large");
            return -1;
        }
        ncap = it->buf_cap ? it->buf_cap * 2 : 8;
        nb = js_realloc(ctx, it->buf, (size_t)ncap * sizeof(JSValue));
        if (!nb) {
            JS_FreeValue(ctx, v);
            return -1;
        }
        it->buf = nb;
        it->buf_cap = ncap;
    }
    it->buf[it->buf_len++] = v;
    return 0;
}

JSValue js_create_iterator_helper(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    JSValueConst func;
    JSValue obj, method;
    int64_t count;
    JSIteratorHelperData* it;

    if (!JS_IsObject(this_val))
        return JS_ThrowTypeErrorNotAnObject(ctx);
    func = JS_UNDEFINED;
    count = 0;

    switch (magic) {
    case JS_ITERATOR_HELPER_KIND_DROP:
    case JS_ITERATOR_HELPER_KIND_TAKE: {
        JSValue v;
        double dlimit;
        v = JS_ToNumber(ctx, argv[0]);
        if (JS_IsException(v))
            goto fail;
        if (JS_ToFloat64(ctx, &dlimit, v)) {
            JS_FreeValue(ctx, v);
            goto fail;
        }
        if (isnan(dlimit)) {
            JS_FreeValue(ctx, v);
            goto range_error;
        }
        if (!isfinite(dlimit)) {
            JS_FreeValue(ctx, v);
            if (dlimit < 0)
                goto range_error;
            else
                count = MAX_SAFE_INTEGER;
        } else {
            v = JS_ToIntegerFree(ctx, v);
            if (JS_IsException(v))
                goto fail;
            if (JS_ToInt64Free(ctx, &count, v))
                goto fail;
        }
        if (count < 0)
            goto range_error;
    } break;
    case JS_ITERATOR_HELPER_KIND_FILTER:
    case JS_ITERATOR_HELPER_KIND_FLAT_MAP:
    case JS_ITERATOR_HELPER_KIND_MAP: {
        func = argv[0];
        if (check_function(ctx, func))
            goto fail;
    } break;
    case JS_ITERATOR_HELPER_KIND_FLAT:
        magic = JS_ITERATOR_HELPER_KIND_FLAT_MAP;
        break;
    default:
        abort();
        break;
    }

    method = JS_GetProperty(ctx, this_val, JS_ATOM_next);
    if (JS_IsException(method))
        goto fail;
    obj = JS_NewObjectClass(ctx, JS_CLASS_ITERATOR_HELPER);
    if (JS_IsException(obj)) {
        JS_FreeValue(ctx, method);
        goto fail;
    }
    it = ctx->rt->iter_helper_free;
    if (it) {
        void* next;
        memcpy(&next, it, sizeof(next));
        ctx->rt->iter_helper_free = next;
        ctx->rt->iter_helper_free_n--;
    } else {
        it = js_malloc(ctx, sizeof(*it));
        if (!it) {
            JS_FreeValue(ctx, obj);
            JS_FreeValue(ctx, method);
            goto fail;
        }
    }
    it->kind = magic;
    it->obj = JS_DupValue(ctx, this_val);
    it->func = JS_DupValue(ctx, func);
    it->next = method;
    it->inner = JS_UNDEFINED;
    it->acc = JS_UNDEFINED;
    it->aux = JS_UNDEFINED;
    it->count = count;
    it->count2 = 0;
    it->executing = 0;
    it->done = 0;
    it->started = 0;
    it->pending = 0;
    it->src_done = 0;
    it->buf = NULL;
    it->buf_len = it->buf_cap = it->buf_head = 0;
    it->cp = NULL;
    JS_SetOpaque(obj, it);
    return obj;
range_error:
    JS_ThrowRangeError(ctx, "must be positive");
fail:
    JS_IteratorClose(ctx, this_val, TRUE);
    return JS_EXCEPTION;
}

static JSValue js_iterator_helper_next(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int* pdone, int magic);

typedef struct JSHelperPreps {
    JSCallPrep cp[4];
    JSValue obj[4];
    int n;
} JSHelperPreps;

static void js_helper_preps_end(JSContext* ctx, JSHelperPreps* hp)
{
    while (hp->n > 0) {
        int i = --hp->n;
        JSIteratorHelperData* h = JS_VALUE_GET_OBJ(hp->obj[i])->u.iterator_helper_data;
        if (h)
            h->cp = NULL;
        js_call_prep_end(ctx, &hp->cp[i]);
        JS_FreeValue(ctx, hp->obj[i]);
    }
}

static int js_helper_preps_begin(JSContext* ctx, JSHelperPreps* hp, JSValueConst obj, JSValueConst next)
{
    hp->n = 0;
    for (;;) {
        JSObject *p, *m;
        JSIteratorHelperData* h;
        if (hp->n >= 4 || JS_VALUE_GET_TAG(obj) != JS_TAG_OBJECT || JS_VALUE_GET_TAG(next) != JS_TAG_OBJECT)
            return 0;
        p = JS_VALUE_GET_OBJ(obj);
        m = JS_VALUE_GET_OBJ(next);
        if (p->class_id != JS_CLASS_ITERATOR_HELPER || m->class_id != JS_CLASS_C_FUNCTION || m->u.cfunc.cproto != JS_CFUNC_iterator_next
            || m->u.cfunc.c_function.iterator_next != js_iterator_helper_next || m->u.cfunc.magic != GEN_MAGIC_NEXT)
            return 0;
        h = p->u.iterator_helper_data;
        if (!h || h->executing || h->done || h->cp)
            return 0;
        switch ((int)h->kind) {
        case JS_ITERATOR_HELPER_KIND_MAP:
        case JS_ITERATOR_HELPER_KIND_FILTER:
        case JS_ITERATOR_HELPER_KIND_FLAT_MAP:
            if (!JS_IsFunction(ctx, h->func))
                return 0;
            if (js_call_prep_begin(ctx, &hp->cp[hp->n], h->func, JS_UNDEFINED, 2) < 0) {
                js_helper_preps_end(ctx, hp);
                return -1;
            }
            hp->obj[hp->n] = JS_DupValue(ctx, obj);
            h->cp = &hp->cp[hp->n];
            hp->n++;
            break;
        case JS_ITERATOR_HELPER_KIND_TAKE:
        case JS_ITERATOR_HELPER_KIND_DROP:
            break;
        default:
            return 0;
        }
        obj = h->obj;
        next = h->next;
    }
}

typedef struct JSIterFastPipe {
    JSArrayIteratorData* ai;
    JSIteratorHelperData* st[4];
    int nst;
    int active;
} JSIterFastPipe;

static void js_iter_fast_pipe_init(JSIterFastPipe* fp, JSValueConst obj, JSValueConst next)
{
    JSIteratorHelperData* rev[4];
    int n = 0, i;
    fp->ai = NULL;
    fp->nst = 0;
    fp->active = 0;
    for (;;) {
        JSObject *p, *m;
        if (JS_VALUE_GET_TAG(obj) != JS_TAG_OBJECT || JS_VALUE_GET_TAG(next) != JS_TAG_OBJECT)
            return;
        p = JS_VALUE_GET_OBJ(obj);
        m = JS_VALUE_GET_OBJ(next);
        if (m->class_id != JS_CLASS_C_FUNCTION || m->u.cfunc.cproto != JS_CFUNC_iterator_next
            || m->u.cfunc.magic != GEN_MAGIC_NEXT)
            return;
        if (p->class_id == JS_CLASS_ARRAY_ITERATOR && m->u.cfunc.c_function.iterator_next == js_array_iterator_next) {
            JSArrayIteratorData* ai = p->u.array_iterator_data;
            if (n == 0 || !ai || ai->kind != JS_ITERATOR_KIND_VALUE || JS_VALUE_GET_TAG(ai->obj) != JS_TAG_OBJECT)
                return;
            {
                JSObject* a = JS_VALUE_GET_OBJ(ai->obj);
                if (!((a->class_id == JS_CLASS_ARRAY && a->fast_array)
                        || a->class_id == JS_CLASS_INT32_ARRAY
                        || a->class_id == JS_CLASS_FLOAT64_ARRAY
                        || a->class_id == JS_CLASS_UINT8_ARRAY))
                    return;
            }
            fp->ai = ai;
            fp->nst = n;
            for (i = 0; i < n; i++)
                fp->st[i] = rev[n - 1 - i];
            fp->active = 1;
            return;
        }
        if (n >= 4 || p->class_id != JS_CLASS_ITERATOR_HELPER
            || m->u.cfunc.c_function.iterator_next != js_iterator_helper_next)
            return;
        {
            JSIteratorHelperData* h = p->u.iterator_helper_data;
            if (!h || h->executing || h->done)
                return;
            switch ((int)h->kind) {
            case JS_ITERATOR_HELPER_KIND_MAP:
            case JS_ITERATOR_HELPER_KIND_FILTER:
            case JS_ITERATOR_HELPER_KIND_TAKE:
            case JS_ITERATOR_HELPER_KIND_DROP:
                break;
            default:
                return;
            }
            rev[n++] = h;
            obj = h->obj;
            next = h->next;
        }
    }
}

static force_inline BOOL js_iter_ta_is_plain(JSObject* a)
{
    JSArrayBuffer* abuf = a->u.array.u1.typed_array->buffer->u.array_buffer;
    return !abuf->detached && !abuf->detach_pending && !abuf->lock_write && abuf->max_byte_length < 0;
}

static force_inline JSValue js_iter_src_read(JSContext* ctx, JSObject* a, uint32_t idx)
{
    if (likely(a->class_id == JS_CLASS_ARRAY))
        return JS_DupValue(ctx, a->u.array.u.values[idx]);
    if (a->class_id == JS_CLASS_INT32_ARRAY)
        return JS_NewInt32(ctx, a->u.array.u.int32_ptr[idx]);
    if (a->class_id == JS_CLASS_FLOAT64_ARRAY)
        return __JS_NewFloat64(ctx, a->u.array.u.double_ptr[idx]);
    return JS_NewInt32(ctx, a->u.array.u.uint8_ptr[idx]);
}

static JSValue js_iter_fast_step(JSContext* ctx, JSIterFastPipe* fp, JSValueConst this_val,
    JSValueConst method, int* pdone)
{
    JSArrayIteratorData* ai = fp->ai;
    int nst = fp->nst;
    int k;
    *pdone = FALSE;
    for (;;) {
        JSValue item;
        JSObject* a;
        uint32_t idx;
        if (unlikely(!fp->active))
            return js_iterator_step(ctx, this_val, method, pdone);
        for (k = nst - 1; k >= 0; k--) {
            JSIteratorHelperData* h = fp->st[k];
            if (unlikely(h->executing))
                return JS_ThrowTypeError(ctx, "cannot invoke a running iterator");
            if (unlikely(h->done)) {
                *pdone = TRUE;
                return JS_UNDEFINED;
            }
            if (h->kind == JS_ITERATOR_HELPER_KIND_TAKE && h->count == 0) {
                for (int j = k; j < nst; j++)
                    fp->st[j]->done = 1;
                if (JS_IteratorClose(ctx, h->obj, FALSE) < 0)
                    return JS_EXCEPTION;
                *pdone = TRUE;
                return JS_UNDEFINED;
            }
        }
        if (unlikely(JS_VALUE_GET_TAG(ai->obj) != JS_TAG_OBJECT)) {
            *pdone = TRUE;
            for (k = 0; k < nst; k++)
                fp->st[k]->done = 1;
            return JS_UNDEFINED;
        }
        a = JS_VALUE_GET_OBJ(ai->obj);
        if (unlikely(a->class_id == JS_CLASS_ARRAY ? !a->fast_array : !js_iter_ta_is_plain(a))) {
            fp->active = 0;
            return js_iterator_step(ctx, this_val, method, pdone);
        }
        if (nst > 0 && fp->st[0]->kind == JS_ITERATOR_HELPER_KIND_DROP && fp->st[0]->count > 0) {
            uint32_t len = a->u.array.count;
            if (ai->idx < len) {
                uint32_t rem = len - ai->idx;
                uint32_t skip = (fp->st[0]->count < (int64_t)rem) ? (uint32_t)fp->st[0]->count : rem;
                ai->idx += skip;
                fp->st[0]->count -= skip;
            }
            if (fp->st[0]->count > 0) {
                JS_FreeValue(ctx, ai->obj);
                ai->obj = JS_UNDEFINED;
                fp->st[0]->count = 0;
                for (k = 0; k < nst; k++)
                    fp->st[k]->done = 1;
                *pdone = TRUE;
                return JS_UNDEFINED;
            }
        }
        idx = ai->idx;
        if (unlikely(idx >= a->u.array.count)) {
            JS_FreeValue(ctx, ai->obj);
            ai->obj = JS_UNDEFINED;
            for (k = 0; k < nst; k++)
                fp->st[k]->done = 1;
            *pdone = TRUE;
            return JS_UNDEFINED;
        }
        ai->idx = idx + 1;
        item = js_iter_src_read(ctx, a, idx);

        for (k = 0; k < nst; k++) {
            JSIteratorHelperData* h = fp->st[k];
            switch ((int)h->kind) {
            case JS_ITERATOR_HELPER_KIND_MAP: {
                JSValue cargs[2] = { item, JS_NewInt64(ctx, h->count++) };
                JSValue res;
                for (int j = k; j < nst; j++)
                    fp->st[j]->executing = 1;
                res = js_call_prep_here(ctx, h->cp) ? js_call_prep(ctx, h->cp, cargs)
                                                    : js_call_owned(ctx, h->func, JS_UNDEFINED, 2, cargs);
                for (int j = k; j < nst; j++)
                    fp->st[j]->executing = 0;
                if (unlikely(JS_IsException(res))) {
                    for (int j = k; j < nst; j++)
                        fp->st[j]->done = 1;
                    JS_IteratorClose(ctx, h->obj, TRUE);
                    return JS_EXCEPTION;
                }
                item = res;
            } break;
            case JS_ITERATOR_HELPER_KIND_FILTER: {
                JSValue cargs[2] = { JS_DupValue(ctx, item), JS_NewInt64(ctx, h->count++) };
                JSValue sel;
                for (int j = k; j < nst; j++)
                    fp->st[j]->executing = 1;
                sel = js_call_prep_here(ctx, h->cp) ? js_call_prep(ctx, h->cp, cargs)
                                                    : js_call_owned(ctx, h->func, JS_UNDEFINED, 2, cargs);
                for (int j = k; j < nst; j++)
                    fp->st[j]->executing = 0;
                if (unlikely(JS_IsException(sel))) {
                    JS_FreeValue(ctx, item);
                    for (int j = k; j < nst; j++)
                        fp->st[j]->done = 1;
                    JS_IteratorClose(ctx, h->obj, TRUE);
                    return JS_EXCEPTION;
                }
                if (!JS_ToBoolFree(ctx, sel)) {
                    JS_FreeValue(ctx, item);
                    goto next_src;
                }
            } break;
            case JS_ITERATOR_HELPER_KIND_TAKE:
                if (unlikely(h->count == 0)) {
                    JS_FreeValue(ctx, item);
                    for (int j = k; j < nst; j++)
                        fp->st[j]->done = 1;
                    if (JS_IteratorClose(ctx, h->obj, FALSE) < 0)
                        return JS_EXCEPTION;
                    *pdone = TRUE;
                    return JS_UNDEFINED;
                }
                h->count--;
                break;
            case JS_ITERATOR_HELPER_KIND_DROP:
                if (h->count > 0) {
                    h->count--;
                    JS_FreeValue(ctx, item);
                    goto next_src;
                }
                break;
            default:
                break;
            }
        }
        return item;
    next_src:;
    }
}

static JSValue js_iterator_proto_func(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    JSValue item, method, ret, func, r;
    int64_t idx;
    int done;
    JSCallPrep cp;
    JSHelperPreps hp;
    JSIterFastPipe fp;

    if (!JS_IsObject(this_val))
        return JS_ThrowTypeErrorNotAnObject(ctx);
    func = JS_UNDEFINED;
    method = JS_UNDEFINED;
    cp.fr = NULL;
    hp.n = 0;

    if (check_function(ctx, argv[0]))
        goto fail;
    func = JS_DupValue(ctx, argv[0]);
    method = JS_GetProperty(ctx, this_val, JS_ATOM_next);
    if (JS_IsException(method))
        goto fail_no_close;
    if (js_call_prep_begin(ctx, &cp, func, JS_UNDEFINED, 2) < 0)
        goto fail_no_close;
    if (js_helper_preps_begin(ctx, &hp, this_val, method) < 0)
        goto fail_no_close;
    js_iter_fast_pipe_init(&fp, this_val, method);

    r = JS_UNDEFINED;

    switch (magic) {
    case JS_ITERATOR_HELPER_KIND_EVERY: {
        r = JS_TRUE;
        for (idx = 0;; idx++) {
            item = fp.active ? js_iter_fast_step(ctx, &fp, this_val, method, &done)
                             : js_iterator_step(ctx, this_val, method, &done);
            if (JS_IsException(item))
                goto fail_no_close;
            if (done)
                break;
            {
                JSValue cargs[2] = { item, JS_NewInt64(ctx, idx) };
                ret = js_call_prep(ctx, &cp, cargs);
            }
            if (JS_IsException(ret))
                goto fail;
            if (!JS_ToBoolFree(ctx, ret)) {
                if (JS_IteratorClose(ctx, this_val, FALSE) < 0)
                    r = JS_EXCEPTION;
                else
                    r = JS_FALSE;
                break;
            }
            ret = JS_UNDEFINED;
            item = JS_UNDEFINED;
        }
    } break;
    case JS_ITERATOR_HELPER_KIND_FIND: {
        for (idx = 0;; idx++) {
            item = fp.active ? js_iter_fast_step(ctx, &fp, this_val, method, &done)
                             : js_iterator_step(ctx, this_val, method, &done);
            if (JS_IsException(item))
                goto fail_no_close;
            if (done)
                break;
            {
                JSValue cargs[2] = { JS_DupValue(ctx, item), JS_NewInt64(ctx, idx) };
                ret = js_call_prep(ctx, &cp, cargs);
            }
            if (JS_IsException(ret)) {
                JS_FreeValue(ctx, item);
                goto fail;
            }
            if (JS_ToBoolFree(ctx, ret)) {
                if (JS_IteratorClose(ctx, this_val, FALSE) < 0) {
                    JS_FreeValue(ctx, item);
                    r = JS_EXCEPTION;
                } else {
                    r = item;
                }
                break;
            }
            JS_FreeValue(ctx, item);
            ret = JS_UNDEFINED;
            item = JS_UNDEFINED;
        }
    } break;
    case JS_ITERATOR_HELPER_KIND_FOR_EACH: {
        for (idx = 0;; idx++) {
            item = fp.active ? js_iter_fast_step(ctx, &fp, this_val, method, &done)
                             : js_iterator_step(ctx, this_val, method, &done);
            if (JS_IsException(item))
                goto fail_no_close;
            if (done)
                break;
            {
                JSValue cargs[2] = { item, JS_NewInt64(ctx, idx) };
                ret = js_call_prep(ctx, &cp, cargs);
            }
            if (JS_IsException(ret))
                goto fail;
            JS_FreeValue(ctx, ret);
            ret = JS_UNDEFINED;
            item = JS_UNDEFINED;
        }
    } break;
    case JS_ITERATOR_HELPER_KIND_SOME: {
        r = JS_FALSE;
        for (idx = 0;; idx++) {
            item = fp.active ? js_iter_fast_step(ctx, &fp, this_val, method, &done)
                             : js_iterator_step(ctx, this_val, method, &done);
            if (JS_IsException(item))
                goto fail_no_close;
            if (done)
                break;
            {
                JSValue cargs[2] = { item, JS_NewInt64(ctx, idx) };
                ret = js_call_prep(ctx, &cp, cargs);
            }
            if (JS_IsException(ret))
                goto fail;
            if (JS_ToBoolFree(ctx, ret)) {
                if (JS_IteratorClose(ctx, this_val, FALSE) < 0)
                    r = JS_EXCEPTION;
                else
                    r = JS_TRUE;
                break;
            }
            ret = JS_UNDEFINED;
            item = JS_UNDEFINED;
        }
    } break;
    default:
        abort();
        break;
    }

    js_helper_preps_end(ctx, &hp);
    js_call_prep_end(ctx, &cp);
    JS_FreeValue(ctx, func);
    JS_FreeValue(ctx, method);
    return r;
fail:
    js_helper_preps_end(ctx, &hp);
    js_call_prep_end(ctx, &cp);
    JS_IteratorClose(ctx, this_val, TRUE);
fail_no_close:
    js_helper_preps_end(ctx, &hp);
    js_call_prep_end(ctx, &cp);
    JS_FreeValue(ctx, func);
    JS_FreeValue(ctx, method);
    return JS_EXCEPTION;
}

static JSValue js_iterator_proto_reduce(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSValue item, method, ret, func, acc;
    int64_t idx;
    int done;
    JSCallPrep cp;
    JSHelperPreps hp;

    if (!JS_IsObject(this_val))
        return JS_ThrowTypeErrorNotAnObject(ctx);
    acc = JS_UNDEFINED;
    func = JS_UNDEFINED;
    method = JS_UNDEFINED;
    cp.fr = NULL;
    hp.n = 0;
    if (check_function(ctx, argv[0]))
        goto exception;
    func = JS_DupValue(ctx, argv[0]);
    method = JS_GetProperty(ctx, this_val, JS_ATOM_next);
    if (JS_IsException(method))
        goto exception_no_close;
    if (argc > 1) {
        acc = JS_DupValue(ctx, argv[1]);
        idx = 0;
    } else {
        acc = js_iterator_step(ctx, this_val, method, &done);
        if (JS_IsException(acc))
            goto exception_no_close;
        if (done) {
            JS_ThrowTypeError(ctx, "empty iterator");
            goto exception_no_close;
        }
        idx = 1;
    }
    if (js_call_prep_begin(ctx, &cp, func, JS_UNDEFINED, 3) < 0)
        goto exception_no_close;
    if (js_helper_preps_begin(ctx, &hp, this_val, method) < 0)
        goto exception_no_close;
    {
        JSIterFastPipe fp;
        js_iter_fast_pipe_init(&fp, this_val, method);
        for (;; idx++) {
            item = fp.active ? js_iter_fast_step(ctx, &fp, this_val, method, &done)
                             : js_iterator_step(ctx, this_val, method, &done);
            if (JS_IsException(item))
                goto exception_no_close;
            if (done)
                break;
            {
                JSValue cargs[3] = { acc, item, JS_NewInt64(ctx, idx) };
                acc = JS_UNDEFINED;
                ret = js_call_prep(ctx, &cp, cargs);
            }
            if (JS_IsException(ret))
                goto exception;
            acc = ret;
        }
    }
    js_helper_preps_end(ctx, &hp);
    js_call_prep_end(ctx, &cp);
    JS_FreeValue(ctx, func);
    JS_FreeValue(ctx, method);
    return acc;
exception:
    js_helper_preps_end(ctx, &hp);
    js_call_prep_end(ctx, &cp);
    JS_IteratorClose(ctx, this_val, TRUE);
exception_no_close:
    js_helper_preps_end(ctx, &hp);
    js_call_prep_end(ctx, &cp);
    JS_FreeValue(ctx, acc);
    JS_FreeValue(ctx, func);
    JS_FreeValue(ctx, method);
    return JS_EXCEPTION;
}

static JSValue js_iterator_proto_includes(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSValue item, method;
    int done;

    if (!JS_IsObject(this_val))
        return JS_ThrowTypeErrorNotAnObject(ctx);
    method = JS_GetProperty(ctx, this_val, JS_ATOM_next);
    if (JS_IsException(method))
        return JS_EXCEPTION;
    for (;;) {
        item = js_iterator_step(ctx, this_val, method, &done);
        if (JS_IsException(item)) {
            JS_FreeValue(ctx, method);
            return JS_EXCEPTION;
        }
        if (done) {
            JS_FreeValue(ctx, method);
            return JS_FALSE;
        }
        if (js_same_value_zero(ctx, item, argv[0])) {
            JS_FreeValue(ctx, item);
            JS_FreeValue(ctx, method);
            if (JS_IteratorClose(ctx, this_val, FALSE) < 0)
                return JS_EXCEPTION;
            return JS_TRUE;
        }
        JS_FreeValue(ctx, item);
    }
}

static JSValue js_iterator_proto_dispose(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    if (!JS_IsObject(this_val))
        return JS_ThrowTypeErrorNotAnObject(ctx);
    if (JS_IteratorClose(ctx, this_val, FALSE) < 0)
        return JS_EXCEPTION;
    return JS_UNDEFINED;
}

static JSValue js_iterator_helper_next(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int* pdone, int magic);

static JSValue js_iterator_range_next(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, BOOL* pdone, int magic);

static int64_t js_iterator_size_hint(JSValueConst obj, JSValueConst next, int depth, int* exact)
{
    JSObject *p, *m;
    int64_t s;
    *exact = 0;
    if (depth > 8 || JS_VALUE_GET_TAG(obj) != JS_TAG_OBJECT || JS_VALUE_GET_TAG(next) != JS_TAG_OBJECT)
        return -1;
    p = JS_VALUE_GET_OBJ(obj);
    m = JS_VALUE_GET_OBJ(next);
    if (m->class_id != JS_CLASS_C_FUNCTION || m->u.cfunc.cproto != JS_CFUNC_iterator_next || m->u.cfunc.magic != GEN_MAGIC_NEXT)
        return -1;
    if (p->class_id == JS_CLASS_ARRAY_ITERATOR && m->u.cfunc.c_function.iterator_next == js_array_iterator_next) {
        JSArrayIteratorData* ai = p->u.array_iterator_data;
        JSObject* a;
        if (!ai)
            return -1;
        if (JS_IsUndefined(ai->obj)) {
            *exact = 1;
            return 0;
        }
        if (JS_VALUE_GET_TAG(ai->obj) != JS_TAG_OBJECT)
            return -1;
        a = JS_VALUE_GET_OBJ(ai->obj);
        if (!(a->class_id == JS_CLASS_ARRAY && a->fast_array)
            && !((a->class_id >= JS_CLASS_UINT8C_ARRAY && a->class_id <= JS_CLASS_FLOAT64_ARRAY) && js_iter_ta_is_plain(a)))
            return -1;
        *exact = 1;
        return a->u.array.count > ai->idx ? (int64_t)a->u.array.count - ai->idx : 0;
    }
    if (p->class_id == JS_CLASS_ITERATOR_HELPER && m->u.cfunc.c_function.iterator_next == js_iterator_helper_next) {
        JSIteratorHelperData* h = p->u.iterator_helper_data;
        if (!h || h->executing)
            return -1;
        if (h->done) {
            *exact = 1;
            return 0;
        }
        switch ((int)h->kind) {
        case JS_ITERATOR_HELPER_KIND_FILTER:
            s = js_iterator_size_hint(h->obj, h->next, depth + 1, exact);
            *exact = 0;
            return s < 0 ? -1 : (s > 1024 ? 1024 : s);
        case JS_ITERATOR_HELPER_KIND_MAP:
            return js_iterator_size_hint(h->obj, h->next, depth + 1, exact);
        case JS_ITERATOR_HELPER_KIND_TAKE:
            s = js_iterator_size_hint(h->obj, h->next, depth + 1, exact);
            return s < 0 ? -1 : (s < h->count ? s : h->count);
        case JS_ITERATOR_HELPER_KIND_DROP:
            s = js_iterator_size_hint(h->obj, h->next, depth + 1, exact);
            return s < 0 ? -1 : (s > h->count ? s - h->count : 0);
        default:
            return -1;
        }
    }
    if (p->class_id == JS_CLASS_ITERATOR_RANGE && m->u.cfunc.c_function.iterator_next == js_iterator_range_next && p->u.opaque) {
        JSIteratorRangeData* r = p->u.opaque;
        if (r->done) {
            *exact = 1;
            return 0;
        }
        if (!r->is_bigint && !r->end_infinite && r->step != 0.0) {
            double span = (r->end - r->start) / r->step;
            if (span >= 0.0 && span < 1e7) {
                int64_t total = r->inclusive ? ((int64_t)span + 1) : (int64_t)ceil(span);
                int64_t rem = total - (int64_t)r->count;
                *exact = 1;
                return rem > 0 ? rem : 0;
            }
        }
    }
    return -1;
}

#define ITER_TOARRAY_CHUNK_LEN 4096u

typedef struct {
    JSValue** chunks;
    uint32_t n_chunks;
    uint32_t cap_chunks;
    uint32_t last_len;
} JSIterChunkBuf;

static void js_iter_chunkbuf_free(JSContext* ctx, JSIterChunkBuf* cb)
{
    for (uint32_t c = 0; c < cb->n_chunks; c++) {
        uint32_t n = (c + 1 < cb->n_chunks) ? ITER_TOARRAY_CHUNK_LEN : cb->last_len;
        JSValue* ch = cb->chunks[c];
        for (uint32_t j = 0; j < n; j++)
            JS_FreeValue(ctx, ch[j]);
        js_free(ctx, ch);
    }
    js_free(ctx, cb->chunks);
    cb->chunks = NULL;
    cb->n_chunks = 0;
    cb->cap_chunks = 0;
    cb->last_len = 0;
}

static int js_iter_chunkbuf_push(JSContext* ctx, JSIterChunkBuf* cb, JSValue item)
{
    if (unlikely(cb->n_chunks == 0 || cb->last_len == ITER_TOARRAY_CHUNK_LEN)) {
        if (unlikely(cb->n_chunks == cb->cap_chunks)) {
            uint32_t nc = cb->cap_chunks ? cb->cap_chunks * 2u : 16u;
            JSValue** p = js_realloc(ctx, cb->chunks, nc * sizeof(JSValue*));
            if (!p) {
                JS_FreeValue(ctx, item);
                return -1;
            }
            cb->chunks = p;
            cb->cap_chunks = nc;
        }
        JSValue* ch = js_malloc(ctx, ITER_TOARRAY_CHUNK_LEN * sizeof(JSValue));
        if (!ch) {
            JS_FreeValue(ctx, item);
            return -1;
        }
        cb->chunks[cb->n_chunks++] = ch;
        cb->last_len = 0;
    }
    cb->chunks[cb->n_chunks - 1][cb->last_len++] = item;
    return 0;
}

static JSValue js_iterator_proto_toArray(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSValue item, method, result;
    int64_t idx;
    int64_t hint;
    int exact_hint = 0;
    JSObject* p;
    int done;
    JSHelperPreps hp;
    JSIterChunkBuf cb = { NULL, 0, 0, 0 };

    hp.n = 0;
    result = JS_UNDEFINED;
    if (!JS_IsObject(this_val))
        return JS_ThrowTypeErrorNotAnObject(ctx);
    method = JS_GetProperty(ctx, this_val, JS_ATOM_next);
    if (JS_IsException(method))
        return JS_EXCEPTION;
    result = JS_NewArray(ctx);
    if (JS_IsException(result))
        goto exception;
    p = JS_VALUE_GET_OBJ(result);
    hint = js_iterator_size_hint(this_val, method, 0, &exact_hint);
    if (p->fast_array && expand_fast_array(ctx, p, hint > 0 && hint < INT32_MAX ? (uint32_t)hint : 8))
        goto exception;
    if (js_helper_preps_begin(ctx, &hp, this_val, method) < 0)
        goto exception;
    {
        JSIterFastPipe fp;
        js_iter_fast_pipe_init(&fp, this_val, method);
        if (exact_hint && p->fast_array) {
            if (fp.active) {
                for (idx = 0;; idx++) {
                    item = js_iter_fast_step(ctx, &fp, this_val, method, &done);
                    if (JS_IsException(item))
                        goto exception;
                    if (done)
                        break;
                    if (likely(p->fast_array && p->u.array.count == idx)) {
                        if (unlikely(p->u.array.count >= p->u.array.u1.size)) {
                            if (expand_fast_array(ctx, p, p->u.array.count + 1) < 0) {
                                JS_FreeValue(ctx, item);
                                goto exception;
                            }
                        }
                        p->u.array.u.values[p->u.array.count++] = item;
                    } else if (JS_DefinePropertyValueInt64(ctx, result, idx, item,
                                   JS_PROP_C_W_E | JS_PROP_THROW)
                        < 0) {
                        goto exception;
                    }
                }
            } else {
                for (idx = 0;; idx++) {
                    item = js_iterator_step(ctx, this_val, method, &done);
                    if (JS_IsException(item))
                        goto exception;
                    if (done)
                        break;
                    if (likely(p->fast_array && p->u.array.count == idx)) {
                        if (unlikely(p->u.array.count >= p->u.array.u1.size)) {
                            if (expand_fast_array(ctx, p, p->u.array.count + 1) < 0) {
                                JS_FreeValue(ctx, item);
                                goto exception;
                            }
                        }
                        p->u.array.u.values[p->u.array.count++] = item;
                    } else if (JS_DefinePropertyValueInt64(ctx, result, idx, item,
                                   JS_PROP_C_W_E | JS_PROP_THROW)
                        < 0) {
                        goto exception;
                    }
                }
            }
        } else {
            JSValue* cur_chunk = NULL;
            uint32_t cur_pos = ITER_TOARRAY_CHUNK_LEN;
            if (fp.active) {
                for (idx = 0;; idx++) {
                    item = js_iter_fast_step(ctx, &fp, this_val, method, &done);
                    if (JS_IsException(item))
                        goto exception;
                    if (done)
                        break;
                    if (likely(idx >= (int64_t)ITER_TOARRAY_CHUNK_LEN)) {
                        if (likely(p->fast_array && idx < (int64_t)INT32_MAX)) {
                            if (unlikely(cur_pos == ITER_TOARRAY_CHUNK_LEN)) {
                                if (js_iter_chunkbuf_push(ctx, &cb, item) < 0)
                                    goto exception;
                                cur_chunk = cb.chunks[cb.n_chunks - 1];
                                cur_pos = 1;
                                continue;
                            }
                            cur_chunk[cur_pos++] = item;
                            cb.last_len = cur_pos;
                            continue;
                        }
                    } else if (likely(p->fast_array && cb.n_chunks == 0 && p->u.array.count == idx)) {
                        if (unlikely(p->u.array.count >= p->u.array.u1.size)) {
                            uint32_t next_cap = p->u.array.u1.size < 16 ? 16 : p->u.array.u1.size * 2u;
                            if (next_cap > ITER_TOARRAY_CHUNK_LEN)
                                next_cap = ITER_TOARRAY_CHUNK_LEN;
                            if (expand_fast_array(ctx, p, next_cap) < 0) {
                                JS_FreeValue(ctx, item);
                                goto exception;
                            }
                        }
                        p->u.array.u.values[p->u.array.count++] = item;
                        continue;
                    }
                    if (cb.n_chunks > 0) {
                        uint32_t base = p->u.array.count;
                        for (uint32_t c = 0; c < cb.n_chunks; c++) {
                            uint32_t n = (c + 1 < cb.n_chunks) ? ITER_TOARRAY_CHUNK_LEN : cb.last_len;
                            JSValue* ch = cb.chunks[c];
                            for (uint32_t j = 0; j < n; j++) {
                                if (JS_DefinePropertyValueInt64(ctx, result, (int64_t)(base++), ch[j],
                                        JS_PROP_C_W_E | JS_PROP_THROW)
                                    < 0) {
                                    for (uint32_t k = j + 1; k < n; k++)
                                        JS_FreeValue(ctx, ch[k]);
                                    js_free(ctx, ch);
                                    for (uint32_t c2 = c + 1; c2 < cb.n_chunks; c2++) {
                                        uint32_t n2 = (c2 + 1 < cb.n_chunks) ? ITER_TOARRAY_CHUNK_LEN : cb.last_len;
                                        for (uint32_t k = 0; k < n2; k++)
                                            JS_FreeValue(ctx, cb.chunks[c2][k]);
                                        js_free(ctx, cb.chunks[c2]);
                                    }
                                    js_free(ctx, cb.chunks);
                                    cb.chunks = NULL;
                                    cb.n_chunks = 0;
                                    JS_FreeValue(ctx, item);
                                    goto exception;
                                }
                            }
                            js_free(ctx, ch);
                        }
                        js_free(ctx, cb.chunks);
                        cb.chunks = NULL;
                        cb.n_chunks = 0;
                        cur_chunk = NULL;
                        cur_pos = ITER_TOARRAY_CHUNK_LEN;
                    }
                    if (JS_DefinePropertyValueInt64(ctx, result, idx, item,
                            JS_PROP_C_W_E | JS_PROP_THROW)
                        < 0) {
                        goto exception;
                    }
                }
            } else {
                for (idx = 0;; idx++) {
                    item = js_iterator_step(ctx, this_val, method, &done);
                    if (JS_IsException(item))
                        goto exception;
                    if (done)
                        break;
                    if (likely(idx >= (int64_t)ITER_TOARRAY_CHUNK_LEN)) {
                        if (likely(p->fast_array && idx < (int64_t)INT32_MAX)) {
                            if (unlikely(cur_pos == ITER_TOARRAY_CHUNK_LEN)) {
                                if (js_iter_chunkbuf_push(ctx, &cb, item) < 0)
                                    goto exception;
                                cur_chunk = cb.chunks[cb.n_chunks - 1];
                                cur_pos = 1;
                                continue;
                            }
                            cur_chunk[cur_pos++] = item;
                            cb.last_len = cur_pos;
                            continue;
                        }
                    } else if (likely(p->fast_array && cb.n_chunks == 0 && p->u.array.count == idx)) {
                        if (unlikely(p->u.array.count >= p->u.array.u1.size)) {
                            uint32_t next_cap = p->u.array.u1.size < 16 ? 16 : p->u.array.u1.size * 2u;
                            if (next_cap > ITER_TOARRAY_CHUNK_LEN)
                                next_cap = ITER_TOARRAY_CHUNK_LEN;
                            if (expand_fast_array(ctx, p, next_cap) < 0) {
                                JS_FreeValue(ctx, item);
                                goto exception;
                            }
                        }
                        p->u.array.u.values[p->u.array.count++] = item;
                        continue;
                    }
                    if (cb.n_chunks > 0) {
                        uint32_t base = p->u.array.count;
                        for (uint32_t c = 0; c < cb.n_chunks; c++) {
                            uint32_t n = (c + 1 < cb.n_chunks) ? ITER_TOARRAY_CHUNK_LEN : cb.last_len;
                            JSValue* ch = cb.chunks[c];
                            for (uint32_t j = 0; j < n; j++) {
                                if (JS_DefinePropertyValueInt64(ctx, result, (int64_t)(base++), ch[j],
                                        JS_PROP_C_W_E | JS_PROP_THROW)
                                    < 0) {
                                    for (uint32_t k = j + 1; k < n; k++)
                                        JS_FreeValue(ctx, ch[k]);
                                    js_free(ctx, ch);
                                    for (uint32_t c2 = c + 1; c2 < cb.n_chunks; c2++) {
                                        uint32_t n2 = (c2 + 1 < cb.n_chunks) ? ITER_TOARRAY_CHUNK_LEN : cb.last_len;
                                        for (uint32_t k = 0; k < n2; k++)
                                            JS_FreeValue(ctx, cb.chunks[c2][k]);
                                        js_free(ctx, cb.chunks[c2]);
                                    }
                                    js_free(ctx, cb.chunks);
                                    cb.chunks = NULL;
                                    cb.n_chunks = 0;
                                    JS_FreeValue(ctx, item);
                                    goto exception;
                                }
                            }
                            js_free(ctx, ch);
                        }
                        js_free(ctx, cb.chunks);
                        cb.chunks = NULL;
                        cb.n_chunks = 0;
                        cur_chunk = NULL;
                        cur_pos = ITER_TOARRAY_CHUNK_LEN;
                    }
                    if (JS_DefinePropertyValueInt64(ctx, result, idx, item,
                            JS_PROP_C_W_E | JS_PROP_THROW)
                        < 0) {
                        goto exception;
                    }
                }
            }
            if (cb.n_chunks > 0) {
                if (unlikely(!p->fast_array || idx > (int64_t)INT32_MAX)) {
                    js_iter_chunkbuf_free(ctx, &cb);
                    JS_ThrowRangeError(ctx, "invalid array length");
                    goto exception;
                }
                if (expand_fast_array(ctx, p, (uint32_t)idx) < 0)
                    goto exception;
                uint32_t off = p->u.array.count;
                for (uint32_t c = 0; c < cb.n_chunks; c++) {
                    uint32_t n = (c + 1 < cb.n_chunks) ? ITER_TOARRAY_CHUNK_LEN : cb.last_len;
                    memcpy(p->u.array.u.values + off, cb.chunks[c], n * sizeof(JSValue));
                    js_free(ctx, cb.chunks[c]);
                    off += n;
                }
                js_free(ctx, cb.chunks);
                cb.chunks = NULL;
                cb.n_chunks = 0;
                p->u.array.count = off;
            }
        }
    }
    js_helper_preps_end(ctx, &hp);
    if (JS_SetProperty(ctx, result, JS_ATOM_length, JS_NewUint32(ctx, idx)) < 0)
        goto exception;
    JS_FreeValue(ctx, method);
    return result;
exception:
    js_iter_chunkbuf_free(ctx, &cb);
    js_helper_preps_end(ctx, &hp);
    JS_FreeValue(ctx, result);
    JS_FreeValue(ctx, method);
    return JS_EXCEPTION;
}

JSValue js_iterator_proto_iterator(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    return JS_DupValue(ctx, this_val);
}

static JSValue js_iterator_proto_get_toStringTag(JSContext* ctx, JSValueConst this_val)
{
    return JS_AtomToString(ctx, JS_ATOM_Iterator);
}

static JSValue js_iterator_proto_set_toStringTag(JSContext* ctx, JSValueConst this_val, JSValueConst val)
{
    int res;

    if (!JS_IsObject(this_val))
        return JS_ThrowTypeErrorNotAnObject(ctx);
    if (js_same_value(ctx, this_val, ctx->class_proto[JS_CLASS_ITERATOR]))
        return JS_ThrowTypeError(ctx, "Cannot assign to read only property");
    res = JS_GetOwnProperty(ctx, NULL, this_val, JS_ATOM_Symbol_toStringTag);
    if (res < 0)
        return JS_EXCEPTION;
    if (res) {
        if (JS_SetProperty(ctx, this_val, JS_ATOM_Symbol_toStringTag, JS_DupValue(ctx, val)) < 0)
            return JS_EXCEPTION;
    } else {
        if (JS_DefinePropertyValue(ctx, this_val, JS_ATOM_Symbol_toStringTag, JS_DupValue(ctx, val), JS_PROP_C_W_E) < 0)
            return JS_EXCEPTION;
    }
    return JS_UNDEFINED;
}

void js_iterator_helper_finalizer(JSRuntime* rt, JSValue val)
{
    JSObject* p = JS_VALUE_GET_OBJ(val);
    JSIteratorHelperData* it = p->u.iterator_helper_data;
    if (it) {
        JS_FreeValueRT(rt, it->obj);
        JS_FreeValueRT(rt, it->func);
        JS_FreeValueRT(rt, it->next);
        JS_FreeValueRT(rt, it->inner);
        JS_FreeValueRT(rt, it->acc);
        JS_FreeValueRT(rt, it->aux);
        js_iter_buf_free(rt, it);
        if (rt->iter_helper_free_n < JS_JOB_FREE_MAX) {
            void* next = rt->iter_helper_free;
            memcpy(it, &next, sizeof(next));
            rt->iter_helper_free = it;
            rt->iter_helper_free_n++;
        } else {
            js_free_rt(rt, it);
        }
    }
}

void js_iterator_helper_mark(JSRuntime* rt, JSValueConst val,
    JS_MarkFunc* mark_func)
{
    JSObject* p = JS_VALUE_GET_OBJ(val);
    JSIteratorHelperData* it = p->u.iterator_helper_data;
    if (it) {
        JS_MarkValue(rt, it->obj, mark_func);
        JS_MarkValue(rt, it->func, mark_func);
        JS_MarkValue(rt, it->next, mark_func);
        JS_MarkValue(rt, it->inner, mark_func);
        JS_MarkValue(rt, it->acc, mark_func);
        JS_MarkValue(rt, it->aux, mark_func);
        {
            uint32_t i;
            for (i = 0; i < it->buf_len; i++)
                JS_MarkValue(rt, it->buf[i], mark_func);
        }
    }
}

static int js_array_iterator_next_intact(JSContext* ctx)
{
    JSPropertyDescriptor desc;
    JSCFunctionType ft;
    int r, ok;
    r = JS_GetOwnPropertyInternal(ctx, &desc, JS_VALUE_GET_OBJ(ctx->class_proto[JS_CLASS_ARRAY_ITERATOR]), JS_ATOM_next);
    if (r <= 0) {
        if (r < 0)
            js_drop_catchable_exception(ctx);
        return 0;
    }
    ft.iterator_next = js_array_iterator_next;
    ok = !(desc.flags & JS_PROP_GETSET) && JS_IsCFunction(ctx, desc.value, ft.generic, 0);
    js_free_desc(ctx, &desc);
    return ok;
}

static JSValue js_array_raw_step(JSContext* ctx, JSValueConst arr, int64_t* pidx, BOOL* pdone)
{
    JSObject* p = JS_VALUE_GET_OBJ(arr);
    uint32_t idx = (uint32_t)*pidx, len;
    JSValue v;
    if (p->fast_array && JS_VALUE_GET_TAG(p->prop[0].u.value) == JS_TAG_INT) {
        len = JS_VALUE_GET_INT(p->prop[0].u.value);
    } else if (js_get_length32(ctx, &len, arr)) {
        *pdone = FALSE;
        return JS_EXCEPTION;
    }
    if (idx >= len) {
        *pdone = TRUE;
        return JS_UNDEFINED;
    }
    *pidx = (int64_t)idx + 1;
    *pdone = FALSE;
    if (p->fast_array && idx < p->u.array.count)
        return JS_DupValue(ctx, p->u.array.u.values[idx]);
    v = JS_GetPropertyUint32(ctx, arr, idx);
    return v;
}

static int js_iterator_skip(JSContext* ctx, JSValueConst obj, JSValueConst next, int* pdone)
{
    JSValue r;
    if (JS_VALUE_GET_TAG(obj) == JS_TAG_OBJECT && JS_VALUE_GET_OBJ(obj)->class_id == JS_CLASS_ARRAY_ITERATOR
        && JS_VALUE_GET_TAG(next) == JS_TAG_OBJECT && JS_VALUE_GET_OBJ(next)->class_id == JS_CLASS_C_FUNCTION
        && JS_VALUE_GET_OBJ(next)->u.cfunc.cproto == JS_CFUNC_iterator_next
        && JS_VALUE_GET_OBJ(next)->u.cfunc.c_function.iterator_next == js_array_iterator_next) {
        r = js_iterator_step(ctx, obj, next, pdone);
        if (JS_IsException(r))
            return -1;
        JS_FreeValue(ctx, r);
        return 0;
    }
    r = JS_IteratorNext2(ctx, obj, next, 0, NULL, pdone);
    if (JS_IsException(r))
        return -1;
    if (*pdone == 2) {
        JSValue d = JS_GetProperty(ctx, r, JS_ATOM_done);
        JS_FreeValue(ctx, r);
        if (JS_IsException(d))
            return -1;
        *pdone = JS_ToBoolFree(ctx, d);
    } else {
        JS_FreeValue(ctx, r);
    }
    return 0;
}

static JSValue js_iterator_helper_next(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv,
    int* pdone, int magic)
{
    JSIteratorHelperData* it;
    JSValue ret;

    *pdone = FALSE;

    it = JS_GetOpaque(this_val, JS_CLASS_ITERATOR_HELPER);
    if (unlikely(!it)) {
        JSIteratorConcatData* cd = JS_GetOpaque(this_val, JS_CLASS_ITERATOR_CONCAT);
        JSIteratorZipData* zd;
        if (cd)
            return magic == GEN_MAGIC_NEXT ? js_iterator_concat_next(ctx, cd, pdone) : js_iterator_concat_return(ctx, cd, pdone);
        zd = JS_GetOpaque(this_val, JS_CLASS_ITERATOR_ZIP);
        if (zd)
            return js_iterator_zip_step(ctx, this_val, zd, pdone, magic);
        it = JS_GetOpaque2(ctx, this_val, JS_CLASS_ITERATOR_HELPER);
        if (!it)
            return JS_EXCEPTION;
    }
    if (it->executing)
        return JS_ThrowTypeError(ctx, "cannot invoke a running iterator");
    if (it->done) {
        *pdone = TRUE;
        return JS_UNDEFINED;
    }

    it->executing = 1;

    if (magic == GEN_MAGIC_RETURN && it->kind < JS_ITERATOR_HELPER_KIND_LAZY_FIRST) {
        *pdone = TRUE;
        ret = JS_UNDEFINED;
        if (JS_IsObject(it->inner)) {
            JSValue inner = it->inner;
            int r;
            it->inner = JS_UNDEFINED;
            JS_FreeValue(ctx, it->aux);
            it->aux = JS_UNDEFINED;
            if (it->pending) {
                JSValue arr = inner;
                it->pending = 0;
                inner = js_create_array_iterator(ctx, arr, 0, NULL, JS_ITERATOR_KIND_VALUE);
                JS_FreeValue(ctx, arr);
                if (JS_IsException(inner))
                    goto fail;
                JS_VALUE_GET_OBJ(inner)->u.array_iterator_data->idx = (uint32_t)it->count2;
            }
            r = JS_IteratorClose(ctx, inner, FALSE);
            JS_FreeValue(ctx, inner);
            if (r < 0)
                goto fail;
        }
        if (JS_IteratorClose(ctx, it->obj, FALSE) < 0)
            ret = JS_EXCEPTION;
        goto done;
    }

    switch ((int)(it->kind)) {
    case JS_ITERATOR_HELPER_KIND_DROP: {
        JSValue item;
        if (it->count > 0 && JS_VALUE_GET_TAG(it->obj) == JS_TAG_OBJECT
            && JS_VALUE_GET_OBJ(it->obj)->class_id == JS_CLASS_ARRAY_ITERATOR
            && JS_VALUE_GET_TAG(it->next) == JS_TAG_OBJECT
            && JS_VALUE_GET_OBJ(it->next)->class_id == JS_CLASS_C_FUNCTION
            && JS_VALUE_GET_OBJ(it->next)->u.cfunc.cproto == JS_CFUNC_iterator_next
            && JS_VALUE_GET_OBJ(it->next)->u.cfunc.c_function.iterator_next == js_array_iterator_next) {
            JSArrayIteratorData* ai = JS_VALUE_GET_OBJ(it->obj)->u.array_iterator_data;
            if (ai && JS_VALUE_GET_TAG(ai->obj) == JS_TAG_OBJECT) {
                JSObject* a = JS_VALUE_GET_OBJ(ai->obj);
                if ((a->class_id == JS_CLASS_ARRAY && a->fast_array)
                    || ((a->class_id >= JS_CLASS_UINT8C_ARRAY && a->class_id <= JS_CLASS_FLOAT64_ARRAY) && js_iter_ta_is_plain(a))) {
                    uint32_t len = a->u.array.count;
                    if (ai->idx < len) {
                        uint32_t rem = len - ai->idx;
                        uint32_t skip = (it->count < (int64_t)rem) ? (uint32_t)it->count : rem;
                        ai->idx += skip;
                        it->count -= skip;
                    }
                    if (it->count > 0) {
                        JS_FreeValue(ctx, ai->obj);
                        ai->obj = JS_UNDEFINED;
                        it->count = 0;
                        *pdone = TRUE;
                        ret = JS_UNDEFINED;
                        goto done;
                    }
                }
            }
        }
        while (it->count > 0) {
            it->count--;
            if (js_iterator_skip(ctx, it->obj, it->next, pdone) < 0)
                goto fail_no_close;
            if (*pdone) {
                ret = JS_UNDEFINED;
                goto done;
            }
        }
        item = js_iterator_step(ctx, it->obj, it->next, pdone);
        if (JS_IsException(item))
            goto fail_no_close;
        ret = item;
        goto done;
    } break;
    case JS_ITERATOR_HELPER_KIND_FILTER: {
        JSValue item, selected;
        for (;;) {
            item = js_iterator_step(ctx, it->obj, it->next, pdone);
            if (JS_IsException(item))
                goto fail_no_close;
            if (*pdone) {
                ret = item;
                goto done;
            }
            {
                JSValue cargs[2] = { JS_DupValue(ctx, item), JS_NewInt64(ctx, it->count++) };
                selected = js_call_prep_here(ctx, it->cp) ? js_call_prep(ctx, it->cp, cargs) : js_call_owned(ctx, it->func, JS_UNDEFINED, 2, cargs);
            }
            if (JS_IsException(selected)) {
                JS_FreeValue(ctx, item);
                goto fail;
            }
            if (JS_ToBoolFree(ctx, selected)) {
                ret = item;
                goto done;
            }
            JS_FreeValue(ctx, item);
        }
    } break;
    case JS_ITERATOR_HELPER_KIND_FLAT_MAP: {
        JSValue item, method, iter;
        for (;;) {
            if (JS_IsUndefined(it->inner)) {
                item = js_iterator_step(ctx, it->obj, it->next, pdone);
                if (JS_IsException(item))
                    goto fail_no_close;
                if (*pdone) {
                    ret = item;
                    goto done;
                }
                if (JS_IsUndefined(it->func)) {
                    ret = item;
                } else {
                    JSValue cargs[2] = { item, JS_NewInt64(ctx, it->count++) };
                    ret = js_call_prep_here(ctx, it->cp) ? js_call_prep(ctx, it->cp, cargs) : js_call_owned(ctx, it->func, JS_UNDEFINED, 2, cargs);
                }
                if (JS_IsException(ret))
                    goto fail;
                if (!JS_IsObject(ret)) {
                    JS_FreeValue(ctx, ret);
                    JS_ThrowTypeError(ctx, "not an object");
                    goto fail;
                }
                method = JS_GetProperty(ctx, ret, JS_ATOM_Symbol_iterator);
                if (JS_IsException(method)) {
                    JS_FreeValue(ctx, ret);
                    goto fail;
                }
                if (JS_IsObject(method) && JS_VALUE_GET_OBJ(method) == JS_VALUE_GET_OBJ(ctx->array_proto_values)
                    && JS_VALUE_GET_OBJ(ret)->class_id == JS_CLASS_ARRAY && js_array_iterator_next_intact(ctx)) {
                    JS_FreeValue(ctx, method);
                    it->inner = ret;
                    it->aux = JS_UNDEFINED;
                    it->pending = 1;
                    it->count2 = 0;
                    goto flat_step;
                }
                if (JS_IsNull(method) || JS_IsUndefined(method)) {
                    JS_FreeValue(ctx, method);
                    iter = ret;
                } else {
                    iter = JS_GetIterator2(ctx, ret, method);
                    JS_FreeValue(ctx, method);
                    JS_FreeValue(ctx, ret);
                    if (JS_IsException(iter))
                        goto fail;
                }
                method = JS_GetProperty(ctx, iter, JS_ATOM_next);
                if (JS_IsException(method)) {
                    JS_FreeValue(ctx, iter);
                    goto fail;
                }
                it->inner = iter;
                it->aux = method;
                it->pending = 0;
            }
        flat_step:
            if (it->pending)
                item = js_array_raw_step(ctx, it->inner, &it->count2, pdone);
            else
                item = js_iterator_step(ctx, it->inner, it->aux, pdone);
            if (JS_IsException(item) || *pdone) {
                JS_FreeValue(ctx, it->inner);
                JS_FreeValue(ctx, it->aux);
                it->inner = JS_UNDEFINED;
                it->aux = JS_UNDEFINED;
                it->pending = 0;
                if (JS_IsException(item))
                    goto fail;
                *pdone = FALSE;
                continue;
            }
            ret = item;
            goto done;
        }
    } break;
    case JS_ITERATOR_HELPER_KIND_MAP: {
        JSValue item;
        item = js_iterator_step(ctx, it->obj, it->next, pdone);
        if (JS_IsException(item))
            goto fail_no_close;
        if (*pdone) {
            ret = item;
            goto done;
        }
        {
            JSValue cargs[2] = { item, JS_NewInt64(ctx, it->count++) };
            ret = js_call_prep_here(ctx, it->cp) ? js_call_prep(ctx, it->cp, cargs) : js_call_owned(ctx, it->func, JS_UNDEFINED, 2, cargs);
        }
        if (JS_IsException(ret))
            goto fail;
        goto done;
    } break;
    case JS_ITERATOR_HELPER_KIND_TAKE: {
        if (it->count > 0) {
            it->count--;
            ret = js_iterator_step(ctx, it->obj, it->next, pdone);
            if (JS_IsException(ret))
                goto fail_no_close;
            goto done;
        }
        *pdone = TRUE;
        if (JS_IteratorClose(ctx, it->obj, FALSE))
            ret = JS_EXCEPTION;
        else
            ret = JS_UNDEFINED;
        goto done;
    } break;
    default:
        if (it->kind >= JS_ITERATOR_HELPER_KIND_LAZY_FIRST) {
            ret = js_iterator_lazy_next(ctx, it, magic, pdone);
            goto done;
        }
        abort();
    }

done:
    it->done = magic != GEN_MAGIC_NEXT || *pdone || JS_IsException(ret);
    it->executing = 0;
    return ret;
fail:
    JS_IteratorClose(ctx, it->obj, TRUE);
fail_no_close:
    ret = JS_EXCEPTION;
    goto done;
}

static void js_iterator_range_finalizer(JSRuntime* rt, JSValue val)
{
    JSIteratorRangeData* r = JS_GetOpaque(val, JS_CLASS_ITERATOR_RANGE);
    if (r) {
        JS_FreeValueRT(rt, r->bcur);
        JS_FreeValueRT(rt, r->bstep);
        JS_FreeValueRT(rt, r->bend);
        js_free_rt(rt, r);
    }
}

static void js_iterator_range_mark(JSRuntime* rt, JSValueConst val,
    JS_MarkFunc* mark_func)
{
    JSIteratorRangeData* r = JS_GetOpaque(val, JS_CLASS_ITERATOR_RANGE);
    if (r) {
        JS_MarkValue(rt, r->bcur, mark_func);
        JS_MarkValue(rt, r->bstep, mark_func);
        JS_MarkValue(rt, r->bend, mark_func);
    }
}

static int js_range_bigint_op(JSContext* ctx, JSValueConst a, JSValueConst b,
    OPCodeEnum op, JSValue* pres)
{
    JSValue st[2];
    st[0] = JS_DupValue(ctx, a);
    st[1] = JS_DupValue(ctx, b);
    if (op == OP_add) {
        if (js_add_slow(ctx, st + 2))
            return -1;
    } else if (op == OP_mul) {
        if (js_binary_arith_slow(ctx, st + 2, op))
            return -1;
    } else {
        if (js_relational_slow(ctx, st + 2, op))
            return -1;
    }
    *pres = st[0];
    return 0;
}

static JSValue js_iterator_range_next(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int* pdone, int magic)
{
    JSIteratorRangeData* r = JS_GetOpaque2(ctx, this_val, JS_CLASS_ITERATOR_RANGE);
    JSValue v;

    *pdone = FALSE;
    if (!r)
        return JS_EXCEPTION;
    if (r->done || r->hits_end)
        goto finish;
    if (unlikely(((int64_t)r->count & 0xffff) == 0xffff) && js_poll_interrupts(ctx))
        return JS_EXCEPTION;
    if (!r->is_bigint) {
        volatile double offset = r->step * r->count;
        double cur = r->start + offset;
        if (cur == r->end)
            r->hits_end = 1;
        r->count += 1;
        if (r->increasing) {
            if (r->inclusive ? cur > r->end : cur >= r->end)
                goto finish;
        } else {
            if (r->inclusive ? r->end > cur : r->end >= cur)
                goto finish;
        }
        return JS_NewFloat64(ctx, cur);
    }
    v = JS_DupValue(ctx, r->bcur);
    r->count += 1;
    if (!r->end_infinite) {
        JSValue eq, past;
        int is_eq, is_past;
        if (js_range_bigint_op(ctx, v, r->bend, OP_lte, &eq))
            goto fail;
        is_eq = 0;
        if (JS_ToBoolFree(ctx, eq)) {
            if (js_range_bigint_op(ctx, r->bend, v, OP_lte, &eq))
                goto fail;
            is_eq = JS_ToBoolFree(ctx, eq);
        }
        if (is_eq)
            r->hits_end = 1;
        if (r->increasing) {
            if (js_range_bigint_op(ctx, v, r->bend, r->inclusive ? OP_gt : OP_gte, &past))
                goto fail;
        } else {
            if (js_range_bigint_op(ctx, r->bend, v, r->inclusive ? OP_gt : OP_gte, &past))
                goto fail;
        }
        is_past = JS_ToBoolFree(ctx, past);
        if (is_past) {
            JS_FreeValue(ctx, v);
            goto finish;
        }
    }
    {
        JSValue nx;
        if (js_range_bigint_op(ctx, r->bcur, r->bstep, OP_add, &nx))
            goto fail;
        JS_FreeValue(ctx, r->bcur);
        r->bcur = nx;
    }
    return v;
fail:
    JS_FreeValue(ctx, v);
    return JS_EXCEPTION;
finish:
    r->done = 1;
    *pdone = TRUE;
    return JS_UNDEFINED;
}

static int js_range_is_neg_zero_or_zero(JSContext* ctx, JSValueConst v, int is_bigint)
{
    if (!is_bigint)
        return JS_VALUE_GET_NORM_TAG(v) == JS_TAG_INT ? JS_VALUE_GET_INT(v) == 0 : JS_VALUE_GET_FLOAT64(v) == 0;
    {
        JSValue zero = JS_NewBigInt64(ctx, 0);
        int r = js_same_value_zero(ctx, v, zero);
        JS_FreeValue(ctx, zero);
        return r;
    }
}

static JSValue js_iterator_range(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSValueConst start = argv[0], end = argv[1], opt = argv[2];
    JSValue step = JS_UNDEFINED, obj;
    JSIteratorRangeData* r;
    int is_bigint, inclusive = 0, end_inf = 0, end_sign = 0, increasing, step_increasing;
    double ds = 0, de = 0, dstep = 0;

    if (JS_IsNumber(start))
        is_bigint = 0;
    else if (JS_IsBigInt(ctx, start))
        is_bigint = 1;
    else
        return JS_ThrowTypeError(ctx, "Iterator.range: start must be a number or a bigint");
    if (!is_bigint) {
        if (JS_ToFloat64(ctx, &ds, start))
            return JS_EXCEPTION;
        if (isnan(ds) || (JS_IsNumber(end) && (JS_ToFloat64(ctx, &de, end), isnan(de))))
            return JS_ThrowRangeError(ctx, "Iterator.range: start and end must not be NaN");
        if (!JS_IsNumber(end))
            return JS_ThrowTypeError(ctx, "Iterator.range: end must be a number");
    } else {
        if (JS_IsNumber(end)) {
            JS_ToFloat64(ctx, &de, end);
            if (isnan(de))
                return JS_ThrowRangeError(ctx, "Iterator.range: end must not be NaN");
            if (!isinf(de))
                return JS_ThrowTypeError(ctx, "Iterator.range: end must be a bigint or an infinity");
        } else if (!JS_IsBigInt(ctx, end)) {
            return JS_ThrowTypeError(ctx, "Iterator.range: end must be a bigint or an infinity");
        }
    }
    if (!is_bigint && isinf(ds))
        return JS_ThrowRangeError(ctx, "Iterator.range: start must be finite");
    if (JS_IsNumber(end) && isinf(de)) {
        end_inf = 1;
        end_sign = de > 0 ? 1 : -1;
    }
    if (JS_IsUndefined(opt) || JS_IsNull(opt)) {
        step = JS_UNDEFINED;
    } else if (JS_IsObject(opt)) {
        step = JS_GetPropertyStr(ctx, opt, "step");
        if (JS_IsException(step))
            return JS_EXCEPTION;
        {
            JSValue inc = JS_GetPropertyStr(ctx, opt, "inclusive");
            if (JS_IsException(inc)) {
                JS_FreeValue(ctx, step);
                return JS_EXCEPTION;
            }
            inclusive = JS_ToBoolFree(ctx, inc);
        }
    } else if (is_bigint ? JS_IsBigInt(ctx, opt) : JS_IsNumber(opt)) {
        step = JS_DupValue(ctx, opt);
    } else {
        return JS_ThrowTypeError(ctx, "Iterator.range: optionOrStep must be an object, a %s or undefined", is_bigint ? "bigint" : "number");
    }
    if (is_bigint) {
        int gt;
        JSValue b;
        if (end_inf) {
            gt = end_sign > 0;
        } else {
            if (js_range_bigint_op(ctx, end, start, OP_gt, &b)) {
                JS_FreeValue(ctx, step);
                return JS_EXCEPTION;
            }
            gt = JS_ToBoolFree(ctx, b);
        }
        increasing = gt;
    } else {
        increasing = end_inf ? end_sign > 0 : de > ds;
    }
    if (JS_IsUndefined(step) || JS_IsNull(step)) {
        JS_FreeValue(ctx, step);
        step = is_bigint ? JS_NewBigInt64(ctx, increasing ? 1 : -1) : JS_NewInt32(ctx, increasing ? 1 : -1);
    }
    if (JS_IsNumber(step)) {
        JS_ToFloat64(ctx, &dstep, step);
        if (isnan(dstep)) {
            JS_FreeValue(ctx, step);
            return JS_ThrowRangeError(ctx, "Iterator.range: step must not be NaN");
        }
    }
    if (is_bigint ? !JS_IsBigInt(ctx, step) : !JS_IsNumber(step)) {
        JS_FreeValue(ctx, step);
        return JS_ThrowTypeError(ctx, "Iterator.range: step must be a %s", is_bigint ? "bigint" : "number");
    }
    if (!is_bigint && isinf(dstep)) {
        JS_FreeValue(ctx, step);
        return JS_ThrowRangeError(ctx, "Iterator.range: step must be finite");
    }
    if (js_range_is_neg_zero_or_zero(ctx, step, is_bigint)) {
        int same;
        if (is_bigint) {
            same = !end_inf && js_same_value_zero(ctx, start, end);
        } else {
            same = ds == de;
        }
        if (!same) {
            JS_FreeValue(ctx, step);
            return JS_ThrowRangeError(ctx, "Iterator.range: step must not be 0");
        }
    }
    if (is_bigint) {
        JSValue zero = JS_NewBigInt64(ctx, 0), b;
        int rc = js_range_bigint_op(ctx, step, zero, OP_gt, &b);
        JS_FreeValue(ctx, zero);
        if (rc) {
            JS_FreeValue(ctx, step);
            return JS_EXCEPTION;
        }
        step_increasing = JS_ToBoolFree(ctx, b);
    } else {
        step_increasing = dstep > 0;
    }
    obj = JS_NewObjectClass(ctx, JS_CLASS_ITERATOR_RANGE);
    if (JS_IsException(obj)) {
        JS_FreeValue(ctx, step);
        return JS_EXCEPTION;
    }
    r = js_mallocz(ctx, sizeof(*r));
    if (!r) {
        JS_FreeValue(ctx, step);
        JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    r->is_bigint = is_bigint;
    r->inclusive = inclusive;
    r->increasing = increasing;
    r->end_infinite = end_inf;
    r->done = increasing != step_increasing;
    r->start = ds;
    r->end = end_inf ? (end_sign > 0 ? (double)INFINITY : -(double)INFINITY) : de;
    r->step = dstep;
    r->count = 0;
    r->bcur = is_bigint ? JS_DupValue(ctx, start) : JS_UNDEFINED;
    r->bend = is_bigint && !end_inf ? JS_DupValue(ctx, end) : JS_UNDEFINED;
    r->bstep = is_bigint ? step : JS_UNDEFINED;
    if (!is_bigint)
        JS_FreeValue(ctx, step);
    JS_SetOpaque(obj, r);
    return obj;
}

const JSCFunctionListEntry js_iterator_range_proto_funcs[] = {
    JS_ITERATOR_NEXT_DEF("next", 0, js_iterator_range_next, 0),
    JS_PROP_STRING_DEF("[Symbol.toStringTag]", "NumericRangeIterator", JS_PROP_CONFIGURABLE),
};

const JSClassShortDef js_iterator_range_class_def[] = {
    { JS_ATOM_Iterator, js_iterator_range_finalizer, js_iterator_range_mark },
};

const JSCFunctionListEntry js_iterator_funcs[] = {
    JS_CFUNC_DEF("concat", 0, js_iterator_concat),
    JS_CFUNC_DEF("from", 1, js_iterator_from),
    JS_CFUNC_MAGIC_DEF("zip", 1, js_iterator_zip, 0),
    JS_CFUNC_MAGIC_DEF("zipKeyed", 1, js_iterator_zip, 1),
};

const JSCFunctionListEntry js_iterator_static_ext_funcs[] = {
    JS_CFUNC_DEF("range", 3, js_iterator_range),
};

const JSCFunctionListEntry js_iterator_proto_funcs[] = {
    JS_CFUNC_MAGIC_DEF("drop", 1, js_create_iterator_helper, JS_ITERATOR_HELPER_KIND_DROP),
    JS_CFUNC_MAGIC_DEF("filter", 1, js_create_iterator_helper, JS_ITERATOR_HELPER_KIND_FILTER),
    JS_CFUNC_MAGIC_DEF("flatMap", 1, js_create_iterator_helper, JS_ITERATOR_HELPER_KIND_FLAT_MAP),
    JS_CFUNC_MAGIC_DEF("map", 1, js_create_iterator_helper, JS_ITERATOR_HELPER_KIND_MAP),
    JS_CFUNC_MAGIC_DEF("take", 1, js_create_iterator_helper, JS_ITERATOR_HELPER_KIND_TAKE),
    JS_CFUNC_MAGIC_DEF("every", 1, js_iterator_proto_func, JS_ITERATOR_HELPER_KIND_EVERY),
    JS_CFUNC_MAGIC_DEF("find", 1, js_iterator_proto_func, JS_ITERATOR_HELPER_KIND_FIND),
    JS_CFUNC_MAGIC_DEF("forEach", 1, js_iterator_proto_func, JS_ITERATOR_HELPER_KIND_FOR_EACH),
    JS_CFUNC_MAGIC_DEF("some", 1, js_iterator_proto_func, JS_ITERATOR_HELPER_KIND_SOME),
    JS_CFUNC_DEF("includes", 1, js_iterator_proto_includes),
    JS_CFUNC_DEF("reduce", 1, js_iterator_proto_reduce),
    JS_CFUNC_DEF("toArray", 0, js_iterator_proto_toArray),
    JS_CFUNC_DEF("[Symbol.dispose]", 0, js_iterator_proto_dispose),
    JS_CFUNC_DEF("[Symbol.iterator]", 0, js_iterator_proto_iterator),
    JS_CGETSET_DEF("[Symbol.toStringTag]", js_iterator_proto_get_toStringTag, js_iterator_proto_set_toStringTag),
};

const JSCFunctionListEntry js_iterator_helper_proto_funcs[] = {
    JS_ITERATOR_NEXT_DEF("next", 0, js_iterator_helper_next, GEN_MAGIC_NEXT),
    JS_ITERATOR_NEXT_DEF("return", 0, js_iterator_helper_next, GEN_MAGIC_RETURN),
    JS_PROP_STRING_DEF("[Symbol.toStringTag]", "Iterator Helper", JS_PROP_CONFIGURABLE),
};

const JSCFunctionListEntry js_array_unscopables_funcs[] = {
    JS_PROP_BOOL_DEF("at", TRUE, JS_PROP_C_W_E),
    JS_PROP_BOOL_DEF("copyWithin", TRUE, JS_PROP_C_W_E),
    JS_PROP_BOOL_DEF("entries", TRUE, JS_PROP_C_W_E),
    JS_PROP_BOOL_DEF("fill", TRUE, JS_PROP_C_W_E),
    JS_PROP_BOOL_DEF("find", TRUE, JS_PROP_C_W_E),
    JS_PROP_BOOL_DEF("findIndex", TRUE, JS_PROP_C_W_E),
    JS_PROP_BOOL_DEF("findLast", TRUE, JS_PROP_C_W_E),
    JS_PROP_BOOL_DEF("findLastIndex", TRUE, JS_PROP_C_W_E),
    JS_PROP_BOOL_DEF("flat", TRUE, JS_PROP_C_W_E),
    JS_PROP_BOOL_DEF("flatMap", TRUE, JS_PROP_C_W_E),
    JS_PROP_BOOL_DEF("includes", TRUE, JS_PROP_C_W_E),
    JS_PROP_BOOL_DEF("keys", TRUE, JS_PROP_C_W_E),
    JS_PROP_BOOL_DEF("toReversed", TRUE, JS_PROP_C_W_E),
    JS_PROP_BOOL_DEF("toSorted", TRUE, JS_PROP_C_W_E),
    JS_PROP_BOOL_DEF("toSpliced", TRUE, JS_PROP_C_W_E),
    JS_PROP_BOOL_DEF("values", TRUE, JS_PROP_C_W_E),
};

int js_array_ext_getel(JSContext* ctx, JSValueConst obj, int64_t i,
    JSValue* pval)
{
    int present;
    // every extension that walks an array-like reads through here: without a check a 2^53 length cannot be stopped
    if (dyn_poll_interrupts(ctx, i))
        return -1;
    present = JS_TryGetPropertyInt64(ctx, obj, i, pval);
    if (present < 0)
        return -1;
    if (!present)
        *pval = JS_UNDEFINED;
    return 0;
}
