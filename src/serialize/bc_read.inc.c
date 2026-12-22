#include "../builtins/poll.inc.c"

JSValue JS_ReadObject2(JSContext* ctx, const uint8_t* buf, size_t buf_len,
    int flags, JSValue (*xfer_fn)(JSContext* ctx, void* opaque, uint32_t idx), void* xfer_opaque)
{
    BCReaderState ss, *s = &ss;
    JSValue obj;

    ctx->binary_object_count += 1;
    ctx->binary_object_size += buf_len;

    memset(s, 0, sizeof(*s));
    s->ctx = ctx;
    s->buf_start = buf;
    s->buf_end = buf + buf_len;
    s->ptr = buf;
    s->allow_bytecode = ((flags & JS_READ_OBJ_BYTECODE) != 0);
    s->is_rom_data = ((flags & JS_READ_OBJ_ROM_DATA) != 0);
    s->allow_sab = ((flags & JS_READ_OBJ_SAB) != 0);
    s->allow_reference = ((flags & JS_READ_OBJ_REFERENCE) != 0);
    s->xfer_fn = xfer_fn;
    s->xfer_opaque = xfer_opaque;
    if (s->allow_bytecode)
        s->first_atom = JS_ATOM_END;
    else
        s->first_atom = 1;
    if (JS_ReadObjectAtoms(s)) {
        obj = JS_EXCEPTION;
    } else {
        obj = JS_ReadObjectRec(s);
    }
    bc_reader_free(s);
    return obj;
}

int check_function(JSContext* ctx, JSValueConst obj)
{
    if (likely(JS_IsFunction(ctx, obj)))
        return 0;
    JS_ThrowTypeError(ctx, "not a function");
    return -1;
}

int check_exception_free(JSContext* ctx, JSValue obj)
{
    JS_FreeValue(ctx, obj);
    return JS_IsException(obj);
}

static JSAtom find_atom(JSContext* ctx, const char* name)
{
    JSAtom atom;
    int len;

    if (*name == '[') {
        name++;
        len = strlen(name) - 1;
        for (atom = JS_ATOM_Symbol_toPrimitive; atom < JS_ATOM_END; atom++) {
            JSAtomStruct* p = ctx->rt->atom_array[atom];
            JSString* str = p;
            if (str->len == len && !memcmp(str->u.str8, name, len))
                return JS_DupAtom(ctx, atom);
        }
        abort();
    } else {
        atom = JS_NewAtom(ctx, name);
    }
    return atom;
}

JSValue JS_NewObjectProtoList(JSContext* ctx, JSValueConst proto,
    const JSCFunctionListEntry* fields, int n_fields)
{
    JSValue obj;
    obj = JS_NewObjectProtoClassAlloc(ctx, proto, JS_CLASS_OBJECT, n_fields);
    if (JS_IsException(obj))
        return obj;
    if (JS_SetPropertyFunctionList(ctx, obj, fields, n_fields)) {
        JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    return obj;
}

JSValue JS_InstantiateFunctionListItem2(JSContext* ctx, JSObject* p,
    JSAtom atom, void* opaque)
{
    const JSCFunctionListEntry* e = opaque;
    JSValue val, proto;

    switch (e->def_type) {
    case JS_DEF_CFUNC:
        val = JS_NewCFunction2(ctx, e->u.func.cfunc.generic,
            e->name, e->u.func.length, e->u.func.cproto, e->magic);
        break;
    case JS_DEF_PROP_STRING:
        val = JS_NewAtomString(ctx, e->u.str);
        break;
    case JS_DEF_OBJECT:
        if (atom == JS_ATOM_Symbol_unscopables)
            proto = JS_NULL;
        else
            proto = ctx->class_proto[JS_CLASS_OBJECT];
        val = JS_NewObjectProtoList(ctx, proto,
            e->u.prop_list.tab, e->u.prop_list.len);
        break;
    default:
        abort();
    }
    return val;
}

static int JS_InstantiateFunctionListItem(JSContext* ctx, JSValueConst obj,
    JSAtom atom,
    const JSCFunctionListEntry* e)
{
    JSValue val;
    int prop_flags = e->prop_flags;

    switch (e->def_type) {
    case JS_DEF_ALIAS: {
        JSAtom atom1 = find_atom(ctx, e->u.alias.name);
        switch (e->u.alias.base) {
        case -1:
            val = JS_GetProperty(ctx, obj, atom1);
            break;
        case 0:
            val = JS_GetProperty(ctx, ctx->global_obj, atom1);
            break;
        case 1:
            val = JS_GetProperty(ctx, ctx->class_proto[JS_CLASS_ARRAY], atom1);
            break;
        default:
            abort();
        }
        JS_FreeAtom(ctx, atom1);
        if (JS_IsException(val))
            return -1;
        if (atom == JS_ATOM_Symbol_toPrimitive) {
            prop_flags = JS_PROP_CONFIGURABLE;
        } else if (atom == JS_ATOM_Symbol_hasInstance) {
            prop_flags = 0;
        }
    } break;
    case JS_DEF_CFUNC:
        if (atom == JS_ATOM_Symbol_toPrimitive) {
            prop_flags = JS_PROP_CONFIGURABLE;
        } else if (atom == JS_ATOM_Symbol_hasInstance) {
            prop_flags = 0;
        }
        if (JS_DefineAutoInitProperty(ctx, obj, atom, JS_AUTOINIT_ID_PROP,
                DYN_UNCONST(e), prop_flags)
            < 0)
            return -1;
        return 0;
    case JS_DEF_CGETSET:
    case JS_DEF_CGETSET_MAGIC: {
        JSValue getter, setter;
        char buf[64];

        getter = JS_UNDEFINED;
        if (e->u.getset.get.generic) {
            snprintf(buf, sizeof(buf), "get %s", e->name);
            getter = JS_NewCFunction2(ctx, e->u.getset.get.generic,
                buf, 0, e->def_type == JS_DEF_CGETSET_MAGIC ? JS_CFUNC_getter_magic : JS_CFUNC_getter,
                e->magic);
            if (JS_IsException(getter))
                return -1;
        }
        setter = JS_UNDEFINED;
        if (e->u.getset.set.generic) {
            snprintf(buf, sizeof(buf), "set %s", e->name);
            setter = JS_NewCFunction2(ctx, e->u.getset.set.generic,
                buf, 1, e->def_type == JS_DEF_CGETSET_MAGIC ? JS_CFUNC_setter_magic : JS_CFUNC_setter,
                e->magic);
            if (JS_IsException(setter)) {
                JS_FreeValue(ctx, getter);
                return -1;
            }
        }
        if (JS_DefinePropertyGetSet(ctx, obj, atom, getter, setter, prop_flags) < 0)
            return -1;
        return 0;
    } break;
    case JS_DEF_PROP_INT32:
        val = JS_NewInt32(ctx, e->u.i32);
        break;
    case JS_DEF_PROP_INT64:
        val = JS_NewInt64(ctx, e->u.i64);
        break;
    case JS_DEF_PROP_DOUBLE:
        val = __JS_NewFloat64(ctx, e->u.f64);
        break;
    case JS_DEF_PROP_UNDEFINED:
        val = JS_UNDEFINED;
        break;
    case JS_DEF_PROP_ATOM:
        val = JS_AtomToValue(ctx, e->u.i32);
        break;
    case JS_DEF_PROP_BOOL:
        val = JS_NewBool(ctx, e->u.i32);
        break;
    case JS_DEF_PROP_STRING:
    case JS_DEF_OBJECT:
        if (JS_DefineAutoInitProperty(ctx, obj, atom, JS_AUTOINIT_ID_PROP,
                DYN_UNCONST(e), prop_flags)
            < 0)
            return -1;
        return 0;
    default:
        abort();
    }
    if (JS_DefinePropertyValue(ctx, obj, atom, val, prop_flags) < 0)
        return -1;
    return 0;
}

int JS_SetPropertyFunctionList(JSContext* ctx, JSValueConst obj,
    const JSCFunctionListEntry* tab, int len)
{
    int i, ret;

    for (i = 0; i < len; i++) {
        const JSCFunctionListEntry* e = &tab[i];
        JSAtom atom = find_atom(ctx, e->name);
        if (atom == JS_ATOM_NULL)
            return -1;
        ret = JS_InstantiateFunctionListItem(ctx, obj, atom, e);
        JS_FreeAtom(ctx, atom);
        if (ret)
            return -1;
    }
    return 0;
}

int JS_AddModuleExportList(JSContext* ctx, JSModuleDef* m,
    const JSCFunctionListEntry* tab, int len)
{
    int i;
    for (i = 0; i < len; i++) {
        if (JS_AddModuleExport(ctx, m, tab[i].name))
            return -1;
    }
    return 0;
}

int JS_SetModuleExportList(JSContext* ctx, JSModuleDef* m,
    const JSCFunctionListEntry* tab, int len)
{
    int i;
    JSValue val;

    for (i = 0; i < len; i++) {
        const JSCFunctionListEntry* e = &tab[i];
        switch (e->def_type) {
        case JS_DEF_CFUNC:
            val = JS_NewCFunction2(ctx, e->u.func.cfunc.generic,
                e->name, e->u.func.length, e->u.func.cproto, e->magic);
            break;
        case JS_DEF_PROP_STRING:
            val = JS_NewString(ctx, e->u.str);
            break;
        case JS_DEF_PROP_INT32:
            val = JS_NewInt32(ctx, e->u.i32);
            break;
        case JS_DEF_PROP_INT64:
            val = JS_NewInt64(ctx, e->u.i64);
            break;
        case JS_DEF_PROP_DOUBLE:
            val = __JS_NewFloat64(ctx, e->u.f64);
            break;
        case JS_DEF_OBJECT:
            val = JS_NewObjectProtoList(ctx, ctx->class_proto[JS_CLASS_OBJECT],
                e->u.prop_list.tab, e->u.prop_list.len);
            break;
        default:
            abort();
        }
        if (JS_SetModuleExport(ctx, m, e->name, val))
            return -1;
    }
    return 0;
}

int JS_SetConstructor2(JSContext* ctx,
    JSValueConst func_obj,
    JSValueConst proto,
    int proto_flags, int ctor_flags)
{
    if (JS_DefinePropertyValue(ctx, func_obj, JS_ATOM_prototype,
            JS_DupValue(ctx, proto), proto_flags)
        < 0)
        return -1;
    if (JS_DefinePropertyValue(ctx, proto, JS_ATOM_constructor,
            JS_DupValue(ctx, func_obj),
            ctor_flags)
        < 0)
        return -1;
    set_cycle_flag(ctx, func_obj);
    set_cycle_flag(ctx, proto);
    return 0;
}

int JS_SetConstructor(JSContext* ctx, JSValueConst func_obj,
    JSValueConst proto)
{
    return JS_SetConstructor2(ctx, func_obj, proto,
        0, JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE);
}

JSValue JS_NewCConstructor(JSContext* ctx, int class_id, const char* name,
    JSCFunction* func, int length, JSCFunctionEnum cproto, int magic,
    JSValueConst parent_ctor,
    const JSCFunctionListEntry* ctor_fields, int n_ctor_fields,
    const JSCFunctionListEntry* proto_fields, int n_proto_fields,
    int flags)
{
    JSValue ctor = JS_UNDEFINED, proto, parent_proto;
    int proto_class_id, proto_flags, ctor_flags;

    proto_flags = 0;
    if (flags & JS_NEW_CTOR_READONLY) {
        ctor_flags = JS_PROP_CONFIGURABLE;
    } else {
        ctor_flags = JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE;
    }

    if (JS_IsUndefined(parent_ctor)) {
        parent_proto = JS_DupValue(ctx, ctx->class_proto[JS_CLASS_OBJECT]);
        parent_ctor = ctx->function_proto;
    } else {
        parent_proto = JS_GetProperty(ctx, parent_ctor, JS_ATOM_prototype);
        if (JS_IsException(parent_proto))
            return JS_EXCEPTION;
    }

    if (flags & JS_NEW_CTOR_PROTO_EXIST) {
        proto = JS_DupValue(ctx, ctx->class_proto[class_id]);
    } else {
        if (flags & JS_NEW_CTOR_PROTO_CLASS)
            proto_class_id = class_id;
        else
            proto_class_id = JS_CLASS_OBJECT;
        proto = JS_NewObjectProtoClassAlloc(ctx, parent_proto, proto_class_id,
            n_proto_fields + 1);
        if (JS_IsException(proto))
            goto fail;
        if (class_id >= 0)
            ctx->class_proto[class_id] = JS_DupValue(ctx, proto);
    }
    if (JS_SetPropertyFunctionList(ctx, proto, proto_fields, n_proto_fields))
        goto fail;

    ctor = JS_NewCFunction3(ctx, func, name, length, cproto, magic, parent_ctor,
        n_ctor_fields + 3);
    if (JS_IsException(ctor))
        goto fail;
    if (JS_SetPropertyFunctionList(ctx, ctor, ctor_fields, n_ctor_fields))
        goto fail;
    if (!(flags & JS_NEW_CTOR_NO_GLOBAL)) {
        if (JS_DefinePropertyValueStr(ctx, ctx->global_obj, name,
                JS_DupValue(ctx, ctor),
                JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE)
            < 0)
            goto fail;
    }
    if (JS_SetConstructor2(ctx, ctor, proto, proto_flags, ctor_flags) < 0)
        goto fail;

    JS_FreeValue(ctx, proto);
    JS_FreeValue(ctx, parent_proto);
    return ctor;
fail:
    JS_FreeValue(ctx, proto);
    JS_FreeValue(ctx, parent_proto);
    JS_FreeValue(ctx, ctor);
    return JS_EXCEPTION;
}

JSValue js_global_eval(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    return JS_EvalObject(ctx, ctx->global_obj, argv[0], JS_EVAL_TYPE_INDIRECT, -1);
}

JSValue js_global_isNaN(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    double d;

    if (unlikely(JS_ToFloat64(ctx, &d, argv[0])))
        return JS_EXCEPTION;
    return JS_NewBool(ctx, isnan(d));
}

JSValue js_global_isFinite(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    double d;
    if (unlikely(JS_ToFloat64(ctx, &d, argv[0])))
        return JS_EXCEPTION;
    return JS_NewBool(ctx, isfinite(d));
}

JSValue JS_ToObject(JSContext* ctx, JSValueConst val)
{
    int tag = JS_VALUE_GET_NORM_TAG(val);
    JSValue obj;

    switch (tag) {
    default:
    case JS_TAG_NULL:
    case JS_TAG_UNDEFINED:
        return JS_ThrowTypeError(ctx, "cannot convert to object");
    case JS_TAG_OBJECT:
    case JS_TAG_EXCEPTION:
        return JS_DupValue(ctx, val);
    case JS_TAG_SHORT_BIG_INT:
    case JS_TAG_BIG_INT:
        obj = JS_NewObjectClass(ctx, JS_CLASS_BIG_INT);
        goto set_value;
    case JS_TAG_INT:
    case JS_TAG_FLOAT64:
        obj = JS_NewObjectClass(ctx, JS_CLASS_NUMBER);
        goto set_value;
    case JS_TAG_STRING:
    case JS_TAG_STRING_ROPE: {
        JSValue str;
        str = JS_ToString(ctx, val);
        if (JS_IsException(str))
            return JS_EXCEPTION;
        obj = JS_NewObjectClass(ctx, JS_CLASS_STRING);
        if (!JS_IsException(obj)) {
            JS_DefinePropertyValue(ctx, obj, JS_ATOM_length,
                JS_NewInt32(ctx, JS_VALUE_GET_STRING(str)->len), 0);
            JS_SetObjectData(ctx, obj, JS_DupValue(ctx, str));
        }
        JS_FreeValue(ctx, str);
        return obj;
    }
    case JS_TAG_BOOL:
        obj = JS_NewObjectClass(ctx, JS_CLASS_BOOLEAN);
        goto set_value;
    case JS_TAG_SYMBOL:
        obj = JS_NewObjectClass(ctx, JS_CLASS_SYMBOL);
    set_value:
        if (!JS_IsException(obj))
            JS_SetObjectData(ctx, obj, JS_DupValue(ctx, val));
        return obj;
    }
}

JSValue JS_ToObjectFree(JSContext* ctx, JSValue val)
{
    JSValue obj = JS_ToObject(ctx, val);
    JS_FreeValue(ctx, val);
    return obj;
}

int js_obj_to_desc(JSContext* ctx, JSPropertyDescriptor* d,
    JSValueConst desc)
{
    JSValue val, getter, setter;
    int flags;

    if (!JS_IsObject(desc)) {
        JS_ThrowTypeErrorNotAnObject(ctx);
        return -1;
    }
    flags = 0;
    val = JS_UNDEFINED;
    getter = JS_UNDEFINED;
    setter = JS_UNDEFINED;
    if (JS_HasProperty(ctx, desc, JS_ATOM_enumerable)) {
        JSValue prop = JS_GetProperty(ctx, desc, JS_ATOM_enumerable);
        if (JS_IsException(prop))
            goto fail;
        flags |= JS_PROP_HAS_ENUMERABLE;
        if (JS_ToBoolFree(ctx, prop))
            flags |= JS_PROP_ENUMERABLE;
    }
    if (JS_HasProperty(ctx, desc, JS_ATOM_configurable)) {
        JSValue prop = JS_GetProperty(ctx, desc, JS_ATOM_configurable);
        if (JS_IsException(prop))
            goto fail;
        flags |= JS_PROP_HAS_CONFIGURABLE;
        if (JS_ToBoolFree(ctx, prop))
            flags |= JS_PROP_CONFIGURABLE;
    }
    if (JS_HasProperty(ctx, desc, JS_ATOM_value)) {
        flags |= JS_PROP_HAS_VALUE;
        val = JS_GetProperty(ctx, desc, JS_ATOM_value);
        if (JS_IsException(val))
            goto fail;
    }
    if (JS_HasProperty(ctx, desc, JS_ATOM_writable)) {
        JSValue prop = JS_GetProperty(ctx, desc, JS_ATOM_writable);
        if (JS_IsException(prop))
            goto fail;
        flags |= JS_PROP_HAS_WRITABLE;
        if (JS_ToBoolFree(ctx, prop))
            flags |= JS_PROP_WRITABLE;
    }
    if (JS_HasProperty(ctx, desc, JS_ATOM_get)) {
        flags |= JS_PROP_HAS_GET;
        getter = JS_GetProperty(ctx, desc, JS_ATOM_get);
        if (JS_IsException(getter) || !(JS_IsUndefined(getter) || JS_IsFunction(ctx, getter))) {
            JS_ThrowTypeError(ctx, "invalid getter");
            goto fail;
        }
    }
    if (JS_HasProperty(ctx, desc, JS_ATOM_set)) {
        flags |= JS_PROP_HAS_SET;
        setter = JS_GetProperty(ctx, desc, JS_ATOM_set);
        if (JS_IsException(setter) || !(JS_IsUndefined(setter) || JS_IsFunction(ctx, setter))) {
            JS_ThrowTypeError(ctx, "invalid setter");
            goto fail;
        }
    }
    if ((flags & (JS_PROP_HAS_SET | JS_PROP_HAS_GET)) && (flags & (JS_PROP_HAS_VALUE | JS_PROP_HAS_WRITABLE))) {
        JS_ThrowTypeError(ctx, "cannot have setter/getter and value or writable");
        goto fail;
    }
    d->flags = flags;
    d->value = val;
    d->getter = getter;
    d->setter = setter;
    return 0;
fail:
    JS_FreeValue(ctx, val);
    JS_FreeValue(ctx, getter);
    JS_FreeValue(ctx, setter);
    return -1;
}

static __exception int JS_DefinePropertyDesc(JSContext* ctx, JSValueConst obj,
    JSAtom prop, JSValueConst desc,
    int flags)
{
    JSPropertyDescriptor d;
    int ret;

    if (js_obj_to_desc(ctx, &d, desc) < 0)
        return -1;

    ret = JS_DefineProperty(ctx, obj, prop,
        d.value, d.getter, d.setter, d.flags | flags);
    js_free_desc(ctx, &d);
    return ret;
}

static __exception int JS_ObjectDefineProperties(JSContext* ctx,
    JSValueConst obj,
    JSValueConst properties)
{
    JSValue props;
    JSObject* p;
    JSPropertyEnum* atoms = NULL;
    JSPropertyDescriptor* descs = NULL;
    uint32_t len = 0, i, n = 0;
    int ret = -1;

    if (!JS_IsObject(obj)) {
        JS_ThrowTypeErrorNotAnObject(ctx);
        return -1;
    }
    props = JS_ToObject(ctx, properties);
    if (JS_IsException(props))
        return -1;
    p = JS_VALUE_GET_OBJ(props);
    if (JS_GetOwnPropertyNamesInternal(ctx, &atoms, &len, p, JS_GPN_STRING_MASK | JS_GPN_SYMBOL_MASK) < 0)
        goto exception;
    descs = js_malloc(ctx, sizeof(*descs) * (len ? len : 1));
    if (!descs)
        goto exception;
    for (i = 0; i < len; i++) {
        JSPropertyDescriptor own;
        JSValue desc;
        int found, r;

        found = JS_GetOwnProperty(ctx, &own, props, atoms[i].atom);
        if (found < 0)
            goto exception;
        if (!found)
            continue;
        js_free_desc(ctx, &own);
        if (!(own.flags & JS_PROP_ENUMERABLE))
            continue;
        desc = JS_GetProperty(ctx, props, atoms[i].atom);
        if (JS_IsException(desc))
            goto exception;
        r = js_obj_to_desc(ctx, &descs[n], desc);
        JS_FreeValue(ctx, desc);
        if (r < 0)
            goto exception;
        if (n != i) {
            JSAtom t = atoms[n].atom;
            atoms[n].atom = atoms[i].atom;
            atoms[i].atom = t;
        }
        n++;
    }
    for (i = 0; i < n; i++) {
        if (JS_DefineProperty(ctx, obj, atoms[i].atom, descs[i].value, descs[i].getter,
                descs[i].setter, descs[i].flags | JS_PROP_THROW)
            < 0)
            goto exception;
    }
    ret = 0;

exception:
    if (descs) {
        for (i = 0; i < n; i++)
            js_free_desc(ctx, &descs[i]);
        js_free(ctx, descs);
    }
    JS_FreePropertyEnum(ctx, atoms, len);
    JS_FreeValue(ctx, props);
    return ret;
}

JSValue js_object_constructor(JSContext* ctx, JSValueConst new_target,
    int argc, JSValueConst* argv)
{
    JSValue ret;
    if (!JS_IsUndefined(new_target) && JS_VALUE_GET_OBJ(new_target) != JS_VALUE_GET_OBJ(JS_GetActiveFunction(ctx))) {
        ret = js_create_from_ctor(ctx, new_target, JS_CLASS_OBJECT);
    } else {
        int tag = JS_VALUE_GET_NORM_TAG(argv[0]);
        switch (tag) {
        case JS_TAG_NULL:
        case JS_TAG_UNDEFINED:
            ret = JS_NewObject(ctx);
            break;
        default:
            ret = JS_ToObject(ctx, argv[0]);
            break;
        }
    }
    return ret;
}

static JSValue js_object_create(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSValueConst proto, props;
    JSValue obj;

    proto = argv[0];
    if (!JS_IsObject(proto) && !JS_IsNull(proto))
        return JS_ThrowTypeError(ctx, "not a prototype");
    obj = JS_NewObjectProto(ctx, proto);
    if (JS_IsException(obj))
        return JS_EXCEPTION;
    props = argv[1];
    if (!JS_IsUndefined(props)) {
        if (JS_ObjectDefineProperties(ctx, obj, props)) {
            JS_FreeValue(ctx, obj);
            return JS_EXCEPTION;
        }
    }
    return obj;
}

JSValue js_object_getPrototypeOf(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    JSValueConst val;

    val = argv[0];
    if (JS_VALUE_GET_TAG(val) != JS_TAG_OBJECT) {
        if (magic || JS_VALUE_GET_TAG(val) == JS_TAG_NULL || JS_VALUE_GET_TAG(val) == JS_TAG_UNDEFINED)
            return JS_ThrowTypeErrorNotAnObject(ctx);
    }
    return JS_GetPrototype(ctx, val);
}

static JSValue js_object_setPrototypeOf(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSValueConst obj;
    obj = argv[0];
    if (JS_SetPrototypeInternal(ctx, obj, argv[1], TRUE) < 0)
        return JS_EXCEPTION;
    return JS_DupValue(ctx, obj);
}

JSValue js_object_defineProperty(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    JSValueConst obj, prop, desc;
    int ret, flags;
    JSAtom atom;

    obj = argv[0];
    prop = argv[1];
    desc = argv[2];

    if (JS_VALUE_GET_TAG(obj) != JS_TAG_OBJECT)
        return JS_ThrowTypeErrorNotAnObject(ctx);
    atom = JS_ValueToAtom(ctx, prop);
    if (unlikely(atom == JS_ATOM_NULL))
        return JS_EXCEPTION;
    flags = 0;
    if (!magic)
        flags |= JS_PROP_THROW;
    ret = JS_DefinePropertyDesc(ctx, obj, atom, desc, flags);
    JS_FreeAtom(ctx, atom);
    if (ret < 0) {
        return JS_EXCEPTION;
    } else if (magic) {
        return JS_NewBool(ctx, ret);
    } else {
        return JS_DupValue(ctx, obj);
    }
}

static JSValue js_object_defineProperties(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSValueConst obj = argv[0];

    if (JS_ObjectDefineProperties(ctx, obj, argv[1]))
        return JS_EXCEPTION;
    else
        return JS_DupValue(ctx, obj);
}

static JSValue js_object___defineGetter__(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    JSValue obj;
    JSValueConst prop, value, get, set;
    int ret, flags;
    JSAtom atom;

    prop = argv[0];
    value = argv[1];

    obj = JS_ToObject(ctx, this_val);
    if (JS_IsException(obj))
        return JS_EXCEPTION;

    if (check_function(ctx, value)) {
        JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    atom = JS_ValueToAtom(ctx, prop);
    if (unlikely(atom == JS_ATOM_NULL)) {
        JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    flags = JS_PROP_THROW | JS_PROP_HAS_ENUMERABLE | JS_PROP_ENUMERABLE | JS_PROP_HAS_CONFIGURABLE | JS_PROP_CONFIGURABLE;
    if (magic) {
        get = JS_UNDEFINED;
        set = value;
        flags |= JS_PROP_HAS_SET;
    } else {
        get = value;
        set = JS_UNDEFINED;
        flags |= JS_PROP_HAS_GET;
    }
    ret = JS_DefineProperty(ctx, obj, atom, JS_UNDEFINED, get, set, flags);
    JS_FreeValue(ctx, obj);
    JS_FreeAtom(ctx, atom);
    if (ret < 0) {
        return JS_EXCEPTION;
    } else {
        return JS_UNDEFINED;
    }
}

JSValue js_object_getOwnPropertyDescriptor(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    JSValueConst prop;
    JSAtom atom;
    JSValue ret, obj;
    JSPropertyDescriptor desc;
    int res, flags;

    if (magic) {
        if (JS_VALUE_GET_TAG(argv[0]) != JS_TAG_OBJECT)
            return JS_ThrowTypeErrorNotAnObject(ctx);
        obj = JS_DupValue(ctx, argv[0]);
    } else {
        obj = JS_ToObject(ctx, argv[0]);
        if (JS_IsException(obj))
            return obj;
    }
    prop = argv[1];
    atom = JS_ValueToAtom(ctx, prop);
    if (unlikely(atom == JS_ATOM_NULL))
        goto exception;
    ret = JS_UNDEFINED;
    if (JS_VALUE_GET_TAG(obj) == JS_TAG_OBJECT) {
        res = JS_GetOwnPropertyInternal(ctx, &desc, JS_VALUE_GET_OBJ(obj), atom);
        if (res < 0)
            goto exception;
        if (res) {
            ret = JS_NewObject(ctx);
            if (JS_IsException(ret))
                goto exception1;
            flags = JS_PROP_C_W_E | JS_PROP_THROW;
            if (desc.flags & JS_PROP_GETSET) {
                if (JS_DefinePropertyValue(ctx, ret, JS_ATOM_get, JS_DupValue(ctx, desc.getter), flags) < 0
                    || JS_DefinePropertyValue(ctx, ret, JS_ATOM_set, JS_DupValue(ctx, desc.setter), flags) < 0)
                    goto exception1;
            } else {
                if (JS_DefinePropertyValue(ctx, ret, JS_ATOM_value, JS_DupValue(ctx, desc.value), flags) < 0
                    || JS_DefinePropertyValue(ctx, ret, JS_ATOM_writable,
                           JS_NewBool(ctx, desc.flags & JS_PROP_WRITABLE), flags)
                        < 0)
                    goto exception1;
            }
            if (JS_DefinePropertyValue(ctx, ret, JS_ATOM_enumerable,
                    JS_NewBool(ctx, desc.flags & JS_PROP_ENUMERABLE), flags)
                    < 0
                || JS_DefinePropertyValue(ctx, ret, JS_ATOM_configurable,
                       JS_NewBool(ctx, desc.flags & JS_PROP_CONFIGURABLE), flags)
                    < 0)
                goto exception1;
            js_free_desc(ctx, &desc);
        }
    }
    JS_FreeAtom(ctx, atom);
    JS_FreeValue(ctx, obj);
    return ret;

exception1:
    js_free_desc(ctx, &desc);
    JS_FreeValue(ctx, ret);
exception:
    JS_FreeAtom(ctx, atom);
    JS_FreeValue(ctx, obj);
    return JS_EXCEPTION;
}

static JSValue js_object_getOwnPropertyDescriptors(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSValue obj, r;
    JSObject* p;
    JSPropertyEnum* props;
    uint32_t len, i;

    r = JS_UNDEFINED;
    obj = JS_ToObject(ctx, argv[0]);
    if (JS_IsException(obj))
        return JS_EXCEPTION;

    p = JS_VALUE_GET_OBJ(obj);
    if (JS_GetOwnPropertyNamesInternal(ctx, &props, &len, p,
            JS_GPN_STRING_MASK | JS_GPN_SYMBOL_MASK))
        goto exception;
    r = JS_NewObject(ctx);
    if (JS_IsException(r))
        goto exception;
    for (i = 0; i < len; i++) {
        JSValue atomValue, desc;
        JSValueConst args[2];

        atomValue = JS_AtomToValue(ctx, props[i].atom);
        if (JS_IsException(atomValue))
            goto exception;
        args[0] = obj;
        args[1] = atomValue;
        desc = js_object_getOwnPropertyDescriptor(ctx, JS_UNDEFINED, 2, args, 0);
        JS_FreeValue(ctx, atomValue);
        if (JS_IsException(desc))
            goto exception;
        if (!JS_IsUndefined(desc)) {
            if (JS_DefinePropertyValue(ctx, r, props[i].atom, desc,
                    JS_PROP_C_W_E | JS_PROP_THROW)
                < 0)
                goto exception;
        }
    }
    JS_FreePropertyEnum(ctx, props, len);
    JS_FreeValue(ctx, obj);
    return r;

exception:
    JS_FreePropertyEnum(ctx, props, len);
    JS_FreeValue(ctx, obj);
    JS_FreeValue(ctx, r);
    return JS_EXCEPTION;
}

static no_inline JSValue JS_GetOwnPropertyNames2_slow(JSContext* ctx, JSValueConst obj1,
    int flags, int kind)
{
    JSValue obj, r, val, key, value;
    JSObject *p, *rp;
    JSPropertyEnum* atoms;
    uint32_t len, i, j;
    BOOL bulk, trust_snapshot;

    r = JS_UNDEFINED;
    val = JS_UNDEFINED;
    obj = JS_ToObject(ctx, obj1);
    if (JS_IsException(obj))
        return JS_EXCEPTION;
    p = JS_VALUE_GET_OBJ(obj);
    trust_snapshot = kind == JS_ITERATOR_KIND_KEY
        || !(flags & JS_GPN_ENUM_ONLY);
    if (JS_GetOwnPropertyNamesInternal(ctx, &atoms, &len, p,
            trust_snapshot ? flags
                           : (flags & ~JS_GPN_ENUM_ONLY)))
        goto exception;
    r = JS_NewArray(ctx);
    if (JS_IsException(r))
        goto exception;
    rp = JS_VALUE_GET_OBJ(r);
    bulk = rp->fast_array && rp->class_id == JS_CLASS_ARRAY
        && (uint64_t)len <= 0x7ffffffeU;
    if (bulk && len > 0 && expand_fast_array(ctx, rp, len))
        goto exception;
    for (j = i = 0; i < len; i++) {
        JSAtom atom = atoms[i].atom;
        if (trust_snapshot) {
            if ((flags & JS_GPN_ENUM_ONLY) && !atoms[i].is_enumerable)
                continue;
        } else {
            JSPropertyDescriptor desc;
            int res;

            res = JS_GetOwnPropertyInternal(ctx, &desc, p, atom);
            if (res < 0)
                goto exception;
            if (!res)
                continue;
            js_free_desc(ctx, &desc);
            if (!(desc.flags & JS_PROP_ENUMERABLE))
                continue;
        }
        switch (kind) {
        default:
        case JS_ITERATOR_KIND_KEY:
            val = JS_AtomToValue(ctx, atom);
            if (JS_IsException(val))
                goto exception;
            break;
        case JS_ITERATOR_KIND_VALUE: {
            val = JS_GetProperty(ctx, obj, atom);
            if (JS_IsException(val))
                goto exception;
            break;
        }
        case JS_ITERATOR_KIND_KEY_AND_VALUE:
            val = JS_NewArray(ctx);
            if (JS_IsException(val))
                goto exception;
            key = JS_AtomToValue(ctx, atom);
            if (JS_IsException(key))
                goto exception1;
            if (bulk) {
                JSObject* vp = JS_VALUE_GET_OBJ(val);
                if (expand_fast_array(ctx, vp, 2)) {
                    JS_FreeValue(ctx, key);
                    goto exception1;
                }
                vp->u.array.u.values[0] = key;
                vp->u.array.count = 1;
                value = JS_GetProperty(ctx, obj, atom);
                if (JS_IsException(value))
                    goto exception1;
                vp->u.array.u.values[1] = value;
                vp->u.array.count = 2;
                if (likely(JS_VALUE_GET_TAG(vp->prop[0].u.value) == JS_TAG_INT))
                    vp->prop[0].u.value = JS_NewInt32(ctx, 2);
            } else {
                if (JS_CreateDataPropertyUint32(ctx, val, 0, key, JS_PROP_THROW) < 0)
                    goto exception1;
                value = JS_GetProperty(ctx, obj, atom);
                if (JS_IsException(value))
                    goto exception1;
                if (JS_CreateDataPropertyUint32(ctx, val, 1, value, JS_PROP_THROW) < 0)
                    goto exception1;
            }
            break;
        }
        if (bulk) {
            rp->u.array.u.values[j] = val;
            rp->u.array.count = ++j;
        } else {
            if (JS_CreateDataPropertyUint32(ctx, r, j++, val, 0) < 0)
                goto exception;
        }
    }
    if (bulk
        && likely(JS_VALUE_GET_TAG(rp->prop[0].u.value) == JS_TAG_INT)
        && (uint32_t)JS_VALUE_GET_INT(rp->prop[0].u.value) < rp->u.array.count)
        rp->prop[0].u.value = JS_NewInt32(ctx, rp->u.array.count);
    goto done;

exception1:
    JS_FreeValue(ctx, val);
exception:
    JS_FreeValue(ctx, r);
    r = JS_EXCEPTION;
done:
    JS_FreePropertyEnum(ctx, atoms, len);
    JS_FreeValue(ctx, obj);
    return r;
}

JSValue JS_GetOwnPropertyNames2(JSContext* ctx, JSValueConst obj1,
    int flags, int kind)
{
    JSValue r, val;
    JSObject *p, *rp;
    uint32_t i, j;

    if (likely(JS_VALUE_GET_TAG(obj1) == JS_TAG_OBJECT)
        && flags == (JS_GPN_ENUM_ONLY | JS_GPN_STRING_MASK)) {
        p = JS_VALUE_GET_OBJ(obj1);
        if (likely(p->class_id == JS_CLASS_OBJECT && !p->is_exotic && !p->fast_array)) {
            JSRuntime* rt = ctx->rt;
            JSShape* sh = p->shape;
            JSShapeProperty* prs = get_shape_prop(sh);
            uint32_t n = (uint32_t)sh->prop_count, count = 0;
            BOOL fast_ok = TRUE;
            for (i = 0; i < n; i++) {
                JSAtom atom = prs[i].atom;
                JSAtomStruct* ap;
                if (atom == JS_ATOM_NULL)
                    continue;
                if (unlikely(__JS_AtomIsTaggedInt(atom))) {
                    fast_ok = FALSE;
                    break;
                }
                ap = rt->atom_array[atom];
                if (unlikely(ap->atom_type != JS_ATOM_TYPE_STRING))
                    continue;
                if (unlikely(ap->is_wide_char || (ap->len > 0 && js_str_data8(ap)[0] >= '0' && js_str_data8(ap)[0] <= '9'))) {
                    fast_ok = FALSE;
                    break;
                }
                if (!(prs[i].flags & JS_PROP_ENUMERABLE))
                    continue;
                if (kind != JS_ITERATOR_KIND_KEY && unlikely(prs[i].flags & JS_PROP_TMASK)) {
                    fast_ok = FALSE;
                    break;
                }
                count++;
            }
            if (likely(fast_ok && count <= 0x7ffffffeU)) {
                r = JS_NewArray(ctx);
                if (unlikely(JS_IsException(r)))
                    return JS_EXCEPTION;
                if (count == 0)
                    return r;
                rp = JS_VALUE_GET_OBJ(r);
                if (likely(rp->fast_array && rp->class_id == JS_CLASS_ARRAY)) {
                    if (unlikely(expand_fast_array(ctx, rp, count))) {
                        JS_FreeValue(ctx, r);
                        return JS_EXCEPTION;
                    }
                    j = 0;
                    for (i = 0; i < n; i++) {
                        JSAtom atom = prs[i].atom;
                        JSAtomStruct* ap;
                        if (atom == JS_ATOM_NULL || !(prs[i].flags & JS_PROP_ENUMERABLE))
                            continue;
                        ap = rt->atom_array[atom];
                        if (unlikely(ap->atom_type != JS_ATOM_TYPE_STRING))
                            continue;
                        if (kind == JS_ITERATOR_KIND_KEY) {
                            js_rc(ap)->ref_count++;
                            rp->u.array.u.values[j++] = JS_MKPTR(JS_TAG_STRING, ap);
                        } else if (kind == JS_ITERATOR_KIND_VALUE) {
                            rp->u.array.u.values[j++] = JS_DupValue(ctx, p->prop[i].u.value);
                        } else {
                            JSObject* vp;
                            val = JS_NewArray(ctx);
                            if (unlikely(JS_IsException(val))) {
                                rp->u.array.count = j;
                                JS_FreeValue(ctx, r);
                                return JS_EXCEPTION;
                            }
                            vp = JS_VALUE_GET_OBJ(val);
                            if (unlikely(!vp->fast_array || expand_fast_array(ctx, vp, 2))) {
                                JS_FreeValue(ctx, val);
                                rp->u.array.count = j;
                                JS_FreeValue(ctx, r);
                                return JS_EXCEPTION;
                            }
                            js_rc(ap)->ref_count++;
                            vp->u.array.u.values[0] = JS_MKPTR(JS_TAG_STRING, ap);
                            vp->u.array.u.values[1] = JS_DupValue(ctx, p->prop[i].u.value);
                            vp->u.array.count = 2;
                            if (likely(JS_VALUE_GET_TAG(vp->prop[0].u.value) == JS_TAG_INT))
                                vp->prop[0].u.value = JS_NewInt32(ctx, 2);
                            rp->u.array.u.values[j++] = val;
                        }
                    }
                    rp->u.array.count = j;
                    if (likely(JS_VALUE_GET_TAG(rp->prop[0].u.value) == JS_TAG_INT))
                        rp->prop[0].u.value = JS_NewInt32(ctx, (int32_t)j);
                    return r;
                }
                JS_FreeValue(ctx, r);
            }
        }
    }
    return JS_GetOwnPropertyNames2_slow(ctx, obj1, flags, kind);
}

static JSValue js_object_getOwnPropertyNames(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    return JS_GetOwnPropertyNames2(ctx, argv[0],
        JS_GPN_STRING_MASK, JS_ITERATOR_KIND_KEY);
}

static JSValue js_object_getOwnPropertySymbols(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    return JS_GetOwnPropertyNames2(ctx, argv[0],
        JS_GPN_SYMBOL_MASK, JS_ITERATOR_KIND_KEY);
}

JSValue js_object_keys(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int kind)
{
    return JS_GetOwnPropertyNames2(ctx, argv[0],
        JS_GPN_ENUM_ONLY | JS_GPN_STRING_MASK, kind);
}

JSValue js_object_isExtensible(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int reflect)
{
    JSValueConst obj;
    int ret;

    obj = argv[0];
    if (JS_VALUE_GET_TAG(obj) != JS_TAG_OBJECT) {
        if (reflect)
            return JS_ThrowTypeErrorNotAnObject(ctx);
        else
            return JS_FALSE;
    }
    ret = JS_IsExtensible(ctx, obj);
    if (ret < 0)
        return JS_EXCEPTION;
    else
        return JS_NewBool(ctx, ret);
}

JSValue js_object_preventExtensions(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int reflect)
{
    JSValueConst obj;
    int ret;

    obj = argv[0];
    if (JS_VALUE_GET_TAG(obj) != JS_TAG_OBJECT) {
        if (reflect)
            return JS_ThrowTypeErrorNotAnObject(ctx);
        else
            return JS_DupValue(ctx, obj);
    }
    ret = JS_PreventExtensions(ctx, obj);
    if (ret < 0)
        return JS_EXCEPTION;
    if (reflect) {
        return JS_NewBool(ctx, ret);
    } else {
        if (!ret)
            return JS_ThrowTypeError(ctx, "proxy preventExtensions handler returned false");
        return JS_DupValue(ctx, obj);
    }
}

static JSValue js_object_hasOwnProperty(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSValue obj;
    JSAtom atom;
    JSObject* p;
    BOOL ret;

    atom = JS_ValueToAtom(ctx, argv[0]);
    if (unlikely(atom == JS_ATOM_NULL))
        return JS_EXCEPTION;
    obj = JS_ToObject(ctx, this_val);
    if (JS_IsException(obj)) {
        JS_FreeAtom(ctx, atom);
        return obj;
    }
    p = JS_VALUE_GET_OBJ(obj);
    ret = JS_GetOwnPropertyInternal(ctx, NULL, p, atom);
    JS_FreeAtom(ctx, atom);
    JS_FreeValue(ctx, obj);
    if (ret < 0)
        return JS_EXCEPTION;
    else
        return JS_NewBool(ctx, ret);
}

static JSValue js_object_hasOwn(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSValue obj;
    JSAtom atom;
    JSObject* p;
    BOOL ret;

    obj = JS_ToObject(ctx, argv[0]);
    if (JS_IsException(obj))
        return obj;
    atom = JS_ValueToAtom(ctx, argv[1]);
    if (unlikely(atom == JS_ATOM_NULL)) {
        JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    p = JS_VALUE_GET_OBJ(obj);
    ret = JS_GetOwnPropertyInternal(ctx, NULL, p, atom);
    JS_FreeAtom(ctx, atom);
    JS_FreeValue(ctx, obj);
    if (ret < 0)
        return JS_EXCEPTION;
    else
        return JS_NewBool(ctx, ret);
}

static JSValue js_object_valueOf(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    return JS_ToObject(ctx, this_val);
}

static JSValue js_object_toString(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSValue obj, tag;
    int is_array;
    JSAtom atom;
    JSObject* p;

    if (JS_IsNull(this_val)) {
        tag = js_new_string8(ctx, "Null");
    } else if (JS_IsUndefined(this_val)) {
        tag = js_new_string8(ctx, "Undefined");
    } else {
        obj = JS_ToObject(ctx, this_val);
        if (JS_IsException(obj))
            return obj;
        is_array = JS_IsArray(ctx, obj);
        if (is_array < 0) {
            JS_FreeValue(ctx, obj);
            return JS_EXCEPTION;
        }
        if (is_array) {
            atom = JS_ATOM_Array;
        } else if (JS_IsFunction(ctx, obj)) {
            atom = JS_ATOM_Function;
        } else {
            p = JS_VALUE_GET_OBJ(obj);
            switch (p->class_id) {
            case JS_CLASS_STRING:
            case JS_CLASS_ARGUMENTS:
            case JS_CLASS_MAPPED_ARGUMENTS:
            case JS_CLASS_ERROR:
            case JS_CLASS_BOOLEAN:
            case JS_CLASS_NUMBER:
            case JS_CLASS_DATE:
            case JS_CLASS_REGEXP:
                atom = ctx->rt->class_array[p->class_id].class_name;
                break;
            default:
                atom = JS_ATOM_Object;
                break;
            }
        }
        tag = JS_GetProperty(ctx, obj, JS_ATOM_Symbol_toStringTag);
        JS_FreeValue(ctx, obj);
        if (JS_IsException(tag))
            return JS_EXCEPTION;
        if (!JS_IsString(tag)) {
            JS_FreeValue(ctx, tag);
            tag = JS_AtomToString(ctx, atom);
        }
    }
    return JS_ConcatString3(ctx, "[object ", tag, "]");
}

static JSValue js_object_toLocaleString(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    return JS_Invoke(ctx, this_val, JS_ATOM_toString, 0, NULL);
}

static JSValue js_object_assign(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSValue obj, s;
    int i;

    s = JS_UNDEFINED;
    obj = JS_ToObject(ctx, argv[0]);
    if (JS_IsException(obj))
        goto exception;
    for (i = 1; i < argc; i++) {
        if (!JS_IsNull(argv[i]) && !JS_IsUndefined(argv[i])) {
            s = JS_ToObject(ctx, argv[i]);
            if (JS_IsException(s))
                goto exception;
            if (JS_CopyDataProperties(ctx, obj, s, JS_UNDEFINED, TRUE))
                goto exception;
            JS_FreeValue(ctx, s);
        }
    }
    return obj;
exception:
    JS_FreeValue(ctx, obj);
    JS_FreeValue(ctx, s);
    return JS_EXCEPTION;
}

JSValue js_object_seal(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int freeze_flag)
{
    JSValueConst obj = argv[0];
    JSObject* p;
    JSPropertyEnum* props;
    uint32_t len, i;
    int flags, desc_flags, res;

    if (!JS_IsObject(obj))
        return JS_DupValue(ctx, obj);

    res = JS_PreventExtensions(ctx, obj);
    if (res < 0)
        return JS_EXCEPTION;
    if (!res) {
        return JS_ThrowTypeError(ctx, "proxy preventExtensions handler returned false");
    }

    p = JS_VALUE_GET_OBJ(obj);
    flags = JS_GPN_STRING_MASK | JS_GPN_SYMBOL_MASK;
    if (JS_GetOwnPropertyNamesInternal(ctx, &props, &len, p, flags))
        return JS_EXCEPTION;

    for (i = 0; i < len; i++) {
        JSPropertyDescriptor desc;
        JSAtom prop = props[i].atom;

        desc_flags = JS_PROP_THROW | JS_PROP_HAS_CONFIGURABLE;
        if (freeze_flag) {
            res = JS_GetOwnPropertyInternal(ctx, &desc, p, prop);
            if (res < 0)
                goto exception;
            if (res) {
                if (desc.flags & JS_PROP_WRITABLE)
                    desc_flags |= JS_PROP_HAS_WRITABLE;
                js_free_desc(ctx, &desc);
            }
        }
        if (JS_DefineProperty(ctx, obj, prop, JS_UNDEFINED,
                JS_UNDEFINED, JS_UNDEFINED, desc_flags)
            < 0)
            goto exception;
    }
    JS_FreePropertyEnum(ctx, props, len);
    return JS_DupValue(ctx, obj);

exception:
    JS_FreePropertyEnum(ctx, props, len);
    return JS_EXCEPTION;
}

static JSValue js_object_isSealed(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int is_frozen)
{
    JSValueConst obj = argv[0];
    JSObject* p;
    JSPropertyEnum* props;
    uint32_t len, i;
    int flags, res;

    if (!JS_IsObject(obj))
        return JS_TRUE;

    // TestIntegrityLevel: an extensible object is neither sealed nor frozen, and its keys are not examined
    res = JS_IsExtensible(ctx, obj);
    if (res < 0)
        return JS_EXCEPTION;
    if (res)
        return JS_FALSE;

    p = JS_VALUE_GET_OBJ(obj);
    flags = JS_GPN_STRING_MASK | JS_GPN_SYMBOL_MASK;
    if (JS_GetOwnPropertyNamesInternal(ctx, &props, &len, p, flags))
        return JS_EXCEPTION;

    for (i = 0; i < len; i++) {
        JSPropertyDescriptor desc;
        JSAtom prop = props[i].atom;

        res = JS_GetOwnPropertyInternal(ctx, &desc, p, prop);
        if (res < 0)
            goto exception;
        if (res) {
            js_free_desc(ctx, &desc);
            if ((desc.flags & JS_PROP_CONFIGURABLE)
                || (is_frozen && (desc.flags & JS_PROP_WRITABLE))) {
                res = FALSE;
                goto done;
            }
        }
    }
    res = TRUE;
done:
    JS_FreePropertyEnum(ctx, props, len);
    return JS_NewBool(ctx, res);

exception:
    JS_FreePropertyEnum(ctx, props, len);
    return JS_EXCEPTION;
}

static JSValue js_object_fromEntries(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSValue obj, iter, next_method = JS_UNDEFINED;
    JSValueConst iterable;
    BOOL done;

    iterable = argv[0];

    obj = JS_NewObject(ctx);
    if (JS_IsException(obj))
        return obj;

    iter = JS_GetIterator(ctx, iterable, FALSE);
    if (JS_IsException(iter))
        goto fail;
    next_method = JS_GetProperty(ctx, iter, JS_ATOM_next);
    if (JS_IsException(next_method))
        goto fail;

    for (;;) {
        JSValue key, value, item;
        item = JS_IteratorNext(ctx, iter, next_method, 0, NULL, &done);
        if (JS_IsException(item))
            goto fail;
        if (done)
            break;

        key = JS_UNDEFINED;
        value = JS_UNDEFINED;
        if (!JS_IsObject(item)) {
            JS_ThrowTypeErrorNotAnObject(ctx);
            goto fail1;
        }
        key = JS_GetPropertyUint32(ctx, item, 0);
        if (JS_IsException(key))
            goto fail1;
        value = JS_GetPropertyUint32(ctx, item, 1);
        if (JS_IsException(value)) {
            JS_FreeValue(ctx, key);
            goto fail1;
        }
        if (JS_DefinePropertyValueValue(ctx, obj, key, value,
                JS_PROP_C_W_E | JS_PROP_THROW)
            < 0) {
        fail1:
            JS_FreeValue(ctx, item);
            goto fail;
        }
        JS_FreeValue(ctx, item);
    }
    JS_FreeValue(ctx, next_method);
    JS_FreeValue(ctx, iter);
    return obj;
fail:
    if (JS_IsObject(iter)) {
        JS_IteratorClose(ctx, iter, TRUE);
    }
    JS_FreeValue(ctx, next_method);
    JS_FreeValue(ctx, iter);
    JS_FreeValue(ctx, obj);
    return JS_EXCEPTION;
}

static JSValue js_object_is(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    return JS_NewBool(ctx, js_same_value(ctx, argv[0], argv[1]));
}

JSValue JS_SpeciesConstructor(JSContext* ctx, JSValueConst obj,
    JSValueConst defaultConstructor)
{
    JSValue ctor, species;

    if (!JS_IsObject(obj))
        return JS_ThrowTypeErrorNotAnObject(ctx);
    ctor = JS_GetProperty(ctx, obj, JS_ATOM_constructor);
    if (JS_IsException(ctor))
        return ctor;
    if (JS_IsUndefined(ctor))
        return JS_DupValue(ctx, defaultConstructor);
    if (!JS_IsObject(ctor)) {
        JS_FreeValue(ctx, ctor);
        return JS_ThrowTypeErrorNotAnObject(ctx);
    }
    species = JS_GetProperty(ctx, ctor, JS_ATOM_Symbol_species);
    JS_FreeValue(ctx, ctor);
    if (JS_IsException(species))
        return species;
    if (JS_IsUndefined(species) || JS_IsNull(species))
        return JS_DupValue(ctx, defaultConstructor);
    if (!JS_IsConstructor(ctx, species)) {
        JS_ThrowTypeErrorNotAConstructor(ctx, species);
        JS_FreeValue(ctx, species);
        return JS_EXCEPTION;
    }
    return species;
}

static JSValue js_object_get___proto__(JSContext* ctx, JSValueConst this_val)
{
    JSValue val, ret;

    val = JS_ToObject(ctx, this_val);
    if (JS_IsException(val))
        return val;
    ret = JS_GetPrototype(ctx, val);
    JS_FreeValue(ctx, val);
    return ret;
}

static JSValue js_object_set___proto__(JSContext* ctx, JSValueConst this_val,
    JSValueConst proto)
{
    if (JS_IsUndefined(this_val) || JS_IsNull(this_val))
        return JS_ThrowTypeErrorNotAnObject(ctx);
    if (!JS_IsObject(proto) && !JS_IsNull(proto))
        return JS_UNDEFINED;
    if (JS_SetPrototypeInternal(ctx, this_val, proto, TRUE) < 0)
        return JS_EXCEPTION;
    else
        return JS_UNDEFINED;
}

static JSValue js_object_isPrototypeOf(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSValue obj, v1;
    JSValueConst v;
    int res;

    v = argv[0];
    if (!JS_IsObject(v))
        return JS_FALSE;
    obj = JS_ToObject(ctx, this_val);
    if (JS_IsException(obj))
        return JS_EXCEPTION;
    v1 = JS_DupValue(ctx, v);
    for (;;) {
        v1 = JS_GetPrototypeFree(ctx, v1);
        if (JS_IsException(v1))
            goto exception;
        if (JS_IsNull(v1)) {
            res = FALSE;
            break;
        }
        if (JS_VALUE_GET_OBJ(obj) == JS_VALUE_GET_OBJ(v1)) {
            res = TRUE;
            break;
        }
        if (js_poll_interrupts(ctx))
            goto exception;
    }
    JS_FreeValue(ctx, v1);
    JS_FreeValue(ctx, obj);
    return JS_NewBool(ctx, res);

exception:
    JS_FreeValue(ctx, v1);
    JS_FreeValue(ctx, obj);
    return JS_EXCEPTION;
}

static JSValue js_object_propertyIsEnumerable(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSValue obj = JS_UNDEFINED, res = JS_EXCEPTION;
    JSAtom prop;
    JSPropertyDescriptor desc;
    int has_prop;

    prop = JS_ValueToAtom(ctx, argv[0]);
    if (unlikely(prop == JS_ATOM_NULL))
        goto exception;
    obj = JS_ToObject(ctx, this_val);
    if (JS_IsException(obj))
        goto exception;

    has_prop = JS_GetOwnPropertyInternal(ctx, &desc, JS_VALUE_GET_OBJ(obj), prop);
    if (has_prop < 0)
        goto exception;
    if (has_prop) {
        res = JS_NewBool(ctx, desc.flags & JS_PROP_ENUMERABLE);
        js_free_desc(ctx, &desc);
    } else {
        res = JS_FALSE;
    }

exception:
    JS_FreeAtom(ctx, prop);
    JS_FreeValue(ctx, obj);
    return res;
}

static JSValue js_object___lookupGetter__(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int setter)
{
    JSValue obj, res = JS_EXCEPTION;
    JSAtom prop = JS_ATOM_NULL;
    JSPropertyDescriptor desc;
    int has_prop;

    obj = JS_ToObject(ctx, this_val);
    if (JS_IsException(obj))
        goto exception;
    prop = JS_ValueToAtom(ctx, argv[0]);
    if (unlikely(prop == JS_ATOM_NULL))
        goto exception;

    for (;;) {
        has_prop = JS_GetOwnPropertyInternal(ctx, &desc, JS_VALUE_GET_OBJ(obj), prop);
        if (has_prop < 0)
            goto exception;
        if (has_prop) {
            if (desc.flags & JS_PROP_GETSET)
                res = JS_DupValue(ctx, setter ? desc.setter : desc.getter);
            else
                res = JS_UNDEFINED;
            js_free_desc(ctx, &desc);
            break;
        }
        obj = JS_GetPrototypeFree(ctx, obj);
        if (JS_IsException(obj))
            goto exception;
        if (JS_IsNull(obj)) {
            res = JS_UNDEFINED;
            break;
        }
        if (js_poll_interrupts(ctx))
            goto exception;
    }

exception:
    JS_FreeAtom(ctx, prop);
    JS_FreeValue(ctx, obj);
    return res;
}

enum {
    OTYPE_UNDEFINED,
    OTYPE_NULL,
    OTYPE_BOOLEAN,
    OTYPE_NUMBER,
    OTYPE_STRING,
    OTYPE_SYMBOL,
    OTYPE_BIGINT,
    OTYPE_FUNCTION,
    OTYPE_ARRAY,
    OTYPE_DATE,
    OTYPE_REGEXP,
    OTYPE_ERROR,
    OTYPE_SET,
    OTYPE_MAP,
    OTYPE_ARGUMENTS,
    OTYPE_OBJECT,
};

static const char* const js_otype_names[] = {
    "Undefined",
    "Null",
    "Boolean",
    "Number",
    "String",
    "Symbol",
    "BigInt",
    "Function",
    "Array",
    "Date",
    "RegExp",
    "Error",
    "Set",
    "Map",
    "Arguments",
    "Object",
};

static int js_value_type_code(JSContext* ctx, JSValueConst v)
{
    int tag = JS_VALUE_GET_NORM_TAG(v);
    switch (tag) {
    case JS_TAG_UNDEFINED:
        return OTYPE_UNDEFINED;
    case JS_TAG_NULL:
        return OTYPE_NULL;
    case JS_TAG_BOOL:
        return OTYPE_BOOLEAN;
    case JS_TAG_INT:
    case JS_TAG_FLOAT64:
        return OTYPE_NUMBER;
    case JS_TAG_STRING:
        return OTYPE_STRING;
    case JS_TAG_SYMBOL:
        return OTYPE_SYMBOL;
    case JS_TAG_BIG_INT:
    case JS_TAG_SHORT_BIG_INT:
        return OTYPE_BIGINT;
    case JS_TAG_OBJECT: {
        JSObject* p = JS_VALUE_GET_OBJ(v);
        if (JS_IsFunction(ctx, v))
            return OTYPE_FUNCTION;
        switch (p->class_id) {
        case JS_CLASS_ARRAY:
            return OTYPE_ARRAY;
        case JS_CLASS_DATE:
            return OTYPE_DATE;
        case JS_CLASS_REGEXP:
            return OTYPE_REGEXP;
        case JS_CLASS_ERROR:
            return OTYPE_ERROR;
        case JS_CLASS_SET:
            return OTYPE_SET;
        case JS_CLASS_MAP:
            return OTYPE_MAP;
        case JS_CLASS_ARGUMENTS:
        case JS_CLASS_MAPPED_ARGUMENTS:
            return OTYPE_ARGUMENTS;
        case JS_CLASS_NUMBER:
            return OTYPE_NUMBER;
        case JS_CLASS_BOOLEAN:
            return OTYPE_BOOLEAN;
        case JS_CLASS_STRING:
            return OTYPE_STRING;
        default:
            return OTYPE_OBJECT;
        }
    }
    default:
        return OTYPE_OBJECT;
    }
}

static JSValue js_object_ext_istype(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    JSValueConst v = argc > 0 ? argv[0] : JS_UNDEFINED;
    return JS_NewBool(ctx, js_value_type_code(ctx, v) == magic);
}

static JSValue js_object_ext_isArray(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    int r = JS_IsArray(ctx, argc > 0 ? argv[0] : JS_UNDEFINED);
    if (r < 0)
        return JS_EXCEPTION;
    return JS_NewBool(ctx, r);
}

static JSValue js_object_ext_isNil(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    JSValueConst v = argc > 0 ? argv[0] : JS_UNDEFINED;
    BOOL nil = JS_IsNull(v) || JS_IsUndefined(v);
    return JS_NewBool(ctx, magic ? !nil : nil);
}

static JSValue js_object_ext_type(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    int t = js_value_type_code(ctx, argc > 0 ? argv[0] : JS_UNDEFINED);
    return js_new_string8(ctx, js_otype_names[t]);
}

static JSValue js_object_ext_defaultTo(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSValueConst d = argc > 0 ? argv[0] : JS_UNDEFINED;
    JSValueConst v = argc > 1 ? argv[1] : JS_UNDEFINED;
    BOOL use_d = JS_IsNull(v) || JS_IsUndefined(v);
    if (!use_d && JS_IsNumber(v)) {
        double dv;
        JS_ToFloat64(ctx, &dv, v);
        if (isnan(dv))
            use_d = TRUE;
    }
    return JS_DupValue(ctx, use_d ? d : v);
}

static JSValue js_object_ext_size(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    JSValue obj;
    JSPropertyEnum* props;
    uint32_t len;
    obj = JS_ToObject(ctx, argc > 0 ? argv[0] : JS_UNDEFINED);
    if (JS_IsException(obj))
        return obj;
    if (JS_GetOwnPropertyNamesInternal(ctx, &props, &len, JS_VALUE_GET_OBJ(obj),
            JS_GPN_ENUM_ONLY | JS_GPN_STRING_MASK)) {
        JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    JS_FreePropertyEnum(ctx, props, len);
    JS_FreeValue(ctx, obj);
    return magic ? JS_NewBool(ctx, len == 0) : JS_NewInt64(ctx, len);
}

static JSValue js_object_ext_invert(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSValue obj, res = JS_UNDEFINED;
    JSPropertyEnum* props = NULL;
    uint32_t len, i;
    obj = JS_ToObject(ctx, argc > 0 ? argv[0] : JS_UNDEFINED);
    if (JS_IsException(obj))
        return obj;
    res = JS_NewObject(ctx);
    if (JS_IsException(res))
        goto fail;
    if (JS_GetOwnPropertyNamesInternal(ctx, &props, &len, JS_VALUE_GET_OBJ(obj),
            JS_GPN_ENUM_ONLY | JS_GPN_STRING_MASK))
        goto fail;
    for (i = 0; i < len; i++) {
        JSValue v = JS_GetProperty(ctx, obj, props[i].atom);
        JSAtom vkey;
        if (JS_IsException(v))
            goto fail;
        vkey = JS_ValueToAtom(ctx, v);
        JS_FreeValue(ctx, v);
        if (vkey == JS_ATOM_NULL)
            goto fail;
        if (JS_DefinePropertyValue(ctx, res, vkey,
                JS_AtomToString(ctx, props[i].atom),
                JS_PROP_C_W_E)
            < 0) {
            JS_FreeAtom(ctx, vkey);
            goto fail;
        }
        JS_FreeAtom(ctx, vkey);
    }
    JS_FreePropertyEnum(ctx, props, len);
    JS_FreeValue(ctx, obj);
    return res;
fail:
    if (props)
        JS_FreePropertyEnum(ctx, props, len);
    JS_FreeValue(ctx, res);
    JS_FreeValue(ctx, obj);
    return JS_EXCEPTION;
}

static JSValue js_object_ext_objOf(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSValue res;
    JSAtom a;
    res = JS_NewObject(ctx);
    if (JS_IsException(res))
        return res;
    a = JS_ValueToAtom(ctx, argc > 0 ? argv[0] : JS_UNDEFINED);
    if (a == JS_ATOM_NULL) {
        JS_FreeValue(ctx, res);
        return JS_EXCEPTION;
    }
    if (JS_DefinePropertyValue(ctx, res, a,
            JS_DupValue(ctx, argc > 1 ? argv[1] : JS_UNDEFINED),
            JS_PROP_C_W_E)
        < 0) {
        JS_FreeAtom(ctx, a);
        JS_FreeValue(ctx, res);
        return JS_EXCEPTION;
    }
    JS_FreeAtom(ctx, a);
    return res;
}

static JSValue js_object_ext_pick(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSValueConst keys = argc > 0 ? argv[0] : JS_UNDEFINED;
    JSValue src, res = JS_UNDEFINED;
    int64_t klen, i;
    src = JS_ToObject(ctx, argc > 1 ? argv[1] : JS_UNDEFINED);
    if (JS_IsException(src))
        return src;
    res = JS_NewObject(ctx);
    if (JS_IsException(res))
        goto fail;
    if (js_get_length64(ctx, &klen, keys))
        goto fail;
    for (i = 0; i < klen; i++) {
        JSValue k = JS_GetPropertyInt64(ctx, keys, i);
        JSAtom a;
        int has;
        if (JS_IsException(k))
            goto fail;
        a = JS_ValueToAtom(ctx, k);
        JS_FreeValue(ctx, k);
        if (a == JS_ATOM_NULL)
            goto fail;
        has = JS_HasProperty(ctx, src, a);
        if (has < 0) {
            JS_FreeAtom(ctx, a);
            goto fail;
        }
        if (has) {
            JSValue v = JS_GetProperty(ctx, src, a);
            if (JS_IsException(v)) {
                JS_FreeAtom(ctx, a);
                goto fail;
            }
            if (JS_DefinePropertyValue(ctx, res, a, v, JS_PROP_C_W_E) < 0) {
                JS_FreeAtom(ctx, a);
                goto fail;
            }
        }
        JS_FreeAtom(ctx, a);
    }
    JS_FreeValue(ctx, src);
    return res;
fail:
    JS_FreeValue(ctx, res);
    JS_FreeValue(ctx, src);
    return JS_EXCEPTION;
}

static int js_atom_order_cmp(const void* a, const void* b)
{
    JSAtom x = *(const JSAtom*)a, y = *(const JSAtom*)b;
    return (x > y) - (x < y);
}

static BOOL js_atom_sorted_has(const JSAtom* tab, int n, JSAtom a)
{
    int lo = 0, hi = n;
    while (lo < hi) {
        int mid = lo + (hi - lo) / 2;
        if (tab[mid] < a)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo < n && tab[lo] == a;
}

static JSValue js_object_ext_omit(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSValueConst keys = argc > 0 ? argv[0] : JS_UNDEFINED;
    JSValue src, res = JS_UNDEFINED;
    JSPropertyEnum* props = NULL;
    JSAtom* skip = NULL;
    uint32_t len = 0, i;
    int64_t klen = 0, j;
    src = JS_ToObject(ctx, argc > 1 ? argv[1] : JS_UNDEFINED);
    if (JS_IsException(src))
        return src;
    res = JS_NewObject(ctx);
    if (JS_IsException(res))
        goto fail;
    if (js_get_length64(ctx, &klen, keys))
        goto fail;
    if (klen > 0) {
        skip = js_malloc(ctx, sizeof(JSAtom) * klen);
        if (!skip)
            goto fail;
        for (j = 0; j < klen; j++)
            skip[j] = JS_ATOM_NULL;
        for (j = 0; j < klen; j++) {
            JSValue k = JS_GetPropertyInt64(ctx, keys, j);
            if (JS_IsException(k))
                goto fail;
            skip[j] = JS_ValueToAtom(ctx, k);
            JS_FreeValue(ctx, k);
            if (skip[j] == JS_ATOM_NULL)
                goto fail;
        }
        if (klen > INT_MAX) {
            JS_ThrowRangeError(ctx, "too many keys");
            goto fail;
        }
        qsort(skip, (size_t)klen, sizeof(JSAtom), js_atom_order_cmp);
    }
    if (JS_GetOwnPropertyNamesInternal(ctx, &props, &len, JS_VALUE_GET_OBJ(src),
            JS_GPN_ENUM_ONLY | JS_GPN_STRING_MASK))
        goto fail;
    for (i = 0; i < len; i++) {
        JSAtom a = props[i].atom;
        JSValue v;
        if (js_atom_sorted_has(skip, (int)klen, a))
            continue;
        v = JS_GetProperty(ctx, src, a);
        if (JS_IsException(v))
            goto fail;
        if (JS_DefinePropertyValue(ctx, res, a, v, JS_PROP_C_W_E) < 0)
            goto fail;
    }
    JS_FreePropertyEnum(ctx, props, len);
    for (j = 0; j < klen; j++)
        JS_FreeAtom(ctx, skip[j]);
    js_free(ctx, skip);
    JS_FreeValue(ctx, src);
    return res;
fail:
    if (props)
        JS_FreePropertyEnum(ctx, props, len);
    if (skip) {
        for (j = 0; j < klen; j++)
            JS_FreeAtom(ctx, skip[j]);
        js_free(ctx, skip);
    }
    JS_FreeValue(ctx, res);
    JS_FreeValue(ctx, src);
    return JS_EXCEPTION;
}

static JSValue js_object_ext_pickBy(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSValueConst pred = argc > 0 ? argv[0] : JS_UNDEFINED;
    JSValue src, res = JS_UNDEFINED;
    JSPropertyEnum* props = NULL;
    uint32_t len = 0, i;
    src = JS_ToObject(ctx, argc > 1 ? argv[1] : JS_UNDEFINED);
    if (JS_IsException(src))
        return src;
    res = JS_NewObject(ctx);
    if (JS_IsException(res))
        goto fail;
    if (JS_GetOwnPropertyNamesInternal(ctx, &props, &len, JS_VALUE_GET_OBJ(src),
            JS_GPN_ENUM_ONLY | JS_GPN_STRING_MASK))
        goto fail;
    for (i = 0; i < len; i++) {
        JSAtom a = props[i].atom;
        JSValue v, ret, cargs[2];
        int keep;
        v = JS_GetProperty(ctx, src, a);
        if (JS_IsException(v))
            goto fail;
        cargs[0] = v;
        cargs[1] = JS_AtomToString(ctx, a);
        ret = JS_Call(ctx, pred, JS_UNDEFINED, 2, (JSValueConst*)cargs);
        JS_FreeValue(ctx, cargs[1]);
        if (JS_IsException(ret)) {
            JS_FreeValue(ctx, v);
            goto fail;
        }
        keep = JS_ToBool(ctx, ret);
        JS_FreeValue(ctx, ret);
        if (keep) {
            if (JS_DefinePropertyValue(ctx, res, a, v, JS_PROP_C_W_E) < 0)
                goto fail;
        } else {
            JS_FreeValue(ctx, v);
        }
    }
    JS_FreePropertyEnum(ctx, props, len);
    JS_FreeValue(ctx, src);
    return res;
fail:
    if (props)
        JS_FreePropertyEnum(ctx, props, len);
    JS_FreeValue(ctx, res);
    JS_FreeValue(ctx, src);
    return JS_EXCEPTION;
}

static JSValue js_object_ext_toPairs(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    return JS_GetOwnPropertyNames2(ctx, argc > 0 ? argv[0] : JS_UNDEFINED,
        JS_GPN_ENUM_ONLY | JS_GPN_STRING_MASK,
        JS_ITERATOR_KIND_KEY_AND_VALUE);
}

static JSValue js_object_ext_fromPairs(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSValueConst pairs = argc > 0 ? argv[0] : JS_UNDEFINED;
    JSValue res;
    int64_t len, i;
    res = JS_NewObject(ctx);
    if (JS_IsException(res))
        return res;
    if (js_get_length64(ctx, &len, pairs))
        goto fail;
    for (i = 0; i < len; i++) {
        JSValue pair = JS_GetPropertyInt64(ctx, pairs, i);
        JSValue k, v;
        JSAtom a;
        if (JS_IsException(pair))
            goto fail;
        k = JS_GetPropertyUint32(ctx, pair, 0);
        v = JS_GetPropertyUint32(ctx, pair, 1);
        JS_FreeValue(ctx, pair);
        if (JS_IsException(k) || JS_IsException(v)) {
            JS_FreeValue(ctx, k);
            JS_FreeValue(ctx, v);
            goto fail;
        }
        a = JS_ValueToAtom(ctx, k);
        JS_FreeValue(ctx, k);
        if (a == JS_ATOM_NULL) {
            JS_FreeValue(ctx, v);
            goto fail;
        }
        if (JS_DefinePropertyValue(ctx, res, a, v, JS_PROP_C_W_E) < 0) {
            JS_FreeAtom(ctx, a);
            goto fail;
        }
        JS_FreeAtom(ctx, a);
    }
    return res;
fail:
    JS_FreeValue(ctx, res);
    return JS_EXCEPTION;
}

static JSValue js_object_ext_assoc(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSValue src, res = JS_UNDEFINED;
    JSAtom a;
    src = JS_ToObject(ctx, argc > 2 ? argv[2] : JS_UNDEFINED);
    if (JS_IsException(src))
        return src;
    res = JS_NewObject(ctx);
    if (JS_IsException(res))
        goto fail;
    if (JS_CopyDataProperties(ctx, res, src, JS_UNDEFINED, TRUE))
        goto fail;
    a = JS_ValueToAtom(ctx, argc > 0 ? argv[0] : JS_UNDEFINED);
    if (a == JS_ATOM_NULL)
        goto fail;
    if (JS_DefinePropertyValue(ctx, res, a,
            JS_DupValue(ctx, argc > 1 ? argv[1] : JS_UNDEFINED),
            JS_PROP_C_W_E)
        < 0) {
        JS_FreeAtom(ctx, a);
        goto fail;
    }
    JS_FreeAtom(ctx, a);
    JS_FreeValue(ctx, src);
    return res;
fail:
    JS_FreeValue(ctx, res);
    JS_FreeValue(ctx, src);
    return JS_EXCEPTION;
}

static JSValue js_object_ext_dissoc(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSValue src, res = JS_UNDEFINED;
    JSAtom a;
    src = JS_ToObject(ctx, argc > 1 ? argv[1] : JS_UNDEFINED);
    if (JS_IsException(src))
        return src;
    res = JS_NewObject(ctx);
    if (JS_IsException(res))
        goto fail;
    if (JS_CopyDataProperties(ctx, res, src, JS_UNDEFINED, TRUE))
        goto fail;
    a = JS_ValueToAtom(ctx, argc > 0 ? argv[0] : JS_UNDEFINED);
    if (a == JS_ATOM_NULL)
        goto fail;
    if (JS_DeleteProperty(ctx, res, a, 0) < 0) {
        JS_FreeAtom(ctx, a);
        goto fail;
    }
    JS_FreeAtom(ctx, a);
    JS_FreeValue(ctx, src);
    return res;
fail:
    JS_FreeValue(ctx, res);
    JS_FreeValue(ctx, src);
    return JS_EXCEPTION;
}

static JSValue js_object_ext_tap(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSValueConst fn = argc > 0 ? argv[0] : JS_UNDEFINED;
    JSValueConst x = argc > 1 ? argv[1] : JS_UNDEFINED;
    JSValue ret = JS_Call(ctx, fn, JS_UNDEFINED, 1, (JSValueConst*)&x);
    if (JS_IsException(ret))
        return JS_EXCEPTION;
    JS_FreeValue(ctx, ret);
    return JS_DupValue(ctx, x);
}

static JSValue js_shallow_clone_container(JSContext* ctx, JSValueConst v)
{
    if (JS_IsArray(ctx, v) > 0) {
        JSValue res;
        int64_t len, i;
        if (js_get_length64(ctx, &len, v))
            return JS_EXCEPTION;
        res = JS_NewArray(ctx);
        if (JS_IsException(res))
            return res;
        for (i = 0; i < len; i++) {
            JSValue el = JS_GetPropertyInt64(ctx, v, i);
            if (JS_IsException(el)) {
                JS_FreeValue(ctx, res);
                return JS_EXCEPTION;
            }
            if (JS_DefinePropertyValueInt64(ctx, res, i, el, JS_PROP_C_W_E) < 0) {
                JS_FreeValue(ctx, res);
                return JS_EXCEPTION;
            }
        }
        return res;
    } else {
        JSValue res = JS_NewObject(ctx);
        if (JS_IsException(res))
            return res;
        if (JS_CopyDataProperties(ctx, res, v, JS_UNDEFINED, TRUE)) {
            JS_FreeValue(ctx, res);
            return JS_EXCEPTION;
        }
        return res;
    }
}

static JSValue js_deep_clone(JSContext* ctx, JSValueConst v, int depth)
{
    int t;
    (void)depth;
    if (js_check_stack_overflow(ctx->rt, 0))
        return JS_ThrowStackOverflow(ctx);
    if (js_poll_interrupts(ctx))
        return JS_EXCEPTION;
    t = js_value_type_code(ctx, v);
    switch (t) {
    case OTYPE_ARRAY: {
        JSValue res;
        int64_t len, i;
        if (js_get_length64(ctx, &len, v))
            return JS_EXCEPTION;
        res = JS_NewArray(ctx);
        if (JS_IsException(res))
            return res;
        for (i = 0; i < len; i++) {
            JSValue el = JS_GetPropertyInt64(ctx, v, i);
            JSValue c;
            if (JS_IsException(el)) {
                JS_FreeValue(ctx, res);
                return JS_EXCEPTION;
            }
            c = js_deep_clone(ctx, el, depth + 1);
            JS_FreeValue(ctx, el);
            if (JS_IsException(c)) {
                JS_FreeValue(ctx, res);
                return JS_EXCEPTION;
            }
            if (JS_DefinePropertyValueInt64(ctx, res, i, c, JS_PROP_C_W_E) < 0) {
                JS_FreeValue(ctx, res);
                return JS_EXCEPTION;
            }
        }
        return res;
    }
    case OTYPE_OBJECT: {
        JSValue res;
        JSPropertyEnum* props = NULL;
        uint32_t len, i;
        res = JS_NewObject(ctx);
        if (JS_IsException(res))
            return res;
        if (JS_GetOwnPropertyNamesInternal(ctx, &props, &len, JS_VALUE_GET_OBJ(v),
                JS_GPN_ENUM_ONLY | JS_GPN_STRING_MASK)) {
            JS_FreeValue(ctx, res);
            return JS_EXCEPTION;
        }
        for (i = 0; i < len; i++) {
            JSValue el = JS_GetProperty(ctx, v, props[i].atom);
            JSValue c;
            if (JS_IsException(el))
                goto obj_fail;
            c = js_deep_clone(ctx, el, depth + 1);
            JS_FreeValue(ctx, el);
            if (JS_IsException(c))
                goto obj_fail;
            if (JS_DefinePropertyValue(ctx, res, props[i].atom, c, JS_PROP_C_W_E) < 0)
                goto obj_fail;
        }
        JS_FreePropertyEnum(ctx, props, len);
        return res;
    obj_fail:
        JS_FreePropertyEnum(ctx, props, len);
        JS_FreeValue(ctx, res);
        return JS_EXCEPTION;
    }
    case OTYPE_DATE: {
        JSValue g, ctor, ms, res;
        double d;
        if (JS_ToFloat64(ctx, &d, v))
            return JS_EXCEPTION;
        g = JS_GetGlobalObject(ctx);
        ctor = JS_GetPropertyStr(ctx, g, "Date");
        JS_FreeValue(ctx, g);
        if (JS_IsException(ctor))
            return JS_EXCEPTION;
        ms = JS_NewFloat64(ctx, d);
        res = JS_CallConstructor(ctx, ctor, 1, (JSValueConst*)&ms);
        JS_FreeValue(ctx, ms);
        JS_FreeValue(ctx, ctor);
        return res;
    }
    case OTYPE_REGEXP: {
        JSValue g, ctor, res;
        g = JS_GetGlobalObject(ctx);
        ctor = JS_GetPropertyStr(ctx, g, "RegExp");
        JS_FreeValue(ctx, g);
        if (JS_IsException(ctor))
            return JS_EXCEPTION;
        res = JS_CallConstructor(ctx, ctor, 1, (JSValueConst*)&v);
        JS_FreeValue(ctx, ctor);
        return res;
    }
    default:
        return JS_DupValue(ctx, v);
    }
}

int js_deep_equals(JSContext* ctx, JSValueConst a, JSValueConst b, int depth)
{
    int ta, tb;
    if (js_check_stack_overflow(ctx->rt, 0)) {
        JS_ThrowStackOverflow(ctx);
        return -1;
    }
    if (js_poll_interrupts(ctx))
        return -1;
    if (js_same_value(ctx, a, b))
        return 1;
    ta = js_value_type_code(ctx, a);
    tb = js_value_type_code(ctx, b);
    if (ta != tb)
        return 0;
    switch (ta) {
    case OTYPE_ARRAY: {
        int64_t la, lb, i;
        if (js_get_length64(ctx, &la, a) || js_get_length64(ctx, &lb, b))
            return -1;
        if (la != lb)
            return 0;
        for (i = 0; i < la; i++) {
            JSValue va = JS_GetPropertyInt64(ctx, a, i);
            JSValue vb;
            int r;
            if (JS_IsException(va))
                return -1;
            vb = JS_GetPropertyInt64(ctx, b, i);
            if (JS_IsException(vb)) {
                JS_FreeValue(ctx, va);
                return -1;
            }
            r = js_deep_equals(ctx, va, vb, depth + 1);
            JS_FreeValue(ctx, va);
            JS_FreeValue(ctx, vb);
            if (r <= 0)
                return r;
        }
        return 1;
    }
    case OTYPE_OBJECT:
    case OTYPE_ARGUMENTS: {
        JSPropertyEnum *pa = NULL, *pb = NULL;
        uint32_t na, nb, i;
        int ret = 1;
        if (JS_GetOwnPropertyNamesInternal(ctx, &pa, &na, JS_VALUE_GET_OBJ(a),
                JS_GPN_ENUM_ONLY | JS_GPN_STRING_MASK))
            return -1;
        if (JS_GetOwnPropertyNamesInternal(ctx, &pb, &nb, JS_VALUE_GET_OBJ(b),
                JS_GPN_ENUM_ONLY | JS_GPN_STRING_MASK)) {
            JS_FreePropertyEnum(ctx, pa, na);
            return -1;
        }
        if (na != nb) {
            ret = 0;
            goto obj_done;
        }
        for (i = 0; i < na; i++) {
            JSPropertyDescriptor desc;
            JSValue va, vb;
            int r, own;
            own = JS_GetOwnPropertyInternal(ctx, &desc, JS_VALUE_GET_OBJ(b), pa[i].atom);
            if (own < 0) {
                ret = -1;
                goto obj_done;
            }
            if (own == 0) {
                ret = 0;
                goto obj_done;
            }
            js_free_desc(ctx, &desc);
            va = JS_GetProperty(ctx, a, pa[i].atom);
            if (JS_IsException(va)) {
                ret = -1;
                goto obj_done;
            }
            vb = JS_GetProperty(ctx, b, pa[i].atom);
            if (JS_IsException(vb)) {
                JS_FreeValue(ctx, va);
                ret = -1;
                goto obj_done;
            }
            r = js_deep_equals(ctx, va, vb, depth + 1);
            JS_FreeValue(ctx, va);
            JS_FreeValue(ctx, vb);
            if (r <= 0) {
                ret = r;
                goto obj_done;
            }
        }
    obj_done:
        JS_FreePropertyEnum(ctx, pa, na);
        JS_FreePropertyEnum(ctx, pb, nb);
        return ret;
    }
    case OTYPE_DATE: {
        double da, db;
        if (JS_ToFloat64(ctx, &da, a) || JS_ToFloat64(ctx, &db, b))
            return -1;
        return (da == db) || (isnan(da) && isnan(db));
    }
    case OTYPE_REGEXP: {
        JSValue sa, sb, fa, fb;
        int r = 0;
        sa = JS_GetPropertyStr(ctx, a, "source");
        sb = JS_GetPropertyStr(ctx, b, "source");
        fa = JS_GetPropertyStr(ctx, a, "flags");
        fb = JS_GetPropertyStr(ctx, b, "flags");
        if (!JS_IsException(sa) && !JS_IsException(sb) && !JS_IsException(fa) && !JS_IsException(fb))
            r = js_same_value(ctx, sa, sb) && js_same_value(ctx, fa, fb);
        JS_FreeValue(ctx, sa);
        JS_FreeValue(ctx, sb);
        JS_FreeValue(ctx, fa);
        JS_FreeValue(ctx, fb);
        return r;
    }
    default:
        return 0;
    }
}

static JSValue js_object_ext_clone(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    return js_deep_clone(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, 0);
}

static JSValue js_object_ext_equals(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    int r = js_deep_equals(ctx, argc > 0 ? argv[0] : JS_UNDEFINED,
        argc > 1 ? argv[1] : JS_UNDEFINED, 0);
    if (r < 0)
        return JS_EXCEPTION;
    return JS_NewBool(ctx, r);
}

static JSValue js_object_ext_identical(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    return JS_NewBool(ctx, js_same_value(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, argc > 1 ? argv[1] : JS_UNDEFINED));
}

static JSValue js_object_path_get(JSContext* ctx, JSValueConst obj, JSValueConst path)
{
    JSValue cur = JS_DupValue(ctx, obj);
    if (JS_IsString(path)) {
        const char* s = JS_ToCString(ctx, path);
        const char* p;
        if (!s) {
            JS_FreeValue(ctx, cur);
            return JS_EXCEPTION;
        }
        p = s;
        while (*p) {
            const char* e = p;
            const char* dot;
            while (*e && *e != '.')
                e++;
            dot = (*e == '.') ? e : NULL;
            JSAtom atom;
            JSValue next;
            if (JS_IsNull(cur) || JS_IsUndefined(cur)) {
                JS_FreeValue(ctx, cur);
                JS_FreeCString(ctx, s);
                return JS_UNDEFINED;
            }
            atom = JS_NewAtomLen(ctx, p, e - p);
            if (atom == JS_ATOM_NULL) {
                JS_FreeValue(ctx, cur);
                JS_FreeCString(ctx, s);
                return JS_EXCEPTION;
            }
            next = JS_GetProperty(ctx, cur, atom);
            JS_FreeAtom(ctx, atom);
            JS_FreeValue(ctx, cur);
            if (JS_IsException(next)) {
                JS_FreeCString(ctx, s);
                return JS_EXCEPTION;
            }
            cur = next;
            p = dot ? dot + 1 : e;
        }
        JS_FreeCString(ctx, s);
        return cur;
    } else {
        int64_t len, i;
        if (js_get_length64(ctx, &len, path)) {
            JS_FreeValue(ctx, cur);
            return JS_EXCEPTION;
        }
        for (i = 0; i < len; i++) {
            JSValue k, next;
            if (JS_IsNull(cur) || JS_IsUndefined(cur)) {
                JS_FreeValue(ctx, cur);
                return JS_UNDEFINED;
            }
            k = JS_GetPropertyInt64(ctx, path, i);
            if (JS_IsException(k)) {
                JS_FreeValue(ctx, cur);
                return JS_EXCEPTION;
            }
            next = JS_GetPropertyValue(ctx, cur, k);
            JS_FreeValue(ctx, cur);
            if (JS_IsException(next))
                return JS_EXCEPTION;
            cur = next;
        }
        return cur;
    }
}

static JSValue js_object_ext_prop(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    JSValueConst def = magic ? argv[0] : JS_UNDEFINED;
    JSValueConst key = argv[magic ? 1 : 0];
    JSValueConst obj = argv[magic ? 2 : 1];
    JSAtom atom;
    JSValue v;
    atom = JS_ValueToAtom(ctx, key);
    if (atom == JS_ATOM_NULL)
        return JS_EXCEPTION;
    v = JS_GetProperty(ctx, obj, atom);
    JS_FreeAtom(ctx, atom);
    if (JS_IsException(v))
        return v;
    if (magic && JS_IsUndefined(v)) {
        JS_FreeValue(ctx, v);
        return JS_DupValue(ctx, def);
    }
    return v;
}

static JSValue js_object_ext_path(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    JSValueConst def = magic ? argv[0] : JS_UNDEFINED;
    JSValueConst path = argv[magic ? 1 : 0];
    JSValueConst obj = argv[magic ? 2 : 1];
    JSValue v = js_object_path_get(ctx, obj, path);
    if (JS_IsException(v))
        return v;
    if (magic && JS_IsUndefined(v)) {
        JS_FreeValue(ctx, v);
        return JS_DupValue(ctx, def);
    }
    return v;
}

static JSValue js_object_ext_props(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSValueConst keys = argc > 0 ? argv[0] : JS_UNDEFINED;
    JSValueConst obj = argc > 1 ? argv[1] : JS_UNDEFINED;
    JSValue res;
    int64_t len, i;
    if (js_get_length64(ctx, &len, keys))
        return JS_EXCEPTION;
    res = JS_NewArray(ctx);
    if (JS_IsException(res))
        return res;
    for (i = 0; i < len; i++) {
        JSValue k = JS_GetPropertyInt64(ctx, keys, i);
        JSAtom atom;
        JSValue v;
        if (JS_IsException(k))
            goto fail;
        atom = JS_ValueToAtom(ctx, k);
        JS_FreeValue(ctx, k);
        if (atom == JS_ATOM_NULL)
            goto fail;
        v = JS_GetProperty(ctx, obj, atom);
        JS_FreeAtom(ctx, atom);
        if (JS_IsException(v))
            goto fail;
        if (JS_DefinePropertyValueInt64(ctx, res, i, v, JS_PROP_C_W_E) < 0)
            goto fail;
    }
    return res;
fail:
    JS_FreeValue(ctx, res);
    return JS_EXCEPTION;
}

static JSValue js_object_ext_paths(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSValueConst list = argc > 0 ? argv[0] : JS_UNDEFINED;
    JSValueConst obj = argc > 1 ? argv[1] : JS_UNDEFINED;
    JSValue res;
    int64_t len, i;
    if (js_get_length64(ctx, &len, list))
        return JS_EXCEPTION;
    res = JS_NewArray(ctx);
    if (JS_IsException(res))
        return res;
    for (i = 0; i < len; i++) {
        JSValue p = JS_GetPropertyInt64(ctx, list, i);
        JSValue v;
        if (JS_IsException(p))
            goto fail;
        v = js_object_path_get(ctx, obj, p);
        JS_FreeValue(ctx, p);
        if (JS_IsException(v))
            goto fail;
        if (JS_DefinePropertyValueInt64(ctx, res, i, v, JS_PROP_C_W_E) < 0)
            goto fail;
    }
    return res;
fail:
    JS_FreeValue(ctx, res);
    return JS_EXCEPTION;
}

static void js_free_atoms(JSContext* ctx, JSAtom* atoms, int n);

static int js_path_to_atoms(JSContext* ctx, JSValueConst path,
    JSAtom** out, int* out_len)
{
    JSAtom* atoms = NULL;
    int n = 0, cap = 0;
    *out = NULL;
    *out_len = 0;
    if (JS_IsString(path)) {
        const char *s = JS_ToCString(ctx, path), *p;
        if (!s)
            return -1;
        p = s;
        while (*p) {
            const char* e = p;
            const char* dot;
            while (*e && *e != '.')
                e++;
            dot = (*e == '.') ? e : NULL;
            JSAtom a;
            if (n >= cap) {
                int ncap = cap ? cap * 2 : 4;
                JSAtom* na = js_realloc(ctx, atoms, sizeof(JSAtom) * ncap);
                if (!na) {
                    JS_FreeCString(ctx, s);
                    goto fail;
                }
                atoms = na;
                cap = ncap;
            }
            a = JS_NewAtomLen(ctx, p, e - p);
            if (a == JS_ATOM_NULL) {
                JS_FreeCString(ctx, s);
                goto fail;
            }
            atoms[n++] = a;
            if (!dot)
                break;
            p = dot + 1;
        }
        JS_FreeCString(ctx, s);
    } else {
        int64_t len, i;
        if (js_get_length64(ctx, &len, path))
            return -1;
        if (len > INT_MAX || (uint64_t)len > SIZE_MAX / sizeof(JSAtom)) {
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        if (len > 0) {
            atoms = js_malloc(ctx, sizeof(JSAtom) * (size_t)len);
            if (!atoms)
                return -1;
            cap = (int)len;
            for (i = 0; i < len; i++) {
                JSValue k = JS_GetPropertyInt64(ctx, path, i);
                JSAtom a;
                if (JS_IsException(k))
                    goto fail;
                a = JS_ValueToAtom(ctx, k);
                JS_FreeValue(ctx, k);
                if (a == JS_ATOM_NULL)
                    goto fail;
                atoms[n++] = a;
            }
        }
    }
    *out = atoms;
    *out_len = n;
    return 0;
fail:
    js_free_atoms(ctx, atoms, n);
    return -1;
}

static void js_free_atoms(JSContext* ctx, JSAtom* atoms, int n)
{
    int i;
    for (i = 0; i < n; i++)
        JS_FreeAtom(ctx, atoms[i]);
    js_free(ctx, atoms);
}

static JSValue js_object_ext_hasPath(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSAtom* atoms;
    int n, i, ok = 1;
    JSValue cur;
    if (js_path_to_atoms(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, &atoms, &n))
        return JS_EXCEPTION;
    cur = JS_DupValue(ctx, argc > 1 ? argv[1] : JS_UNDEFINED);
    for (i = 0; i < n; i++) {
        JSPropertyDescriptor desc;
        int own;
        JSValue next;
        if (!JS_IsObject(cur)) {
            ok = 0;
            break;
        }
        own = JS_GetOwnPropertyInternal(ctx, &desc, JS_VALUE_GET_OBJ(cur), atoms[i]);
        if (own < 0) {
            JS_FreeValue(ctx, cur);
            js_free_atoms(ctx, atoms, n);
            return JS_EXCEPTION;
        }
        if (own == 0) {
            ok = 0;
            break;
        }
        js_free_desc(ctx, &desc);
        next = JS_GetProperty(ctx, cur, atoms[i]);
        JS_FreeValue(ctx, cur);
        if (JS_IsException(next)) {
            js_free_atoms(ctx, atoms, n);
            return JS_EXCEPTION;
        }
        cur = next;
    }
    JS_FreeValue(ctx, cur);
    js_free_atoms(ctx, atoms, n);
    return JS_NewBool(ctx, ok);
}

static JSValue js_object_ext_has(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    JSValueConst obj = argc > 1 ? argv[1] : JS_UNDEFINED;
    JSAtom atom;
    int r;
    if (!JS_IsObject(obj))
        return JS_FALSE;
    atom = JS_ValueToAtom(ctx, argc > 0 ? argv[0] : JS_UNDEFINED);
    if (atom == JS_ATOM_NULL)
        return JS_EXCEPTION;
    if (magic) {
        r = JS_HasProperty(ctx, obj, atom);
    } else {
        JSPropertyDescriptor desc;
        r = JS_GetOwnPropertyInternal(ctx, &desc, JS_VALUE_GET_OBJ(obj), atom);
        if (r > 0)
            js_free_desc(ctx, &desc);
    }
    JS_FreeAtom(ctx, atom);
    if (r < 0)
        return JS_EXCEPTION;
    return JS_NewBool(ctx, r);
}

static JSValue js_object_ext_keysIn(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    JSValue obj, res, proto;
    JSAtom* seen = NULL;
    int seen_n = 0, seen_cap = 0;
    int64_t out_i = 0;
    obj = JS_ToObject(ctx, argc > 0 ? argv[0] : JS_UNDEFINED);
    if (JS_IsException(obj))
        return obj;
    res = JS_NewArray(ctx);
    if (JS_IsException(res)) {
        JS_FreeValue(ctx, obj);
        return res;
    }
    proto = JS_DupValue(ctx, obj);
    while (JS_IsObject(proto)) {
        JSPropertyEnum* props = NULL;
        uint32_t len, i;
        JSValue nextproto;
        int level_start = seen_n;
        if (js_poll_interrupts(ctx))
            goto fail;
        if (JS_GetOwnPropertyNamesInternal(ctx, &props, &len, JS_VALUE_GET_OBJ(proto),
                JS_GPN_ENUM_ONLY | JS_GPN_STRING_MASK))
            goto fail;
        for (i = 0; i < len; i++) {
            JSAtom a = props[i].atom;
            JSValue item;
            if (js_atom_sorted_has(seen, level_start, a))
                continue;
            if (seen_n >= seen_cap) {
                int ncap = seen_cap ? seen_cap * 2 : 8;
                JSAtom* ns = js_realloc(ctx, seen, sizeof(JSAtom) * ncap);
                if (!ns) {
                    JS_FreePropertyEnum(ctx, props, len);
                    goto fail;
                }
                seen = ns;
                seen_cap = ncap;
            }
            seen[seen_n++] = JS_DupAtom(ctx, a);
            if (magic) {
                item = JS_GetProperty(ctx, obj, a);
                if (JS_IsException(item)) {
                    JS_FreePropertyEnum(ctx, props, len);
                    goto fail;
                }
            } else {
                item = JS_AtomToString(ctx, a);
            }
            if (JS_DefinePropertyValueInt64(ctx, res, out_i++, item, JS_PROP_C_W_E) < 0) {
                JS_FreePropertyEnum(ctx, props, len);
                goto fail;
            }
        }
        JS_FreePropertyEnum(ctx, props, len);
        if (seen_n > level_start)
            qsort(seen, seen_n, sizeof(JSAtom), js_atom_order_cmp);
        nextproto = JS_GetPrototype(ctx, proto);
        JS_FreeValue(ctx, proto);
        if (JS_IsException(nextproto)) {
            proto = JS_NULL;
            goto fail;
        }
        proto = nextproto;
    }
    JS_FreeValue(ctx, proto);
    js_free_atoms(ctx, seen, seen_n);
    JS_FreeValue(ctx, obj);
    return res;
fail:
    JS_FreeValue(ctx, proto);
    js_free_atoms(ctx, seen, seen_n);
    JS_FreeValue(ctx, res);
    JS_FreeValue(ctx, obj);
    return JS_EXCEPTION;
}

static JSValue js_object_ext_propEq(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    JSAtom atom;
    JSValue va, vb;
    int r;
    if (magic) {
        atom = JS_ValueToAtom(ctx, argv[0]);
        if (atom == JS_ATOM_NULL)
            return JS_EXCEPTION;
        va = JS_GetProperty(ctx, argv[1], atom);
        if (JS_IsException(va)) {
            JS_FreeAtom(ctx, atom);
            return JS_EXCEPTION;
        }
        vb = JS_GetProperty(ctx, argv[2], atom);
        JS_FreeAtom(ctx, atom);
        if (JS_IsException(vb)) {
            JS_FreeValue(ctx, va);
            return JS_EXCEPTION;
        }
    } else {
        atom = JS_ValueToAtom(ctx, argv[1]);
        if (atom == JS_ATOM_NULL)
            return JS_EXCEPTION;
        va = JS_GetProperty(ctx, argv[2], atom);
        JS_FreeAtom(ctx, atom);
        if (JS_IsException(va))
            return JS_EXCEPTION;
        vb = JS_DupValue(ctx, argv[0]);
    }
    r = js_deep_equals(ctx, va, vb, 0);
    JS_FreeValue(ctx, va);
    JS_FreeValue(ctx, vb);
    if (r < 0)
        return JS_EXCEPTION;
    return JS_NewBool(ctx, r);
}

static JSValue js_object_ext_pathEq(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSValue v = js_object_path_get(ctx, argc > 2 ? argv[2] : JS_UNDEFINED,
        argc > 1 ? argv[1] : JS_UNDEFINED);
    int r;
    if (JS_IsException(v))
        return v;
    r = js_deep_equals(ctx, v, argc > 0 ? argv[0] : JS_UNDEFINED, 0);
    JS_FreeValue(ctx, v);
    if (r < 0)
        return JS_EXCEPTION;
    return JS_NewBool(ctx, r);
}

static JSValue js_object_ext_where(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    JSValueConst spec = argc > 0 ? argv[0] : JS_UNDEFINED;
    JSValueConst obj = argc > 1 ? argv[1] : JS_UNDEFINED;
    JSValue specobj;
    JSPropertyEnum* props = NULL;
    uint32_t len, i;
    int result = 1;
    specobj = JS_ToObject(ctx, spec);
    if (JS_IsException(specobj))
        return specobj;
    if (JS_GetOwnPropertyNamesInternal(ctx, &props, &len, JS_VALUE_GET_OBJ(specobj),
            JS_GPN_ENUM_ONLY | JS_GPN_STRING_MASK)) {
        JS_FreeValue(ctx, specobj);
        return JS_EXCEPTION;
    }
    for (i = 0; i < len && result; i++) {
        JSValue sv = JS_GetProperty(ctx, specobj, props[i].atom);
        JSValue ov;
        if (JS_IsException(sv)) {
            result = -1;
            break;
        }
        ov = JS_GetProperty(ctx, obj, props[i].atom);
        if (JS_IsException(ov)) {
            JS_FreeValue(ctx, sv);
            result = -1;
            break;
        }
        if (magic) {
            int r = js_deep_equals(ctx, ov, sv, 0);
            if (r < 0)
                result = -1;
            else if (r == 0)
                result = 0;
        } else {
            JSValue ret = JS_Call(ctx, sv, JS_UNDEFINED, 1, (JSValueConst*)&ov);
            if (JS_IsException(ret))
                result = -1;
            else {
                if (!JS_ToBool(ctx, ret))
                    result = 0;
                JS_FreeValue(ctx, ret);
            }
        }
        JS_FreeValue(ctx, sv);
        JS_FreeValue(ctx, ov);
    }
    JS_FreePropertyEnum(ctx, props, len);
    JS_FreeValue(ctx, specobj);
    if (result < 0)
        return JS_EXCEPTION;
    return JS_NewBool(ctx, result);
}

static JSValue js_object_ext_merge(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    JSValueConst a = argc > 0 ? argv[0] : JS_UNDEFINED;
    JSValueConst b = argc > 1 ? argv[1] : JS_UNDEFINED;
    JSValue res, oa = JS_UNDEFINED, ob = JS_UNDEFINED;
    res = JS_NewObject(ctx);
    if (JS_IsException(res))
        return res;
    oa = JS_ToObject(ctx, a);
    if (JS_IsException(oa))
        goto fail;
    ob = JS_ToObject(ctx, b);
    if (JS_IsException(ob))
        goto fail;
    if (JS_CopyDataProperties(ctx, res, oa, JS_UNDEFINED, TRUE))
        goto fail;
    if (magic == 0) {
        if (JS_CopyDataProperties(ctx, res, ob, JS_UNDEFINED, TRUE))
            goto fail;
    } else {
        JSPropertyEnum* props = NULL;
        uint32_t len, i;
        if (JS_GetOwnPropertyNamesInternal(ctx, &props, &len, JS_VALUE_GET_OBJ(ob),
                JS_GPN_ENUM_ONLY | JS_GPN_STRING_MASK))
            goto fail;
        for (i = 0; i < len; i++) {
            JSPropertyDescriptor desc;
            int has = JS_GetOwnPropertyInternal(ctx, &desc, JS_VALUE_GET_OBJ(res), props[i].atom);
            if (has < 0) {
                JS_FreePropertyEnum(ctx, props, len);
                goto fail;
            }
            if (has) {
                js_free_desc(ctx, &desc);
                continue;
            }
            {
                JSValue v = JS_GetProperty(ctx, ob, props[i].atom);
                if (JS_IsException(v)) {
                    JS_FreePropertyEnum(ctx, props, len);
                    goto fail;
                }
                if (JS_DefinePropertyValue(ctx, res, props[i].atom, v, JS_PROP_C_W_E) < 0) {
                    JS_FreePropertyEnum(ctx, props, len);
                    goto fail;
                }
            }
        }
        JS_FreePropertyEnum(ctx, props, len);
    }
    JS_FreeValue(ctx, oa);
    JS_FreeValue(ctx, ob);
    return res;
fail:
    JS_FreeValue(ctx, oa);
    JS_FreeValue(ctx, ob);
    JS_FreeValue(ctx, res);
    return JS_EXCEPTION;
}

static JSValue js_deep_merge(JSContext* ctx, JSValueConst l, JSValueConst r,
    int depth, int right_wins)
{
    JSValue res;
    JSPropertyEnum* props = NULL;
    uint32_t len, i;
    if (js_check_stack_overflow(ctx->rt, 0))
        return JS_ThrowStackOverflow(ctx);
    if (js_poll_interrupts(ctx))
        return JS_EXCEPTION;
    res = JS_NewObject(ctx);
    if (JS_IsException(res))
        return res;
    if (JS_CopyDataProperties(ctx, res, l, JS_UNDEFINED, TRUE))
        goto fail;
    if (JS_GetOwnPropertyNamesInternal(ctx, &props, &len, JS_VALUE_GET_OBJ(r),
            JS_GPN_ENUM_ONLY | JS_GPN_STRING_MASK))
        goto fail;
    for (i = 0; i < len; i++) {
        JSAtom a = props[i].atom;
        JSValue rv, lv;
        JSPropertyDescriptor desc;
        int has_l;
        rv = JS_GetProperty(ctx, r, a);
        if (JS_IsException(rv))
            goto fail2;
        has_l = JS_GetOwnPropertyInternal(ctx, &desc, JS_VALUE_GET_OBJ(res), a);
        if (has_l < 0) {
            JS_FreeValue(ctx, rv);
            goto fail2;
        }
        if (has_l == 0) {
            if (JS_DefinePropertyValue(ctx, res, a, rv, JS_PROP_C_W_E) < 0)
                goto fail2;
            continue;
        }
        js_free_desc(ctx, &desc);
        lv = JS_GetProperty(ctx, res, a);
        if (JS_IsException(lv)) {
            JS_FreeValue(ctx, rv);
            goto fail2;
        }
        if (js_value_type_code(ctx, lv) == OTYPE_OBJECT && js_value_type_code(ctx, rv) == OTYPE_OBJECT) {
            JSValue merged = js_deep_merge(ctx, lv, rv, depth + 1, right_wins);
            JS_FreeValue(ctx, lv);
            JS_FreeValue(ctx, rv);
            if (JS_IsException(merged))
                goto fail2;
            if (JS_DefinePropertyValue(ctx, res, a, merged, JS_PROP_C_W_E) < 0)
                goto fail2;
        } else if (right_wins) {
            JS_FreeValue(ctx, lv);
            if (JS_DefinePropertyValue(ctx, res, a, rv, JS_PROP_C_W_E) < 0)
                goto fail2;
        } else {
            JS_FreeValue(ctx, lv);
            JS_FreeValue(ctx, rv);
        }
    }
    JS_FreePropertyEnum(ctx, props, len);
    return res;
fail2:
    JS_FreePropertyEnum(ctx, props, len);
fail:
    JS_FreeValue(ctx, res);
    return JS_EXCEPTION;
}

static JSValue js_object_ext_mergeDeep(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    JSValue oa, ob, res;
    oa = JS_ToObject(ctx, argc > 0 ? argv[0] : JS_UNDEFINED);
    if (JS_IsException(oa))
        return oa;
    ob = JS_ToObject(ctx, argc > 1 ? argv[1] : JS_UNDEFINED);
    if (JS_IsException(ob)) {
        JS_FreeValue(ctx, oa);
        return ob;
    }
    res = js_deep_merge(ctx, oa, ob, 0, magic ? 0 : 1);
    JS_FreeValue(ctx, oa);
    JS_FreeValue(ctx, ob);
    return res;
}

static JSValue js_assoc_path(JSContext* ctx, JSAtom* atoms, int i, int n,
    JSValueConst val, JSValueConst cur)
{
    JSValue container, child, newchild;
    if (js_check_stack_overflow(ctx->rt, 0))
        return JS_ThrowStackOverflow(ctx);
    if (i == n)
        return JS_DupValue(ctx, val);
    if (JS_IsObject(cur))
        container = js_shallow_clone_container(ctx, cur);
    else
        container = JS_NewObject(ctx);
    if (JS_IsException(container))
        return container;
    if (JS_IsObject(cur)) {
        child = JS_GetProperty(ctx, cur, atoms[i]);
        if (JS_IsException(child)) {
            JS_FreeValue(ctx, container);
            return JS_EXCEPTION;
        }
    } else {
        child = JS_UNDEFINED;
    }
    newchild = js_assoc_path(ctx, atoms, i + 1, n, val, child);
    JS_FreeValue(ctx, child);
    if (JS_IsException(newchild)) {
        JS_FreeValue(ctx, container);
        return JS_EXCEPTION;
    }
    if (JS_DefinePropertyValue(ctx, container, atoms[i], newchild, JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, container);
        return JS_EXCEPTION;
    }
    return container;
}

static JSValue js_object_ext_assocPath(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSAtom* atoms;
    int n;
    JSValue res;
    if (js_path_to_atoms(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, &atoms, &n))
        return JS_EXCEPTION;
    res = js_assoc_path(ctx, atoms, 0, n, argc > 1 ? argv[1] : JS_UNDEFINED,
        argc > 2 ? argv[2] : JS_UNDEFINED);
    js_free_atoms(ctx, atoms, n);
    return res;
}

static JSValue js_dissoc_path(JSContext* ctx, JSAtom* atoms, int i, int n,
    JSValueConst cur)
{
    JSValue container, child, newchild;
    JSPropertyDescriptor desc;
    int own;
    if (js_check_stack_overflow(ctx->rt, 0))
        return JS_ThrowStackOverflow(ctx);
    if (!JS_IsObject(cur))
        return JS_DupValue(ctx, cur);
    if (i == n - 1) {
        container = js_shallow_clone_container(ctx, cur);
        if (JS_IsException(container))
            return container;
        if (JS_DeleteProperty(ctx, container, atoms[i], 0) < 0) {
            JS_FreeValue(ctx, container);
            return JS_EXCEPTION;
        }
        return container;
    }
    own = JS_GetOwnPropertyInternal(ctx, &desc, JS_VALUE_GET_OBJ(cur), atoms[i]);
    if (own < 0)
        return JS_EXCEPTION;
    if (own == 0)
        return JS_DupValue(ctx, cur);
    js_free_desc(ctx, &desc);
    child = JS_GetProperty(ctx, cur, atoms[i]);
    if (JS_IsException(child))
        return JS_EXCEPTION;
    newchild = js_dissoc_path(ctx, atoms, i + 1, n, child);
    JS_FreeValue(ctx, child);
    if (JS_IsException(newchild))
        return JS_EXCEPTION;
    container = js_shallow_clone_container(ctx, cur);
    if (JS_IsException(container)) {
        JS_FreeValue(ctx, newchild);
        return JS_EXCEPTION;
    }
    if (JS_DefinePropertyValue(ctx, container, atoms[i], newchild, JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, container);
        return JS_EXCEPTION;
    }
    return container;
}

static JSValue js_object_ext_dissocPath(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSAtom* atoms;
    int n;
    JSValue res;
    if (js_path_to_atoms(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, &atoms, &n))
        return JS_EXCEPTION;
    if (n == 0)
        res = JS_DupValue(ctx, argc > 1 ? argv[1] : JS_UNDEFINED);
    else
        res = js_dissoc_path(ctx, atoms, 0, n, argc > 1 ? argv[1] : JS_UNDEFINED);
    js_free_atoms(ctx, atoms, n);
    return res;
}

static JSValue js_object_ext_get(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSValue v = js_object_path_get(ctx, argc > 0 ? argv[0] : JS_UNDEFINED,
        argc > 1 ? argv[1] : JS_UNDEFINED);
    if (JS_IsException(v))
        return v;
    if (JS_IsUndefined(v) && argc > 2) {
        JS_FreeValue(ctx, v);
        return JS_DupValue(ctx, argv[2]);
    }
    return v;
}

static JSValue js_object_ext_set(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSValueConst obj = argc > 0 ? argv[0] : JS_UNDEFINED;
    JSValueConst value = argc > 2 ? argv[2] : JS_UNDEFINED;
    JSAtom* atoms;
    int n, i;
    JSValue cur;
    if (!JS_IsObject(obj))
        return JS_DupValue(ctx, obj);
    if (js_path_to_atoms(ctx, argc > 1 ? argv[1] : JS_UNDEFINED, &atoms, &n))
        return JS_EXCEPTION;
    if (n == 0) {
        js_free_atoms(ctx, atoms, n);
        return JS_DupValue(ctx, obj);
    }
    cur = JS_DupValue(ctx, obj);
    for (i = 0; i < n - 1; i++) {
        JSValue next = JS_UNDEFINED;
        int own = JS_GetOwnPropertyInternal(ctx, NULL, JS_VALUE_GET_OBJ(cur), atoms[i]);
        if (own < 0)
            goto fail;
        if (own) {
            next = JS_GetProperty(ctx, cur, atoms[i]);
            if (JS_IsException(next))
                goto fail;
        }
        if (!JS_IsObject(next)) {
            JS_FreeValue(ctx, next);
            next = JS_NewObject(ctx);
            if (JS_IsException(next))
                goto fail;
            if (JS_DefinePropertyValue(ctx, cur, atoms[i], JS_DupValue(ctx, next), JS_PROP_C_W_E | JS_PROP_THROW) < 0) {
                JS_FreeValue(ctx, next);
                goto fail;
            }
        }
        JS_FreeValue(ctx, cur);
        cur = next;
    }
    {
        int own = JS_GetOwnPropertyInternal(ctx, NULL, JS_VALUE_GET_OBJ(cur), atoms[n - 1]);
        if (own < 0)
            goto fail;
        if (own) {
            if (JS_SetProperty(ctx, cur, atoms[n - 1], JS_DupValue(ctx, value)) < 0)
                goto fail;
        } else if (JS_DefinePropertyValue(ctx, cur, atoms[n - 1], JS_DupValue(ctx, value), JS_PROP_C_W_E | JS_PROP_THROW) < 0) {
            goto fail;
        }
    }
    JS_FreeValue(ctx, cur);
    js_free_atoms(ctx, atoms, n);
    return JS_DupValue(ctx, obj);
fail:
    JS_FreeValue(ctx, cur);
    js_free_atoms(ctx, atoms, n);
    return JS_EXCEPTION;
}

static JSValue js_object_ext_defaults(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSValue res, a, b = JS_UNDEFINED;
    res = JS_NewObject(ctx);
    if (JS_IsException(res))
        return res;
    a = JS_ToObject(ctx, argc > 1 ? argv[1] : JS_UNDEFINED);
    if (JS_IsException(a))
        goto fail;
    b = JS_ToObject(ctx, argc > 0 ? argv[0] : JS_UNDEFINED);
    if (JS_IsException(b))
        goto fail;
    if (JS_CopyDataProperties(ctx, res, a, JS_UNDEFINED, TRUE))
        goto fail;
    if (JS_CopyDataProperties(ctx, res, b, JS_UNDEFINED, TRUE))
        goto fail;
    JS_FreeValue(ctx, a);
    JS_FreeValue(ctx, b);
    return res;
fail:
    JS_FreeValue(ctx, a);
    JS_FreeValue(ctx, b);
    JS_FreeValue(ctx, res);
    return JS_EXCEPTION;
}

static JSValue js_evolve(JSContext* ctx, JSValueConst transforms, JSValueConst obj, int depth)
{
    JSValue res;
    JSPropertyEnum* props = NULL;
    uint32_t len, i;
    if (js_check_stack_overflow(ctx->rt, 0))
        return JS_ThrowStackOverflow(ctx);
    if (js_poll_interrupts(ctx))
        return JS_EXCEPTION;
    res = JS_NewObject(ctx);
    if (JS_IsException(res))
        return res;
    if (JS_CopyDataProperties(ctx, res, obj, JS_UNDEFINED, TRUE))
        goto fail;
    if (JS_GetOwnPropertyNamesInternal(ctx, &props, &len, JS_VALUE_GET_OBJ(res),
            JS_GPN_ENUM_ONLY | JS_GPN_STRING_MASK))
        goto fail;
    for (i = 0; i < len; i++) {
        JSAtom a = props[i].atom;
        JSPropertyDescriptor d;
        JSValue t, v, nv;
        int has_t = JS_GetOwnPropertyInternal(ctx, &d, JS_VALUE_GET_OBJ(transforms), a);
        if (has_t < 0)
            goto fail2;
        if (!has_t)
            continue;
        js_free_desc(ctx, &d);
        t = JS_GetProperty(ctx, transforms, a);
        if (JS_IsException(t))
            goto fail2;
        v = JS_GetProperty(ctx, res, a);
        if (JS_IsException(v)) {
            JS_FreeValue(ctx, t);
            goto fail2;
        }
        if (JS_IsFunction(ctx, t)) {
            nv = JS_Call(ctx, t, JS_UNDEFINED, 1, (JSValueConst*)&v);
        } else if (js_value_type_code(ctx, t) == OTYPE_OBJECT && js_value_type_code(ctx, v) == OTYPE_OBJECT) {
            nv = js_evolve(ctx, t, v, depth + 1);
        } else {
            nv = JS_DupValue(ctx, v);
        }
        JS_FreeValue(ctx, t);
        JS_FreeValue(ctx, v);
        if (JS_IsException(nv))
            goto fail2;
        if (JS_DefinePropertyValue(ctx, res, a, nv, JS_PROP_C_W_E) < 0)
            goto fail2;
    }
    JS_FreePropertyEnum(ctx, props, len);
    return res;
fail2:
    JS_FreePropertyEnum(ctx, props, len);
fail:
    JS_FreeValue(ctx, res);
    return JS_EXCEPTION;
}

static JSValue js_object_ext_evolve(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSValue t, o, r;
    t = JS_ToObject(ctx, argc > 0 ? argv[0] : JS_UNDEFINED);
    if (JS_IsException(t))
        return t;
    o = JS_ToObject(ctx, argc > 1 ? argv[1] : JS_UNDEFINED);
    if (JS_IsException(o)) {
        JS_FreeValue(ctx, t);
        return o;
    }
    r = js_evolve(ctx, t, o, 0);
    JS_FreeValue(ctx, t);
    JS_FreeValue(ctx, o);
    return r;
}

static JSValue js_object_ext_mapObj(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    JSValueConst fn = argc > 0 ? argv[0] : JS_UNDEFINED;
    JSValue src, res = JS_UNDEFINED;
    JSPropertyEnum* props = NULL;
    uint32_t len, i;
    src = JS_ToObject(ctx, argc > 1 ? argv[1] : JS_UNDEFINED);
    if (JS_IsException(src))
        return src;
    res = magic ? JS_DupValue(ctx, src) : JS_NewObject(ctx);
    if (JS_IsException(res)) {
        JS_FreeValue(ctx, src);
        return res;
    }
    if (JS_GetOwnPropertyNamesInternal(ctx, &props, &len, JS_VALUE_GET_OBJ(src),
            JS_GPN_ENUM_ONLY | JS_GPN_STRING_MASK))
        goto fail;
    for (i = 0; i < len; i++) {
        JSAtom a = props[i].atom;
        JSValue v = JS_GetProperty(ctx, src, a), r;
        JSValueConst cargs[3];
        if (JS_IsException(v))
            goto fail;
        cargs[0] = v;
        cargs[1] = JS_AtomToString(ctx, a);
        cargs[2] = src;
        r = JS_Call(ctx, fn, JS_UNDEFINED, 3, cargs);
        JS_FreeValue(ctx, (JSValue)cargs[1]);
        JS_FreeValue(ctx, v);
        if (JS_IsException(r))
            goto fail;
        if (magic) {
            JS_FreeValue(ctx, r);
        } else if (JS_DefinePropertyValue(ctx, res, a, r, JS_PROP_C_W_E) < 0)
            goto fail;
    }
    JS_FreePropertyEnum(ctx, props, len);
    JS_FreeValue(ctx, src);
    return res;
fail:
    if (props)
        JS_FreePropertyEnum(ctx, props, len);
    JS_FreeValue(ctx, res);
    JS_FreeValue(ctx, src);
    return JS_EXCEPTION;
}

static JSValue js_object_ext_mapKeys(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSValueConst fn = argc > 0 ? argv[0] : JS_UNDEFINED;
    JSValue src, res = JS_UNDEFINED;
    JSPropertyEnum* props = NULL;
    uint32_t len, i;
    src = JS_ToObject(ctx, argc > 1 ? argv[1] : JS_UNDEFINED);
    if (JS_IsException(src))
        return src;
    res = JS_NewObject(ctx);
    if (JS_IsException(res)) {
        JS_FreeValue(ctx, src);
        return res;
    }
    if (JS_GetOwnPropertyNamesInternal(ctx, &props, &len, JS_VALUE_GET_OBJ(src),
            JS_GPN_ENUM_ONLY | JS_GPN_STRING_MASK))
        goto fail;
    for (i = 0; i < len; i++) {
        JSAtom a = props[i].atom;
        JSValue ks = JS_AtomToString(ctx, a), nk, v;
        JSAtom na;
        nk = JS_Call(ctx, fn, JS_UNDEFINED, 1, (JSValueConst*)&ks);
        JS_FreeValue(ctx, ks);
        if (JS_IsException(nk))
            goto fail;
        na = JS_ValueToAtom(ctx, nk);
        JS_FreeValue(ctx, nk);
        if (na == JS_ATOM_NULL)
            goto fail;
        v = JS_GetProperty(ctx, src, a);
        if (JS_IsException(v)) {
            JS_FreeAtom(ctx, na);
            goto fail;
        }
        if (JS_DefinePropertyValue(ctx, res, na, v, JS_PROP_C_W_E) < 0) {
            JS_FreeAtom(ctx, na);
            goto fail;
        }
        JS_FreeAtom(ctx, na);
    }
    JS_FreePropertyEnum(ctx, props, len);
    JS_FreeValue(ctx, src);
    return res;
fail:
    if (props)
        JS_FreePropertyEnum(ctx, props, len);
    JS_FreeValue(ctx, res);
    JS_FreeValue(ctx, src);
    return JS_EXCEPTION;
}

static JSValue js_object_ext_mergeWith(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    JSValueConst fn = argc > 0 ? argv[0] : JS_UNDEFINED;
    JSValue res, oa = JS_UNDEFINED, ob = JS_UNDEFINED;
    JSPropertyEnum* props = NULL;
    uint32_t len, i;
    res = JS_NewObject(ctx);
    if (JS_IsException(res))
        return res;
    oa = JS_ToObject(ctx, argc > 1 ? argv[1] : JS_UNDEFINED);
    if (JS_IsException(oa))
        goto fail;
    ob = JS_ToObject(ctx, argc > 2 ? argv[2] : JS_UNDEFINED);
    if (JS_IsException(ob))
        goto fail;
    if (JS_CopyDataProperties(ctx, res, oa, JS_UNDEFINED, TRUE))
        goto fail;
    if (JS_GetOwnPropertyNamesInternal(ctx, &props, &len, JS_VALUE_GET_OBJ(ob),
            JS_GPN_ENUM_ONLY | JS_GPN_STRING_MASK))
        goto fail;
    for (i = 0; i < len; i++) {
        JSAtom a = props[i].atom;
        JSPropertyDescriptor d;
        JSValue bv = JS_GetProperty(ctx, ob, a), av, nv;
        int has_a;
        if (JS_IsException(bv))
            goto fail2;
        has_a = JS_GetOwnPropertyInternal(ctx, &d, JS_VALUE_GET_OBJ(res), a);
        if (has_a < 0) {
            JS_FreeValue(ctx, bv);
            goto fail2;
        }
        if (!has_a) {
            if (JS_DefinePropertyValue(ctx, res, a, bv, JS_PROP_C_W_E) < 0)
                goto fail2;
            continue;
        }
        js_free_desc(ctx, &d);
        av = JS_GetProperty(ctx, res, a);
        if (JS_IsException(av)) {
            JS_FreeValue(ctx, bv);
            goto fail2;
        }
        {
            JSValueConst cargs[3];
            int na = 0;
            JSValue ks = JS_UNDEFINED;
            if (magic) {
                ks = JS_AtomToString(ctx, a);
                cargs[na++] = ks;
            }
            cargs[na++] = av;
            cargs[na++] = bv;
            nv = JS_Call(ctx, fn, JS_UNDEFINED, na, cargs);
            JS_FreeValue(ctx, ks);
        }
        JS_FreeValue(ctx, av);
        JS_FreeValue(ctx, bv);
        if (JS_IsException(nv))
            goto fail2;
        if (JS_DefinePropertyValue(ctx, res, a, nv, JS_PROP_C_W_E) < 0)
            goto fail2;
    }
    JS_FreePropertyEnum(ctx, props, len);
    JS_FreeValue(ctx, oa);
    JS_FreeValue(ctx, ob);
    return res;
fail2:
    JS_FreePropertyEnum(ctx, props, len);
fail:
    JS_FreeValue(ctx, oa);
    JS_FreeValue(ctx, ob);
    JS_FreeValue(ctx, res);
    return JS_EXCEPTION;
}

static JSValue js_object_ext_modify(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSValue src, res = JS_UNDEFINED, v, nv;
    JSAtom a;
    JSPropertyDescriptor d;
    int has;
    src = JS_ToObject(ctx, argc > 2 ? argv[2] : JS_UNDEFINED);
    if (JS_IsException(src))
        return src;
    res = js_shallow_clone_container(ctx, src);
    if (JS_IsException(res)) {
        JS_FreeValue(ctx, src);
        return res;
    }
    a = JS_ValueToAtom(ctx, argc > 0 ? argv[0] : JS_UNDEFINED);
    if (a == JS_ATOM_NULL)
        goto fail;
    has = JS_GetOwnPropertyInternal(ctx, &d, JS_VALUE_GET_OBJ(res), a);
    if (has < 0) {
        JS_FreeAtom(ctx, a);
        goto fail;
    }
    if (has) {
        js_free_desc(ctx, &d);
        v = JS_GetProperty(ctx, res, a);
        if (JS_IsException(v)) {
            JS_FreeAtom(ctx, a);
            goto fail;
        }
        nv = JS_Call(ctx, argc > 1 ? argv[1] : JS_UNDEFINED, JS_UNDEFINED, 1, (JSValueConst*)&v);
        JS_FreeValue(ctx, v);
        if (JS_IsException(nv)) {
            JS_FreeAtom(ctx, a);
            goto fail;
        }
        if (JS_DefinePropertyValue(ctx, res, a, nv, JS_PROP_C_W_E) < 0) {
            JS_FreeAtom(ctx, a);
            goto fail;
        }
    }
    JS_FreeAtom(ctx, a);
    JS_FreeValue(ctx, src);
    return res;
fail:
    JS_FreeValue(ctx, res);
    JS_FreeValue(ctx, src);
    return JS_EXCEPTION;
}

static JSValue js_object_ext_modifyPath(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSValueConst path = argc > 0 ? argv[0] : JS_UNDEFINED;
    JSValueConst fn = argc > 1 ? argv[1] : JS_UNDEFINED;
    JSValueConst obj = argc > 2 ? argv[2] : JS_UNDEFINED;
    JSValue cur, nv, r;
    JSAtom* atoms;
    int n;
    cur = js_object_path_get(ctx, obj, path);
    if (JS_IsException(cur))
        return cur;
    if (JS_IsUndefined(cur)) {
        JS_FreeValue(ctx, cur);
        return JS_DupValue(ctx, obj);
    }
    nv = JS_Call(ctx, fn, JS_UNDEFINED, 1, (JSValueConst*)&cur);
    JS_FreeValue(ctx, cur);
    if (JS_IsException(nv))
        return nv;
    if (js_path_to_atoms(ctx, path, &atoms, &n)) {
        JS_FreeValue(ctx, nv);
        return JS_EXCEPTION;
    }
    r = js_assoc_path(ctx, atoms, 0, n, nv, obj);
    js_free_atoms(ctx, atoms, n);
    JS_FreeValue(ctx, nv);
    return r;
}

static JSValue js_object_ext_pickAll(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSValueConst keys = argc > 0 ? argv[0] : JS_UNDEFINED;
    JSValue src, res = JS_UNDEFINED;
    int64_t klen, i;
    src = JS_ToObject(ctx, argc > 1 ? argv[1] : JS_UNDEFINED);
    if (JS_IsException(src))
        return src;
    res = JS_NewObject(ctx);
    if (JS_IsException(res))
        goto fail;
    if (js_get_length64(ctx, &klen, keys))
        goto fail;
    for (i = 0; i < klen; i++) {
        JSValue k = JS_GetPropertyInt64(ctx, keys, i), v;
        JSAtom a;
        if (JS_IsException(k))
            goto fail;
        a = JS_ValueToAtom(ctx, k);
        JS_FreeValue(ctx, k);
        if (a == JS_ATOM_NULL)
            goto fail;
        v = JS_GetProperty(ctx, src, a);
        if (JS_IsException(v)) {
            JS_FreeAtom(ctx, a);
            goto fail;
        }
        if (JS_DefinePropertyValue(ctx, res, a, v, JS_PROP_C_W_E) < 0) {
            JS_FreeAtom(ctx, a);
            goto fail;
        }
        JS_FreeAtom(ctx, a);
    }
    JS_FreeValue(ctx, src);
    return res;
fail:
    JS_FreeValue(ctx, res);
    JS_FreeValue(ctx, src);
    return JS_EXCEPTION;
}

static JSValue js_object_ext_project(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSValueConst keys = argc > 0 ? argv[0] : JS_UNDEFINED;
    JSValueConst arr = argc > 1 ? argv[1] : JS_UNDEFINED;
    JSValue res;
    int64_t len, i;
    JSValueConst pargs[2];
    if (js_get_length64(ctx, &len, arr))
        return JS_EXCEPTION;
    res = JS_NewArray(ctx);
    if (JS_IsException(res))
        return res;
    pargs[0] = keys;
    for (i = 0; i < len; i++) {
        JSValue el = JS_GetPropertyInt64(ctx, arr, i), picked;
        if (JS_IsException(el)) {
            JS_FreeValue(ctx, res);
            return JS_EXCEPTION;
        }
        pargs[1] = el;
        picked = js_object_ext_pick(ctx, JS_UNDEFINED, 2, pargs);
        JS_FreeValue(ctx, el);
        if (JS_IsException(picked)) {
            JS_FreeValue(ctx, res);
            return JS_EXCEPTION;
        }
        if (JS_DefinePropertyValueInt64(ctx, res, i, picked, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, res);
            return JS_EXCEPTION;
        }
    }
    return res;
}

static JSValue js_object_ext_satisfies(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    JSValueConst pred = argc > 0 ? argv[0] : JS_UNDEFINED;
    JSValue v, r;
    int b;
    if (magic) {
        v = js_object_path_get(ctx, argc > 2 ? argv[2] : JS_UNDEFINED,
            argc > 1 ? argv[1] : JS_UNDEFINED);
    } else {
        JSAtom a = JS_ValueToAtom(ctx, argc > 1 ? argv[1] : JS_UNDEFINED);
        if (a == JS_ATOM_NULL)
            return JS_EXCEPTION;
        v = JS_GetProperty(ctx, argc > 2 ? argv[2] : JS_UNDEFINED, a);
        JS_FreeAtom(ctx, a);
    }
    if (JS_IsException(v))
        return v;
    r = JS_Call(ctx, pred, JS_UNDEFINED, 1, (JSValueConst*)&v);
    JS_FreeValue(ctx, v);
    if (JS_IsException(r))
        return r;
    b = JS_ToBool(ctx, r);
    JS_FreeValue(ctx, r);
    return JS_NewBool(ctx, b);
}

static JSValue js_object_ext_whereAny(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSValueConst obj = argc > 1 ? argv[1] : JS_UNDEFINED;
    JSValue spec;
    JSPropertyEnum* props = NULL;
    uint32_t len, i;
    int result = 0;
    spec = JS_ToObject(ctx, argc > 0 ? argv[0] : JS_UNDEFINED);
    if (JS_IsException(spec))
        return spec;
    if (JS_GetOwnPropertyNamesInternal(ctx, &props, &len, JS_VALUE_GET_OBJ(spec),
            JS_GPN_ENUM_ONLY | JS_GPN_STRING_MASK)) {
        JS_FreeValue(ctx, spec);
        return JS_EXCEPTION;
    }
    for (i = 0; i < len && result == 0; i++) {
        JSValue sv = JS_GetProperty(ctx, spec, props[i].atom), ov, r;
        if (JS_IsException(sv)) {
            result = -1;
            break;
        }
        ov = JS_GetProperty(ctx, obj, props[i].atom);
        if (JS_IsException(ov)) {
            JS_FreeValue(ctx, sv);
            result = -1;
            break;
        }
        r = JS_Call(ctx, sv, JS_UNDEFINED, 1, (JSValueConst*)&ov);
        JS_FreeValue(ctx, sv);
        JS_FreeValue(ctx, ov);
        if (JS_IsException(r)) {
            result = -1;
            break;
        }
        if (JS_ToBool(ctx, r))
            result = 1;
        JS_FreeValue(ctx, r);
    }
    JS_FreePropertyEnum(ctx, props, len);
    JS_FreeValue(ctx, spec);
    if (result < 0)
        return JS_EXCEPTION;
    return JS_NewBool(ctx, result);
}

static JSValue js_object_ext_renameKeys(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSValueConst map = argc > 0 ? argv[0] : JS_UNDEFINED;
    JSValue src, res = JS_UNDEFINED;
    JSPropertyEnum* props = NULL;
    uint32_t len, i;
    src = JS_ToObject(ctx, argc > 1 ? argv[1] : JS_UNDEFINED);
    if (JS_IsException(src))
        return src;
    res = JS_NewObject(ctx);
    if (JS_IsException(res)) {
        JS_FreeValue(ctx, src);
        return res;
    }
    if (JS_GetOwnPropertyNamesInternal(ctx, &props, &len, JS_VALUE_GET_OBJ(src),
            JS_GPN_ENUM_ONLY | JS_GPN_STRING_MASK))
        goto fail;
    for (i = 0; i < len; i++) {
        JSAtom a = props[i].atom, na;
        JSValue mapped = JS_GetProperty(ctx, map, a), v;
        if (JS_IsException(mapped))
            goto fail;
        if (JS_IsUndefined(mapped)) {
            na = JS_DupAtom(ctx, a);
        } else {
            na = JS_ValueToAtom(ctx, mapped);
        }
        JS_FreeValue(ctx, mapped);
        if (na == JS_ATOM_NULL)
            goto fail;
        v = JS_GetProperty(ctx, src, a);
        if (JS_IsException(v)) {
            JS_FreeAtom(ctx, na);
            goto fail;
        }
        if (JS_DefinePropertyValue(ctx, res, na, v, JS_PROP_C_W_E) < 0) {
            JS_FreeAtom(ctx, na);
            goto fail;
        }
        JS_FreeAtom(ctx, na);
    }
    JS_FreePropertyEnum(ctx, props, len);
    JS_FreeValue(ctx, src);
    return res;
fail:
    if (props)
        JS_FreePropertyEnum(ctx, props, len);
    JS_FreeValue(ctx, res);
    JS_FreeValue(ctx, src);
    return JS_EXCEPTION;
}

static JSValue js_object_ext_is(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSValueConst ctor = argc > 0 ? argv[0] : JS_UNDEFINED;
    JSValueConst val = argc > 1 ? argv[1] : JS_UNDEFINED;
    int r;
    if (JS_IsNull(val) || JS_IsUndefined(val))
        return JS_FALSE;
    r = JS_IsInstanceOf(ctx, val, ctor);
    if (r < 0)
        return JS_EXCEPTION;
    if (!r) {
        JSValue c = JS_GetPropertyStr(ctx, val, "constructor");
        if (JS_IsException(c))
            return JS_EXCEPTION;
        r = js_same_value(ctx, c, ctor);
        JS_FreeValue(ctx, c);
    }
    return JS_NewBool(ctx, r);
}

static JSValue js_object_ext_propIs(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSValueConst iargs[2];
    JSAtom a;
    JSValue v, r;
    a = JS_ValueToAtom(ctx, argc > 1 ? argv[1] : JS_UNDEFINED);
    if (a == JS_ATOM_NULL)
        return JS_EXCEPTION;
    v = JS_GetProperty(ctx, argc > 2 ? argv[2] : JS_UNDEFINED, a);
    JS_FreeAtom(ctx, a);
    if (JS_IsException(v))
        return v;
    iargs[0] = argc > 0 ? argv[0] : JS_UNDEFINED;
    iargs[1] = v;
    r = js_object_ext_is(ctx, JS_UNDEFINED, 2, iargs);
    JS_FreeValue(ctx, v);
    return r;
}

enum { LENS_KEY,
    LENS_PATH,
    LENS_CUSTOM };

static JSValue js_lens_make(JSContext* ctx, int kind, JSValueConst focus,
    JSValueConst getter, JSValueConst setter)
{
    JSValue g, L, proto, lens;
    g = JS_GetGlobalObject(ctx);
    L = JS_GetPropertyStr(ctx, g, "Lens");
    JS_FreeValue(ctx, g);
    if (JS_IsException(L))
        return L;
    proto = JS_GetPropertyStr(ctx, L, "prototype");
    JS_FreeValue(ctx, L);
    if (JS_IsException(proto))
        return proto;
    lens = JS_NewObjectProto(ctx, proto);
    JS_FreeValue(ctx, proto);
    if (JS_IsException(lens))
        return lens;
    if (JS_DefinePropertyValueStr(ctx, lens, "__lk", JS_NewInt32(ctx, kind), 0) < 0 || JS_DefinePropertyValueStr(ctx, lens, "__lf", JS_DupValue(ctx, focus), 0) < 0 || JS_DefinePropertyValueStr(ctx, lens, "__lg", JS_DupValue(ctx, getter), 0) < 0 || JS_DefinePropertyValueStr(ctx, lens, "__ls", JS_DupValue(ctx, setter), 0) < 0) {
        JS_FreeValue(ctx, lens);
        return JS_EXCEPTION;
    }
    return lens;
}

static JSValue js_lens_ctor_key(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    (void)this_val;
    return js_lens_make(ctx, LENS_KEY, argc > 0 ? argv[0] : JS_UNDEFINED,
        JS_UNDEFINED, JS_UNDEFINED);
}

static JSValue js_lens_ctor_path(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    (void)this_val;
    return js_lens_make(ctx, LENS_PATH, argc > 0 ? argv[0] : JS_UNDEFINED,
        JS_UNDEFINED, JS_UNDEFINED);
}

static JSValue js_lens_ctor_custom(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    (void)this_val;
    return js_lens_make(ctx, LENS_CUSTOM, JS_UNDEFINED,
        argc > 0 ? argv[0] : JS_UNDEFINED,
        argc > 1 ? argv[1] : JS_UNDEFINED);
}

static int js_lens_kind(JSContext* ctx, JSValueConst lens)
{
    JSValue kv = JS_GetPropertyStr(ctx, lens, "__lk");
    int kind;
    if (JS_IsException(kv))
        return -1;
    if (!JS_IsNumber(kv)) {
        JS_FreeValue(ctx, kv);
        JS_ThrowTypeError(ctx, "not a lens");
        return -1;
    }
    if (JS_ToInt32(ctx, &kind, kv)) {
        JS_FreeValue(ctx, kv);
        return -1;
    }
    JS_FreeValue(ctx, kv);
    if (kind < LENS_KEY || kind > LENS_CUSTOM) {
        JS_ThrowTypeError(ctx, "not a lens");
        return -1;
    }
    return kind;
}

static JSValue js_lens_do_view(JSContext* ctx, JSValueConst lens, JSValueConst o)
{
    int kind = js_lens_kind(ctx, lens);
    JSValue focus, r;
    if (kind < 0)
        return JS_EXCEPTION;
    if (kind == LENS_CUSTOM) {
        JSValue g = JS_GetPropertyStr(ctx, lens, "__lg");
        if (JS_IsException(g))
            return g;
        r = JS_Call(ctx, g, JS_UNDEFINED, 1, (JSValueConst*)&o);
        JS_FreeValue(ctx, g);
        return r;
    }
    focus = JS_GetPropertyStr(ctx, lens, "__lf");
    if (JS_IsException(focus))
        return focus;
    if (kind == LENS_KEY)
        return JS_GetPropertyValue(ctx, o, focus);
    r = js_object_path_get(ctx, o, focus);
    JS_FreeValue(ctx, focus);
    return r;
}

static JSValue js_lens_do_set(JSContext* ctx, JSValueConst lens,
    JSValueConst v, JSValueConst o)
{
    int kind = js_lens_kind(ctx, lens);
    JSValue focus, container, r;
    if (kind < 0)
        return JS_EXCEPTION;
    if (kind == LENS_CUSTOM) {
        JSValue s = JS_GetPropertyStr(ctx, lens, "__ls");
        JSValueConst args[2];
        if (JS_IsException(s))
            return s;
        args[0] = v;
        args[1] = o;
        r = JS_Call(ctx, s, JS_UNDEFINED, 2, args);
        JS_FreeValue(ctx, s);
        return r;
    }
    focus = JS_GetPropertyStr(ctx, lens, "__lf");
    if (JS_IsException(focus))
        return focus;
    if (kind == LENS_PATH) {
        JSAtom* atoms;
        int n;
        if (js_path_to_atoms(ctx, focus, &atoms, &n)) {
            JS_FreeValue(ctx, focus);
            return JS_EXCEPTION;
        }
        JS_FreeValue(ctx, focus);
        r = js_assoc_path(ctx, atoms, 0, n, v, o);
        js_free_atoms(ctx, atoms, n);
        return r;
    }
    {
        JSAtom atom = JS_ValueToAtom(ctx, focus);
        JS_FreeValue(ctx, focus);
        if (atom == JS_ATOM_NULL)
            return JS_EXCEPTION;
        container = js_shallow_clone_container(ctx, o);
        if (JS_IsException(container)) {
            JS_FreeAtom(ctx, atom);
            return container;
        }
        if (JS_DefinePropertyValue(ctx, container, atom, JS_DupValue(ctx, v), JS_PROP_C_W_E | JS_PROP_THROW) < 0) {
            JS_FreeAtom(ctx, atom);
            JS_FreeValue(ctx, container);
            return JS_EXCEPTION;
        }
        JS_FreeAtom(ctx, atom);
        return container;
    }
}

static JSValue js_lens_do_over(JSContext* ctx, JSValueConst lens,
    JSValueConst fn, JSValueConst o)
{
    JSValue cur = js_lens_do_view(ctx, lens, o), nv, r;
    if (JS_IsException(cur))
        return cur;
    nv = JS_Call(ctx, fn, JS_UNDEFINED, 1, (JSValueConst*)&cur);
    JS_FreeValue(ctx, cur);
    if (JS_IsException(nv))
        return nv;
    r = js_lens_do_set(ctx, lens, nv, o);
    JS_FreeValue(ctx, nv);
    return r;
}

static JSValue js_lens_m_view(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    return js_lens_do_view(ctx, this_val, argc > 0 ? argv[0] : JS_UNDEFINED);
}
static JSValue js_lens_m_set(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    return js_lens_do_set(ctx, this_val, argc > 0 ? argv[0] : JS_UNDEFINED, argc > 1 ? argv[1] : JS_UNDEFINED);
}
static JSValue js_lens_m_over(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    return js_lens_do_over(ctx, this_val, argc > 0 ? argv[0] : JS_UNDEFINED, argc > 1 ? argv[1] : JS_UNDEFINED);
}

static JSValue js_lens_s_view(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    return js_lens_do_view(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, argc > 1 ? argv[1] : JS_UNDEFINED);
}
static JSValue js_lens_s_set(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    return js_lens_do_set(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, argc > 1 ? argv[1] : JS_UNDEFINED, argc > 2 ? argv[2] : JS_UNDEFINED);
}
static JSValue js_lens_s_over(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    return js_lens_do_over(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, argc > 1 ? argv[1] : JS_UNDEFINED, argc > 2 ? argv[2] : JS_UNDEFINED);
}

const JSCFunctionListEntry js_lens_proto_funcs[] = {
    JS_CFUNC_DEF("view", 1, js_lens_m_view),
    JS_CFUNC_DEF("set", 2, js_lens_m_set),
    JS_CFUNC_DEF("over", 2, js_lens_m_over),
    JS_PROP_STRING_DEF("[Symbol.toStringTag]", "Lens", JS_PROP_CONFIGURABLE),
};

const JSCFunctionListEntry js_lens_static_funcs[] = {
    JS_CFUNC_DEF("prop", 1, js_lens_ctor_key),
    JS_CFUNC_DEF("index", 1, js_lens_ctor_key),
    JS_CFUNC_DEF("path", 1, js_lens_ctor_path),
    JS_CFUNC_DEF("lens", 2, js_lens_ctor_custom),
    JS_CFUNC_DEF("view", 2, js_lens_s_view),
    JS_CFUNC_DEF("set", 3, js_lens_s_set),
    JS_CFUNC_DEF("over", 3, js_lens_s_over),
    JS_PROP_STRING_DEF("[Symbol.toStringTag]", "Lens", JS_PROP_CONFIGURABLE),
};

static JSValue js_lens_constructor(JSContext* ctx, JSValueConst new_target,
    int argc, JSValueConst* argv)
{
    (void)new_target;
    return js_lens_make(ctx, LENS_CUSTOM, JS_UNDEFINED,
        argc > 0 ? argv[0] : JS_UNDEFINED,
        argc > 1 ? argv[1] : JS_UNDEFINED);
}

int JS_AddIntrinsicLens(JSContext* ctx)
{
    JSValue proto, ctor;
    proto = JS_NewObject(ctx);
    if (JS_IsException(proto))
        return -1;
    if (JS_SetPropertyFunctionList(ctx, proto, js_lens_proto_funcs, countof(js_lens_proto_funcs)) < 0) {
        JS_FreeValue(ctx, proto);
        return -1;
    }
    ctor = JS_NewCFunction2(ctx, js_lens_constructor, "Lens", 2,
        JS_CFUNC_constructor_or_func, 0);
    if (JS_IsException(ctor)) {
        JS_FreeValue(ctx, proto);
        return -1;
    }
    if (JS_SetPropertyFunctionList(ctx, ctor, js_lens_static_funcs, countof(js_lens_static_funcs)) < 0) {
        JS_FreeValue(ctx, ctor);
        JS_FreeValue(ctx, proto);
        return -1;
    }
    if (JS_SetConstructor(ctx, ctor, proto) < 0) {
        JS_FreeValue(ctx, ctor);
        JS_FreeValue(ctx, proto);
        return -1;
    }
    JS_FreeValue(ctx, proto);
    if (JS_DefinePropertyValueStr(ctx, ctx->global_obj, "Lens", ctor,
            JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE)
        < 0)
        return -1;
    return 0;
}

JSValue js_function_proto(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    return JS_UNDEFINED;
}

JSValue js_function_constructor(JSContext* ctx, JSValueConst new_target,
    int argc, JSValueConst* argv, int magic)
{
    JSFunctionKindEnum func_kind = magic;
    int i, n, ret;
    JSValue s, proto, obj = JS_UNDEFINED, params = JS_UNDEFINED, body = JS_UNDEFINED;
    StringBuffer b_s, *b = &b_s;

    n = argc - 1;
    string_buffer_init(ctx, b, 0);
    for (i = 0; i < n; i++) {
        if (i != 0) {
            string_buffer_putc8(b, ',');
        }
        if (string_buffer_concat_value(b, argv[i]))
            goto fail;
    }
    params = string_buffer_end(b);
    if (JS_IsException(params))
        goto fail1;
    body = n >= 0 ? JS_ToString(ctx, argv[n]) : JS_AtomToString(ctx, JS_ATOM_empty_string);
    if (JS_IsException(body))
        goto fail1;

    string_buffer_init(ctx, b, 0);
    string_buffer_putc8(b, '(');

    if (func_kind == JS_FUNC_ASYNC || func_kind == JS_FUNC_ASYNC_GENERATOR) {
        string_buffer_puts8(b, "async ");
    }
    string_buffer_puts8(b, "function");

    if (func_kind == JS_FUNC_GENERATOR || func_kind == JS_FUNC_ASYNC_GENERATOR) {
        string_buffer_putc8(b, '*');
    }
    string_buffer_puts8(b, " anonymous(");
    if (string_buffer_concat_value(b, params))
        goto fail;
    {
        JSValue head = string_buffer_end(b);
        const char* hs;
        size_t hlen;
        if (JS_IsException(head))
            goto fail1;
        hs = JS_ToCStringLen(ctx, &hlen, head);
        if (!hs) {
            JS_FreeValue(ctx, head);
            goto fail1;
        }
        JS_FreeCString(ctx, hs);
        if (hlen > INT32_MAX - 2) {
            JS_FreeValue(ctx, head);
            JS_ThrowRangeError(ctx, "Function: source too long");
            goto fail1;
        }
        ctx->dyn_fn_params_end = (int)hlen + 1;
        string_buffer_init(ctx, b, 0);
        if (string_buffer_concat_value_free(b, head))
            goto fail;
    }
    string_buffer_puts8(b, "\n) {\n");
    if (string_buffer_concat_value(b, body))
        goto fail;
    string_buffer_puts8(b, "\n})");
    s = string_buffer_end(b);
    if (JS_IsException(s))
        goto fail1;
    {
        const char* ss;
        size_t slen;
        ss = JS_ToCStringLen(ctx, &slen, s);
        if (!ss) {
            JS_FreeValue(ctx, s);
            goto fail1;
        }
        JS_FreeCString(ctx, ss);
        ctx->dyn_fn_body_end = (int)slen - 2;
    }

    obj = JS_EvalObject(ctx, ctx->global_obj, s, JS_EVAL_TYPE_INDIRECT | JS_EVAL_FLAG_DYNAMIC_FUNCTION, -1);
    JS_FreeValue(ctx, s);
    JS_FreeValue(ctx, params);
    JS_FreeValue(ctx, body);
    params = body = JS_UNDEFINED;
    if (JS_IsException(obj))
        goto fail1;
    if (!JS_IsUndefined(new_target)) {
        proto = JS_GetProperty(ctx, new_target, JS_ATOM_prototype);
        if (JS_IsException(proto))
            goto fail1;
        if (!JS_IsObject(proto)) {
            JSContext* realm;
            JS_FreeValue(ctx, proto);
            realm = JS_GetFunctionRealm(ctx, new_target);
            if (!realm)
                goto fail1;
            proto = JS_DupValue(ctx, realm->class_proto[func_kind_to_class_id[func_kind]]);
        }
        ret = JS_SetPrototypeInternal(ctx, obj, proto, TRUE);
        JS_FreeValue(ctx, proto);
        if (ret < 0)
            goto fail1;
    }
    return obj;

fail:
    string_buffer_free(b);
fail1:
    JS_FreeValue(ctx, params);
    JS_FreeValue(ctx, body);
    JS_FreeValue(ctx, obj);
    return JS_EXCEPTION;
}

__exception int js_get_length32(JSContext* ctx, uint32_t* pres,
    JSValueConst obj)
{
    JSValue len_val;
    len_val = JS_GetProperty(ctx, obj, JS_ATOM_length);
    if (JS_IsException(len_val)) {
        *pres = 0;
        return -1;
    }
    return JS_ToUint32Free(ctx, pres, len_val);
}

__exception int js_get_length64(JSContext* ctx, int64_t* pres,
    JSValueConst obj)
{
    JSValue len_val;
    len_val = JS_GetProperty(ctx, obj, JS_ATOM_length);
    if (JS_IsException(len_val)) {
        *pres = 0;
        return -1;
    }
    return JS_ToLengthFree(ctx, pres, len_val);
}

void free_arg_list(JSContext* ctx, JSValue* tab, uint32_t len)
{
    uint32_t i;
    for (i = 0; i < len; i++) {
        JS_FreeValue(ctx, tab[i]);
    }
    js_free(ctx, tab);
}

JSValue* build_arg_list(JSContext* ctx, uint32_t* plen,
    JSValueConst array_arg)
{
    uint32_t len, i;
    int64_t len64;
    JSValue *tab, ret;
    JSObject* p;

    if (JS_VALUE_GET_TAG(array_arg) != JS_TAG_OBJECT) {
        JS_ThrowTypeError(ctx, "not a object");
        return NULL;
    }
    if (js_get_length64(ctx, &len64, array_arg))
        return NULL;
    if (len64 > JS_MAX_LOCAL_VARS) {
        JS_ThrowRangeError(ctx, "too many arguments in function call (only %d allowed)",
            JS_MAX_LOCAL_VARS);
        return NULL;
    }
    len = len64;
    tab = js_mallocz(ctx, sizeof(tab[0]) * max_uint32(1, len));
    if (!tab)
        return NULL;
    p = JS_VALUE_GET_OBJ(array_arg);
    if ((p->class_id == JS_CLASS_ARRAY || p->class_id == JS_CLASS_ARGUMENTS || p->class_id == JS_CLASS_MAPPED_ARGUMENTS) && p->fast_array && len == p->u.array.count) {
        if (p->class_id == JS_CLASS_MAPPED_ARGUMENTS) {
            for (i = 0; i < len; i++) {
                tab[i] = JS_DupValue(ctx, *p->u.array.u.var_refs[i]->pvalue);
            }
        } else {
            for (i = 0; i < len; i++) {
                tab[i] = JS_DupValue(ctx, p->u.array.u.values[i]);
            }
        }
    } else {
        for (i = 0; i < len; i++) {
            ret = JS_GetPropertyUint32(ctx, array_arg, i);
            if (JS_IsException(ret)) {
                free_arg_list(ctx, tab, i);
                return NULL;
            }
            tab[i] = ret;
        }
    }
    *plen = len;
    return tab;
}

JSValue js_function_apply(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    JSValueConst this_arg, array_arg;
    uint32_t len;
    JSValue *tab, ret;

    if (check_function(ctx, this_val))
        return JS_EXCEPTION;
    this_arg = argv[0];
    array_arg = argv[1];
    if ((JS_VALUE_GET_TAG(array_arg) == JS_TAG_UNDEFINED || JS_VALUE_GET_TAG(array_arg) == JS_TAG_NULL) && magic != 2) {
        return JS_Call(ctx, this_val, this_arg, 0, NULL);
    }
    tab = build_arg_list(ctx, &len, array_arg);
    if (!tab)
        return JS_EXCEPTION;
    if (magic & 1) {
        ret = JS_CallConstructor2(ctx, this_val, this_arg, len, (JSValueConst*)tab);
    } else {
        ret = JS_Call(ctx, this_val, this_arg, len, (JSValueConst*)tab);
    }
    free_arg_list(ctx, tab, len);
    return ret;
}

static JSValue js_function_call(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    if (argc <= 0) {
        return JS_Call(ctx, this_val, JS_UNDEFINED, 0, NULL);
    } else {
        return JS_Call(ctx, this_val, argv[0], argc - 1, argv + 1);
    }
}

static JSValue js_function_bind(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSBoundFunction* bf;
    JSValue func_obj, name1, len_val;
    JSObject* p;
    int arg_count, i, ret;

    if (check_function(ctx, this_val))
        return JS_EXCEPTION;

    {
        JSValue proto = JS_GetPrototype(ctx, this_val);
        if (JS_IsException(proto))
            return JS_EXCEPTION;
        func_obj = JS_NewObjectProtoClass(ctx, proto, JS_CLASS_BOUND_FUNCTION);
        JS_FreeValue(ctx, proto);
    }
    if (JS_IsException(func_obj))
        return JS_EXCEPTION;
    p = JS_VALUE_GET_OBJ(func_obj);
    p->is_constructor = JS_IsConstructor(ctx, this_val);
    arg_count = max_int(0, argc - 1);
    bf = js_malloc(ctx, sizeof(*bf) + arg_count * sizeof(JSValue));
    if (!bf)
        goto exception;
    bf->func_obj = JS_DupValue(ctx, this_val);
    bf->this_val = JS_DupValue(ctx, argv[0]);
    bf->argc = arg_count;
    for (i = 0; i < arg_count; i++) {
        bf->argv[i] = JS_DupValue(ctx, argv[i + 1]);
    }
    p->u.bound_function = bf;

    ret = JS_GetOwnProperty(ctx, NULL, this_val, JS_ATOM_length);
    if (ret < 0)
        goto exception;
    if (!ret) {
        len_val = JS_NewInt32(ctx, 0);
    } else {
        len_val = JS_GetProperty(ctx, this_val, JS_ATOM_length);
        if (JS_IsException(len_val))
            goto exception;
        if (JS_VALUE_GET_TAG(len_val) == JS_TAG_INT) {
            int len1 = JS_VALUE_GET_INT(len_val);
            if (len1 <= arg_count)
                len1 = 0;
            else
                len1 -= arg_count;
            len_val = JS_NewInt32(ctx, len1);
        } else if (JS_VALUE_GET_NORM_TAG(len_val) == JS_TAG_FLOAT64) {
            double d = JS_VALUE_GET_FLOAT64(len_val);
            if (isnan(d)) {
                d = 0.0;
            } else {
                d = trunc(d);
                if (d <= (double)arg_count)
                    d = 0.0;
                else
                    d -= (double)arg_count;
            }
            len_val = JS_NewFloat64(ctx, d);
        } else {
            JS_FreeValue(ctx, len_val);
            len_val = JS_NewInt32(ctx, 0);
        }
    }
    JS_DefinePropertyValue(ctx, func_obj, JS_ATOM_length,
        len_val, JS_PROP_CONFIGURABLE);

    name1 = JS_GetProperty(ctx, this_val, JS_ATOM_name);
    if (JS_IsException(name1))
        goto exception;
    if (!JS_IsString(name1)) {
        JS_FreeValue(ctx, name1);
        name1 = JS_AtomToString(ctx, JS_ATOM_empty_string);
    }
    name1 = JS_ConcatString3(ctx, "bound ", name1, "");
    if (JS_IsException(name1))
        goto exception;
    JS_DefinePropertyValue(ctx, func_obj, JS_ATOM_name, name1,
        JS_PROP_CONFIGURABLE);
    return func_obj;
exception:
    JS_FreeValue(ctx, func_obj);
    return JS_EXCEPTION;
}

static BOOL js_native_function_name_ok(JSValueConst name)
{
    JSString* p;
    int i, c, first;

    if (JS_VALUE_GET_TAG(name) != JS_TAG_STRING)
        return FALSE;
    p = JS_VALUE_GET_STRING(name);
    i = 0;
    if (p->len > 4 && !p->is_wide_char && (!memcmp(p->u.str8, "get ", 4) || !memcmp(p->u.str8, "set ", 4)))
        i = 4;
    first = 1;
    while (i < (int)p->len) {
        c = p->is_wide_char ? p->u.str16[i] : p->u.str8[i];
        i++;
        if (c >= 0xD800 && c < 0xDC00 && i < (int)p->len && p->u.str16[i] >= 0xDC00 && p->u.str16[i] < 0xE000) {
            c = 0x10000 + ((c - 0xD800) << 10) + (p->u.str16[i] - 0xDC00);
            i++;
        }
        if (first ? !lre_js_is_ident_first(c) : !lre_js_is_ident_next(c))
            return FALSE;
        first = 0;
    }
    return TRUE;
}

static JSValue js_function_toString(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSObject* p;
    JSFunctionKindEnum func_kind = JS_FUNC_NORMAL;

    if (check_function(ctx, this_val))
        return JS_EXCEPTION;

    p = JS_VALUE_GET_OBJ(this_val);
    if (js_class_has_bytecode(p->class_id)) {
        JSFunctionBytecode* b = p->u.func.function_bytecode;
        if (b->has_debug && b->debug.source) {
            return JS_NewStringLenWtf8(ctx, b->debug.source, b->debug.source_len);
        }
        func_kind = b->func_kind;
    }
    {
        JSValue name;
        const char *pref, *suff;

        switch (func_kind) {
        default:
        case JS_FUNC_NORMAL:
            pref = "function ";
            break;
        case JS_FUNC_GENERATOR:
            pref = "function *";
            break;
        case JS_FUNC_ASYNC:
            pref = "async function ";
            break;
        case JS_FUNC_ASYNC_GENERATOR:
            pref = "async function *";
            break;
        }
        suff = "() {\n    [native code]\n}";
        if (p->class_id == JS_CLASS_BOUND_FUNCTION) {
            name = JS_AtomToString(ctx, JS_ATOM_empty_string);
        } else {
            name = JS_GetProperty(ctx, this_val, JS_ATOM_name);
            if (JS_IsException(name))
                return JS_EXCEPTION;
            if (!js_native_function_name_ok(name)) {
                JS_FreeValue(ctx, name);
                name = JS_AtomToString(ctx, JS_ATOM_empty_string);
            }
        }
        return JS_ConcatString3(ctx, pref, name, suff);
    }
}

static JSValue js_function_hasInstance(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    int ret;
    ret = JS_OrdinaryIsInstanceOf(ctx, argv[0], this_val);
    if (ret < 0)
        return JS_EXCEPTION;
    else
        return JS_NewBool(ctx, ret);
}

static JSValue js_fn_make_closure(JSContext* ctx, JSCFunctionData* cb,
    int length, int magic,
    JSValueConst* lead, int nlead,
    JSValueConst first, int include_first,
    int argc, JSValueConst* argv)
{
    int nf = (include_first ? 1 : 0) + argc;
    int dlen = 1 + nlead + nf;
    JSValueConst* data;
    JSValue r;
    int i, j = 0;
    if (dlen > 255)
        return JS_ThrowRangeError(ctx, "too many functions to combine (max ~253)");
    data = js_malloc(ctx, sizeof(JSValueConst) * dlen);
    if (!data)
        return JS_EXCEPTION;
    data[j++] = JS_NewInt32(ctx, nf);
    for (i = 0; i < nlead; i++)
        data[j++] = lead[i];
    if (include_first)
        data[j++] = first;
    for (i = 0; i < argc; i++)
        data[j++] = argv[i];
    r = JS_NewCFunctionData(ctx, cb, length, magic, dlen, data);
    js_free(ctx, (void*)data);
    return r;
}

static JSValue js_fn_chain_call(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic, JSValue* fd)
{
    int cnt = JS_VALUE_GET_INT(fd[0]);
    int i;
    JSValue acc = JS_UNDEFINED;
    if (cnt == 0)
        return argc > 0 ? JS_DupValue(ctx, argv[0]) : JS_UNDEFINED;
    for (i = 0; i < cnt; i++) {
        JSValueConst f = fd[1 + (magic ? (cnt - 1 - i) : i)];
        JSValue r;
        if (i == 0)
            r = JS_Call(ctx, f, this_val, argc, argv);
        else
            r = JS_Call(ctx, f, this_val, 1, (JSValueConst*)&acc);
        JS_FreeValue(ctx, acc);
        if (JS_IsException(r))
            return JS_EXCEPTION;
        acc = r;
    }
    return acc;
}

static JSValue js_fn_logical_call(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic, JSValue* fd)
{
    int cnt = JS_VALUE_GET_INT(fd[0]);
    int i, b;
    if (magic == 2) {
        JSValue r = JS_Call(ctx, fd[1], this_val, argc, argv);
        if (JS_IsException(r))
            return JS_EXCEPTION;
        b = JS_ToBool(ctx, r);
        JS_FreeValue(ctx, r);
        return JS_NewBool(ctx, !b);
    }
    for (i = 0; i < cnt; i++) {
        JSValue r = JS_Call(ctx, fd[1 + i], this_val, argc, argv);
        if (JS_IsException(r))
            return JS_EXCEPTION;
        b = JS_ToBool(ctx, r);
        JS_FreeValue(ctx, r);
        if (magic == 0 && !b)
            return JS_FALSE;
        if (magic == 1 && b)
            return JS_TRUE;
    }
    return JS_NewBool(ctx, magic == 0);
}

static JSValue js_fn_juxt_call(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic, JSValue* fd)
{
    int cnt = JS_VALUE_GET_INT(fd[0]);
    JSValue res;
    int i;
    (void)magic;
    res = JS_NewArray(ctx);
    if (JS_IsException(res))
        return res;
    for (i = 0; i < cnt; i++) {
        JSValue r = JS_Call(ctx, fd[1 + i], this_val, argc, argv);
        if (JS_IsException(r)) {
            JS_FreeValue(ctx, res);
            return JS_EXCEPTION;
        }
        if (JS_DefinePropertyValueInt64(ctx, res, i, r, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, res);
            return JS_EXCEPTION;
        }
    }
    return res;
}

static JSValue js_fn_converge_call(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic, JSValue* fd)
{
    int cnt = JS_VALUE_GET_INT(fd[0]);
    JSValueConst after = fd[1];
    JSValue *results = NULL, r;
    int i, filled = 0;
    (void)magic;
    if (cnt > 0) {
        results = js_malloc(ctx, sizeof(JSValue) * cnt);
        if (!results)
            return JS_EXCEPTION;
    }
    for (i = 0; i < cnt; i++) {
        results[i] = JS_Call(ctx, fd[2 + i], this_val, argc, argv);
        if (JS_IsException(results[i]))
            goto fail;
        filled = i + 1;
    }
    r = JS_Call(ctx, after, this_val, cnt, (JSValueConst*)results);
    for (i = 0; i < cnt; i++)
        JS_FreeValue(ctx, results[i]);
    js_free(ctx, results);
    return r;
fail:
    for (i = 0; i < filled; i++)
        JS_FreeValue(ctx, results[i]);
    js_free(ctx, results);
    return JS_EXCEPTION;
}

static JSValue js_fn_useWith_call(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic, JSValue* fd)
{
    int cnt = JS_VALUE_GET_INT(fd[0]);
    JSValueConst f = fd[1];
    JSValue *out = NULL, r;
    int i, filled = 0;
    (void)magic;
    if (cnt > 0) {
        out = js_malloc(ctx, sizeof(JSValue) * cnt);
        if (!out)
            return JS_EXCEPTION;
    }
    for (i = 0; i < cnt; i++) {
        JSValueConst a = i < argc ? argv[i] : JS_UNDEFINED;
        out[i] = JS_Call(ctx, fd[2 + i], JS_UNDEFINED, 1, (JSValueConst*)&a);
        if (JS_IsException(out[i]))
            goto fail;
        filled = i + 1;
    }
    r = JS_Call(ctx, f, this_val, cnt, (JSValueConst*)out);
    for (i = 0; i < cnt; i++)
        JS_FreeValue(ctx, out[i]);
    js_free(ctx, out);
    return r;
fail:
    for (i = 0; i < filled; i++)
        JS_FreeValue(ctx, out[i]);
    js_free(ctx, out);
    return JS_EXCEPTION;
}

static JSValue js_fn_flip_call(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic, JSValue* fd)
{
    JSValueConst f = fd[0];
    JSValueConst* na;
    JSValue r;
    int i;
    (void)magic;
    if (argc < 2)
        return JS_Call(ctx, f, this_val, argc, argv);
    na = js_malloc(ctx, sizeof(JSValueConst) * argc);
    if (!na)
        return JS_EXCEPTION;
    for (i = 0; i < argc; i++)
        na[i] = argv[i];
    na[0] = argv[1];
    na[1] = argv[0];
    r = JS_Call(ctx, f, this_val, argc, na);
    js_free(ctx, (void*)na);
    return r;
}

static JSValue js_fn_nary_call(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic, JSValue* fd)
{
    JSValueConst f = fd[0];
    JSValueConst* na;
    JSValue r;
    int n, i;
    (void)magic;
    if (JS_ToInt32(ctx, &n, fd[1]))
        return JS_EXCEPTION;
    if (n < 0)
        n = 0;
    if (n == 0)
        return JS_Call(ctx, f, this_val, 0, NULL);
    na = js_malloc(ctx, sizeof(JSValueConst) * n);
    if (!na)
        return JS_EXCEPTION;
    for (i = 0; i < n; i++)
        na[i] = i < argc ? argv[i] : JS_UNDEFINED;
    r = JS_Call(ctx, f, this_val, n, na);
    js_free(ctx, (void*)na);
    return r;
}

static JSValue js_fn_once_call(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic, JSValue* fd)
{
    JSValueConst f = fd[0], cell = fd[1];
    JSValue done, r;
    (void)magic;
    done = JS_GetPropertyInt64(ctx, cell, 0);
    if (JS_IsException(done))
        return JS_EXCEPTION;
    if (JS_ToBool(ctx, done)) {
        JS_FreeValue(ctx, done);
        return JS_GetPropertyInt64(ctx, cell, 1);
    }
    JS_FreeValue(ctx, done);
    r = JS_Call(ctx, f, this_val, argc, argv);
    if (JS_IsException(r))
        return JS_EXCEPTION;
    if (JS_DefinePropertyValueInt64(ctx, cell, 0, JS_TRUE, JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, r);
        return JS_EXCEPTION;
    }
    if (JS_DefinePropertyValueInt64(ctx, cell, 1, JS_DupValue(ctx, r), JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, r);
        return JS_EXCEPTION;
    }
    return r;
}

static JSValue js_fn_partial_call(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic, JSValue* fd)
{
    int np = JS_VALUE_GET_INT(fd[0]);
    JSValueConst f = fd[1];
    JSValueConst* na;
    JSValue r;
    int total = np + argc, i, j = 0;
    (void)this_val;
    na = js_malloc(ctx, sizeof(JSValueConst) * (total ? total : 1));
    if (!na)
        return JS_EXCEPTION;
    if (magic == 0) {
        for (i = 0; i < np; i++)
            na[j++] = fd[2 + i];
        for (i = 0; i < argc; i++)
            na[j++] = argv[i];
    } else {
        for (i = 0; i < argc; i++)
            na[j++] = argv[i];
        for (i = 0; i < np; i++)
            na[j++] = fd[2 + i];
    }
    r = JS_Call(ctx, f, JS_UNDEFINED, total, na);
    js_free(ctx, (void*)na);
    return r;
}

static JSValue js_fn_ifElse_call(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic, JSValue* fd)
{
    JSValue p;
    int b;
    (void)magic;
    p = JS_Call(ctx, fd[0], this_val, argc, argv);
    if (JS_IsException(p))
        return JS_EXCEPTION;
    b = JS_ToBool(ctx, p);
    JS_FreeValue(ctx, p);
    return JS_Call(ctx, b ? fd[1] : fd[2], this_val, argc, argv);
}

static JSValue js_fn_when_call(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic, JSValue* fd)
{
    JSValue p;
    int b;
    p = JS_Call(ctx, fd[0], this_val, argc, argv);
    if (JS_IsException(p))
        return JS_EXCEPTION;
    b = JS_ToBool(ctx, p);
    JS_FreeValue(ctx, p);
    if ((magic == 0 && b) || (magic == 1 && !b))
        return JS_Call(ctx, fd[1], this_val, argc, argv);
    return argc > 0 ? JS_DupValue(ctx, argv[0]) : JS_UNDEFINED;
}

static JSValue js_fn_tryCatch_call(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic, JSValue* fd)
{
    JSValue r, exc, hr;
    JSValueConst* na;
    int i;
    (void)magic;
    r = JS_Call(ctx, fd[0], this_val, argc, argv);
    if (!JS_IsException(r))
        return r;
    if (js_exception_uncatchable(ctx))
        return JS_EXCEPTION;
    exc = JS_GetException(ctx);
    na = js_malloc(ctx, sizeof(JSValueConst) * (argc + 1));
    if (!na) {
        JS_FreeValue(ctx, exc);
        return JS_EXCEPTION;
    }
    na[0] = exc;
    for (i = 0; i < argc; i++)
        na[i + 1] = argv[i];
    hr = JS_Call(ctx, fd[1], this_val, argc + 1, na);
    js_free(ctx, (void*)na);
    JS_FreeValue(ctx, exc);
    return hr;
}

static JSValue js_fn_curry_call(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic, JSValue* fd)
{
    int accn = JS_VALUE_GET_INT(fd[0]);
    int arity = JS_VALUE_GET_INT(fd[1]);
    JSValueConst f = fd[2];
    int total = accn + argc, i, j = 0;
    JSValue r;
    (void)this_val;
    (void)magic;
    if (total >= arity) {
        JSValueConst* cv = js_malloc(ctx, sizeof(JSValueConst) * (total ? total : 1));
        if (!cv)
            return JS_EXCEPTION;
        for (i = 0; i < accn; i++)
            cv[j++] = fd[3 + i];
        for (i = 0; i < argc; i++)
            cv[j++] = argv[i];
        r = JS_Call(ctx, f, JS_UNDEFINED, total, cv);
        js_free(ctx, (void*)cv);
        return r;
    } else {
        int dlen = 3 + total;
        JSValueConst* nd;
        if (dlen > 255)
            return JS_ThrowRangeError(ctx, "curry arity too large (max ~252)");
        nd = js_malloc(ctx, sizeof(JSValueConst) * dlen);
        if (!nd)
            return JS_EXCEPTION;
        nd[j++] = JS_NewInt32(ctx, total);
        nd[j++] = JS_NewInt32(ctx, arity);
        nd[j++] = f;
        for (i = 0; i < accn; i++)
            nd[j++] = fd[3 + i];
        for (i = 0; i < argc; i++)
            nd[j++] = argv[i];
        r = JS_NewCFunctionData(ctx, js_fn_curry_call, arity - total, 0, dlen, nd);
        js_free(ctx, (void*)nd);
        return r;
    }
}

static JSValue js_function_ext_chain(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    return js_fn_make_closure(ctx, js_fn_chain_call, 0, magic,
        NULL, 0, this_val, 1, argc, argv);
}

static JSValue js_function_ext_logical(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    return js_fn_make_closure(ctx, js_fn_logical_call, 0, magic,
        NULL, 0, this_val, 1, argc, argv);
}

static JSValue js_function_ext_juxt(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    (void)magic;
    return js_fn_make_closure(ctx, js_fn_juxt_call, 0, 0,
        NULL, 0, this_val, 1, argc, argv);
}

static JSValue js_function_ext_converge(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    (void)magic;
    return js_fn_make_closure(ctx, js_fn_converge_call, 0, 0,
        &this_val, 1, JS_UNDEFINED, 0, argc, argv);
}

static JSValue js_function_ext_useWith(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    (void)magic;
    return js_fn_make_closure(ctx, js_fn_useWith_call, 0, 0,
        &this_val, 1, JS_UNDEFINED, 0, argc, argv);
}

static JSValue js_function_ext_flip(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    (void)argc;
    (void)argv;
    (void)magic;
    return JS_NewCFunctionData(ctx, js_fn_flip_call, 0, 0, 1, (JSValueConst*)&this_val);
}

static JSValue js_function_ext_nary(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    JSValueConst nd[2];
    JSValue nv, r;
    int n;
    if (magic == 0) {
        if (JS_ToInt32(ctx, &n, argc > 0 ? argv[0] : JS_UNDEFINED))
            return JS_EXCEPTION;
    } else {
        n = magic;
    }
    nv = JS_NewInt32(ctx, n);
    nd[0] = this_val;
    nd[1] = nv;
    r = JS_NewCFunctionData(ctx, js_fn_nary_call, n < 0 ? 0 : n, 0, 2, nd);
    JS_FreeValue(ctx, nv);
    return r;
}

static JSValue js_function_ext_once(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    JSValueConst nd[2];
    JSValue cell, r;
    (void)argc;
    (void)argv;
    (void)magic;
    cell = JS_NewArray(ctx);
    if (JS_IsException(cell))
        return cell;
    if (JS_DefinePropertyValueInt64(ctx, cell, 0, JS_FALSE, JS_PROP_C_W_E) < 0 || JS_DefinePropertyValueInt64(ctx, cell, 1, JS_UNDEFINED, JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, cell);
        return JS_EXCEPTION;
    }
    nd[0] = this_val;
    nd[1] = cell;
    r = JS_NewCFunctionData(ctx, js_fn_once_call, 0, 0, 2, nd);
    JS_FreeValue(ctx, cell);
    return r;
}

int64_t date_now(void);

enum { JS_FNT_TIMER = 0,
    JS_FNT_ARGS,
    JS_FNT_THIS,
    JS_FNT_LAST,
    JS_FNT_RESULT };

static JSValue js_fn_timer_global(JSContext* ctx, const char* name)
{
    JSValue g = JS_GetGlobalObject(ctx), f;
    f = JS_GetPropertyStr(ctx, g, name);
    JS_FreeValue(ctx, g);
    if (JS_IsException(f))
        return f;
    if (!JS_IsFunction(ctx, f)) {
        JS_FreeValue(ctx, f);
        return JS_ThrowTypeError(ctx,
            "globalThis.%s is not a function: debounce, throttle and delay need "
            "an event loop to schedule against",
            name);
    }
    return f;
}

static int js_fn_timer_clear(JSContext* ctx, JSValueConst cell)
{
    JSValue id = JS_GetPropertyInt64(ctx, cell, JS_FNT_TIMER), clr, r;
    if (JS_IsException(id))
        return -1;
    if (JS_IsUndefined(id) || JS_IsNull(id)) {
        JS_FreeValue(ctx, id);
        return 0;
    }
    clr = js_fn_timer_global(ctx, "clearTimeout");
    if (JS_IsException(clr)) {
        JS_FreeValue(ctx, id);
        return -1;
    }
    r = JS_Call(ctx, clr, JS_UNDEFINED, 1, (JSValueConst*)&id);
    JS_FreeValue(ctx, clr);
    JS_FreeValue(ctx, id);
    if (JS_IsException(r))
        return -1;
    JS_FreeValue(ctx, r);
    return JS_DefinePropertyValueInt64(ctx, cell, JS_FNT_TIMER, JS_UNDEFINED, JS_PROP_C_W_E) < 0 ? -1 : 0;
}

static int js_fn_timer_arm(JSContext* ctx, JSValueConst cell, JSValueConst cb,
    double ms)
{
    JSValue st = js_fn_timer_global(ctx, "setTimeout"), id;
    JSValueConst args[2];
    JSValue msv;
    if (JS_IsException(st))
        return -1;
    msv = JS_NewFloat64(ctx, ms);
    args[0] = cb;
    args[1] = msv;
    id = JS_Call(ctx, st, JS_UNDEFINED, 2, args);
    JS_FreeValue(ctx, st);
    JS_FreeValue(ctx, msv);
    if (JS_IsException(id))
        return -1;
    return JS_DefinePropertyValueInt64(ctx, cell, JS_FNT_TIMER, id, JS_PROP_C_W_E) < 0 ? -1 : 0;
}

static int js_fn_timer_save(JSContext* ctx, JSValueConst cell,
    JSValueConst this_val, int argc, JSValueConst* argv)
{
    JSValue a = JS_NewArray(ctx);
    int i;
    if (JS_IsException(a))
        return -1;
    for (i = 0; i < argc; i++)
        if (JS_DefinePropertyValueInt64(ctx, a, i, JS_DupValue(ctx, argv[i]), JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, a);
            return -1;
        }
    if (JS_DefinePropertyValueInt64(ctx, cell, JS_FNT_ARGS, a, JS_PROP_C_W_E) < 0)
        return -1;
    return JS_DefinePropertyValueInt64(ctx, cell, JS_FNT_THIS,
               JS_DupValue(ctx, this_val), JS_PROP_C_W_E)
            < 0
        ? -1
        : 0;
}

static JSValue js_fn_timer_invoke(JSContext* ctx, JSValueConst f,
    JSValueConst cell)
{
    JSValue a, thisv, r = JS_UNDEFINED;
    int64_t n = 0, i;
    JSValue* argv = NULL;

    a = JS_GetPropertyInt64(ctx, cell, JS_FNT_ARGS);
    if (JS_IsException(a))
        return JS_EXCEPTION;
    if (JS_IsUndefined(a)) {
        JS_FreeValue(ctx, a);
        return JS_UNDEFINED;
    }
    thisv = JS_GetPropertyInt64(ctx, cell, JS_FNT_THIS);
    if (JS_IsException(thisv)) {
        JS_FreeValue(ctx, a);
        return JS_EXCEPTION;
    }
    if (js_get_length64(ctx, &n, a))
        goto fail;
    if (n > JS_MAX_LOCAL_VARS) {
        JS_ThrowRangeError(ctx, "too many arguments");
        goto fail;
    }
    if (n > 0) {
        argv = js_malloc(ctx, sizeof(JSValue) * (size_t)n);
        if (!argv)
            goto fail;
        for (i = 0; i < n; i++) {
            argv[i] = JS_GetPropertyInt64(ctx, a, i);
            if (JS_IsException(argv[i])) {
                while (i-- > 0)
                    JS_FreeValue(ctx, argv[i]);
                js_free(ctx, argv);
                argv = NULL;
                goto fail;
            }
        }
    }
    if (JS_DefinePropertyValueInt64(ctx, cell, JS_FNT_ARGS, JS_UNDEFINED, JS_PROP_C_W_E) < 0 || JS_DefinePropertyValueInt64(ctx, cell, JS_FNT_THIS, JS_UNDEFINED, JS_PROP_C_W_E) < 0)
        goto fail;
    r = JS_Call(ctx, f, thisv, (int)n, (JSValueConst*)argv);
    for (i = 0; i < n; i++)
        JS_FreeValue(ctx, argv[i]);
    js_free(ctx, argv);
    JS_FreeValue(ctx, a);
    JS_FreeValue(ctx, thisv);
    if (JS_IsException(r))
        return JS_EXCEPTION;
    if (JS_DefinePropertyValueInt64(ctx, cell, JS_FNT_RESULT, JS_DupValue(ctx, r), JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, r);
        return JS_EXCEPTION;
    }
    return r;
fail:
    if (argv) {
        for (i = 0; i < n; i++)
            JS_FreeValue(ctx, argv[i]);
        js_free(ctx, argv);
    }
    JS_FreeValue(ctx, a);
    JS_FreeValue(ctx, thisv);
    return JS_EXCEPTION;
}

static JSValue js_fn_timer_fire(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic,
    JSValue* fd)
{
    JSValue r;
    (void)this_val;
    (void)argc;
    (void)argv;
    (void)magic;
    if (JS_DefinePropertyValueInt64(ctx, fd[1], JS_FNT_TIMER, JS_UNDEFINED, JS_PROP_C_W_E) < 0)
        return JS_EXCEPTION;
    if (JS_DefinePropertyValueInt64(ctx, fd[1], JS_FNT_LAST,
            JS_NewFloat64(ctx, (double)date_now()), JS_PROP_C_W_E)
        < 0)
        return JS_EXCEPTION;
    r = js_fn_timer_invoke(ctx, fd[0], fd[1]);
    if (JS_IsException(r))
        return JS_EXCEPTION;
    JS_FreeValue(ctx, r);
    return JS_UNDEFINED;
}

static JSValue js_fn_debounce_call(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic,
    JSValue* fd)
{
    JSValue cb, msv;
    double ms;
    (void)magic;
    if (js_fn_timer_clear(ctx, fd[1]))
        return JS_EXCEPTION;
    if (js_fn_timer_save(ctx, fd[1], this_val, argc, argv))
        return JS_EXCEPTION;
    msv = JS_GetPropertyInt64(ctx, fd[2], 0);
    if (JS_ToFloat64(ctx, &ms, msv)) {
        JS_FreeValue(ctx, msv);
        return JS_EXCEPTION;
    }
    JS_FreeValue(ctx, msv);
    cb = JS_NewCFunctionData(ctx, js_fn_timer_fire, 0, 0, 2, (JSValueConst*)fd);
    if (JS_IsException(cb))
        return JS_EXCEPTION;
    if (js_fn_timer_arm(ctx, fd[1], cb, ms)) {
        JS_FreeValue(ctx, cb);
        return JS_EXCEPTION;
    }
    JS_FreeValue(ctx, cb);
    return JS_UNDEFINED;
}

static JSValue js_fn_throttle_call(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic,
    JSValue* fd)
{
    JSValue lastv, msv, timer, cb, r;
    double ms, last, now = (double)date_now();
    (void)magic;

    msv = JS_GetPropertyInt64(ctx, fd[2], 0);
    if (JS_ToFloat64(ctx, &ms, msv)) {
        JS_FreeValue(ctx, msv);
        return JS_EXCEPTION;
    }
    JS_FreeValue(ctx, msv);
    lastv = JS_GetPropertyInt64(ctx, fd[1], JS_FNT_LAST);
    if (JS_IsException(lastv))
        return JS_EXCEPTION;
    if (JS_ToFloat64(ctx, &last, lastv)) {
        JS_FreeValue(ctx, lastv);
        return JS_EXCEPTION;
    }
    JS_FreeValue(ctx, lastv);

    if (now - last >= ms) {
        if (JS_DefinePropertyValueInt64(ctx, fd[1], JS_FNT_LAST, JS_NewFloat64(ctx, now), JS_PROP_C_W_E) < 0)
            return JS_EXCEPTION;
        if (js_fn_timer_save(ctx, fd[1], this_val, argc, argv))
            return JS_EXCEPTION;
        return js_fn_timer_invoke(ctx, fd[0], fd[1]);
    }
    if (js_fn_timer_save(ctx, fd[1], this_val, argc, argv))
        return JS_EXCEPTION;
    timer = JS_GetPropertyInt64(ctx, fd[1], JS_FNT_TIMER);
    if (JS_IsException(timer))
        return JS_EXCEPTION;
    if (JS_IsUndefined(timer)) {
        cb = JS_NewCFunctionData(ctx, js_fn_timer_fire, 0, 0, 2, (JSValueConst*)fd);
        if (JS_IsException(cb)) {
            JS_FreeValue(ctx, timer);
            return JS_EXCEPTION;
        }
        if (js_fn_timer_arm(ctx, fd[1], cb, ms - (now - last))) {
            JS_FreeValue(ctx, cb);
            JS_FreeValue(ctx, timer);
            return JS_EXCEPTION;
        }
        JS_FreeValue(ctx, cb);
    }
    JS_FreeValue(ctx, timer);
    r = JS_GetPropertyInt64(ctx, fd[1], JS_FNT_RESULT);
    return r;
}

static JSValue js_fn_timer_cancel(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic,
    JSValue* fd)
{
    (void)this_val;
    (void)argc;
    (void)argv;
    (void)magic;
    if (js_fn_timer_clear(ctx, fd[0]))
        return JS_EXCEPTION;
    if (JS_DefinePropertyValueInt64(ctx, fd[0], JS_FNT_ARGS, JS_UNDEFINED, JS_PROP_C_W_E) < 0 || JS_DefinePropertyValueInt64(ctx, fd[0], JS_FNT_THIS, JS_UNDEFINED, JS_PROP_C_W_E) < 0)
        return JS_EXCEPTION;
    return JS_UNDEFINED;
}

static JSValue js_fn_timer_flush(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic,
    JSValue* fd)
{
    (void)this_val;
    (void)argc;
    (void)argv;
    (void)magic;
    if (js_fn_timer_clear(ctx, fd[1]))
        return JS_EXCEPTION;
    if (JS_DefinePropertyValueInt64(ctx, fd[1], JS_FNT_LAST,
            JS_NewFloat64(ctx, (double)date_now()), JS_PROP_C_W_E)
        < 0)
        return JS_EXCEPTION;
    return js_fn_timer_invoke(ctx, fd[0], fd[1]);
}

static JSValue js_fn_timer_cell(JSContext* ctx, double last)
{
    JSValue cell = JS_NewArray(ctx);
    if (JS_IsException(cell))
        return cell;
    if (JS_DefinePropertyValueInt64(ctx, cell, JS_FNT_TIMER, JS_UNDEFINED, JS_PROP_C_W_E) < 0 || JS_DefinePropertyValueInt64(ctx, cell, JS_FNT_ARGS, JS_UNDEFINED, JS_PROP_C_W_E) < 0 || JS_DefinePropertyValueInt64(ctx, cell, JS_FNT_THIS, JS_UNDEFINED, JS_PROP_C_W_E) < 0 || JS_DefinePropertyValueInt64(ctx, cell, JS_FNT_LAST, JS_NewFloat64(ctx, last), JS_PROP_C_W_E) < 0 || JS_DefinePropertyValueInt64(ctx, cell, JS_FNT_RESULT, JS_UNDEFINED, JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, cell);
        return JS_EXCEPTION;
    }
    return cell;
}

static JSValue js_function_ext_timed(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    JSValue cell, msbox, wrapper, m;
    JSValueConst nd[3], cd[2];
    double ms = 0;

    if (argc > 0 && JS_ToFloat64(ctx, &ms, argv[0]))
        return JS_EXCEPTION;
    if (!(ms >= 0))
        return JS_ThrowRangeError(ctx, "the delay must be a non-negative number");
    cell = js_fn_timer_cell(ctx, magic ? -1e18 : 0);
    if (JS_IsException(cell))
        return cell;
    msbox = JS_NewArray(ctx);
    if (JS_IsException(msbox)) {
        JS_FreeValue(ctx, cell);
        return msbox;
    }
    if (JS_DefinePropertyValueInt64(ctx, msbox, 0, JS_NewFloat64(ctx, ms), JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, cell);
        JS_FreeValue(ctx, msbox);
        return JS_EXCEPTION;
    }
    nd[0] = this_val;
    nd[1] = cell;
    nd[2] = msbox;
    wrapper = JS_NewCFunctionData(ctx,
        magic ? js_fn_throttle_call : js_fn_debounce_call, 0, 0, 3, nd);
    if (JS_IsException(wrapper))
        goto done;

    cd[0] = cell;
    m = JS_NewCFunctionData(ctx, js_fn_timer_cancel, 0, 0, 1, cd);
    if (JS_IsException(m)) {
        JS_FreeValue(ctx, wrapper);
        wrapper = JS_EXCEPTION;
        goto done;
    }
    JS_SetPropertyStr(ctx, wrapper, "cancel", m);

    cd[0] = this_val;
    cd[1] = cell;
    m = JS_NewCFunctionData(ctx, js_fn_timer_flush, 0, 0, 2, cd);
    if (JS_IsException(m)) {
        JS_FreeValue(ctx, wrapper);
        wrapper = JS_EXCEPTION;
        goto done;
    }
    JS_SetPropertyStr(ctx, wrapper, "flush", m);
done:
    JS_FreeValue(ctx, cell);
    JS_FreeValue(ctx, msbox);
    return wrapper;
}

static JSValue js_function_ext_delay(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    JSValue cell, cb, handle, m;
    JSValueConst nd[2];
    double ms = 0;
    int i;
    (void)magic;

    if (argc > 0 && JS_ToFloat64(ctx, &ms, argv[0]))
        return JS_EXCEPTION;
    if (!(ms >= 0))
        return JS_ThrowRangeError(ctx, "the delay must be a non-negative number");
    cell = js_fn_timer_cell(ctx, 0);
    if (JS_IsException(cell))
        return cell;
    {
        JSValue a = JS_NewArray(ctx);
        if (JS_IsException(a)) {
            JS_FreeValue(ctx, cell);
            return a;
        }
        for (i = 1; i < argc; i++)
            if (JS_DefinePropertyValueInt64(ctx, a, i - 1, JS_DupValue(ctx, argv[i]), JS_PROP_C_W_E) < 0) {
                JS_FreeValue(ctx, a);
                JS_FreeValue(ctx, cell);
                return JS_EXCEPTION;
            }
        if (JS_DefinePropertyValueInt64(ctx, cell, JS_FNT_ARGS, a, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, cell);
            return JS_EXCEPTION;
        }
    }
    nd[0] = this_val;
    nd[1] = cell;
    cb = JS_NewCFunctionData(ctx, js_fn_timer_fire, 0, 0, 2, nd);
    if (JS_IsException(cb)) {
        JS_FreeValue(ctx, cell);
        return cb;
    }
    if (js_fn_timer_arm(ctx, cell, cb, ms)) {
        JS_FreeValue(ctx, cb);
        JS_FreeValue(ctx, cell);
        return JS_EXCEPTION;
    }
    JS_FreeValue(ctx, cb);
    handle = JS_NewObject(ctx);
    if (JS_IsException(handle)) {
        JS_FreeValue(ctx, cell);
        return handle;
    }
    m = JS_NewCFunctionData(ctx, js_fn_timer_cancel, 0, 0, 1, (JSValueConst*)&cell);
    if (JS_IsException(m)) {
        JS_FreeValue(ctx, handle);
        JS_FreeValue(ctx, cell);
        return JS_EXCEPTION;
    }
    JS_SetPropertyStr(ctx, handle, "cancel", m);
    JS_FreeValue(ctx, cell);
    return handle;
}

static JSValue js_fn_memoize_call(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic,
    JSValue* fd)
{
    JSValueConst f = fd[0], cache = fd[1], keyfn = fd[2];
    JSValueConst mget = fd[3], mset = fd[4], mhas = fd[5];
    JSValue key, got, has, r;
    (void)magic;

    if (JS_IsFunction(ctx, keyfn)) {
        key = JS_Call(ctx, keyfn, this_val, argc, argv);
        if (JS_IsException(key))
            return JS_EXCEPTION;
    } else {
        if (argc > 1)
            return JS_ThrowTypeError(ctx,
                "memoize() keys on the first argument only; pass a key function "
                "-- memoize(fn) -- for a call with %d arguments",
                argc);
        key = JS_DupValue(ctx, argc > 0 ? argv[0] : JS_UNDEFINED);
    }
    got = JS_Call(ctx, mget, cache, 1, (JSValueConst*)&key);
    if (JS_IsException(got)) {
        JS_FreeValue(ctx, key);
        return JS_EXCEPTION;
    }
    if (!JS_IsUndefined(got)) {
        JS_FreeValue(ctx, key);
        return got;
    }
    JS_FreeValue(ctx, got);
    has = JS_Call(ctx, mhas, cache, 1, (JSValueConst*)&key);
    if (JS_IsException(has)) {
        JS_FreeValue(ctx, key);
        return JS_EXCEPTION;
    }
    if (JS_ToBool(ctx, has)) {
        JS_FreeValue(ctx, has);
        JS_FreeValue(ctx, key);
        return JS_UNDEFINED;
    }
    JS_FreeValue(ctx, has);
    r = JS_Call(ctx, f, this_val, argc, argv);
    if (JS_IsException(r)) {
        JS_FreeValue(ctx, key);
        return JS_EXCEPTION;
    }
    {
        JSValueConst sa[2];
        JSValue sr;
        sa[0] = key;
        sa[1] = r;
        sr = JS_Call(ctx, mset, cache, 2, sa);
        JS_FreeValue(ctx, key);
        if (JS_IsException(sr)) {
            JS_FreeValue(ctx, r);
            return JS_EXCEPTION;
        }
        JS_FreeValue(ctx, sr);
    }
    return r;
}

static JSValue js_function_ext_memoize(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    JSValue g, mapctor, cache, wrapper;
    JSValue mget = JS_UNDEFINED, mset = JS_UNDEFINED, mhas = JS_UNDEFINED;
    JSValueConst nd[6];
    (void)magic;

    g = JS_GetGlobalObject(ctx);
    mapctor = JS_GetPropertyStr(ctx, g, "Map");
    JS_FreeValue(ctx, g);
    if (JS_IsException(mapctor))
        return mapctor;
    cache = JS_CallConstructor(ctx, mapctor, 0, NULL);
    JS_FreeValue(ctx, mapctor);
    if (JS_IsException(cache))
        return cache;
    mget = JS_GetPropertyStr(ctx, cache, "get");
    mset = JS_GetPropertyStr(ctx, cache, "set");
    mhas = JS_GetPropertyStr(ctx, cache, "has");
    if (JS_IsException(mget) || JS_IsException(mset) || JS_IsException(mhas)) {
        JS_FreeValue(ctx, cache);
        JS_FreeValue(ctx, mget);
        JS_FreeValue(ctx, mset);
        JS_FreeValue(ctx, mhas);
        return JS_EXCEPTION;
    }
    nd[0] = this_val;
    nd[1] = cache;
    nd[2] = argc > 0 ? argv[0] : JS_UNDEFINED;
    nd[3] = mget;
    nd[4] = mset;
    nd[5] = mhas;
    wrapper = JS_NewCFunctionData(ctx, js_fn_memoize_call, 0, 0, 6, nd);
    JS_FreeValue(ctx, cache);
    JS_FreeValue(ctx, mget);
    JS_FreeValue(ctx, mset);
    JS_FreeValue(ctx, mhas);
    return wrapper;
}

static JSValue js_function_ext_partial(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    return js_fn_make_closure(ctx, js_fn_partial_call, 0, magic,
        &this_val, 1, JS_UNDEFINED, 0, argc, argv);
}

static JSValue js_function_ext_ifElse(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    JSValueConst nd[3];
    (void)magic;
    nd[0] = this_val;
    nd[1] = argc > 0 ? argv[0] : JS_UNDEFINED;
    nd[2] = argc > 1 ? argv[1] : JS_UNDEFINED;
    return JS_NewCFunctionData(ctx, js_fn_ifElse_call, 0, 0, 3, nd);
}

static JSValue js_function_ext_when(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    JSValueConst nd[2];
    nd[0] = this_val;
    nd[1] = argc > 0 ? argv[0] : JS_UNDEFINED;
    return JS_NewCFunctionData(ctx, js_fn_when_call, 0, magic, 2, nd);
}

static JSValue js_function_ext_tryCatch(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    JSValueConst nd[2];
    (void)magic;
    nd[0] = this_val;
    nd[1] = argc > 0 ? argv[0] : JS_UNDEFINED;
    return JS_NewCFunctionData(ctx, js_fn_tryCatch_call, 0, 0, 2, nd);
}

static JSValue js_function_ext_curry(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    JSValueConst nd[3];
    JSValue r;
    int n;
    if (magic) {
        if (JS_ToInt32(ctx, &n, argc > 0 ? argv[0] : JS_UNDEFINED))
            return JS_EXCEPTION;
    } else {
        JSValue lv = JS_GetProperty(ctx, this_val, JS_ATOM_length);
        if (JS_IsException(lv))
            return JS_EXCEPTION;
        if (JS_ToInt32(ctx, &n, lv)) {
            JS_FreeValue(ctx, lv);
            return JS_EXCEPTION;
        }
        JS_FreeValue(ctx, lv);
    }
    if (n < 0)
        n = 0;
    nd[0] = JS_NewInt32(ctx, 0);
    nd[1] = JS_NewInt32(ctx, n);
    nd[2] = this_val;
    r = JS_NewCFunctionData(ctx, js_fn_curry_call, n, 0, 3, nd);
    return r;
}

static JSValue js_fn_o_call(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic, JSValue* fd)
{
    JSValueConst f = fd[0], g = fd[1];
    JSValue r;
    if (magic == 0) {
        JSValueConst x = argc > 0 ? argv[0] : JS_UNDEFINED;
        JSValue gx = JS_Call(ctx, g, this_val, 1, (JSValueConst*)&x);
        if (JS_IsException(gx))
            return gx;
        r = JS_Call(ctx, f, this_val, 1, (JSValueConst*)&gx);
        JS_FreeValue(ctx, gx);
    } else {
        JSValueConst a = argc > 0 ? argv[0] : JS_UNDEFINED;
        JSValueConst b = argc > 1 ? argv[1] : JS_UNDEFINED;
        JSValue ga = JS_Call(ctx, g, this_val, 1, (JSValueConst*)&a), gb, args2[2];
        if (JS_IsException(ga))
            return ga;
        gb = JS_Call(ctx, g, this_val, 1, (JSValueConst*)&b);
        if (JS_IsException(gb)) {
            JS_FreeValue(ctx, ga);
            return gb;
        }
        args2[0] = ga;
        args2[1] = gb;
        r = JS_Call(ctx, f, this_val, 2, (JSValueConst*)args2);
        JS_FreeValue(ctx, ga);
        JS_FreeValue(ctx, gb);
    }
    return r;
}

static JSValue js_fn_unapply_call(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic, JSValue* fd)
{
    JSValue arr, r;
    int i;
    (void)magic;
    arr = JS_NewArray(ctx);
    if (JS_IsException(arr))
        return arr;
    for (i = 0; i < argc; i++)
        if (JS_DefinePropertyValueInt64(ctx, arr, i, JS_DupValue(ctx, argv[i]), JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
    r = JS_Call(ctx, fd[0], this_val, 1, (JSValueConst*)&arr);
    JS_FreeValue(ctx, arr);
    return r;
}

static JSValue js_fn_comparator_call(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic, JSValue* fd)
{
    JSValueConst a = argc > 0 ? argv[0] : JS_UNDEFINED;
    JSValueConst b = argc > 1 ? argv[1] : JS_UNDEFINED;
    JSValueConst ab[2], ba[2];
    JSValue r;
    int t;
    (void)magic;
    ab[0] = a;
    ab[1] = b;
    r = JS_Call(ctx, fd[0], JS_UNDEFINED, 2, ab);
    if (JS_IsException(r))
        return r;
    t = JS_ToBool(ctx, r);
    JS_FreeValue(ctx, r);
    if (t)
        return JS_NewInt32(ctx, -1);
    ba[0] = b;
    ba[1] = a;
    r = JS_Call(ctx, fd[0], JS_UNDEFINED, 2, ba);
    if (JS_IsException(r))
        return r;
    t = JS_ToBool(ctx, r);
    JS_FreeValue(ctx, r);
    return JS_NewInt32(ctx, t ? 1 : 0);
}

#define FN_UNTIL_MAX 10000000

static JSValue js_fn_until_call(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic, JSValue* fd)
{
    JSValue x = JS_DupValue(ctx, argc > 0 ? argv[0] : JS_UNDEFINED);
    int64_t i;
    (void)magic;
    for (i = 0; i < FN_UNTIL_MAX; i++) {
        JSValue p = JS_Call(ctx, fd[0], JS_UNDEFINED, 1, (JSValueConst*)&x), nx;
        int done;
        if (JS_IsException(p)) {
            JS_FreeValue(ctx, x);
            return p;
        }
        done = JS_ToBool(ctx, p);
        JS_FreeValue(ctx, p);
        if (done)
            return x;
        nx = JS_Call(ctx, fd[1], JS_UNDEFINED, 1, (JSValueConst*)&x);
        JS_FreeValue(ctx, x);
        if (JS_IsException(nx))
            return nx;
        x = nx;
    }
    JS_FreeValue(ctx, x);
    return JS_ThrowRangeError(ctx, "until: iteration cap exceeded (predicate never satisfied?)");
}

static JSValue js_fn_thunkify_apply(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic, JSValue* fd)
{
    JSValueConst f = fd[0];
    (void)this_val;
    (void)magic;
    return js_fn_make_closure(ctx, js_fn_partial_call, 0, 0, &f, 1, JS_UNDEFINED, 0, argc, argv);
}

static JSValue js_function_ext_o(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    JSValueConst nd[2];
    nd[0] = this_val;
    nd[1] = argc > 0 ? argv[0] : JS_UNDEFINED;
    return JS_NewCFunctionData(ctx, js_fn_o_call, 0, magic, 2, nd);
}

static JSValue js_function_ext_unapply(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    (void)argc;
    (void)argv;
    (void)magic;
    return JS_NewCFunctionData(ctx, js_fn_unapply_call, 0, 0, 1, (JSValueConst*)&this_val);
}

static JSValue js_function_ext_comparator(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    (void)argc;
    (void)argv;
    (void)magic;
    return JS_NewCFunctionData(ctx, js_fn_comparator_call, 2, 0, 1, (JSValueConst*)&this_val);
}

static JSValue js_function_ext_until(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    JSValueConst nd[2];
    (void)magic;
    nd[0] = this_val;
    nd[1] = argc > 0 ? argv[0] : JS_UNDEFINED;
    return JS_NewCFunctionData(ctx, js_fn_until_call, 1, 0, 2, nd);
}

static JSValue js_function_ext_thunkify(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    (void)argc;
    (void)argv;
    (void)magic;
    return JS_NewCFunctionData(ctx, js_fn_thunkify_apply, 0, 0, 1, (JSValueConst*)&this_val);
}

static JSValue js_fn_always_call(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic, JSValue* fd)
{
    (void)this_val;
    (void)argc;
    (void)argv;
    (void)magic;
    return JS_DupValue(ctx, fd[0]);
}

static JSValue js_fn_cond_call(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic, JSValue* fd)
{
    JSValueConst pairs = fd[0];
    int64_t n, i;
    (void)magic;
    if (js_get_length64(ctx, &n, pairs))
        return JS_EXCEPTION;
    for (i = 0; i < n; i++) {
        JSValue pair, pred, xf, p;
        int b;
        pair = JS_GetPropertyInt64(ctx, pairs, i);
        if (JS_IsException(pair))
            return JS_EXCEPTION;
        pred = JS_GetPropertyInt64(ctx, pair, 0);
        if (JS_IsException(pred)) {
            JS_FreeValue(ctx, pair);
            return JS_EXCEPTION;
        }
        p = JS_Call(ctx, pred, this_val, argc, argv);
        JS_FreeValue(ctx, pred);
        if (JS_IsException(p)) {
            JS_FreeValue(ctx, pair);
            return JS_EXCEPTION;
        }
        b = JS_ToBool(ctx, p);
        JS_FreeValue(ctx, p);
        if (b) {
            xf = JS_GetPropertyInt64(ctx, pair, 1);
            JS_FreeValue(ctx, pair);
            if (JS_IsException(xf))
                return JS_EXCEPTION;
            {
                JSValue r = JS_Call(ctx, xf, this_val, argc, argv);
                JS_FreeValue(ctx, xf);
                return r;
            }
        }
        JS_FreeValue(ctx, pair);
    }
    return JS_UNDEFINED;
}

static JSValue js_fn_uncurryN_call(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic, JSValue* fd)
{
    int depth = JS_VALUE_GET_INT(fd[0]);
    JSValue value = JS_DupValue(ctx, fd[1]);
    int cur = 1, idx = 0;
    (void)magic;
    while (cur <= depth && JS_IsFunction(ctx, value)) {
        int end, n;
        JSValue nv;
        if (cur == depth) {
            end = argc;
        } else {
            JSValue lv = JS_GetProperty(ctx, value, JS_ATOM_length);
            int32_t fl;
            if (JS_IsException(lv)) {
                JS_FreeValue(ctx, value);
                return JS_EXCEPTION;
            }
            if (JS_ToInt32(ctx, &fl, lv)) {
                JS_FreeValue(ctx, lv);
                JS_FreeValue(ctx, value);
                return JS_EXCEPTION;
            }
            JS_FreeValue(ctx, lv);
            end = idx + (fl < 0 ? 0 : fl);
        }
        if (end > argc)
            end = argc;
        if (end < idx)
            end = idx;
        n = end - idx;
        nv = JS_Call(ctx, value, this_val, n, argv + idx);
        JS_FreeValue(ctx, value);
        if (JS_IsException(nv))
            return JS_EXCEPTION;
        value = nv;
        cur++;
        idx = end;
    }
    return value;
}

#define FN_LIFT_MAX 10000000

static JSValue js_fn_lift_call(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic, JSValue* fd)
{
    int arity = JS_VALUE_GET_INT(fd[0]);
    JSValueConst fn = fd[1];
    JSValue result = JS_UNDEFINED, ret = JS_EXCEPTION;
    JSValue *lists = NULL, *tuple = NULL;
    int64_t *lens = NULL, *odom = NULL, total = 1;
    int i;
    int64_t out = 0;
    (void)this_val;
    (void)magic;

    if (arity <= 0) {
        JSValue r, arr;
        r = JS_Call(ctx, fn, JS_UNDEFINED, 0, NULL);
        if (JS_IsException(r))
            return JS_EXCEPTION;
        arr = JS_NewArray(ctx);
        if (JS_IsException(arr)) {
            JS_FreeValue(ctx, r);
            return JS_EXCEPTION;
        }
        if (JS_DefinePropertyValueInt64(ctx, arr, 0, r, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
        return arr;
    }
    lists = js_mallocz(ctx, sizeof(JSValue) * arity);
    lens = js_mallocz(ctx, sizeof(int64_t) * arity);
    odom = js_mallocz(ctx, sizeof(int64_t) * arity);
    tuple = js_mallocz(ctx, sizeof(JSValue) * arity);
    if (!lists || !lens || !odom || !tuple) {
        JS_ThrowOutOfMemory(ctx);
        goto done;
    }
    for (i = 0; i < arity; i++)
        lists[i] = JS_UNDEFINED;
    for (i = 0; i < arity; i++) {
        lists[i] = JS_ToObject(ctx, i < argc ? argv[i] : JS_UNDEFINED);
        if (JS_IsException(lists[i])) {
            lists[i] = JS_UNDEFINED;
            goto done;
        }
        if (js_get_length64(ctx, &lens[i], lists[i]))
            goto done;
        if (lens[i] == 0) {
            total = 0;
            break;
        }
        if (total > FN_LIFT_MAX / lens[i]) {
            JS_ThrowRangeError(ctx, "lift: product of list lengths too large");
            goto done;
        }
        total *= lens[i];
    }
    result = JS_NewArray(ctx);
    if (JS_IsException(result)) {
        result = JS_UNDEFINED;
        goto done;
    }
    while (total > 0) {
        JSValue r;
        int filled = 0;
        for (i = 0; i < arity; i++) {
            tuple[i] = JS_GetPropertyInt64(ctx, lists[i], odom[i]);
            if (JS_IsException(tuple[i]))
                goto tuple_fail;
            filled = i + 1;
        }
        r = JS_Call(ctx, fn, JS_UNDEFINED, arity, (JSValueConst*)tuple);
        for (i = 0; i < arity; i++)
            JS_FreeValue(ctx, tuple[i]);
        if (JS_IsException(r))
            goto done;
        if (JS_DefinePropertyValueInt64(ctx, result, out++, r, JS_PROP_C_W_E) < 0)
            goto done;
        for (i = arity - 1; i >= 0; i--) {
            if (++odom[i] < lens[i])
                break;
            odom[i] = 0;
            if (i == 0) {
                total = 0;
            }
        }
        continue;
    tuple_fail:
        for (i = 0; i < filled; i++)
            JS_FreeValue(ctx, tuple[i]);
        goto done;
    }
    ret = result;
    result = JS_UNDEFINED;
done:
    if (lists) {
        for (i = 0; i < arity; i++)
            JS_FreeValue(ctx, lists[i]);
        js_free(ctx, lists);
    }
    js_free(ctx, lens);
    js_free(ctx, odom);
    js_free(ctx, tuple);
    JS_FreeValue(ctx, result);
    return ret;
}

static JSValue js_fn_ap_s_call(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic, JSValue* fd)
{
    JSValueConst f = fd[0], g = fd[1];
    JSValueConst x = argc > 0 ? argv[0] : JS_UNDEFINED;
    JSValue fx, gx, r;
    (void)this_val;
    (void)magic;
    fx = JS_Call(ctx, f, JS_UNDEFINED, 1, (JSValueConst*)&x);
    if (JS_IsException(fx))
        return fx;
    gx = JS_Call(ctx, g, JS_UNDEFINED, 1, (JSValueConst*)&x);
    if (JS_IsException(gx)) {
        JS_FreeValue(ctx, fx);
        return gx;
    }
    r = JS_Call(ctx, fx, JS_UNDEFINED, 1, (JSValueConst*)&gx);
    JS_FreeValue(ctx, fx);
    JS_FreeValue(ctx, gx);
    return r;
}

static JSValue js_function_static_plain(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    JSValueConst a0 = argc > 0 ? argv[0] : JS_UNDEFINED;
    (void)this_val;
    switch (magic) {
    case 0:
        return JS_DupValue(ctx, a0);
    case 1: {
        JSValue arr = JS_NewArray(ctx);
        if (JS_IsException(arr))
            return arr;
        if (JS_DefinePropertyValueInt64(ctx, arr, 0, JS_DupValue(ctx, a0), JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
        return arr;
    }
    case 2:
        return JS_NewBool(ctx, !JS_ToBool(ctx, a0));
    case 3: {
        double d;
        if (JS_ToFloat64(ctx, &d, a0))
            return JS_EXCEPTION;
        return JS_NewFloat64(ctx, -d);
    }
    default:
        return JS_Call(ctx, argc > 1 ? argv[1] : JS_UNDEFINED, JS_UNDEFINED, 1, (JSValueConst*)&a0);
    }
}

static JSValue js_function_static_always(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    JSValueConst x = argc > 0 ? argv[0] : JS_UNDEFINED;
    (void)this_val;
    (void)magic;
    return JS_NewCFunctionData(ctx, js_fn_always_call, 0, 0, 1, (JSValueConst*)&x);
}

static JSValue js_function_static_cond(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    JSValueConst pairs = argc > 0 ? argv[0] : JS_UNDEFINED;
    (void)this_val;
    (void)magic;
    return JS_NewCFunctionData(ctx, js_fn_cond_call, 0, 0, 1, (JSValueConst*)&pairs);
}

static JSValue js_function_static_uncurryN(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    JSValueConst nd[2];
    JSValue nv, r;
    int depth;
    (void)this_val;
    (void)magic;
    if (JS_ToInt32(ctx, &depth, argc > 0 ? argv[0] : JS_UNDEFINED))
        return JS_EXCEPTION;
    if (depth < 0)
        depth = 0;
    nv = JS_NewInt32(ctx, depth);
    nd[0] = nv;
    nd[1] = argc > 1 ? argv[1] : JS_UNDEFINED;
    r = JS_NewCFunctionData(ctx, js_fn_uncurryN_call, depth, 0, 2, nd);
    JS_FreeValue(ctx, nv);
    return r;
}

static JSValue js_function_static_lift(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    JSValueConst fn, nd[2];
    JSValue nv, r;
    int arity;
    (void)this_val;
    if (magic == 1) {
        if (JS_ToInt32(ctx, &arity, argc > 0 ? argv[0] : JS_UNDEFINED))
            return JS_EXCEPTION;
        fn = argc > 1 ? argv[1] : JS_UNDEFINED;
    } else {
        JSValue lv;
        fn = argc > 0 ? argv[0] : JS_UNDEFINED;
        lv = JS_GetProperty(ctx, fn, JS_ATOM_length);
        if (JS_IsException(lv))
            return JS_EXCEPTION;
        if (JS_ToInt32(ctx, &arity, lv)) {
            JS_FreeValue(ctx, lv);
            return JS_EXCEPTION;
        }
        JS_FreeValue(ctx, lv);
    }
    if (arity < 0)
        arity = 0;
    nv = JS_NewInt32(ctx, arity);
    nd[0] = nv;
    nd[1] = fn;
    r = JS_NewCFunctionData(ctx, js_fn_lift_call, arity, 0, 2, nd);
    JS_FreeValue(ctx, nv);
    return r;
}

static JSValue js_function_static_ap(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    JSValueConst applyF = argc > 0 ? argv[0] : JS_UNDEFINED;
    JSValueConst applyX = argc > 1 ? argv[1] : JS_UNDEFINED;
    JSValue fns = JS_UNDEFINED, xs = JS_UNDEFINED, result = JS_UNDEFINED, ret = JS_EXCEPTION;
    int64_t nf, nx, fi, xi, w = 0;
    (void)this_val;
    (void)magic;

    if (JS_IsFunction(ctx, applyF)) {
        JSValueConst nd[2];
        nd[0] = applyF;
        nd[1] = applyX;
        return JS_NewCFunctionData(ctx, js_fn_ap_s_call, 1, 0, 2, nd);
    }
    fns = JS_ToObject(ctx, applyF);
    if (JS_IsException(fns)) {
        fns = JS_UNDEFINED;
        goto done;
    }
    xs = JS_ToObject(ctx, applyX);
    if (JS_IsException(xs)) {
        xs = JS_UNDEFINED;
        goto done;
    }
    if (js_get_length64(ctx, &nf, fns) || js_get_length64(ctx, &nx, xs))
        goto done;
    result = JS_NewArray(ctx);
    if (JS_IsException(result)) {
        result = JS_UNDEFINED;
        goto done;
    }
    for (fi = 0; fi < nf; fi++) {
        JSValue f = JS_GetPropertyInt64(ctx, fns, fi);
        if (JS_IsException(f))
            goto done;
        for (xi = 0; xi < nx; xi++) {
            JSValue x = JS_GetPropertyInt64(ctx, xs, xi), r;
            if (JS_IsException(x)) {
                JS_FreeValue(ctx, f);
                goto done;
            }
            r = JS_Call(ctx, f, JS_UNDEFINED, 1, (JSValueConst*)&x);
            JS_FreeValue(ctx, x);
            if (JS_IsException(r)) {
                JS_FreeValue(ctx, f);
                goto done;
            }
            if (JS_DefinePropertyValueInt64(ctx, result, w++, r, JS_PROP_C_W_E) < 0) {
                JS_FreeValue(ctx, f);
                goto done;
            }
        }
        JS_FreeValue(ctx, f);
    }
    ret = result;
    result = JS_UNDEFINED;
done:
    JS_FreeValue(ctx, result);
    JS_FreeValue(ctx, fns);
    JS_FreeValue(ctx, xs);
    return ret;
}

static JSValue iterator_to_array(JSContext* ctx, JSValueConst items)
{
    JSValue iter, next_method = JS_UNDEFINED;
    JSValue v, r = JS_UNDEFINED;
    int64_t k;
    BOOL done;

    iter = JS_GetIterator(ctx, items, FALSE);
    if (JS_IsException(iter))
        goto exception;
    next_method = JS_GetProperty(ctx, iter, JS_ATOM_next);
    if (JS_IsException(next_method))
        goto exception;
    r = JS_NewArray(ctx);
    if (JS_IsException(r))
        goto exception;
    for (k = 0;; k++) {
        v = JS_IteratorNext(ctx, iter, next_method, 0, NULL, &done);
        if (JS_IsException(v))
            goto exception_close;
        if (done)
            break;
        if (JS_DefinePropertyValueInt64(ctx, r, k, v,
                JS_PROP_C_W_E | JS_PROP_THROW)
            < 0)
            goto exception_close;
    }
done:
    JS_FreeValue(ctx, next_method);
    JS_FreeValue(ctx, iter);
    return r;
exception_close:
    JS_IteratorClose(ctx, iter, TRUE);
exception:
    JS_FreeValue(ctx, r);
    r = JS_EXCEPTION;
    goto done;
}

JSValue js_error_constructor(JSContext* ctx, JSValueConst new_target,
    int argc, JSValueConst* argv, int magic)
{
    JSValue obj, msg, proto;
    JSValueConst message, options;
    int arg_index;

    if (JS_IsUndefined(new_target))
        new_target = JS_GetActiveFunction(ctx);
    proto = JS_GetProperty(ctx, new_target, JS_ATOM_prototype);
    if (JS_IsException(proto))
        return proto;
    if (!JS_IsObject(proto)) {
        JSContext* realm;
        JSValueConst proto1;

        JS_FreeValue(ctx, proto);
        realm = JS_GetFunctionRealm(ctx, new_target);
        if (!realm)
            return JS_EXCEPTION;
        if (magic < 0) {
            proto1 = realm->class_proto[JS_CLASS_ERROR];
        } else {
            proto1 = realm->native_error_proto[magic];
        }
        proto = JS_DupValue(ctx, proto1);
    }
    obj = JS_NewObjectProtoClass(ctx, proto, JS_CLASS_ERROR);
    JS_FreeValue(ctx, proto);
    if (JS_IsException(obj))
        return obj;
    if (magic == JS_SUPPRESSED_ERROR)
        arg_index = 2;
    else
        arg_index = (magic == JS_AGGREGATE_ERROR);

    message = argv[arg_index++];
    if (!JS_IsUndefined(message)) {
        msg = JS_ToString(ctx, message);
        if (unlikely(JS_IsException(msg)))
            goto exception;
        if (JS_DefinePropertyValue(ctx, obj, JS_ATOM_message, msg,
                JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE)
            < 0)
            goto exception;
    }

    if (magic == JS_SUPPRESSED_ERROR) {
        if (JS_DefinePropertyValue(ctx, obj, JS_ATOM_error,
                JS_DupValue(ctx, argv[0]),
                JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE)
                < 0
            || JS_DefinePropertyValue(ctx, obj, JS_ATOM_suppressed,
                   JS_DupValue(ctx, argv[1]),
                   JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE)
                < 0)
            goto exception;
    } else {
        if (arg_index < argc) {
            options = argv[arg_index];
            if (JS_IsObject(options)) {
                int present = JS_HasProperty(ctx, options, JS_ATOM_cause);
                if (present < 0)
                    goto exception;
                if (present) {
                    JSValue cause = JS_GetProperty(ctx, options, JS_ATOM_cause);
                    if (JS_IsException(cause))
                        goto exception;
                    if (JS_DefinePropertyValue(ctx, obj, JS_ATOM_cause, cause,
                            JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE)
                        < 0)
                        goto exception;
                }
            }
        }

        if (magic == JS_AGGREGATE_ERROR) {
            JSValue error_list = iterator_to_array(ctx, argv[0]);
            if (JS_IsException(error_list))
                goto exception;
            if (JS_DefinePropertyValue(ctx, obj, JS_ATOM_errors, error_list,
                    JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE)
                < 0)
                goto exception;
        }
    }

    build_backtrace(ctx, obj, NULL, 0, 0, JS_BACKTRACE_FLAG_SKIP_FIRST_LEVEL);
    if (unlikely(JS_HasException(ctx)))
        goto exception;
    return obj;
exception:
    JS_FreeValue(ctx, obj);
    return JS_EXCEPTION;
}

static JSValue js_error_toString(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSValue name, msg;

    if (!JS_IsObject(this_val))
        return JS_ThrowTypeErrorNotAnObject(ctx);
    name = JS_GetProperty(ctx, this_val, JS_ATOM_name);
    if (JS_IsUndefined(name))
        name = JS_AtomToString(ctx, JS_ATOM_Error);
    else
        name = JS_ToStringFree(ctx, name);
    if (JS_IsException(name))
        return JS_EXCEPTION;

    msg = JS_GetProperty(ctx, this_val, JS_ATOM_message);
    if (JS_IsUndefined(msg))
        msg = JS_AtomToString(ctx, JS_ATOM_empty_string);
    else
        msg = JS_ToStringFree(ctx, msg);
    if (JS_IsException(msg)) {
        JS_FreeValue(ctx, name);
        return JS_EXCEPTION;
    }
    if (!JS_IsEmptyString(name) && !JS_IsEmptyString(msg))
        name = JS_ConcatString3(ctx, "", name, ": ");
    return JS_ConcatString(ctx, name, msg);
}

static JSValue js_error_isError(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    return JS_NewBool(ctx, JS_IsError(ctx, argv[0]));
}

JSValue js_aggregate_error_constructor(JSContext* ctx,
    JSValueConst errors)
{
    JSValue obj;

    obj = JS_NewObjectProtoClass(ctx,
        ctx->native_error_proto[JS_AGGREGATE_ERROR],
        JS_CLASS_ERROR);
    if (JS_IsException(obj))
        return obj;
    if (JS_DefinePropertyValue(ctx, obj, JS_ATOM_errors, JS_DupValue(ctx, errors),
            JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE)
        < 0) {
        JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    return obj;
}

typedef struct JSSlowArrEnt {
    uint32_t idx;
    uint32_t pos;
    JSValue val;
} JSSlowArrEnt;

static int js_slow_arr_ent_cmp(const void* a, const void* b, void* arg)
{
    uint32_t ia = ((const JSSlowArrEnt*)a)->idx;
    uint32_t ib = ((const JSSlowArrEnt*)b)->idx;
    (void)arg;
    return ia < ib ? -1 : ia > ib ? +1
                                  : 0;
}

static int js_slow_arr_find(JSSlowArrEnt* ents, int occ, int64_t tgt, int hint)
{
    int lo, hi;
    if (hint >= 0 && hint < occ && (int64_t)ents[hint].idx == tgt)
        return hint;
    lo = 0;
    hi = occ - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if ((int64_t)ents[mid].idx == tgt)
            return mid;
        if ((int64_t)ents[mid].idx < tgt)
            lo = mid + 1;
        else
            hi = mid - 1;
    }
    return -1;
}

static void js_slow_arr_sort(JSSlowArrEnt* ents, int occ)
{
    int k;
    int64_t shifts = 0;
    for (k = 1; k < occ; k++) {
        JSSlowArrEnt t = ents[k];
        int j = k - 1;
        if (ents[j].idx <= t.idx)
            continue;
        while (j >= 0 && ents[j].idx > t.idx) {
            ents[j + 1] = ents[j];
            j--;
            shifts++;
        }
        ents[j + 1] = t;
        if (shifts > (int64_t)4 * occ) {
            rqsort(ents, occ, sizeof(*ents), js_slow_arr_ent_cmp, NULL);
            return;
        }
    }
}

static BOOL js_proto_chain_no_indexed(JSContext* ctx, JSObject* p)
{
    JSObject* proto = p->shape->proto;
    for (; proto != NULL; proto = proto->shape->proto) {
        JSShape* sh = proto->shape;
        JSShapeProperty* prs = get_shape_prop(sh);
        int i;
        if (unlikely(proto->class_id != JS_CLASS_OBJECT && proto->class_id != JS_CLASS_ARRAY))
            return FALSE;
        for (i = 0; i < sh->prop_count; i++) {
            JSAtom a = prs[i].atom;
            if (a == JS_ATOM_NULL)
                continue;
            if (__JS_AtomIsTaggedInt(a))
                return FALSE;
            if (unlikely(JS_AtomIsArrayIndex(ctx, &(uint32_t) { 0 }, a)))
                return FALSE;
        }
    }
    return TRUE;
}

static BOOL js_slow_array_scan_start(JSContext* ctx, JSObject* p)
{
    JSShape* sh;
    JSShapeProperty* prs;
    int i;
    if (p->class_id != JS_CLASS_ARRAY || p->fast_array)
        return FALSE;
    if (!js_proto_chain_no_indexed(ctx, p))
        return FALSE;
    sh = p->shape;
    prs = get_shape_prop(sh);
    for (i = 0; i < sh->prop_count; i++) {
        JSAtom a = prs[i].atom;
        if (a == JS_ATOM_NULL || __JS_AtomIsTaggedInt(a))
            continue;
        {
            uint32_t dummy;
            if (JS_AtomIsArrayIndex(ctx, &dummy, a))
                return FALSE;
        }
    }
    return TRUE;
}

static BOOL js_slow_array_scan_ok(JSContext* ctx, JSObject* p)
{
    JSShape* sh;
    JSShapeProperty* prs;
    int i;
    if (!js_slow_array_scan_start(ctx, p))
        return FALSE;
    sh = p->shape;
    prs = get_shape_prop(sh);
    for (i = 0; i < sh->prop_count; i++) {
        if (prs[i].atom != JS_ATOM_NULL && __JS_AtomIsTaggedInt(prs[i].atom) && (prs[i].flags & JS_PROP_TMASK) != 0)
            return FALSE;
    }
    return TRUE;
}

static no_inline BOOL js_slow_array_try_convert_fast(JSContext* ctx,
    JSObject* p)
{
    JSShape* sh;
    JSShapeProperty* prs;
    JSValue* vals;
    int64_t len = -1;
    uint32_t occ = 0;
    int i;

    if (p->class_id != JS_CLASS_ARRAY || p->fast_array)
        return FALSE;
    if (unlikely(p == JS_VALUE_GET_OBJ(ctx->class_proto[JS_CLASS_ARRAY])))
        return FALSE;
    if (js_shape_prepare_update(ctx, p, NULL)) {
        js_drop_catchable_exception(ctx);
        return FALSE;
    }
    sh = p->shape;
    prs = get_shape_prop(sh);
    for (i = 0; i < sh->prop_count; i++, prs++) {
        JSAtom a = prs->atom;
        if (a == JS_ATOM_NULL)
            continue;
        if (__JS_AtomIsTaggedInt(a)) {
            if (prs->flags != JS_PROP_C_W_E)
                return FALSE;
            occ++;
        } else if (a == JS_ATOM_length) {
            if (!(prs->flags & JS_PROP_WRITABLE))
                return FALSE;
        }
    }
    if (occ == 0 || occ > INT32_MAX)
        return FALSE;
    prs = get_shape_prop(sh);
    if (prs[0].atom != JS_ATOM_length || JS_VALUE_GET_TAG(p->prop[0].u.value) != JS_TAG_INT)
        return FALSE;
    len = JS_VALUE_GET_INT(p->prop[0].u.value);
    if (len != (int64_t)occ)
        return FALSE;

    vals = js_malloc_rt(ctx->rt, sizeof(JSValue) * occ);
    if (!vals)
        return FALSE;

    prs = get_shape_prop(sh);
    for (i = 0; i < sh->prop_count; i++, prs++) {
        JSAtom a = prs->atom;
        if (a == JS_ATOM_NULL || !__JS_AtomIsTaggedInt(a))
            continue;
        vals[__JS_AtomToUInt32(a)] = JS_DupValue(ctx, p->prop[i].u.value);
        free_property(ctx->rt, &p->prop[i], prs->flags);
        JS_FreeAtom(ctx, a);
        prs->flags = 0;
        prs->atom = JS_ATOM_NULL;
        p->prop[i].u.value = JS_UNDEFINED;
        sh->deleted_prop_count++;
    }
    if (compact_properties(ctx, p) < 0)
        js_drop_catchable_exception(ctx);

    p->u.array.u.values = vals;
    p->u.array.u1.size = occ;
    p->u.array.count = occ;
    p->u.array.head = 0;
    p->fast_array = TRUE;
    return TRUE;
}

static no_inline int js_slow_array_shift_unshift(JSContext* ctx, JSObject* p,
    int64_t len, int64_t delta)
{
    JSShape* sh;
    JSShapeProperty* prs;
    JSSlowArrEnt* ents;
    JSValue* rval;
    int* ridx;
    int nring, head, tail, count;
    int occ = 0, cap = 0, k, kk, kk2, asc, ret = 0;
    int64_t i, t;

    if (len < 2 || len > UINT32_MAX)
        return 0;
    if (delta > 0 && len + delta > UINT32_MAX)
        return 0;
    if (js_slow_array_try_convert_fast(ctx, p))
        return 0;
    if (!js_slow_array_scan_start(ctx, p))
        return 0;
    sh = p->shape;
    occ = 0;
    cap = 0;
    ents = NULL;
    asc = 1;
    prs = get_shape_prop(sh);
    for (i = 0; i < sh->prop_count; i++, prs++) {
        JSAtom a = prs->atom;
        if (a == JS_ATOM_NULL || !__JS_AtomIsTaggedInt(a))
            continue;
        if (prs->flags != JS_PROP_C_W_E) {
            js_free(ctx, ents);
            return 0;
        }
        if (occ == cap) {
            int newcap = cap < 16 ? 16 : cap * 2;
            JSSlowArrEnt* nents = js_realloc(ctx, ents,
                sizeof(*ents) * newcap);
            if (!nents) {
                js_free(ctx, ents);
                return -1;
            }
            ents = nents;
            cap = newcap;
        }
        ents[occ].idx = __JS_AtomToUInt32(a);
        ents[occ].pos = (uint32_t)i;
        ents[occ].val = JS_UNDEFINED;
        if ((int64_t)ents[occ].idx >= len) {
            js_free(ctx, ents);
            return 0;
        }
        if (occ > 0 && ents[occ - 1].idx >= ents[occ].idx)
            asc = 0;
        occ++;
    }
    if (occ == 0) {
        js_free(ctx, ents);
        return 1;
    }
    if (!asc)
        js_slow_arr_sort(ents, occ);
    if (delta > 0 && (int64_t)ents[occ - 1].idx + delta > INT32_MAX) {
        js_free(ctx, ents);
        return 0;
    }

    nring = delta > 0 ? (delta < occ ? delta : occ) : 1;
    ridx = js_malloc(ctx, sizeof(*ridx) * nring);
    if (!ridx) {
        js_free(ctx, ents);
        return -1;
    }
    rval = js_malloc(ctx, sizeof(*rval) * nring);
    if (!rval) {
        js_free(ctx, ridx);
        js_free(ctx, ents);
        return -1;
    }
    head = tail = count = 0;
    for (kk = 0; kk < occ; kk++) {
        int slot = delta < 0 ? occ - 1 - kk : kk;
        int64_t a = (int64_t)ents[slot].idx;
        JSProperty* pslot = &p->prop[ents[slot].pos];
        JSValue own = pslot->u.value;
        pslot->u.value = JS_UNDEFINED;
        if (count > 0 && (int64_t)ents[ridx[head]].idx == a) {
            pslot->u.value = rval[head];
            head = (head + 1) % nring;
            count--;
        }
        t = a + delta;
        if (t < 0) {
            JS_FreeValue(ctx, own);
            continue;
        }
        kk2 = js_slow_arr_find(ents, occ, t, slot + (int)delta);
        if (kk2 >= 0) {
            rval[tail] = own;
            ridx[tail] = kk2;
            tail = (tail + 1) % nring;
            count++;
        } else {
            JSProperty* pr;
            pr = add_property(ctx, p, __JS_AtomFromUInt32((uint32_t)t),
                JS_PROP_C_W_E);
            if (!pr) {
                JS_FreeValue(ctx, own);
                ret = -1;
                goto drain;
            }
            pr->u.value = own;
        }
    }
    for (k = 0; k < occ; k++) {
        int64_t src = (int64_t)ents[k].idx - delta;
        int hint = (delta == -1) ? k + 1 : (delta == 1 ? k - 1 : -1);
        if (src < 0 || js_slow_arr_find(ents, occ, src, hint) < 0)
            delete_property(ctx, p, __JS_AtomFromUInt32(ents[k].idx));
    }
    ret = 1;

drain:
    while (count > 0) {
        JS_FreeValue(ctx, rval[head]);
        head = (head + 1) % nring;
        count--;
    }
    js_free(ctx, ridx);
    js_free(ctx, rval);
    js_free(ctx, ents);
    return ret;
}

static no_inline int js_slow_array_fill_range(JSContext* ctx, JSObject* sp,
    JSValueConst arr,
    int64_t start, int64_t final,
    int64_t base, BOOL is_slice)
{
    JSShape* sh;
    JSShapeProperty* prs;
    int64_t i, prev;
    int first = 1;

    if (!js_slow_array_scan_ok(ctx, sp))
        return 0;
    sh = sp->shape;
    prs = get_shape_prop(sh);
    prev = -1;
    for (i = 0; i < sh->prop_count; i++, prs++) {
        JSAtom a = prs->atom;
        uint32_t idx;
        int64_t v;
        JSValue val;
        if (a == JS_ATOM_NULL || !__JS_AtomIsTaggedInt(a))
            continue;
        idx = __JS_AtomToUInt32(a);
        v = (int64_t)idx;
        if (!first && v <= prev)
            return 0;
        prev = v;
        first = 0;
        if (v < start || v >= final)
            continue;
        val = JS_DupValue(ctx, sp->prop[i].u.value);
        if (is_slice) {
            if (JS_CreateDataPropertyUint32(ctx, arr,
                    (uint32_t)(v - start),
                    val, JS_PROP_THROW)
                < 0)
                return -1;
        } else {
            if (JS_DefinePropertyValueInt64(ctx, arr, base + v, val,
                    JS_PROP_C_W_E | JS_PROP_THROW)
                < 0)
                return -1;
        }
    }
    return 1;
}

static int JS_CopySubArray(JSContext* ctx,

    JSValueConst obj, int64_t to_pos,
    int64_t from_pos, int64_t count, int dir)
{
    JSObject* p;
    int64_t i, from, to, len;
    JSValue val;
    int fromPresent;

    p = NULL;
    if (JS_VALUE_GET_TAG(obj) == JS_TAG_OBJECT) {
        p = JS_VALUE_GET_OBJ(obj);
        if (p->class_id != JS_CLASS_ARRAY || !p->fast_array) {
            js_slow_array_try_convert_fast(ctx, p);
        }
        if (p->class_id != JS_CLASS_ARRAY || !p->fast_array) {
            p = NULL;
        }
    }

    for (i = 0; i < count;) {
        if (js_poll_interrupts(ctx))
            goto exception;
        if (dir < 0) {
            from = from_pos + count - i - 1;
            to = to_pos + count - i - 1;
        } else {
            from = from_pos + i;
            to = to_pos + i;
        }
        if (p && p->fast_array && from >= 0 && from < (len = p->u.array.count) && to >= 0 && to < len) {
            int64_t l, j;
            l = count - i;
            if (dir < 0) {
                l = min_int64(l, from + 1);
                l = min_int64(l, to + 1);
                for (j = 0; j < l; j++) {
                    set_value(ctx, &p->u.array.u.values[to - j],
                        JS_DupValue(ctx, p->u.array.u.values[from - j]));
                }
            } else {
                l = min_int64(l, len - from);
                l = min_int64(l, len - to);
                for (j = 0; j < l; j++) {
                    set_value(ctx, &p->u.array.u.values[to + j],
                        JS_DupValue(ctx, p->u.array.u.values[from + j]));
                }
            }
            i += l;
        } else {
            fromPresent = JS_TryGetPropertyInt64(ctx, obj, from, &val);
            if (fromPresent < 0)
                goto exception;

            if (fromPresent) {
                if (JS_SetPropertyInt64(ctx, obj, to, val) < 0)
                    goto exception;
            } else {
                if (JS_DeletePropertyInt64(ctx, obj, to, JS_PROP_THROW) < 0)
                    goto exception;
            }
            i++;
        }
    }
    return 0;

exception:
    return -1;
}

JSValue js_array_constructor(JSContext* ctx, JSValueConst new_target,
    int argc, JSValueConst* argv)
{
    JSValue obj;
    int i;

    obj = js_create_from_ctor(ctx, new_target, JS_CLASS_ARRAY);
    if (JS_IsException(obj))
        return obj;
    if (argc == 1 && JS_IsNumber(argv[0])) {
        uint32_t len;
        if (JS_ToArrayLengthFree(ctx, &len, JS_DupValue(ctx, argv[0]), TRUE))
            goto fail;
        if (JS_SetProperty(ctx, obj, JS_ATOM_length, JS_NewUint32(ctx, len)) < 0)
            goto fail;
    } else {
        for (i = 0; i < argc; i++) {
            if (JS_SetPropertyUint32(ctx, obj, i, JS_DupValue(ctx, argv[i])) < 0)
                goto fail;
        }
    }
    return obj;
fail:
    JS_FreeValue(ctx, obj);
    return JS_EXCEPTION;
}

JSValue js_create_array_iterator(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic);
JSValue js_create_typed_array_iterator(JSContext* ctx,
    JSValueConst this_val,
    int argc, JSValueConst* argv,
    int magic);

int js_from_fast_probe(JSContext* ctx, JSValueConst items,
    JSValueConst iter, BOOL need_iter_close,
    JSObject** pp, uint32_t* pcount, BOOL* pis_ta)
{
    JSObject* p;
    JSCFunctionType ft;
    uint32_t count;
    JSValue v;
    int is_ta_iter;

    *pp = NULL;
    *pcount = 0;
    *pis_ta = FALSE;

    ft.iterator_next = js_array_iterator_next;
    v = JS_GetProperty(ctx, ctx->class_proto[JS_CLASS_ARRAY_ITERATOR],
        JS_ATOM_next);
    if (JS_IsException(v))
        return -1;
    if (!JS_IsCFunction(ctx, v, ft.generic, 0)) {
        JS_FreeValue(ctx, v);
        return 0;
    }
    JS_FreeValue(ctx, v);

    if (need_iter_close) {
        v = JS_GetProperty(ctx, ctx->class_proto[JS_CLASS_ARRAY_ITERATOR],
            JS_ATOM_return);
        if (JS_IsException(v))
            return -1;
        if (!JS_IsUndefined(v) && !JS_IsNull(v)) {
            JS_FreeValue(ctx, v);
            return 0;
        }
        JS_FreeValue(ctx, v);
    }

    ft.generic_magic = js_create_array_iterator;
    is_ta_iter = 0;
    if (!JS_IsCFunction(ctx, iter, ft.generic, JS_ITERATOR_KIND_VALUE)) {
        ft.generic_magic = js_create_typed_array_iterator;
        if (!JS_IsCFunction(ctx, iter, ft.generic, JS_ITERATOR_KIND_VALUE))
            return 0;
        is_ta_iter = 1;
    }

    if (JS_VALUE_GET_TAG(items) != JS_TAG_OBJECT)
        return 0;
    p = JS_VALUE_GET_OBJ(items);
    if (p->class_id == JS_CLASS_ARRAY) {
        uint32_t len32;
        if (is_ta_iter)
            return 0;
        if (!p->fast_array)
            return 0;
        if (js_get_length32(ctx, &len32, items))
            return -1;
        count = p->u.array.count;
        if (len32 != count)
            return 0;
        *pis_ta = FALSE;
    } else if (p->class_id >= JS_CLASS_UINT8C_ARRAY && p->class_id <= JS_CLASS_FLOAT64_ARRAY) {
        if (typed_array_is_oob(p))
            return 0;
        count = p->u.array.count;
        *pis_ta = TRUE;
    } else {
        return 0;
    }
    if (count > 0x7ffffffe)
        return 0;
    *pp = p;
    *pcount = count;
    return 1;
}

static BOOL js_from_target_fast(JSValueConst r, JSValueConst src,
    JSObject** prp)
{
    JSObject* rp;
    if (JS_VALUE_GET_TAG(r) != JS_TAG_OBJECT)
        return FALSE;
    rp = JS_VALUE_GET_OBJ(r);
    if (rp->class_id != JS_CLASS_ARRAY || !rp->fast_array || !rp->extensible || rp->u.array.count != 0 || JS_VALUE_GET_TAG(rp->prop[0].u.value) != JS_TAG_INT || JS_VALUE_GET_INT(rp->prop[0].u.value) != 0)
        return FALSE;
    if (JS_VALUE_GET_TAG(src) == JS_TAG_OBJECT && rp == JS_VALUE_GET_OBJ(src))
        return FALSE;
    *prp = rp;
    return TRUE;
}

static int js_from_store_element(JSContext* ctx, JSValueConst r,
    JSObject* rp, int64_t k, JSValue v)
{
    if (likely(rp->class_id == JS_CLASS_ARRAY && rp->fast_array && ((uint64_t)k < (uint64_t)rp->u.array.count || can_extend_fast_array(rp)))) {
        return JS_SetPropertyValue(ctx, r, JS_NewInt32(ctx, (int32_t)k), v,
            JS_PROP_C_W_E | JS_PROP_THROW);
    }
    return JS_DefinePropertyValueInt64(ctx, r, k, v,
        JS_PROP_C_W_E | JS_PROP_THROW);
}

static JSValue js_from_read_element(JSContext* ctx, JSValueConst obj,
    JSObject* p, int64_t k)
{
    if (p->class_id == JS_CLASS_ARRAY && p->fast_array && (uint64_t)k < (uint64_t)p->u.array.count)
        return JS_DupValue(ctx, p->u.array.u.values[k]);
    return JS_GetPropertyInt64(ctx, obj, k);
}

static JSValue js_array_from(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSValueConst items = argv[0], mapfn, this_arg;
    JSValueConst args[2];
    JSValue iter, r, v, v2, arrayLike, next_method, enum_obj;
    int64_t k, len;
    int done, mapping;

    mapping = FALSE;
    mapfn = JS_UNDEFINED;
    this_arg = JS_UNDEFINED;
    r = JS_UNDEFINED;
    arrayLike = JS_UNDEFINED;
    iter = JS_UNDEFINED;
    enum_obj = JS_UNDEFINED;
    next_method = JS_UNDEFINED;

    if (argc > 1) {
        mapfn = argv[1];
        if (!JS_IsUndefined(mapfn)) {
            if (check_function(ctx, mapfn))
                goto exception;
            mapping = 1;
            if (argc > 2)
                this_arg = argv[2];
        }
    }
    iter = JS_GetProperty(ctx, items, JS_ATOM_Symbol_iterator);
    if (JS_IsException(iter))
        goto exception;
    if (!JS_IsUndefined(iter) && !JS_IsNull(iter)) {
        JSObject *sp, *rp;
        uint32_t count, i;
        BOOL is_ta, fast;

        if (!JS_IsFunction(ctx, iter)) {
            JS_ThrowTypeError(ctx, "value is not iterable");
            goto exception;
        }
        if (JS_IsConstructor(ctx, this_val))
            r = JS_CallConstructor(ctx, this_val, 0, NULL);
        else
            r = JS_NewArray(ctx);
        if (JS_IsException(r))
            goto exception;
        fast = js_from_fast_probe(ctx, items, iter, mapping, &sp, &count,
            &is_ta);
        if (fast < 0)
            goto exception;
        if (fast && js_from_target_fast(r, items, &rp)) {
            if (!mapping) {
                if (count != 0 && expand_fast_array(ctx, rp, count))
                    goto exception;
                if (is_ta) {
                    for (i = 0; i < count; i++) {
                        v = JS_GetPropertyInt64(ctx, items, i);
                        if (JS_IsException(v))
                            goto exception;
                        rp->u.array.u.values[i] = v;
                    }
                } else {
                    JSValue* sv = sp->u.array.u.values;
                    for (i = 0; i < count; i++)
                        rp->u.array.u.values[i] = JS_DupValue(ctx, sv[i]);
                }
                rp->u.array.count = count;
                k = count;
            } else {
                for (k = 0;; k++) {
                    uint32_t len32;
                    if (is_ta) {
                        if (typed_array_is_oob(sp)) {
                            JS_ThrowTypeErrorArrayBufferOOB(ctx);
                            goto exception_close;
                        }
                        len32 = sp->u.array.count;
                    } else {
                        if (js_get_length32(ctx, &len32, items))
                            goto exception_close;
                    }
                    if (k >= len32)
                        break;
                    v = js_from_read_element(ctx, items, sp, k);
                    if (JS_IsException(v))
                        goto exception_close;
                    args[0] = v;
                    args[1] = JS_NewInt32(ctx, k);
                    v2 = JS_Call(ctx, mapfn, this_arg, 2, args);
                    JS_FreeValue(ctx, v);
                    v = v2;
                    if (JS_IsException(v))
                        goto exception_close;
                    if (js_from_store_element(ctx, r, rp, k, v) < 0)
                        goto exception_close;
                }
            }
        } else {
            enum_obj = JS_GetIterator2(ctx, items, iter);
            if (JS_IsException(enum_obj))
                goto exception;
            next_method = JS_GetProperty(ctx, enum_obj, JS_ATOM_next);
            if (JS_IsException(next_method))
                goto exception;
            for (k = 0;; k++) {
                if (unlikely(((k + 1) & (DYN_POLL_VALUES - 1)) == 0) && dyn_poll_now(ctx))
                    goto exception_close;
                v = JS_IteratorNext(ctx, enum_obj, next_method, 0, NULL, &done);
                if (JS_IsException(v))
                    goto exception;
                if (done)
                    break;
                if (mapping) {
                    args[0] = v;
                    args[1] = JS_NewInt32(ctx, k);
                    v2 = JS_Call(ctx, mapfn, this_arg, 2, args);
                    JS_FreeValue(ctx, v);
                    v = v2;
                    if (JS_IsException(v))
                        goto exception_close;
                }
                if (JS_DefinePropertyValueInt64(ctx, r, k, v,
                        JS_PROP_C_W_E | JS_PROP_THROW)
                    < 0)
                    goto exception_close;
            }
        }
    } else {
        JSObject *sp, *rp;
        uint32_t count, i;
        BOOL is_ta, fast;

        arrayLike = JS_ToObject(ctx, items);
        if (JS_IsException(arrayLike))
            goto exception;
        if (js_get_length64(ctx, &len, arrayLike) < 0)
            goto exception;
        v = JS_NewInt64(ctx, len);
        args[0] = v;
        if (JS_IsConstructor(ctx, this_val)) {
            r = JS_CallConstructor(ctx, this_val, 1, args);
        } else {
            r = js_array_constructor(ctx, JS_UNDEFINED, 1, args);
        }
        JS_FreeValue(ctx, v);
        if (JS_IsException(r))
            goto exception;
        fast = FALSE;
        sp = NULL;
        count = 0;
        is_ta = FALSE;
        if (len <= 0x7ffffffe && JS_VALUE_GET_TAG(arrayLike) == JS_TAG_OBJECT) {
            JSObject* ap = JS_VALUE_GET_OBJ(arrayLike);
            if (ap->class_id == JS_CLASS_ARRAY && ap->fast_array) {
                if ((uint64_t)ap->u.array.count >= (uint64_t)len) {
                    sp = ap;
                    count = (uint32_t)len;
                    fast = TRUE;
                }
            } else if (ap->class_id >= JS_CLASS_UINT8C_ARRAY && ap->class_id <= JS_CLASS_FLOAT64_ARRAY && !typed_array_is_oob(ap) && (uint64_t)ap->u.array.count >= (uint64_t)len) {
                sp = ap;
                count = (uint32_t)len;
                is_ta = TRUE;
                fast = TRUE;
            }
        }
        if (fast && js_from_target_fast(r, arrayLike, &rp)) {
            if (!mapping) {
                if (count != 0 && expand_fast_array(ctx, rp, count))
                    goto exception;
                if (is_ta) {
                    for (i = 0; i < count; i++) {
                        v = JS_GetPropertyInt64(ctx, arrayLike, i);
                        if (JS_IsException(v))
                            goto exception;
                        rp->u.array.u.values[i] = v;
                    }
                } else {
                    JSValue* sv = sp->u.array.u.values;
                    for (i = 0; i < count; i++)
                        rp->u.array.u.values[i] = JS_DupValue(ctx, sv[i]);
                }
                rp->u.array.count = count;
                k = count;
            } else {
                for (k = 0; k < len; k++) {
                    v = js_from_read_element(ctx, arrayLike, sp, k);
                    if (JS_IsException(v))
                        goto exception;
                    args[0] = v;
                    args[1] = JS_NewInt32(ctx, k);
                    v2 = JS_Call(ctx, mapfn, this_arg, 2, args);
                    JS_FreeValue(ctx, v);
                    v = v2;
                    if (JS_IsException(v))
                        goto exception;
                    if (js_from_store_element(ctx, r, rp, k, v) < 0)
                        goto exception;
                }
            }
        } else {
            for (k = 0; k < len; k++) {
                if (js_poll_interrupts(ctx))
                    goto exception;
                v = JS_GetPropertyInt64(ctx, arrayLike, k);
                if (JS_IsException(v))
                    goto exception;
                if (mapping) {
                    args[0] = v;
                    args[1] = JS_NewInt32(ctx, k);
                    v2 = JS_Call(ctx, mapfn, this_arg, 2, args);
                    JS_FreeValue(ctx, v);
                    v = v2;
                    if (JS_IsException(v))
                        goto exception;
                }
                if (JS_DefinePropertyValueInt64(ctx, r, k, v,
                        JS_PROP_C_W_E | JS_PROP_THROW)
                    < 0)
                    goto exception;
            }
        }
    }
    if (JS_SetProperty(ctx, r, JS_ATOM_length, JS_NewUint32(ctx, k)) < 0)
        goto exception;
    goto done;

exception_close:
    JS_IteratorClose(ctx, enum_obj, TRUE);
exception:
    JS_FreeValue(ctx, r);
    r = JS_EXCEPTION;
done:
    JS_FreeValue(ctx, arrayLike);
    JS_FreeValue(ctx, iter);
    JS_FreeValue(ctx, enum_obj);
    JS_FreeValue(ctx, next_method);
    return r;
}

enum {
    FROMASYNC_PHASE_NEXT = 0,
    FROMASYNC_PHASE_MAPPED,
    FROMASYNC_PHASE_ELEMENT,
    FROMASYNC_PHASE_MAPPED_ELEMENT,
    FROMASYNC_PHASE_CLOSE,
};
#define FROMASYNC_REJECTED 8

enum {
    FROMASYNC_DATA_RESOLVE = 0,
    FROMASYNC_DATA_REJECT,
    FROMASYNC_DATA_ARRAY,
    FROMASYNC_DATA_ITER,
    FROMASYNC_DATA_NEXT,
    FROMASYNC_DATA_K,
    FROMASYNC_DATA_MAPFN,
    FROMASYNC_DATA_THIS_ARG,
    FROMASYNC_DATA_COUNT,
};

static JSValue js_array_fromAsync_resume(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv,
    int magic, JSValue* func_data);

static int js_array_fromAsync_await(JSContext* ctx, JSValue value, int phase,
    JSValueConst* func_data, int data_len)
{
    JSValue promise, on_settled[2];
    JSValueConst throwaway[2] = { JS_UNDEFINED, JS_UNDEFINED };
    int i, res;

    promise = js_promise_resolve(ctx, ctx->promise_ctor, 1,
        (JSValueConst*)&value, 0);
    JS_FreeValue(ctx, value);
    if (JS_IsException(promise))
        return -1;
    for (i = 0; i < 2; i++) {
        on_settled[i] = JS_NewCFunctionData(ctx, js_array_fromAsync_resume, 1,
            phase | (i ? FROMASYNC_REJECTED : 0),
            data_len, func_data);
        if (JS_IsException(on_settled[i])) {
            if (i)
                JS_FreeValue(ctx, on_settled[0]);
            JS_FreeValue(ctx, promise);
            return -1;
        }
    }
    res = perform_promise_then(ctx, promise, (JSValueConst*)on_settled,
        throwaway);
    JS_FreeValue(ctx, on_settled[0]);
    JS_FreeValue(ctx, on_settled[1]);
    JS_FreeValue(ctx, promise);
    return res;
}

static void js_array_fromAsync_reject(JSContext* ctx, JSValueConst reject)
{
    JSValue error, res;

    if (js_exception_uncatchable(ctx))
        return;
    error = JS_GetException(ctx);
    res = JS_Call(ctx, reject, JS_UNDEFINED, 1, (JSValueConst*)&error);
    if (JS_IsException(res))
        js_drop_catchable_exception(ctx);
    JS_FreeValue(ctx, res);
    JS_FreeValue(ctx, error);
}

static void js_array_fromAsync_close_reject(JSContext* ctx, JSValueConst iter,
    JSValueConst reject)
{
    JSValue error, method, res;
    JSValueConst data[2];

    if (js_exception_uncatchable(ctx))
        return;
    error = JS_GetException(ctx);
    method = JS_GetProperty(ctx, iter, JS_ATOM_return);
    if (JS_IsException(method)) {
        js_drop_catchable_exception(ctx);
        goto reject_now;
    }
    if (JS_IsUndefined(method) || JS_IsNull(method)) {
        JS_FreeValue(ctx, method);
        goto reject_now;
    }
    res = JS_Call(ctx, method, iter, 0, NULL);
    JS_FreeValue(ctx, method);
    if (JS_IsException(res)) {
        js_drop_catchable_exception(ctx);
        goto reject_now;
    }
    data[0] = reject;
    data[1] = (JSValueConst)error;
    if (js_array_fromAsync_await(ctx, res, FROMASYNC_PHASE_CLOSE, data, 2)) {
        js_drop_catchable_exception(ctx);
        goto reject_now;
    }
    JS_FreeValue(ctx, error);
    return;
reject_now:
    if (js_exception_uncatchable(ctx)) {
        JS_FreeValue(ctx, error);
        return;
    }
    res = JS_Call(ctx, reject, JS_UNDEFINED, 1, (JSValueConst*)&error);
    if (JS_IsException(res))
        js_drop_catchable_exception(ctx);
    JS_FreeValue(ctx, res);
    JS_FreeValue(ctx, error);
}

static void js_array_fromAsync_step(JSContext* ctx, JSValueConst* func_data)
{
    JSValue next_result;
    int64_t k;

    JS_ToInt64(ctx, &k, func_data[FROMASYNC_DATA_K]);
    if (k >= MAX_SAFE_INTEGER) {
        JS_ThrowTypeError(ctx, "too many elements");
        js_array_fromAsync_close_reject(ctx, func_data[FROMASYNC_DATA_ITER],
            func_data[FROMASYNC_DATA_REJECT]);
        return;
    }
    next_result = JS_Call(ctx, func_data[FROMASYNC_DATA_NEXT],
        func_data[FROMASYNC_DATA_ITER], 0, NULL);
    if (JS_IsException(next_result))
        goto reject;
    if (js_array_fromAsync_await(ctx, next_result, FROMASYNC_PHASE_NEXT,
            func_data, FROMASYNC_DATA_COUNT))
        goto reject;
    return;
reject:
    js_array_fromAsync_reject(ctx, func_data[FROMASYNC_DATA_REJECT]);
}

static void js_array_fromAsync_step_arraylike(JSContext* ctx,
    JSValueConst* func_data)
{
    JSValue v, res;
    int64_t k, len;

    JS_ToInt64(ctx, &k, func_data[FROMASYNC_DATA_K]);
    JS_ToInt64(ctx, &len, func_data[FROMASYNC_DATA_NEXT]);
    if (k >= len) {
        if (JS_SetProperty(ctx, func_data[FROMASYNC_DATA_ARRAY],
                JS_ATOM_length, JS_NewInt64(ctx, len))
            < 0)
            goto reject;
        res = JS_Call(ctx, func_data[FROMASYNC_DATA_RESOLVE], JS_UNDEFINED,
            1, &func_data[FROMASYNC_DATA_ARRAY]);
        if (JS_IsException(res))
            js_drop_catchable_exception(ctx);
        JS_FreeValue(ctx, res);
        return;
    }
    v = JS_GetPropertyInt64(ctx, func_data[FROMASYNC_DATA_ITER], k);
    if (JS_IsException(v))
        goto reject;
    if (js_array_fromAsync_await(ctx, v, FROMASYNC_PHASE_ELEMENT,
            func_data, FROMASYNC_DATA_COUNT))
        goto reject;
    return;
reject:
    js_array_fromAsync_reject(ctx, func_data[FROMASYNC_DATA_REJECT]);
}

static void js_array_fromAsync_define(JSContext* ctx, JSValue value,
    JSValueConst* func_data, BOOL arraylike)
{
    JSValueConst data[FROMASYNC_DATA_COUNT];
    int64_t k;
    int i;

    JS_ToInt64(ctx, &k, func_data[FROMASYNC_DATA_K]);
    if (JS_DefinePropertyValueInt64(ctx, func_data[FROMASYNC_DATA_ARRAY], k,
            value, JS_PROP_C_W_E | JS_PROP_THROW)
        < 0) {
        if (arraylike)
            js_array_fromAsync_reject(ctx, func_data[FROMASYNC_DATA_REJECT]);
        else
            js_array_fromAsync_close_reject(ctx,
                func_data[FROMASYNC_DATA_ITER],
                func_data[FROMASYNC_DATA_REJECT]);
        return;
    }
    for (i = 0; i < FROMASYNC_DATA_COUNT; i++)
        data[i] = func_data[i];
    data[FROMASYNC_DATA_K] = (JSValueConst)JS_NewInt64(ctx, k + 1);
    if (arraylike)
        js_array_fromAsync_step_arraylike(ctx, data);
    else
        js_array_fromAsync_step(ctx, data);
}

static JSValue js_array_fromAsync_resume(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv,
    int magic, JSValue* func_data)
{
    JSValueConst v = argv[0];
    JSValue value, mapped, res, done_val;
    int phase = magic & 7;
    int done;

    if (phase == FROMASYNC_PHASE_CLOSE) {
        res = JS_Call(ctx, func_data[0], JS_UNDEFINED, 1,
            (JSValueConst*)&func_data[1]);
        if (JS_IsException(res)) {
            if (js_exception_uncatchable(ctx))
                return JS_EXCEPTION;
            JS_FreeValue(ctx, JS_GetException(ctx));
        }
        JS_FreeValue(ctx, res);
        return JS_UNDEFINED;
    }

    if (magic & FROMASYNC_REJECTED) {
        if (phase == FROMASYNC_PHASE_MAPPED) {
            JS_Throw(ctx, JS_DupValue(ctx, v));
            js_array_fromAsync_close_reject(ctx,
                func_data[FROMASYNC_DATA_ITER],
                func_data[FROMASYNC_DATA_REJECT]);
        } else {
            res = JS_Call(ctx, func_data[FROMASYNC_DATA_REJECT], JS_UNDEFINED,
                1, &v);
            if (JS_IsException(res)) {
                if (js_exception_uncatchable(ctx))
                    return JS_EXCEPTION;
                JS_FreeValue(ctx, JS_GetException(ctx));
            }
            JS_FreeValue(ctx, res);
        }
        return JS_UNDEFINED;
    }

    switch (phase) {
    case FROMASYNC_PHASE_NEXT:
        if (!JS_IsObject(v)) {
            JS_ThrowTypeError(ctx, "iterator must return an object");
            goto reject;
        }
        done_val = JS_GetProperty(ctx, v, JS_ATOM_done);
        if (JS_IsException(done_val))
            goto reject;
        done = JS_ToBoolFree(ctx, done_val);
        if (done) {
            int64_t k;
            JS_ToInt64(ctx, &k, func_data[FROMASYNC_DATA_K]);
            if (JS_SetProperty(ctx, func_data[FROMASYNC_DATA_ARRAY],
                    JS_ATOM_length, JS_NewInt64(ctx, k))
                < 0)
                goto reject;
            res = JS_Call(ctx, func_data[FROMASYNC_DATA_RESOLVE], JS_UNDEFINED,
                1, (JSValueConst*)&func_data[FROMASYNC_DATA_ARRAY]);
            if (JS_IsException(res))
                js_drop_catchable_exception(ctx);
            JS_FreeValue(ctx, res);
            break;
        }
        value = JS_GetProperty(ctx, v, JS_ATOM_value);
        if (JS_IsException(value))
            goto reject;
        if (!JS_IsUndefined(func_data[FROMASYNC_DATA_MAPFN])) {
            JSValueConst args[2];
            args[0] = (JSValueConst)value;
            args[1] = func_data[FROMASYNC_DATA_K];
            mapped = JS_Call(ctx, func_data[FROMASYNC_DATA_MAPFN],
                func_data[FROMASYNC_DATA_THIS_ARG], 2, args);
            JS_FreeValue(ctx, value);
            if (JS_IsException(mapped))
                goto reject_close;
            if (js_array_fromAsync_await(ctx, mapped, FROMASYNC_PHASE_MAPPED,
                    (JSValueConst*)func_data,
                    FROMASYNC_DATA_COUNT))
                goto reject_close;
        } else {
            js_array_fromAsync_define(ctx, value, (JSValueConst*)func_data,
                FALSE);
        }
        break;
    case FROMASYNC_PHASE_MAPPED:
        js_array_fromAsync_define(ctx, JS_DupValue(ctx, v),
            (JSValueConst*)func_data, FALSE);
        break;
    case FROMASYNC_PHASE_ELEMENT:
        if (!JS_IsUndefined(func_data[FROMASYNC_DATA_MAPFN])) {
            JSValueConst args[2];
            args[0] = v;
            args[1] = func_data[FROMASYNC_DATA_K];
            mapped = JS_Call(ctx, func_data[FROMASYNC_DATA_MAPFN],
                func_data[FROMASYNC_DATA_THIS_ARG], 2, args);
            if (JS_IsException(mapped))
                goto reject;
            if (js_array_fromAsync_await(ctx, mapped,
                    FROMASYNC_PHASE_MAPPED_ELEMENT,
                    (JSValueConst*)func_data,
                    FROMASYNC_DATA_COUNT))
                goto reject;
        } else {
            js_array_fromAsync_define(ctx, JS_DupValue(ctx, v),
                (JSValueConst*)func_data, TRUE);
        }
        break;
    case FROMASYNC_PHASE_MAPPED_ELEMENT:
        js_array_fromAsync_define(ctx, JS_DupValue(ctx, v),
            (JSValueConst*)func_data, TRUE);
        break;
    }
    return JS_UNDEFINED;
reject_close:
    js_array_fromAsync_close_reject(ctx, func_data[FROMASYNC_DATA_ITER],
        func_data[FROMASYNC_DATA_REJECT]);
    return JS_UNDEFINED;
reject:
    js_array_fromAsync_reject(ctx, func_data[FROMASYNC_DATA_REJECT]);
    return JS_UNDEFINED;
}

static JSValue js_array_fromAsync(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSValueConst items = argv[0], mapfn, this_arg;
    JSValueConst data[FROMASYNC_DATA_COUNT];
    JSValue promise, resolving_funcs[2], method, iter, next_method, r, v;

    mapfn = JS_UNDEFINED;
    this_arg = JS_UNDEFINED;
    if (argc > 1) {
        mapfn = argv[1];
        if (argc > 2)
            this_arg = argv[2];
    }
    method = JS_UNDEFINED;
    iter = JS_UNDEFINED;
    next_method = JS_UNDEFINED;
    r = JS_UNDEFINED;

    promise = JS_NewPromiseCapability(ctx, resolving_funcs);
    if (JS_IsException(promise))
        return promise;
    if (!JS_IsUndefined(mapfn) && !JS_IsFunction(ctx, mapfn)) {
        JS_ThrowTypeError(ctx, "not a function");
        goto reject;
    }
    method = JS_GetProperty(ctx, items, JS_ATOM_Symbol_asyncIterator);
    if (JS_IsException(method))
        goto reject;
    if (JS_IsUndefined(method) || JS_IsNull(method)) {
        JS_FreeValue(ctx, method);
        method = JS_GetProperty(ctx, items, JS_ATOM_Symbol_iterator);
        if (JS_IsException(method))
            goto reject;
        if (JS_IsUndefined(method) || JS_IsNull(method)) {
            int64_t len;

            JS_FreeValue(ctx, method);
            method = JS_UNDEFINED;
            iter = JS_ToObject(ctx, items);
            if (JS_IsException(iter))
                goto reject;
            if (js_get_length64(ctx, &len, iter))
                goto reject;
            v = JS_NewInt64(ctx, len);
            if (JS_IsConstructor(ctx, this_val))
                r = JS_CallConstructor(ctx, this_val, 1, (JSValueConst*)&v);
            else
                r = js_array_constructor(ctx, JS_UNDEFINED, 1,
                    (JSValueConst*)&v);
            JS_FreeValue(ctx, v);
            if (JS_IsException(r))
                goto reject;
            data[FROMASYNC_DATA_RESOLVE] = (JSValueConst)resolving_funcs[0];
            data[FROMASYNC_DATA_REJECT] = (JSValueConst)resolving_funcs[1];
            data[FROMASYNC_DATA_ARRAY] = (JSValueConst)r;
            data[FROMASYNC_DATA_ITER] = (JSValueConst)iter;
            data[FROMASYNC_DATA_NEXT] = (JSValueConst)JS_NewInt64(ctx, len);
            data[FROMASYNC_DATA_K] = (JSValueConst)JS_NewInt32(ctx, 0);
            data[FROMASYNC_DATA_MAPFN] = mapfn;
            data[FROMASYNC_DATA_THIS_ARG] = this_arg;
            js_array_fromAsync_step_arraylike(ctx, data);
            goto done;
        }
        if (!JS_IsFunction(ctx, method)) {
            JS_ThrowTypeError(ctx, "value is not iterable");
            goto reject;
        }
        v = JS_GetIterator2(ctx, items, method);
        if (JS_IsException(v))
            goto reject;
        iter = JS_CreateAsyncFromSyncIterator(ctx, v);
        JS_FreeValue(ctx, v);
        if (JS_IsException(iter))
            goto reject;
    } else {
        if (!JS_IsFunction(ctx, method)) {
            JS_ThrowTypeError(ctx, "value is not async iterable");
            goto reject;
        }
        iter = JS_GetIterator2(ctx, items, method);
        if (JS_IsException(iter))
            goto reject;
    }
    JS_FreeValue(ctx, method);
    method = JS_UNDEFINED;
    next_method = JS_GetProperty(ctx, iter, JS_ATOM_next);
    if (JS_IsException(next_method))
        goto reject;
    if (JS_IsConstructor(ctx, this_val))
        r = JS_CallConstructor(ctx, this_val, 0, NULL);
    else
        r = JS_NewArray(ctx);
    if (JS_IsException(r))
        goto reject;
    data[FROMASYNC_DATA_RESOLVE] = (JSValueConst)resolving_funcs[0];
    data[FROMASYNC_DATA_REJECT] = (JSValueConst)resolving_funcs[1];
    data[FROMASYNC_DATA_ARRAY] = (JSValueConst)r;
    data[FROMASYNC_DATA_ITER] = (JSValueConst)iter;
    data[FROMASYNC_DATA_NEXT] = (JSValueConst)next_method;
    data[FROMASYNC_DATA_K] = (JSValueConst)JS_NewInt32(ctx, 0);
    data[FROMASYNC_DATA_MAPFN] = mapfn;
    data[FROMASYNC_DATA_THIS_ARG] = this_arg;
    js_array_fromAsync_step(ctx, data);
    goto done;
reject:
    js_array_fromAsync_reject(ctx, resolving_funcs[1]);
done:
    JS_FreeValue(ctx, method);
    JS_FreeValue(ctx, iter);
    JS_FreeValue(ctx, next_method);
    JS_FreeValue(ctx, r);
    JS_FreeValue(ctx, resolving_funcs[0]);
    JS_FreeValue(ctx, resolving_funcs[1]);
    if (js_exception_uncatchable(ctx)) {
        JS_FreeValue(ctx, promise);
        return JS_EXCEPTION;
    }
    return promise;
}

static JSValue js_array_of(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSValue obj, args[1];
    int i;

    if (JS_IsConstructor(ctx, this_val)) {
        args[0] = JS_NewInt32(ctx, argc);
        obj = JS_CallConstructor(ctx, this_val, 1, (JSValueConst*)args);
    } else {
        obj = JS_NewArray(ctx);
    }
    if (JS_IsException(obj))
        return JS_EXCEPTION;
    for (i = 0; i < argc; i++) {
        if (JS_CreateDataPropertyUint32(ctx, obj, i, JS_DupValue(ctx, argv[i]),
                JS_PROP_THROW)
            < 0) {
            goto fail;
        }
    }
    if (JS_SetProperty(ctx, obj, JS_ATOM_length, JS_NewUint32(ctx, argc)) < 0) {
    fail:
        JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    return obj;
}

static JSValue js_array_isArray(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    int ret;
    ret = JS_IsArray(ctx, argv[0]);
    if (ret < 0)
        return JS_EXCEPTION;
    else
        return JS_NewBool(ctx, ret);
}

JSValue js_get_this(JSContext* ctx,
    JSValueConst this_val)
{
    return JS_DupValue(ctx, this_val);
}

static JSValue JS_ArraySpeciesGetCtor(JSContext* ctx, JSValueConst obj)
{
    JSValue ctor, species;
    int res;
    JSContext* realm;

    res = JS_IsArray(ctx, obj);
    if (res < 0)
        return JS_EXCEPTION;
    if (!res)
        return JS_UNDEFINED;
    ctor = JS_GetProperty(ctx, obj, JS_ATOM_constructor);
    if (JS_IsException(ctor))
        return ctor;
    if (JS_IsConstructor(ctx, ctor)) {
        realm = JS_GetFunctionRealm(ctx, ctor);
        if (!realm) {
            JS_FreeValue(ctx, ctor);
            return JS_EXCEPTION;
        }
        if (realm != ctx && js_same_value(ctx, ctor, realm->array_ctor)) {
            JS_FreeValue(ctx, ctor);
            ctor = JS_UNDEFINED;
        }
    }
    if (JS_IsObject(ctor)) {
        species = JS_GetProperty(ctx, ctor, JS_ATOM_Symbol_species);
        JS_FreeValue(ctx, ctor);
        if (JS_IsException(species))
            return species;
        ctor = species;
        if (JS_IsNull(ctor))
            ctor = JS_UNDEFINED;
    }
    if (!JS_IsUndefined(ctor) && js_same_value(ctx, ctor, ctx->array_ctor)) {
        JS_FreeValue(ctx, ctor);
        ctor = JS_UNDEFINED;
    }
    return ctor;
}

static JSValue JS_ArrayCreateFromCtor(JSContext* ctx, JSValueConst ctor, int64_t len)
{
    JSValue len_val, ret;

    len_val = JS_NewInt64(ctx, len);
    if (JS_IsUndefined(ctor)) {
        ret = js_array_constructor(ctx, JS_UNDEFINED, 1, (JSValueConst*)&len_val);
    } else {
        ret = JS_CallConstructor(ctx, ctor, 1, (JSValueConst*)&len_val);
    }
    JS_FreeValue(ctx, len_val);
    return ret;
}

JSValue JS_ArraySpeciesCreate(JSContext* ctx, JSValueConst obj, int64_t len)
{
    JSValue ctor, ret;

    ctor = JS_ArraySpeciesGetCtor(ctx, obj);
    if (JS_IsException(ctor))
        return ctor;
    ret = JS_ArrayCreateFromCtor(ctx, ctor, len);
    JS_FreeValue(ctx, ctor);
    return ret;
}

static int JS_isConcatSpreadable(JSContext* ctx, JSValueConst obj)
{
    JSValue val;

    if (!JS_IsObject(obj))
        return FALSE;
    val = JS_GetProperty(ctx, obj, JS_ATOM_Symbol_isConcatSpreadable);
    if (JS_IsException(val))
        return -1;
    if (!JS_IsUndefined(val))
        return JS_ToBoolFree(ctx, val);
    return JS_IsArray(ctx, obj);
}

// Get(obj, idx) with no HasProperty first; *pval stays undefined on failure and is otherwise owned by the caller
static int js_read_element(JSContext* ctx, JSValueConst obj, int64_t idx, JSValue* pval)
{
    JSValue val = JS_GetPropertyInt64(ctx, obj, idx);
    if (JS_IsException(val)) {
        *pval = JS_UNDEFINED;
        return -1;
    }
    *pval = val;
    return 0;
}

JSValue js_array_at(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSValue obj, ret;
    int64_t len, idx;
    JSValue* arrp;
    uint32_t count;

    obj = JS_ToObject(ctx, this_val);
    if (js_get_length64(ctx, &len, obj))
        goto exception;

    if (JS_ToInt64Sat(ctx, &idx, argv[0]))
        goto exception;

    if (idx < 0)
        idx = len + idx;
    if (idx < 0 || idx >= len) {
        ret = JS_UNDEFINED;
    } else if (js_get_fast_array(ctx, obj, &arrp, &count) && idx < count) {
        ret = JS_DupValue(ctx, arrp[idx]);
    } else {
        if (js_read_element(ctx, obj, idx, &ret))
            goto exception;
    }
    JS_FreeValue(ctx, obj);
    return ret;
exception:
    JS_FreeValue(ctx, obj);
    return JS_EXCEPTION;
}

JSValue js_array_with(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSValue arr, obj, ret, *arrp, *pval;
    JSObject* p;
    int64_t i, len, idx;
    uint32_t count32;

    ret = JS_EXCEPTION;
    arr = JS_UNDEFINED;
    obj = JS_ToObject(ctx, this_val);
    if (js_get_length64(ctx, &len, obj))
        goto exception;

    if (JS_ToInt64Sat(ctx, &idx, argv[0]))
        goto exception;

    if (idx < 0)
        idx = len + idx;

    if (idx < 0 || idx >= len) {
        JS_ThrowRangeError(ctx, "invalid array index: %" PRId64, idx);
        goto exception;
    }

    arr = js_allocate_fast_array(ctx, len);
    if (JS_IsException(arr))
        goto exception;

    p = JS_VALUE_GET_OBJ(arr);
    i = 0;
    pval = p->u.array.u.values;
    if (js_get_fast_array(ctx, obj, &arrp, &count32) && count32 == len) {
        for (; i < idx; i++, pval++)
            *pval = JS_DupValue(ctx, arrp[i]);
        *pval = JS_DupValue(ctx, argv[1]);
        for (i++, pval++; i < len; i++, pval++)
            *pval = JS_DupValue(ctx, arrp[i]);
    } else {
        for (; i < idx; i++, pval++) {
            if (dyn_poll_interrupts(ctx, i))
                goto exception;
            if (js_read_element(ctx, obj, i, pval))
                goto exception;
        }
        *pval = JS_DupValue(ctx, argv[1]);
        for (i++, pval++; i < len; i++, pval++) {
            if (dyn_poll_interrupts(ctx, i))
                goto exception;
            if (js_read_element(ctx, obj, i, pval))
                goto exception;
        }
    }

    ret = arr;
    arr = JS_UNDEFINED;

exception:
    JS_FreeValue(ctx, arr);
    JS_FreeValue(ctx, obj);
    return ret;
}

JSValue js_array_concat(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSValue obj, arr, val;
    JSValueConst e;
    int64_t len, k, n;
    int i, res, arr_plain;

    arr = JS_UNDEFINED;
    obj = JS_ToObject(ctx, this_val);
    if (JS_IsException(obj))
        goto exception;

    arr = JS_ArraySpeciesCreate(ctx, obj, 0);
    if (JS_IsException(arr))
        goto exception;
    arr_plain = JS_VALUE_GET_TAG(arr) == JS_TAG_OBJECT && JS_VALUE_GET_OBJ(arr)->class_id == JS_CLASS_ARRAY;
    n = 0;
    for (i = -1; i < argc; i++) {
        if (i < 0)
            e = obj;
        else
            e = argv[i];

        res = JS_isConcatSpreadable(ctx, e);
        if (res < 0)
            goto exception;
        if (res) {
            if (js_get_length64(ctx, &len, e))
                goto exception;
            if (n + len > MAX_SAFE_INTEGER) {
                JS_ThrowTypeError(ctx, "Array too long");
                goto exception;
            }
            if (arr_plain && len > 0 && JS_VALUE_GET_TAG(e) == JS_TAG_OBJECT) {
                JSObject* sp = JS_VALUE_GET_OBJ(e);
                JSObject* tp = JS_VALUE_GET_OBJ(arr);
                if (sp->class_id == JS_CLASS_ARRAY && sp->fast_array && len == sp->u.array.count
                    && tp->fast_array && tp->extensible && (int64_t)tp->u.array.count == n
                    && n + len <= INT32_MAX && JS_VALUE_GET_TAG(tp->prop[0].u.value) == JS_TAG_INT
                    && (get_shape_prop(tp->shape)->flags & JS_PROP_WRITABLE) != 0) {
                    uint32_t j, c = (uint32_t)len;
                    if (expand_fast_array(ctx, tp, (uint32_t)(n + len)))
                        goto exception;
                    for (j = 0; j < c; j++)
                        tp->u.array.u.values[n + j] = JS_DupValue(ctx, sp->u.array.u.values[j]);
                    tp->u.array.count = (uint32_t)(n + len);
                    if ((uint32_t)JS_VALUE_GET_INT(tp->prop[0].u.value) < tp->u.array.count)
                        tp->prop[0].u.value = JS_NewInt32(ctx, (int32_t)tp->u.array.count);
                    n += len;
                    continue;
                }
                if (sp->class_id == JS_CLASS_ARRAY && !sp->fast_array) {
                    js_slow_array_try_convert_fast(ctx, sp);
                    res = js_slow_array_fill_range(ctx, sp, arr,
                        0, len, n, FALSE);
                    if (res < 0)
                        goto exception;
                    if (res > 0) {
                        n += len;
                        continue;
                    }
                }
            }
            for (k = 0; k < len; k++, n++) {
                if (js_poll_interrupts(ctx))
                    goto exception;
                res = JS_TryGetPropertyInt64(ctx, e, k, &val);
                if (res < 0)
                    goto exception;
                if (res) {
                    if (JS_DefinePropertyValueInt64(ctx, arr, n, val,
                            JS_PROP_C_W_E | JS_PROP_THROW)
                        < 0)
                        goto exception;
                }
            }
        } else {
            if (n >= MAX_SAFE_INTEGER) {
                JS_ThrowTypeError(ctx, "Array too long");
                goto exception;
            }
            if (JS_DefinePropertyValueInt64(ctx, arr, n, JS_DupValue(ctx, e),
                    JS_PROP_C_W_E | JS_PROP_THROW)
                < 0)
                goto exception;
            n++;
        }
    }
    if (JS_SetProperty(ctx, arr, JS_ATOM_length, JS_NewInt64(ctx, n)) < 0)
        goto exception;

    JS_FreeValue(ctx, obj);
    return arr;

exception:
    JS_FreeValue(ctx, arr);
    JS_FreeValue(ctx, obj);
    return JS_EXCEPTION;
}

JSValue js_typed_array___speciesCreate(JSContext* ctx,
    JSValueConst this_val,
    int argc, JSValueConst* argv);

static force_inline int js_array_try_get_fast(JSContext* ctx, JSValueConst obj, int64_t k, JSValue* pval)
{
    JSObject* p = JS_VALUE_GET_OBJ(obj);
    if (likely(p->class_id == JS_CLASS_ARRAY && p->fast_array && (uint64_t)k < p->u.array.count)) {
        *pval = JS_DupValue(ctx, p->u.array.u.values[k]);
        return TRUE;
    }
    return JS_TryGetPropertyInt64(ctx, obj, k, pval);
}

static force_inline int js_array_fast_push_el(JSContext* ctx, JSValueConst arr, int64_t idx, JSValue val)
{
    if (likely(JS_VALUE_GET_TAG(arr) == JS_TAG_OBJECT && (uint64_t)idx < (uint64_t)INT32_MAX)) {
        JSObject* dp = JS_VALUE_GET_OBJ(arr);
        if (likely(dp->class_id == JS_CLASS_ARRAY && dp->fast_array
                && (uint64_t)idx == dp->u.array.count && dp->extensible
                && JS_VALUE_GET_TAG(dp->prop[0].u.value) == JS_TAG_INT
                && (get_shape_prop(dp->shape)->flags & JS_PROP_WRITABLE))) {
            uint32_t new_len = dp->u.array.count + 1;
            if (new_len > (uint32_t)JS_VALUE_GET_INT(dp->prop[0].u.value))
                dp->prop[0].u.value = JS_NewInt32(ctx, (int32_t)new_len);
            if (unlikely(new_len > dp->u.array.u1.size)) {
                if (expand_fast_array(ctx, dp, new_len)) {
                    JS_FreeValue(ctx, val);
                    return -1;
                }
            }
            dp->u.array.u.values[new_len - 1] = val;
            dp->u.array.count = new_len;
            return 1;
        }
    }
    return JS_DefinePropertyValueInt64(ctx, arr, idx, val, JS_PROP_C_W_E | JS_PROP_THROW);
}

JSValue js_array_every(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int special)
{
    JSValue obj, val, index_val, res, ret;
    JSValueConst args[3];
    JSValueConst func, this_arg;
    int64_t len, k, n;
    int present;
    JSCallPrep cp;

    ret = JS_UNDEFINED;
    val = JS_UNDEFINED;
    cp.fr = NULL;
    if (special & special_TA) {
        obj = JS_DupValue(ctx, this_val);
        len = js_typed_array_get_length_unsafe(ctx, obj);
        if (len < 0)
            goto exception;
    } else {
        obj = JS_ToObject(ctx, this_val);
        if (JS_IsException(obj) || js_get_length64(ctx, &len, obj))
            goto exception;
    }
    func = argv[0];
    this_arg = JS_UNDEFINED;
    if (argc > 1)
        this_arg = argv[1];

    if (check_function(ctx, func))
        goto exception;

    switch (special) {
    case special_every:
    case special_every | special_TA:
        ret = JS_TRUE;
        break;
    case special_some:
    case special_some | special_TA:
        ret = JS_FALSE;
        break;
    case special_map:
        ret = JS_ArraySpeciesCreate(ctx, obj, len);
        if (JS_IsException(ret))
            goto exception;
        if (len > 0 && len < INT32_MAX && JS_VALUE_GET_TAG(ret) == JS_TAG_OBJECT
            && JS_VALUE_GET_TAG(obj) == JS_TAG_OBJECT) {
            JSObject* dp = JS_VALUE_GET_OBJ(ret);
            JSObject* sp_arr = JS_VALUE_GET_OBJ(obj);
            if (dp->class_id == JS_CLASS_ARRAY && dp->fast_array && dp->u.array.count == 0
                && sp_arr->class_id == JS_CLASS_ARRAY && sp_arr->fast_array
                && sp_arr->u.array.count == (uint64_t)len) {
                if (expand_fast_array(ctx, dp, (uint32_t)len))
                    goto exception;
            }
        }
        break;
    case special_filter:
        ret = JS_ArraySpeciesCreate(ctx, obj, 0);
        if (JS_IsException(ret))
            goto exception;
        break;
    case special_map | special_TA:
        args[0] = obj;
        args[1] = JS_NewInt32(ctx, len);
        ret = js_typed_array___speciesCreate(ctx, JS_UNDEFINED, 2, args);
        if (JS_IsException(ret))
            goto exception;
        break;
    case special_filter | special_TA:
        ret = JS_NewArray(ctx);
        if (JS_IsException(ret))
            goto exception;
        break;
    }
    n = 0;

    if (js_call_prep_begin(ctx, &cp, func, this_arg, 3) < 0)
        goto exception;
    for (k = 0; k < len; k++) {
        if (js_poll_interrupts(ctx))
            goto exception;
        if (special & special_TA) {
            val = JS_GetPropertyInt64(ctx, obj, k);
            if (JS_IsException(val))
                goto exception;
            present = TRUE;
        } else {
            present = js_array_try_get_fast(ctx, obj, k, &val);
            if (present < 0)
                goto exception;
        }
        if (present) {
            index_val = JS_NewInt64(ctx, k);
            if (JS_IsException(index_val))
                goto exception;
            args[0] = val;
            args[1] = index_val;
            args[2] = obj;
            res = js_call_prep_dup(ctx, &cp, args);
            JS_FreeValue(ctx, index_val);
            if (JS_IsException(res))
                goto exception;
            switch (special) {
            case special_every:
            case special_every | special_TA:
                if (!JS_ToBoolFree(ctx, res)) {
                    ret = JS_FALSE;
                    goto done;
                }
                break;
            case special_some:
            case special_some | special_TA:
                if (JS_ToBoolFree(ctx, res)) {
                    ret = JS_TRUE;
                    goto done;
                }
                break;
            case special_map:
                if (unlikely(js_array_fast_push_el(ctx, ret, k, res) < 0))
                    goto exception;
                break;
            case special_map | special_TA:
                if (JS_SetPropertyValue(ctx, ret, JS_NewInt32(ctx, k), res, JS_PROP_THROW) < 0)
                    goto exception;
                break;
            case special_filter:
            case special_filter | special_TA:
                if (JS_ToBoolFree(ctx, res)) {
                    if (unlikely(js_array_fast_push_el(ctx, ret, n++, JS_DupValue(ctx, val)) < 0))
                        goto exception;
                }
                break;
            default:
                JS_FreeValue(ctx, res);
                break;
            }
            JS_FreeValue(ctx, val);
            val = JS_UNDEFINED;
        }
    }
done:
    js_call_prep_end(ctx, &cp);
    if (special == (special_filter | special_TA)) {
        JSValue arr;
        args[0] = obj;
        args[1] = JS_NewInt32(ctx, n);
        arr = js_typed_array___speciesCreate(ctx, JS_UNDEFINED, 2, args);
        if (JS_IsException(arr))
            goto exception;
        args[0] = ret;
        res = JS_Invoke(ctx, arr, JS_ATOM_set, 1, args);
        if (check_exception_free(ctx, res)) {
            JS_FreeValue(ctx, arr);
            goto exception;
        }
        JS_FreeValue(ctx, ret);
        ret = arr;
    }
    JS_FreeValue(ctx, val);
    JS_FreeValue(ctx, obj);
    return ret;

exception:
    js_call_prep_end(ctx, &cp);
    JS_FreeValue(ctx, ret);
    JS_FreeValue(ctx, val);
    JS_FreeValue(ctx, obj);
    return JS_EXCEPTION;
}

JSValue js_array_reduce(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int special)
{
    JSValue obj, val, index_val, acc, acc1;
    JSValueConst args[4];
    JSValueConst func;
    int64_t len, k, k1;
    int present;
    JSCallPrep cp;

    acc = JS_UNDEFINED;
    val = JS_UNDEFINED;
    cp.fr = NULL;
    if (special & special_TA) {
        obj = JS_DupValue(ctx, this_val);
        len = js_typed_array_get_length_unsafe(ctx, obj);
        if (len < 0)
            goto exception;
    } else {
        obj = JS_ToObject(ctx, this_val);
        if (JS_IsException(obj) || js_get_length64(ctx, &len, obj))
            goto exception;
    }
    func = argv[0];

    if (check_function(ctx, func))
        goto exception;

    k = 0;
    if (argc > 1) {
        acc = JS_DupValue(ctx, argv[1]);
    } else {
        for (;;) {
            if (js_poll_interrupts(ctx))
                goto exception;
            if (k >= len) {
                JS_ThrowTypeError(ctx, "empty array");
                goto exception;
            }
            k1 = (special & special_reduceRight) ? len - k - 1 : k;
            k++;
            if (special & special_TA) {
                acc = JS_GetPropertyInt64(ctx, obj, k1);
                if (JS_IsException(acc))
                    goto exception;
                break;
            } else {
                present = JS_TryGetPropertyInt64(ctx, obj, k1, &acc);
                if (present < 0)
                    goto exception;
                if (present)
                    break;
            }
        }
    }
    if (js_call_prep_begin(ctx, &cp, func, JS_UNDEFINED, 4) < 0)
        goto exception;
    for (; k < len; k++) {
        if (js_poll_interrupts(ctx))
            goto exception;
        k1 = (special & special_reduceRight) ? len - k - 1 : k;
        if (special & special_TA) {
            val = JS_GetPropertyInt64(ctx, obj, k1);
            if (JS_IsException(val))
                goto exception;
            present = TRUE;
        } else {
            present = js_array_try_get_fast(ctx, obj, k1, &val);
            if (present < 0)
                goto exception;
        }
        if (present) {
            index_val = JS_NewInt64(ctx, k1);
            if (JS_IsException(index_val))
                goto exception;
            args[0] = acc;
            args[1] = val;
            args[2] = index_val;
            args[3] = obj;
            acc1 = js_call_prep_dup(ctx, &cp, args);
            JS_FreeValue(ctx, index_val);
            JS_FreeValue(ctx, val);
            val = JS_UNDEFINED;
            if (JS_IsException(acc1))
                goto exception;
            JS_FreeValue(ctx, acc);
            acc = acc1;
        }
    }
    js_call_prep_end(ctx, &cp);
    JS_FreeValue(ctx, obj);
    return acc;

exception:
    js_call_prep_end(ctx, &cp);
    JS_FreeValue(ctx, acc);
    JS_FreeValue(ctx, val);
    JS_FreeValue(ctx, obj);
    return JS_EXCEPTION;
}

JSValue js_array_fill(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSValue obj;
    int64_t len, start, end;

    obj = JS_ToObject(ctx, this_val);
    if (js_get_length64(ctx, &len, obj))
        goto exception;

    start = 0;
    if (argc > 1 && !JS_IsUndefined(argv[1])) {
        if (JS_ToInt64Clamp(ctx, &start, argv[1], 0, len, len))
            goto exception;
    }

    end = len;
    if (argc > 2 && !JS_IsUndefined(argv[2])) {
        if (JS_ToInt64Clamp(ctx, &end, argv[2], 0, len, len))
            goto exception;
    }

    {
        JSValue* arrp;
        uint32_t count;
        if (js_get_fast_array(ctx, obj, &arrp, &count) && end <= count) {
            while (start < end) {
                int64_t stop = min_int64(end, (start | DYN_POLL_MASK) + 1);
                if (dyn_poll_interrupts(ctx, start))
                    goto exception;
                for (; start < stop; start++)
                    set_value(ctx, &arrp[start], JS_DupValue(ctx, argv[0]));
            }
            return obj;
        }
        if (js_get_fast_array(ctx, obj, &arrp, &count) && start <= count && end > count
            && end <= INT32_MAX && can_extend_fast_array(JS_VALUE_GET_OBJ(obj))) {
            JSObject* p = JS_VALUE_GET_OBJ(obj);
            if (expand_fast_array(ctx, p, (uint32_t)end))
                goto exception;
            arrp = p->u.array.u.values;
            for (; start < count; start++)
                set_value(ctx, &arrp[start], JS_DupValue(ctx, argv[0]));
            for (; start < end; start++) {
                if (dyn_poll_interrupts(ctx, start)) {
                    p->u.array.count = (uint32_t)start;
                    goto exception;
                }
                arrp[start] = JS_DupValue(ctx, argv[0]);
            }
            p->u.array.count = (uint32_t)end;
            return obj;
        }
    }
    while (start < end) {
        if (dyn_poll_interrupts(ctx, start))
            goto exception;
        if (JS_SetPropertyInt64(ctx, obj, start,
                JS_DupValue(ctx, argv[0]))
            < 0)
            goto exception;
        start++;
    }
    return obj;

exception:
    JS_FreeValue(ctx, obj);
    return JS_EXCEPTION;
}

static inline int64_t js_array_int_prescan(const JSValue* arrp, int64_t n, int64_t end, int v)
{
    while (n + 4 <= end) {
        int m = 0, k;
        for (k = 0; k < 4; k++) {
            JSValueConst e = arrp[n + k];
            m |= (JS_VALUE_GET_TAG(e) != JS_TAG_INT) | (JS_VALUE_GET_INT(e) == v);
        }
        if (m)
            break;
        n += 4;
    }
    return n;
}

JSValue js_array_includes(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSValue obj, val;
    int64_t len, n;
    JSValue* arrp;
    uint32_t count;
    int res;

    obj = JS_ToObject(ctx, this_val);
    if (JS_IsException(obj) || js_get_length64(ctx, &len, obj))
        goto exception;

    res = FALSE;
    if (len > 0) {
        n = 0;
        if (argc > 1) {
            if (JS_ToInt64Clamp(ctx, &n, argv[1], 0, len, len))
                goto exception;
        }
        if (js_get_fast_array(ctx, obj, &arrp, &count)) {
            if (JS_VALUE_GET_TAG(argv[0]) == JS_TAG_INT) {
                int v = JS_VALUE_GET_INT(argv[0]);
                while (n < count) {
                    int64_t nend = (n | DYN_POLL_MASK) + 1;
                    if (nend > count)
                        nend = count;
                    if (dyn_poll_interrupts(ctx, n))
                        goto exception;
                    n = js_array_int_prescan(arrp, n, nend, v);
                    for (; n < nend; n++) {
                        JSValueConst e = arrp[n];
                        if (JS_VALUE_GET_TAG(e) == JS_TAG_INT) {
                            if (JS_VALUE_GET_INT(e) == v) {
                                res = TRUE;
                                goto done;
                            }
                        } else if (js_strict_eq2(ctx, argv[0], e,
                                       JS_EQ_SAME_VALUE_ZERO)) {
                            res = TRUE;
                            goto done;
                        }
                    }
                }
            } else {
                while (n < count) {
                    int64_t nend = (n | DYN_POLL_MASK) + 1;
                    if (nend > count)
                        nend = count;
                    if (dyn_poll_interrupts(ctx, n))
                        goto exception;
                    for (; n < nend; n++) {
                        if (js_strict_eq2(ctx, argv[0], arrp[n],
                                JS_EQ_SAME_VALUE_ZERO)) {
                            res = TRUE;
                            goto done;
                        }
                    }
                }
            }
        } else {
            JSObject* p = JS_VALUE_GET_OBJ(obj);
            if (js_slow_array_scan_start(ctx, p)) {
                JSShape* sh = p->shape;
                JSShapeProperty* prs = get_shape_prop(sh);
                int64_t i;
                int eligible = 1;
                if (JS_IsUndefined(argv[0])) {
                    int64_t occ = 0;
                    for (i = 0; eligible && i < sh->prop_count; i++, prs++) {
                        JSAtom a = prs->atom;
                        if (a == JS_ATOM_NULL || !__JS_AtomIsTaggedInt(a))
                            continue;
                        if (prs->flags & JS_PROP_TMASK) {
                            eligible = 0;
                            break;
                        }
                        if ((int64_t)__JS_AtomToUInt32(a) < n)
                            continue;
                        occ++;
                        if (JS_IsUndefined(p->prop[i].u.value)) {
                            res = TRUE;
                            break;
                        }
                    }
                    if (eligible && !res && occ < len - n)
                        res = TRUE;
                } else if (JS_VALUE_GET_TAG(argv[0]) == JS_TAG_INT) {
                    int v = JS_VALUE_GET_INT(argv[0]);
                    for (i = 0; eligible && i < sh->prop_count; i++, prs++) {
                        JSAtom a = prs->atom;
                        JSValueConst e;
                        if (a == JS_ATOM_NULL || !__JS_AtomIsTaggedInt(a))
                            continue;
                        if (prs->flags & JS_PROP_TMASK) {
                            eligible = 0;
                            break;
                        }
                        if ((int64_t)__JS_AtomToUInt32(a) < n)
                            continue;
                        e = p->prop[i].u.value;
                        if (JS_VALUE_GET_TAG(e) == JS_TAG_INT) {
                            if (JS_VALUE_GET_INT(e) == v) {
                                res = TRUE;
                                goto done;
                            }
                        } else if (js_strict_eq2(ctx, argv[0], e,
                                       JS_EQ_SAME_VALUE_ZERO)) {
                            res = TRUE;
                            goto done;
                        }
                    }
                } else {
                    for (i = 0; eligible && i < sh->prop_count; i++, prs++) {
                        JSAtom a = prs->atom;
                        if (a == JS_ATOM_NULL || !__JS_AtomIsTaggedInt(a))
                            continue;
                        if (prs->flags & JS_PROP_TMASK) {
                            eligible = 0;
                            break;
                        }
                        if ((int64_t)__JS_AtomToUInt32(a) < n)
                            continue;
                        if (js_strict_eq2(ctx, argv[0], p->prop[i].u.value,
                                JS_EQ_SAME_VALUE_ZERO)) {
                            res = TRUE;
                            goto done;
                        }
                    }
                }
                if (eligible)
                    goto done;
                res = FALSE;
            }
        }
        for (; n < len; n++) {
            if (dyn_poll_interrupts(ctx, n))
                goto exception;
            val = JS_GetPropertyInt64(ctx, obj, n);
            if (JS_IsException(val))
                goto exception;
            if (js_strict_eq2(ctx, argv[0], val,
                    JS_EQ_SAME_VALUE_ZERO)) {
                JS_FreeValue(ctx, val);
                res = TRUE;
                break;
            }
            JS_FreeValue(ctx, val);
        }
    }
done:
    JS_FreeValue(ctx, obj);
    return JS_NewBool(ctx, res);

exception:
    JS_FreeValue(ctx, obj);
    return JS_EXCEPTION;
}

JSValue js_array_indexOf(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSValue obj, val;
    int64_t len, n, res;
    JSValue* arrp;
    uint32_t count;

    obj = JS_ToObject(ctx, this_val);
    if (JS_IsException(obj) || js_get_length64(ctx, &len, obj))
        goto exception;

    res = -1;
    if (len > 0) {
        n = 0;
        if (argc > 1) {
            if (JS_ToInt64Clamp(ctx, &n, argv[1], 0, len, len))
                goto exception;
        }
        if (js_get_fast_array(ctx, obj, &arrp, &count)) {
            if (JS_VALUE_GET_TAG(argv[0]) == JS_TAG_INT) {
                int v = JS_VALUE_GET_INT(argv[0]);
                while (n < count) {
                    int64_t nend = (n | DYN_POLL_MASK) + 1;
                    if (nend > count)
                        nend = count;
                    if (dyn_poll_interrupts(ctx, n))
                        goto exception;
                    n = js_array_int_prescan(arrp, n, nend, v);
                    for (; n < nend; n++) {
                        JSValueConst e = arrp[n];
                        if (JS_VALUE_GET_TAG(e) == JS_TAG_INT) {
                            if (JS_VALUE_GET_INT(e) == v) {
                                res = n;
                                goto done;
                            }
                        } else if (js_strict_eq2(ctx, argv[0], e, JS_EQ_STRICT)) {
                            res = n;
                            goto done;
                        }
                    }
                }
            } else {
                while (n < count) {
                    int64_t nend = (n | DYN_POLL_MASK) + 1;
                    if (nend > count)
                        nend = count;
                    if (dyn_poll_interrupts(ctx, n))
                        goto exception;
                    for (; n < nend; n++) {
                        if (js_strict_eq2(ctx, argv[0], arrp[n], JS_EQ_STRICT)) {
                            res = n;
                            goto done;
                        }
                    }
                }
            }
        } else {
            JSObject* p = JS_VALUE_GET_OBJ(obj);
            if (js_slow_array_scan_start(ctx, p)) {
                JSShape* sh = p->shape;
                JSShapeProperty* prs = get_shape_prop(sh);
                int64_t i;
                int eligible = 1;
                if (!JS_IsUndefined(argv[0])) {
                    if (JS_VALUE_GET_TAG(argv[0]) == JS_TAG_INT) {
                        int v = JS_VALUE_GET_INT(argv[0]);
                        for (i = 0; eligible && i < sh->prop_count;
                            i++, prs++) {
                            JSAtom a = prs->atom;
                            JSValueConst e;
                            uint32_t idx;
                            if (a == JS_ATOM_NULL || !__JS_AtomIsTaggedInt(a))
                                continue;
                            if (prs->flags & JS_PROP_TMASK) {
                                eligible = 0;
                                break;
                            }
                            idx = __JS_AtomToUInt32(a);
                            if ((int64_t)idx < n)
                                continue;
                            e = p->prop[i].u.value;
                            if (JS_VALUE_GET_TAG(e) == JS_TAG_INT) {
                                if (JS_VALUE_GET_INT(e) == v && (res < 0 || (int64_t)idx < res)) {
                                    res = idx;
                                }
                            } else if (js_strict_eq2(ctx, argv[0], e,
                                           JS_EQ_STRICT)
                                && (res < 0 || (int64_t)idx < res)) {
                                res = idx;
                            }
                        }
                    } else {
                        for (i = 0; eligible && i < sh->prop_count;
                            i++, prs++) {
                            JSAtom a = prs->atom;
                            uint32_t idx;
                            if (a == JS_ATOM_NULL || !__JS_AtomIsTaggedInt(a))
                                continue;
                            if (prs->flags & JS_PROP_TMASK) {
                                eligible = 0;
                                break;
                            }
                            idx = __JS_AtomToUInt32(a);
                            if ((int64_t)idx < n)
                                continue;
                            if (js_strict_eq2(ctx, argv[0],
                                    p->prop[i].u.value,
                                    JS_EQ_STRICT)
                                && (res < 0 || (int64_t)idx < res)) {
                                res = idx;
                            }
                        }
                    }
                    if (eligible)
                        goto done;
                    res = -1;
                }
            }
        }
        for (; n < len; n++) {
            int present;
            if (dyn_poll_interrupts(ctx, n))
                goto exception;
            present = JS_TryGetPropertyInt64(ctx, obj, n, &val);
            if (present < 0)
                goto exception;
            if (present) {
                if (js_strict_eq2(ctx, argv[0], val, JS_EQ_STRICT)) {
                    JS_FreeValue(ctx, val);
                    res = n;
                    break;
                }
                JS_FreeValue(ctx, val);
            }
        }
    }
done:
    JS_FreeValue(ctx, obj);
    return JS_NewInt64(ctx, res);

exception:
    JS_FreeValue(ctx, obj);
    return JS_EXCEPTION;
}

JSValue js_array_lastIndexOf(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSValue obj, val;
    int64_t len, n, res;
    JSValue* arrp;
    uint32_t count;
    int present;

    obj = JS_ToObject(ctx, this_val);
    if (JS_IsException(obj) || js_get_length64(ctx, &len, obj))
        goto exception;

    res = -1;
    if (len > 0) {
        n = len - 1;
        if (argc > 1) {
            if (JS_ToInt64Clamp(ctx, &n, argv[1], -1, len - 1, len))
                goto exception;
        }
        if (js_get_fast_array(ctx, obj, &arrp, &count) && n < count) {
            if (JS_VALUE_GET_TAG(argv[0]) == JS_TAG_INT) {
                int v = JS_VALUE_GET_INT(argv[0]);
                while (n >= 0) {
                    int64_t nend = n - DYN_POLL_INTERVAL;
                    if (nend < -1)
                        nend = -1;
                    if (dyn_poll_interrupts(ctx, n))
                        goto exception;
                    for (; n > nend; n--) {
                        JSValueConst e = arrp[n];
                        if (JS_VALUE_GET_TAG(e) == JS_TAG_INT) {
                            if (JS_VALUE_GET_INT(e) == v) {
                                res = n;
                                goto done;
                            }
                        } else if (js_strict_eq2(ctx, argv[0], e, JS_EQ_STRICT)) {
                            res = n;
                            goto done;
                        }
                    }
                }
            } else {
                while (n >= 0) {
                    int64_t nend = n - DYN_POLL_INTERVAL;
                    if (nend < -1)
                        nend = -1;
                    if (dyn_poll_interrupts(ctx, n))
                        goto exception;
                    for (; n > nend; n--) {
                        if (js_strict_eq2(ctx, argv[0], arrp[n], JS_EQ_STRICT)) {
                            res = n;
                            goto done;
                        }
                    }
                }
            }
            goto done;
        }
        {
            JSObject* p = JS_VALUE_GET_OBJ(obj);
            if (js_slow_array_scan_start(ctx, p) && !JS_IsUndefined(argv[0])) {
                JSShape* sh = p->shape;
                JSShapeProperty* prs = get_shape_prop(sh);
                int64_t i;
                int eligible = 1;
                if (JS_VALUE_GET_TAG(argv[0]) == JS_TAG_INT) {
                    int v = JS_VALUE_GET_INT(argv[0]);
                    for (i = 0; eligible && i < sh->prop_count; i++, prs++) {
                        JSAtom a = prs->atom;
                        JSValueConst e;
                        uint32_t idx;
                        if (a == JS_ATOM_NULL || !__JS_AtomIsTaggedInt(a))
                            continue;
                        if (prs->flags & JS_PROP_TMASK) {
                            eligible = 0;
                            break;
                        }
                        idx = __JS_AtomToUInt32(a);
                        if ((int64_t)idx > n)
                            continue;
                        e = p->prop[i].u.value;
                        if (JS_VALUE_GET_TAG(e) == JS_TAG_INT) {
                            if (JS_VALUE_GET_INT(e) == v && idx > res)
                                res = idx;
                        } else if (js_strict_eq2(ctx, argv[0], e,
                                       JS_EQ_STRICT)
                            && idx > res) {
                            res = idx;
                        }
                    }
                } else {
                    for (i = 0; eligible && i < sh->prop_count; i++, prs++) {
                        JSAtom a = prs->atom;
                        uint32_t idx;
                        if (a == JS_ATOM_NULL || !__JS_AtomIsTaggedInt(a))
                            continue;
                        if (prs->flags & JS_PROP_TMASK) {
                            eligible = 0;
                            break;
                        }
                        idx = __JS_AtomToUInt32(a);
                        if ((int64_t)idx > n)
                            continue;
                        if (js_strict_eq2(ctx, argv[0],
                                p->prop[i].u.value,
                                JS_EQ_STRICT)
                            && idx > res) {
                            res = idx;
                        }
                    }
                }
                if (eligible)
                    goto done;
                res = -1;
            }
        }
        for (; n >= 0; n--) {
            if (dyn_poll_interrupts(ctx, n))
                goto exception;
            present = JS_TryGetPropertyInt64(ctx, obj, n, &val);
            if (present < 0)
                goto exception;
            if (present) {
                if (js_strict_eq2(ctx, argv[0], val, JS_EQ_STRICT)) {
                    JS_FreeValue(ctx, val);
                    res = n;
                    break;
                }
                JS_FreeValue(ctx, val);
            }
        }
    }
done:
    JS_FreeValue(ctx, obj);
    return JS_NewInt64(ctx, res);

exception:
    JS_FreeValue(ctx, obj);
    return JS_EXCEPTION;
}

JSValue js_array_find(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int mode)
{
    JSValueConst func, this_arg;
    JSValueConst args[3];
    JSValue obj, val, index_val, res;
    int64_t len, k, end;
    int dir;

    JSCallPrep cp;
    cp.fr = NULL;
    index_val = JS_UNDEFINED;
    val = JS_UNDEFINED;
    obj = JS_ToObject(ctx, this_val);
    if (js_get_length64(ctx, &len, obj))
        goto exception;

    func = argv[0];
    if (check_function(ctx, func))
        goto exception;

    this_arg = JS_UNDEFINED;
    if (argc > 1)
        this_arg = argv[1];

    k = 0;
    dir = 1;
    end = len;
    if (mode == ArrayFindLast || mode == ArrayFindLastIndex) {
        k = len - 1;
        dir = -1;
        end = -1;
    }

    if (js_call_prep_begin(ctx, &cp, func, this_arg, 3) < 0)
        goto exception;
    for (; k != end; k += dir) {
        index_val = JS_NewInt64(ctx, k);
        if (JS_IsException(index_val))
            goto exception;
        val = JS_GetPropertyValue(ctx, obj, index_val);
        if (JS_IsException(val))
            goto exception;
        args[0] = val;
        args[1] = index_val;
        args[2] = this_val;
        res = js_call_prep_dup(ctx, &cp, args);
        if (JS_IsException(res))
            goto exception;
        if (JS_ToBoolFree(ctx, res)) {
            js_call_prep_end(ctx, &cp);
            if (mode == ArrayFindIndex || mode == ArrayFindLastIndex) {
                JS_FreeValue(ctx, val);
                JS_FreeValue(ctx, obj);
                return index_val;
            } else {
                JS_FreeValue(ctx, index_val);
                JS_FreeValue(ctx, obj);
                return val;
            }
        }
        JS_FreeValue(ctx, val);
        JS_FreeValue(ctx, index_val);
    }
    js_call_prep_end(ctx, &cp);
    JS_FreeValue(ctx, obj);
    if (mode == ArrayFindIndex || mode == ArrayFindLastIndex)
        return JS_NewInt32(ctx, -1);
    else
        return JS_UNDEFINED;

exception:
    js_call_prep_end(ctx, &cp);
    JS_FreeValue(ctx, index_val);
    JS_FreeValue(ctx, val);
    JS_FreeValue(ctx, obj);
    return JS_EXCEPTION;
}

JSValue js_array_toString(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSValue obj, method, ret;

    obj = JS_ToObject(ctx, this_val);
    if (JS_IsException(obj))
        return JS_EXCEPTION;
    method = JS_GetProperty(ctx, obj, JS_ATOM_join);
    if (JS_IsException(method)) {
        ret = JS_EXCEPTION;
    } else if (!JS_IsFunction(ctx, method)) {
        JS_FreeValue(ctx, method);
        ret = js_object_toString(ctx, obj, 0, NULL);
    } else {
        ret = JS_CallFree(ctx, method, obj, 0, NULL);
    }
    JS_FreeValue(ctx, obj);
    return ret;
}

#define JS_JOIN_HOLE_RUN 16

static BOOL js_join_shape_has_index(JSContext* ctx, JSShape* sh, int64_t from, int64_t* next)
{
    JSShapeProperty* sp = get_shape_prop(sh);
    uint32_t idx;
    BOOL any = FALSE;
    int k;
    for (k = 0; k < sh->prop_count; k++) {
        if (sp[k].atom != JS_ATOM_NULL && JS_AtomIsArrayIndex(ctx, &idx, sp[k].atom)) {
            any = TRUE;
            if (next && (int64_t)idx >= from && (int64_t)idx < *next)
                *next = idx;
        }
    }
    return any;
}

static int64_t js_array_join_skip(JSContext* ctx, JSValueConst obj, int64_t i, int64_t n)
{
    JSObject *p, *q;
    int64_t next = n;
    if (JS_VALUE_GET_TAG(obj) != JS_TAG_OBJECT)
        return i;
    p = JS_VALUE_GET_OBJ(obj);
    if (p->class_id != JS_CLASS_ARRAY)
        return i;
    if (p->fast_array && (uint64_t)i < p->u.array.count)
        return i;
    for (q = p->shape->proto; q; q = q->shape->proto) {
        if (q->class_id != JS_CLASS_OBJECT && q->class_id != JS_CLASS_ARRAY)
            return i;
        if (q->fast_array && q->u.array.count)
            return i;
        if (!q->fast_array && js_join_shape_has_index(ctx, q->shape, 0, NULL))
            return i;
    }
    if (p->fast_array)
        return n;
    js_join_shape_has_index(ctx, p->shape, i, &next);
    return next;
}

static no_inline int64_t js_array_join_gap(JSContext* ctx, JSValueConst obj, StringBuffer* b, int c, JSString* sep, int64_t last, int64_t n, int64_t* hole_run)
{
    int64_t k, i = last + 1, cost, skip;
    if (JS_VALUE_GET_TAG(obj) != JS_TAG_OBJECT)
        return last;
    cost = JS_JOIN_HOLE_RUN + JS_VALUE_GET_OBJ(obj)->shape->prop_count;
    if (*hole_run < cost) {
        *hole_run = cost;
        return last;
    }
    skip = js_array_join_skip(ctx, obj, i, n);
    if (skip - i < cost)
        *hole_run *= 2;
    if (skip <= i)
        return last;
    if (c >= 0 || sep->len) {
        for (k = i; k < skip; k++) {
            if (dyn_poll_interrupts(ctx, k))
                return -1;
            if (c >= 0 ? string_buffer_putc8(b, c) : string_buffer_concat(b, sep, 0, sep->len))
                return -1;
        }
    }
    return skip - 1;
}

JSValue js_array_join(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int toLocaleString)
{
    JSValue obj, sep = JS_UNDEFINED, el;
    StringBuffer b_s, *b = &b_s;
    JSString* p = NULL;
    int64_t i, n, holes = JS_JOIN_HOLE_RUN, hole_run = JS_JOIN_HOLE_RUN;
    int c;

    obj = JS_ToObject(ctx, this_val);
    if (js_get_length64(ctx, &n, obj))
        goto exception;

    c = ',';
    if (!toLocaleString && argc > 0 && !JS_IsUndefined(argv[0])) {
        sep = JS_ToString(ctx, argv[0]);
        if (JS_IsException(sep))
            goto exception;
        p = JS_VALUE_GET_STRING(sep);
        if (p->len == 1 && !p->is_wide_char)
            c = js_str_data8(p)[0];
        else
            c = -1;
    }
    {
        int64_t sep_len = c >= 0 ? 1 : (int64_t)p->len;
        if (n > 1 && sep_len > 0 && n - 1 > JS_STRING_LEN_MAX / sep_len) {
            JS_FreeValue(ctx, sep);
            JS_ThrowRangeError(ctx, "invalid string length");
            goto exception;
        }
    }
    string_buffer_init(ctx, b, (int)min_int64(max_int64(n * 4, 16), 1 << 20));

    for (i = 0; i < n; i++) {
        if (dyn_poll_interrupts(ctx, i))
            goto fail;
        if (i > 0) {
            if (c >= 0) {
                string_buffer_putc8(b, c);
            } else {
                string_buffer_concat(b, p, 0, p->len);
            }
        }
        if (!toLocaleString && JS_VALUE_GET_TAG(obj) == JS_TAG_OBJECT) {
            JSObject* ap = JS_VALUE_GET_OBJ(obj);
            if (ap->class_id == JS_CLASS_ARRAY && ap->fast_array && (uint64_t)i < ap->u.array.count) {
                JSValueConst ev = ap->u.array.u.values[i];
                if (JS_VALUE_GET_TAG(ev) == JS_TAG_INT) {
                    char nb[16];
                    size_t nl = i32toa(nb, JS_VALUE_GET_INT(ev));
                    if (string_buffer_write8(b, (const uint8_t*)nb, (int)nl))
                        goto fail;
                    continue;
                }
                if (JS_VALUE_GET_TAG(ev) == JS_TAG_STRING) {
                    JSString* es = JS_VALUE_GET_STRING(ev);
                    if (string_buffer_concat(b, es, 0, es->len))
                        goto fail;
                    continue;
                }
            }
        }
        el = JS_GetPropertyUint32(ctx, obj, i);
        if (JS_IsException(el))
            goto fail;
        if (JS_IsNull(el) || JS_IsUndefined(el)) {
            if (unlikely(--holes < 0)) {
                i = js_array_join_gap(ctx, obj, b, c, p, i, n, &hole_run);
                if (i < 0)
                    goto fail;
                holes = hole_run;
            }
        } else {
            if (toLocaleString) {
                el = JS_ToLocaleStringFree(ctx, el);
            }
            if (string_buffer_concat_value_free(b, el))
                goto fail;
        }
    }
    JS_FreeValue(ctx, sep);
    JS_FreeValue(ctx, obj);
    return string_buffer_end(b);

fail:
    string_buffer_free(b);
    JS_FreeValue(ctx, sep);
exception:
    JS_FreeValue(ctx, obj);
    return JS_EXCEPTION;
}

JSValue js_array_pop(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int shift)
{
    JSValue obj, res = JS_UNDEFINED;
    int64_t len, newLen;
    JSValue* arrp;
    uint32_t count32;

    if (likely(JS_VALUE_GET_TAG(this_val) == JS_TAG_OBJECT)) {
        JSObject* p = JS_VALUE_GET_OBJ(this_val);
        if (likely(p->class_id == JS_CLASS_ARRAY && p->fast_array && p->u.array.count > 0
                && JS_VALUE_GET_TAG(p->prop[0].u.value) == JS_TAG_INT
                && (uint32_t)JS_VALUE_GET_INT(p->prop[0].u.value) == p->u.array.count
                && (get_shape_prop(p->shape)->flags & JS_PROP_WRITABLE) != 0)) {
            uint32_t c = p->u.array.count - 1;
            if (shift) {
                res = p->u.array.u.values[0];
                if (c == 0) {
                    js_fast_array_unhead(p);
                } else {
                    p->u.array.u.values++;
                    p->u.array.head++;
                    p->u.array.u1.size--;
                }
            } else {
                res = p->u.array.u.values[c];
            }
            p->u.array.count = c;
            p->prop[0].u.value = JS_NewInt32(ctx, c);
            return res;
        }
    }
    obj = JS_ToObject(ctx, this_val);
    if (JS_IsException(obj) || js_get_length64(ctx, &len, obj))
        goto exception;
    newLen = 0;
    if (len > 0) {
        newLen = len - 1;
        if (js_get_fast_array(ctx, obj, &arrp, &count32) && count32 == len) {
            JSObject* p = JS_VALUE_GET_OBJ(obj);
            if (shift) {
                res = arrp[0];
                memmove(arrp, arrp + 1, (count32 - 1) * sizeof(*arrp));
                p->u.array.count--;
            } else {
                res = arrp[count32 - 1];
                p->u.array.count--;
            }
        } else {
            if (shift) {
                int r = 0;
                JSObject* ap = JS_VALUE_GET_OBJ(obj);
                res = JS_GetPropertyInt64(ctx, obj, 0);
                if (JS_IsException(res))
                    goto exception;
                if (ap->class_id == JS_CLASS_ARRAY && !ap->fast_array)
                    r = js_slow_array_shift_unshift(ctx, ap, len, -1);
                if (r < 0)
                    goto exception;
                if (!r && JS_CopySubArray(ctx, obj, 0, 1, len - 1, +1))
                    goto exception;
            } else {
                res = JS_GetPropertyInt64(ctx, obj, newLen);
                if (JS_IsException(res))
                    goto exception;
            }
            if (JS_DeletePropertyInt64(ctx, obj, newLen, JS_PROP_THROW) < 0)
                goto exception;
        }
    }
    if (JS_SetProperty(ctx, obj, JS_ATOM_length, JS_NewInt64(ctx, newLen)) < 0)
        goto exception;

    JS_FreeValue(ctx, obj);
    return res;

exception:
    JS_FreeValue(ctx, res);
    JS_FreeValue(ctx, obj);
    return JS_EXCEPTION;
}

static JSValue __attribute__((noinline)) js_array_unshift_fast(JSContext* ctx, JSObject* p,
    int argc, JSValueConst* argv)
{
    uint64_t new_len;
    int i;
    if (!(p->class_id == JS_CLASS_ARRAY && p->fast_array && can_extend_fast_array(p) && JS_VALUE_GET_TAG(p->prop[0].u.value) == JS_TAG_INT && JS_VALUE_GET_INT(p->prop[0].u.value) == p->u.array.count && (get_shape_prop(p->shape)->flags & JS_PROP_WRITABLE) != 0))
        return JS_UNINITIALIZED;
    new_len = (uint64_t)p->u.array.count + argc;
    if (new_len > INT32_MAX)
        return JS_UNINITIALIZED;
    if (p->u.array.head < (uint32_t)argc && js_fast_array_grow_front(ctx, p, argc))
        return JS_EXCEPTION;
    p->u.array.u.values -= argc;
    p->u.array.head -= argc;
    p->u.array.u1.size += argc;
    for (i = 0; i < argc; i++)
        p->u.array.u.values[i] = JS_DupValue(ctx, argv[i]);
    p->u.array.count = (uint32_t)new_len;
    p->prop[0].u.value = JS_NewInt32(ctx, (int32_t)new_len);
    return JS_NewInt32(ctx, (int32_t)new_len);
}

static no_inline JSValue js_array_push_slow(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int unshift)
{
    JSValue obj;
    int i;
    int64_t len, from, newLen;

    if (unshift && argc > 0 && JS_VALUE_GET_TAG(this_val) == JS_TAG_OBJECT) {
        JSValue r = js_array_unshift_fast(ctx, JS_VALUE_GET_OBJ(this_val), argc, argv);
        if (!JS_IsUninitialized(r))
            return r;
    }
    obj = JS_ToObject(ctx, this_val);
    if (JS_IsException(obj) || js_get_length64(ctx, &len, obj))
        goto exception;
    newLen = len + argc;
    if (newLen > MAX_SAFE_INTEGER) {
        JS_ThrowTypeError(ctx, "Array too long");
        goto exception;
    }
    from = len;
    if (unshift && argc > 0) {
        int r = 0;
        JSObject* ap = JS_VALUE_GET_OBJ(obj);
        if (ap->class_id == JS_CLASS_ARRAY && !ap->fast_array)
            r = js_slow_array_shift_unshift(ctx, ap, len, argc);
        if (r < 0)
            goto exception;
        if (!r && JS_CopySubArray(ctx, obj, argc, 0, len, -1))
            goto exception;
        from = 0;
    }
    for (i = 0; i < argc; i++) {
        if (JS_SetPropertyInt64(ctx, obj, from + i,
                JS_DupValue(ctx, argv[i]))
            < 0)
            goto exception;
    }
    if (JS_SetProperty(ctx, obj, JS_ATOM_length, JS_NewInt64(ctx, newLen)) < 0)
        goto exception;

    JS_FreeValue(ctx, obj);
    return JS_NewInt64(ctx, newLen);

exception:
    JS_FreeValue(ctx, obj);
    return JS_EXCEPTION;
}

JSValue js_array_push(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int unshift)
{
    int i;

    if (likely(JS_VALUE_GET_TAG(this_val) == JS_TAG_OBJECT && !unshift)) {
        JSObject* p = JS_VALUE_GET_OBJ(this_val);
        if (likely(p->class_id == JS_CLASS_ARRAY && p->fast_array && can_extend_fast_array(p) && JS_VALUE_GET_TAG(p->prop[0].u.value) == JS_TAG_INT && JS_VALUE_GET_INT(p->prop[0].u.value) == p->u.array.count && (get_shape_prop(p->shape)->flags & JS_PROP_WRITABLE) != 0)) {
            uint32_t new_len;
            new_len = p->u.array.count + argc;
            if (likely(new_len <= INT32_MAX)) {
                if (unlikely(new_len > p->u.array.u1.size)) {
                    if (expand_fast_array(ctx, p, new_len))
                        return JS_EXCEPTION;
                }
                for (i = 0; i < argc; i++)
                    p->u.array.u.values[p->u.array.count + i] = JS_DupValue(ctx, argv[i]);
                p->prop[0].u.value = JS_NewInt32(ctx, new_len);
                p->u.array.count = new_len;
                return JS_NewInt32(ctx, new_len);
            }
        }
    }
    return js_array_push_slow(ctx, this_val, argc, argv, unshift);
}

JSValue js_array_reverse(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSValue obj, lval, hval;
    JSValue* arrp;
    int64_t len, l, h;
    int l_present, h_present;
    uint32_t count32;

    lval = JS_UNDEFINED;
    obj = JS_ToObject(ctx, this_val);
    if (js_get_length64(ctx, &len, obj))
        goto exception;

    if (JS_VALUE_GET_TAG(obj) == JS_TAG_OBJECT && JS_VALUE_GET_OBJ(obj)->class_id == JS_CLASS_ARRAY && !JS_VALUE_GET_OBJ(obj)->fast_array) {
        js_slow_array_try_convert_fast(ctx, JS_VALUE_GET_OBJ(obj));
    }
    if (js_get_fast_array(ctx, obj, &arrp, &count32) && count32 == len) {
        uint32_t ll, hh;

        if (count32 > 1) {
            for (ll = 0, hh = count32 - 1; ll < hh; ll++, hh--) {
                if (dyn_poll_interrupts(ctx, ll)) {
                    lval = JS_UNDEFINED;
                    goto exception;
                }
                lval = arrp[ll];
                arrp[ll] = arrp[hh];
                arrp[hh] = lval;
            }
        }
        return obj;
    }
    if (len > 1 && len <= UINT32_MAX && JS_VALUE_GET_TAG(obj) == JS_TAG_OBJECT) {
        JSObject* p = JS_VALUE_GET_OBJ(obj);
        if (js_slow_array_scan_ok(ctx, p)) {
            JSShape* sh = p->shape;
            JSShapeProperty* prs = get_shape_prop(sh);
            JSSlowArrEnt *ents, *moves = NULL;
            int occ = 0, k, nmoves = 0, ncap = 0, asc = 1, r = 1;
            int64_t i;
            for (i = 0; i < sh->prop_count; i++, prs++) {
                if (prs->atom != JS_ATOM_NULL && __JS_AtomIsTaggedInt(prs->atom)) {
                    if (prs->flags != JS_PROP_C_W_E)
                        goto generic_reverse;
                    occ++;
                }
            }
            if (occ == 0)
                return obj;
            ents = js_malloc(ctx, sizeof(*ents) * occ);
            if (!ents)
                goto exception;
            k = 0;
            prs = get_shape_prop(sh);
            for (i = 0; i < sh->prop_count; i++, prs++) {
                JSAtom a = prs->atom;
                if (a == JS_ATOM_NULL || !__JS_AtomIsTaggedInt(a))
                    continue;
                ents[k].idx = __JS_AtomToUInt32(a);
                ents[k].pos = (uint32_t)i;
                ents[k].val = JS_UNDEFINED;
                if ((int64_t)ents[k].idx >= len) {
                    js_free(ctx, ents);
                    goto generic_reverse;
                }
                if (k > 0 && ents[k - 1].idx >= ents[k].idx)
                    asc = 0;
                k++;
            }
            if (!asc)
                js_slow_arr_sort(ents, occ);
            if ((int64_t)len - 1 - ents[0].idx > INT32_MAX) {
                js_free(ctx, ents);
                goto generic_reverse;
            }
            for (k = 0; k < occ; k++) {
                int64_t m = (int64_t)len - 1 - ents[k].idx;
                int kk;
                if (m < ents[k].idx)
                    break;
                if (m == ents[k].idx)
                    continue;
                kk = js_slow_arr_find(ents, occ, m, occ - 1 - k);
                if (kk >= 0) {
                    JSProperty* pa = &p->prop[ents[k].pos];
                    JSProperty* pb = &p->prop[ents[kk].pos];
                    JSValue t = pa->u.value;
                    pa->u.value = pb->u.value;
                    pb->u.value = t;
                } else {
                    if (nmoves == ncap) {
                        int ncap2 = ncap < 8 ? 8 : ncap * 2;
                        JSSlowArrEnt* nmv = js_realloc(ctx, moves, sizeof(*nmv) * ncap2);
                        if (!nmv) {
                            r = -1;
                            break;
                        }
                        moves = nmv;
                        ncap = ncap2;
                    }
                    moves[nmoves].idx = ents[k].idx;
                    moves[nmoves].pos = 0;
                    moves[nmoves].val = JS_DupValue(ctx, p->prop[ents[k].pos].u.value);
                    nmoves++;
                }
            }
            if (r > 0) {
                for (k = 0; k < occ; k++) {
                    int64_t m = (int64_t)len - 1 - ents[k].idx;
                    if (m >= ents[k].idx)
                        continue;
                    if (js_slow_arr_find(ents, occ, m, occ - 1 - k) < 0) {
                        if (nmoves == ncap) {
                            int ncap2 = ncap < 8 ? 8 : ncap * 2;
                            JSSlowArrEnt* nmv = js_realloc(ctx, moves,
                                sizeof(*nmv) * ncap2);
                            if (!nmv) {
                                r = -1;
                                break;
                            }
                            moves = nmv;
                            ncap = ncap2;
                        }
                        moves[nmoves].idx = ents[k].idx;
                        moves[nmoves].pos = 0;
                        moves[nmoves].val = JS_DupValue(ctx,
                            p->prop[ents[k].pos].u.value);
                        nmoves++;
                    }
                }
            }
            for (k = 0; r > 0 && k < nmoves; k++) {
                int64_t m = (int64_t)len - 1 - moves[k].idx;
                JSProperty* pr;
                pr = add_property(ctx, p, __JS_AtomFromUInt32((uint32_t)m),
                    JS_PROP_C_W_E);
                if (!pr) {
                    r = -1;
                    break;
                }
                pr->u.value = moves[k].val;
                moves[k].val = JS_UNDEFINED;
            }
            for (k = 0; k < nmoves; k++) {
                if (!JS_IsUndefined(moves[k].val))
                    JS_FreeValue(ctx, moves[k].val);
                else
                    delete_property(ctx, p,
                        __JS_AtomFromUInt32(moves[k].idx));
            }
            js_free(ctx, moves);
            js_free(ctx, ents);
            if (r < 0)
                goto exception;
            return obj;
        }
    }
generic_reverse:
    for (l = 0, h = len - 1; l < h; l++, h--) {
        if (dyn_poll_interrupts(ctx, l))
            goto exception;
        l_present = JS_TryGetPropertyInt64(ctx, obj, l, &lval);
        if (l_present < 0)
            goto exception;
        h_present = JS_TryGetPropertyInt64(ctx, obj, h, &hval);
        if (h_present < 0)
            goto exception;
        if (h_present) {
            if (JS_SetPropertyInt64(ctx, obj, l, hval) < 0)
                goto exception;

            if (l_present) {
                if (JS_SetPropertyInt64(ctx, obj, h, lval) < 0) {
                    lval = JS_UNDEFINED;
                    goto exception;
                }
                lval = JS_UNDEFINED;
            } else {
                if (JS_DeletePropertyInt64(ctx, obj, h, JS_PROP_THROW) < 0)
                    goto exception;
            }
        } else {
            if (l_present) {
                if (JS_DeletePropertyInt64(ctx, obj, l, JS_PROP_THROW) < 0)
                    goto exception;
                if (JS_SetPropertyInt64(ctx, obj, h, lval) < 0) {
                    lval = JS_UNDEFINED;
                    goto exception;
                }
                lval = JS_UNDEFINED;
            }
        }
    }
    return obj;

exception:
    JS_FreeValue(ctx, lval);
    JS_FreeValue(ctx, obj);
    return JS_EXCEPTION;
}

JSValue js_array_toReversed(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSValue arr, obj, ret, *arrp, *pval;
    JSObject* p;
    int64_t i, len;
    uint32_t count32;

    ret = JS_EXCEPTION;
    arr = JS_UNDEFINED;
    obj = JS_ToObject(ctx, this_val);
    if (js_get_length64(ctx, &len, obj))
        goto exception;

    arr = js_allocate_fast_array(ctx, len);
    if (JS_IsException(arr))
        goto exception;

    if (len > 0) {
        p = JS_VALUE_GET_OBJ(arr);

        i = len - 1;
        pval = p->u.array.u.values;
        if (js_get_fast_array(ctx, obj, &arrp, &count32) && count32 == len) {
            for (; i >= 0; i--, pval++)
                *pval = JS_DupValue(ctx, arrp[i]);
        } else {
            for (; i >= 0; i--, pval++) {
                if (dyn_poll_interrupts(ctx, i))
                    goto exception;
                if (js_read_element(ctx, obj, i, pval))
                    goto exception;
            }
        }
    }

    ret = arr;
    arr = JS_UNDEFINED;

exception:
    JS_FreeValue(ctx, arr);
    JS_FreeValue(ctx, obj);
    return ret;
}

JSValue js_array_slice(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSValue obj, arr, val, ctor;
    int64_t len, start, k, final, n, count;
    int kPresent;
    JSValue* arrp;
    uint32_t count32;

    arr = JS_UNDEFINED;
    obj = JS_ToObject(ctx, this_val);
    if (js_get_length64(ctx, &len, obj))
        goto exception;

    if (JS_ToInt64Clamp(ctx, &start, argv[0], 0, len, len))
        goto exception;

    final = len;
    if (!JS_IsUndefined(argv[1])) {
        if (JS_ToInt64Clamp(ctx, &final, argv[1], 0, len, len))
            goto exception;
    }
    count = max_int64(final - start, 0);

    if (JS_VALUE_GET_TAG(obj) == JS_TAG_OBJECT && JS_VALUE_GET_OBJ(obj)->class_id == JS_CLASS_ARRAY && !JS_VALUE_GET_OBJ(obj)->fast_array) {
        js_slow_array_try_convert_fast(ctx, JS_VALUE_GET_OBJ(obj));
    }

    ctor = JS_ArraySpeciesGetCtor(ctx, obj);
    if (JS_IsException(ctor))
        goto exception;

    final = start + count;
    if (JS_IsUndefined(ctor) && js_get_fast_array(ctx, obj, &arrp, &count32) && final <= count32) {
        arr = js_create_array(ctx, count, (JSValueConst*)arrp + start);
    } else {
        int filled = 0;
        arr = JS_ArrayCreateFromCtor(ctx, ctor, count);
        JS_FreeValue(ctx, ctor);
        if (JS_IsException(arr))
            goto exception;

        if (JS_VALUE_GET_TAG(obj) == JS_TAG_OBJECT && count > 0) {
            JSObject* sp = JS_VALUE_GET_OBJ(obj);
            if (sp->class_id == JS_CLASS_ARRAY && !sp->fast_array) {
                filled = js_slow_array_fill_range(ctx, sp, arr,
                    start, final, 0, TRUE);
                if (filled < 0)
                    goto exception;
            }
        }
        if (!filled) {
            n = 0;
            for (k = start; k < final; k++, n++) {
                if (js_poll_interrupts(ctx))
                    goto exception;
                kPresent = JS_TryGetPropertyInt64(ctx, obj, k, &val);
                if (kPresent < 0)
                    goto exception;
                if (kPresent) {
                    if (JS_CreateDataPropertyUint32(ctx, arr, n, val, JS_PROP_THROW) < 0)
                        goto exception;
                }
            }
            if (JS_SetProperty(ctx, arr, JS_ATOM_length, JS_NewInt64(ctx, n)) < 0)
                goto exception;
        }
    }
    JS_FreeValue(ctx, obj);
    return arr;

exception:
    JS_FreeValue(ctx, obj);
    JS_FreeValue(ctx, arr);
    return JS_EXCEPTION;
}

JSValue js_array_splice(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSValue obj, arr, val, ctor;
    int64_t len, start, k, final, n, del_count, new_len;
    int kPresent;
    uint32_t i, item_count;
    JSObject* p;

    arr = JS_UNDEFINED;
    obj = JS_ToObject(ctx, this_val);
    if (JS_IsException(obj) || js_get_length64(ctx, &len, obj))
        goto exception;

    if (JS_ToInt64Clamp(ctx, &start, argv[0], 0, len, len))
        goto exception;

    if (argc == 0) {
        item_count = 0;
        del_count = 0;
    } else if (argc == 1) {
        item_count = 0;
        del_count = len - start;
    } else {
        item_count = argc - 2;
        if (JS_ToInt64Clamp(ctx, &del_count, argv[1], 0, len - start, 0))
            goto exception;
    }
    if (len + item_count - del_count > MAX_SAFE_INTEGER) {
        JS_ThrowTypeError(ctx, "Array too long");
        goto exception;
    }
    final = start + del_count;
    new_len = len + item_count - del_count;

    ctor = JS_ArraySpeciesGetCtor(ctx, obj);
    if (JS_IsException(ctor))
        goto exception;

    p = JS_VALUE_GET_PTR(obj);
    if (JS_IsUndefined(ctor) && p->class_id == JS_CLASS_ARRAY && p->fast_array && final <= p->u.array.count && (get_shape_prop(p->shape)->flags & JS_PROP_WRITABLE) && can_extend_fast_array(p)) {
        uint32_t count32 = p->u.array.count;
        JSValue* arrp = p->u.array.u.values;

        arr = js_create_array(ctx, del_count, (JSValueConst*)arrp + start);
        if (JS_IsException(arr))
            goto exception;

        if (item_count != del_count) {
            uint32_t new_count32;
            new_count32 = count32 + item_count - del_count;
            if (del_count > item_count) {
                uint32_t shrink = (uint32_t)(del_count - item_count);
                for (i = 0; i < del_count - item_count; i++)
                    JS_FreeValue(ctx, arrp[start + item_count + i]);
                if ((uint64_t)start + item_count < (uint64_t)count32 - final) {
                    memmove(arrp + shrink, arrp, (start + item_count) * sizeof(arrp[0]));
                    p->u.array.u.values += shrink;
                    p->u.array.head += shrink;
                    p->u.array.u1.size -= shrink;
                    arrp = p->u.array.u.values;
                } else {
                    memmove(arrp + start + item_count, arrp + final,
                        (count32 - final) * sizeof(arrp[0]));
                }
            } else {
                if (unlikely(new_count32 > p->u.array.u1.size)) {
                    if (expand_fast_array(ctx, p, new_count32))
                        goto exception;
                    arrp = p->u.array.u.values;
                }
                memmove(arrp + start + item_count, arrp + final,
                    (count32 - final) * sizeof(arrp[0]));
                for (i = 0; i < item_count - del_count; i++)
                    arrp[start + del_count + i] = JS_UNDEFINED;
            }
            p->u.array.count = new_count32;
        }
        for (i = 0; i < item_count; i++)
            set_value(ctx, &arrp[start + i], JS_DupValue(ctx, argv[i + 2]));
    } else {
        arr = JS_ArrayCreateFromCtor(ctx, ctor, del_count);
        JS_FreeValue(ctx, ctor);
        if (JS_IsException(arr))
            goto exception;

        n = 0;
        for (k = start; k < final; k++, n++) {
            if (js_poll_interrupts(ctx))
                goto exception;
            kPresent = JS_TryGetPropertyInt64(ctx, obj, k, &val);
            if (kPresent < 0)
                goto exception;
            if (kPresent) {
                if (JS_CreateDataPropertyUint32(ctx, arr, n, val, JS_PROP_THROW) < 0)
                    goto exception;
            }
        }
        if (JS_SetProperty(ctx, arr, JS_ATOM_length, JS_NewInt64(ctx, n)) < 0)
            goto exception;

        if (item_count != del_count) {
            if (JS_CopySubArray(ctx, obj, start + item_count,
                    start + del_count, len - (start + del_count),
                    item_count <= del_count ? +1 : -1)
                < 0)
                goto exception;

            for (k = len; k-- > new_len;) {
                if (js_poll_interrupts(ctx))
                    goto exception;
                if (JS_DeletePropertyInt64(ctx, obj, k, JS_PROP_THROW) < 0)
                    goto exception;
            }
        }
        for (i = 0; i < item_count; i++) {
            if (JS_SetPropertyInt64(ctx, obj, start + i, JS_DupValue(ctx, argv[i + 2])) < 0)
                goto exception;
        }
    }
    if (JS_SetProperty(ctx, obj, JS_ATOM_length, JS_NewInt64(ctx, new_len)) < 0)
        goto exception;
    JS_FreeValue(ctx, obj);
    return arr;

exception:
    JS_FreeValue(ctx, obj);
    JS_FreeValue(ctx, arr);
    return JS_EXCEPTION;
}

JSValue js_array_toSpliced(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSValue arr, obj, ret, *arrp, *pval, *last;
    JSObject* p;
    int64_t i, j, len, newlen, start, add, del;
    uint32_t count32;

    pval = NULL;
    last = NULL;
    ret = JS_EXCEPTION;
    arr = JS_UNDEFINED;

    obj = JS_ToObject(ctx, this_val);
    if (js_get_length64(ctx, &len, obj))
        goto exception;

    start = 0;
    if (argc > 0)
        if (JS_ToInt64Clamp(ctx, &start, argv[0], 0, len, len))
            goto exception;

    del = 0;
    if (argc > 0)
        del = len - start;
    if (argc > 1)
        if (JS_ToInt64Clamp(ctx, &del, argv[1], 0, del, 0))
            goto exception;

    add = 0;
    if (argc > 2)
        add = argc - 2;

    newlen = len + add - del;
    if (newlen > MAX_SAFE_INTEGER) {
        JS_ThrowTypeError(ctx, "invalid array length");
        goto exception;
    }

    arr = js_allocate_fast_array(ctx, newlen);
    if (JS_IsException(arr))
        goto exception;

    if (newlen <= 0)
        goto done;

    p = JS_VALUE_GET_OBJ(arr);
    pval = &p->u.array.u.values[0];
    last = &p->u.array.u.values[newlen];

    if (js_get_fast_array(ctx, obj, &arrp, &count32) && count32 == len) {
        for (i = 0; i < start; i++, pval++)
            *pval = JS_DupValue(ctx, arrp[i]);
        for (j = 0; j < add; j++, pval++)
            *pval = JS_DupValue(ctx, argv[2 + j]);
        for (i += del; i < len; i++, pval++)
            *pval = JS_DupValue(ctx, arrp[i]);
    } else {
        for (i = 0; i < start; i++, pval++) {
            if (dyn_poll_interrupts(ctx, i))
                goto exception;
            if (js_read_element(ctx, obj, i, pval))
                goto exception;
        }
        for (j = 0; j < add; j++, pval++)
            *pval = JS_DupValue(ctx, argv[2 + j]);
        for (i += del; i < len; i++, pval++) {
            if (dyn_poll_interrupts(ctx, i))
                goto exception;
            if (js_read_element(ctx, obj, i, pval))
                goto exception;
        }
    }

    assert(pval == last);

done:
    ret = arr;
    arr = JS_UNDEFINED;

exception:
    JS_FreeValue(ctx, arr);
    JS_FreeValue(ctx, obj);
    return ret;
}

JSValue js_array_copyWithin(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSValue obj;
    int64_t len, from, to, final, count;

    obj = JS_ToObject(ctx, this_val);
    if (js_get_length64(ctx, &len, obj))
        goto exception;

    if (JS_ToInt64Clamp(ctx, &to, argv[0], 0, len, len))
        goto exception;

    if (JS_ToInt64Clamp(ctx, &from, argv[1], 0, len, len))
        goto exception;

    final = len;
    if (argc > 2 && !JS_IsUndefined(argv[2])) {
        if (JS_ToInt64Clamp(ctx, &final, argv[2], 0, len, len))
            goto exception;
    }

    count = min_int64(final - from, len - to);

    if (JS_CopySubArray(ctx, obj, to, from, count,
            (from < to && to < from + count) ? -1 : +1))
        goto exception;

    return obj;

exception:
    JS_FreeValue(ctx, obj);
    return JS_EXCEPTION;
}

static int64_t JS_FlattenIntoArray(JSContext* ctx, JSValueConst target,
    JSValueConst source, int64_t sourceLen,
    int64_t targetIndex, int depth,
    JSValueConst mapperFunction,
    JSValueConst thisArg)
{
    JSValue element;
    int64_t sourceIndex, elementLen;
    int present, is_array;

    if (js_check_stack_overflow(ctx->rt, 0)) {
        JS_ThrowStackOverflow(ctx);
        return -1;
    }

    for (sourceIndex = 0; sourceIndex < sourceLen; sourceIndex++) {
        if (js_poll_interrupts(ctx))
            return -1;
        present = JS_TryGetPropertyInt64(ctx, source, sourceIndex, &element);
        if (present < 0)
            return -1;
        if (!present)
            continue;
        if (!JS_IsUndefined(mapperFunction)) {
            JSValueConst args[3] = { element, JS_NewInt64(ctx, sourceIndex), source };
            element = JS_Call(ctx, mapperFunction, thisArg, 3, args);
            JS_FreeValue(ctx, (JSValue)args[0]);
            JS_FreeValue(ctx, (JSValue)args[1]);
            if (JS_IsException(element))
                return -1;
        }
        if (depth > 0) {
            is_array = JS_IsArray(ctx, element);
            if (is_array < 0)
                goto fail;
            if (is_array) {
                if (js_get_length64(ctx, &elementLen, element) < 0)
                    goto fail;
                targetIndex = JS_FlattenIntoArray(ctx, target, element,
                    elementLen, targetIndex,
                    depth - 1,
                    JS_UNDEFINED, JS_UNDEFINED);
                if (targetIndex < 0)
                    goto fail;
                JS_FreeValue(ctx, element);
                continue;
            }
        }
        if (targetIndex >= MAX_SAFE_INTEGER) {
            JS_ThrowTypeError(ctx, "Array too long");
            goto fail;
        }
        if (JS_DefinePropertyValueInt64(ctx, target, targetIndex, element,
                JS_PROP_C_W_E | JS_PROP_THROW)
            < 0)
            return -1;
        targetIndex++;
    }
    return targetIndex;

fail:
    JS_FreeValue(ctx, element);
    return -1;
}

JSValue js_array_flatten(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int map)
{
    JSValue obj, arr;
    JSValueConst mapperFunction, thisArg;
    int64_t sourceLen;
    int depthNum;

    arr = JS_UNDEFINED;
    obj = JS_ToObject(ctx, this_val);
    if (js_get_length64(ctx, &sourceLen, obj))
        goto exception;

    depthNum = 1;
    mapperFunction = JS_UNDEFINED;
    thisArg = JS_UNDEFINED;
    if (map) {
        mapperFunction = argv[0];
        if (argc > 1) {
            thisArg = argv[1];
        }
        if (check_function(ctx, mapperFunction))
            goto exception;
    } else {
        if (argc > 0 && !JS_IsUndefined(argv[0])) {
            if (JS_ToInt32Sat(ctx, &depthNum, argv[0]) < 0)
                goto exception;
        }
    }
    arr = JS_ArraySpeciesCreate(ctx, obj, 0);
    if (JS_IsException(arr))
        goto exception;
    if (JS_FlattenIntoArray(ctx, arr, obj, sourceLen, 0, depthNum,
            mapperFunction, thisArg)
        < 0)
        goto exception;
    JS_FreeValue(ctx, obj);
    return arr;

exception:
    JS_FreeValue(ctx, obj);
    JS_FreeValue(ctx, arr);
    return JS_EXCEPTION;
}

typedef struct ValueSlot {
    JSValue val;
    JSString* str;
    int64_t pos;
} ValueSlot;

struct array_sort_context {
    JSContext* ctx;
    int exception;
    int has_method;
    JSValueConst method;
};

static int js_array_cmp_generic(const void* a, const void* b, void* opaque)
{
    struct array_sort_context* psc = opaque;
    JSContext* ctx = psc->ctx;
    JSValueConst argv[2];
    JSValue res;
    ValueSlot* ap = DYN_UNCONST(a);
    ValueSlot* bp = DYN_UNCONST(b);
    int cmp;

    if (psc->exception)
        return 0;

    if (psc->has_method) {
        if (!memcmp(&ap->val, &bp->val, sizeof(ap->val)))
            goto cmp_same;
        argv[0] = ap->val;
        argv[1] = bp->val;
        res = JS_Call(ctx, psc->method, JS_UNDEFINED, 2, argv);
        if (JS_IsException(res))
            goto exception;
        if (JS_VALUE_GET_TAG(res) == JS_TAG_INT) {
            int val = JS_VALUE_GET_INT(res);
            cmp = (val > 0) - (val < 0);
        } else {
            double val;
            if (JS_ToFloat64Free(ctx, &val, res) < 0)
                goto exception;
            cmp = (val > 0) - (val < 0);
        }
    } else {
        if (!ap->str) {
            JSValue str = JS_ToString(ctx, ap->val);
            if (JS_IsException(str))
                goto exception;
            ap->str = JS_VALUE_GET_STRING(str);
        }
        if (!bp->str) {
            JSValue str = JS_ToString(ctx, bp->val);
            if (JS_IsException(str))
                goto exception;
            bp->str = JS_VALUE_GET_STRING(str);
        }
        cmp = js_string_compare(ctx, ap->str, bp->str);
    }
    if (cmp != 0)
        return cmp;
cmp_same:
    return (ap->pos > bp->pos) - (ap->pos < bp->pos);

exception:
    psc->exception = 1;
    return 0;
}

JSValue js_array_sort(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    struct array_sort_context asc = { ctx, 0, 0, argv[0] };
    JSValue obj = JS_UNDEFINED;
    ValueSlot* array = NULL;
    size_t array_size = 0, pos = 0, n = 0;
    int64_t i, len, undefined_count = 0;
    int present;

    if (!JS_IsUndefined(asc.method)) {
        if (check_function(ctx, asc.method))
            goto exception;
        asc.has_method = 1;
    }
    obj = JS_ToObject(ctx, this_val);
    if (js_get_length64(ctx, &len, obj))
        goto exception;

    for (i = 0; i < len; i++) {
        if (dyn_poll_interrupts(ctx, i))
            goto exception;
        if (pos >= array_size) {
            size_t new_size, slack;
            ValueSlot* new_array;
            new_size = (array_size + (array_size >> 1) + 31) & ~15;
            new_array = js_realloc2(ctx, array, new_size * sizeof(*array), &slack);
            if (new_array == NULL)
                goto exception;
            new_size += slack / sizeof(*new_array);
            array = new_array;
            array_size = new_size;
        }
        present = JS_TryGetPropertyInt64(ctx, obj, i, &array[pos].val);
        if (present < 0)
            goto exception;
        if (present == 0)
            continue;
        if (JS_IsUndefined(array[pos].val)) {
            undefined_count++;
            continue;
        }
        array[pos].str = NULL;
        array[pos].pos = i;
        pos++;
    }
    if (!asc.has_method) {
        rqsort(array, pos, sizeof(*array), js_array_cmp_generic, &asc);
    } else if (rmergesort_scratch(pos) == 1) {
        ValueSlot pivot;
        rmergesort(array, pos, sizeof(*array), js_array_cmp_generic, &asc, &pivot);
    } else {
        void* scratch = js_malloc(ctx, rmergesort_scratch(pos) * sizeof(*array));
        if (!scratch)
            goto exception;
        rmergesort(array, pos, sizeof(*array), js_array_cmp_generic, &asc, scratch);
        js_free(ctx, scratch);
    }
    if (asc.exception)
        goto exception;

    while (n < pos) {
        if (array[n].str)
            JS_FreeValue(ctx, JS_MKPTR(JS_TAG_STRING, array[n].str));
        if (JS_SetPropertyInt64(ctx, obj, n, array[n].val) < 0) {
            n++;
            goto exception;
        }
        n++;
    }
    js_free(ctx, array);
    for (i = n; undefined_count-- > 0; i++) {
        if (JS_SetPropertyInt64(ctx, obj, i, JS_UNDEFINED) < 0)
            goto fail;
    }
    for (; i < len; i++) {
        if (dyn_poll_interrupts(ctx, i))
            goto fail;
        if (JS_DeletePropertyInt64(ctx, obj, i, JS_PROP_THROW) < 0)
            goto fail;
    }
    return obj;

exception:
    for (; n < pos; n++) {
        JS_FreeValue(ctx, array[n].val);
        if (array[n].str)
            JS_FreeValue(ctx, JS_MKPTR(JS_TAG_STRING, array[n].str));
    }
    js_free(ctx, array);
fail:
    JS_FreeValue(ctx, obj);
    return JS_EXCEPTION;
}

JSValue js_array_toSorted(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSValue arr, obj, ret, *arrp, *pval;
    JSObject* p;
    int64_t i, len;
    uint32_t count32;
    int ok;

    ok = JS_IsUndefined(argv[0]) || JS_IsFunction(ctx, argv[0]);
    if (!ok)
        return JS_ThrowTypeError(ctx, "not a function");

    ret = JS_EXCEPTION;
    arr = JS_UNDEFINED;
    obj = JS_ToObject(ctx, this_val);
    if (js_get_length64(ctx, &len, obj))
        goto exception;

    arr = js_allocate_fast_array(ctx, len);
    if (JS_IsException(arr))
        goto exception;

    if (len > 0) {
        p = JS_VALUE_GET_OBJ(arr);
        i = 0;
        pval = p->u.array.u.values;
        if (js_get_fast_array(ctx, obj, &arrp, &count32) && count32 == len) {
            for (; i < len; i++, pval++)
                *pval = JS_DupValue(ctx, arrp[i]);
        } else {
            for (; i < len; i++, pval++) {
                if (dyn_poll_interrupts(ctx, i))
                    goto exception;
                if (js_read_element(ctx, obj, i, pval))
                    goto exception;
            }
        }
    }

    ret = js_array_sort(ctx, arr, argc, argv);
    if (JS_IsException(ret))
        goto exception;
    JS_FreeValue(ctx, ret);

    ret = arr;
    arr = JS_UNDEFINED;

exception:
    JS_FreeValue(ctx, arr);
    JS_FreeValue(ctx, obj);
    return ret;
}

void js_array_iterator_finalizer(JSRuntime* rt, JSValue val)
{
    JSObject* p = JS_VALUE_GET_OBJ(val);
    JSArrayIteratorData* it = p->u.array_iterator_data;
    if (it) {
        JS_FreeValueRT(rt, it->obj);
        if (rt->array_iter_free_n < JS_JOB_FREE_MAX) {
            void* next = rt->array_iter_free;
            memcpy(it, &next, sizeof(next));
            rt->array_iter_free = it;
            rt->array_iter_free_n++;
        } else {
            js_free_rt(rt, it);
        }
    }
}

void js_array_iterator_mark(JSRuntime* rt, JSValueConst val,
    JS_MarkFunc* mark_func)
{
    JSObject* p = JS_VALUE_GET_OBJ(val);
    JSArrayIteratorData* it = p->u.array_iterator_data;
    if (it) {
        JS_MarkValue(rt, it->obj, mark_func);
    }
}

JSValue js_create_array_iterator(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    JSValue enum_obj, arr;
    JSArrayIteratorData* it;
    JSIteratorKindEnum kind;
    int class_id;

    kind = magic & 3;
    if (magic & 4) {
        arr = JS_ToStringCheckObject(ctx, this_val);
        class_id = JS_CLASS_STRING_ITERATOR;
    } else {
        arr = JS_ToObject(ctx, this_val);
        class_id = JS_CLASS_ARRAY_ITERATOR;
    }
    if (JS_IsException(arr))
        goto fail;
    enum_obj = JS_NewObjectClass(ctx, class_id);
    if (JS_IsException(enum_obj))
        goto fail;
    it = ctx->rt->array_iter_free;
    if (it) {
        void* next;
        memcpy(&next, it, sizeof(next));
        ctx->rt->array_iter_free = next;
        ctx->rt->array_iter_free_n--;
    } else {
        it = js_malloc(ctx, sizeof(*it));
        if (!it)
            goto fail1;
    }
    it->obj = arr;
    it->kind = kind;
    it->idx = 0;
    JS_SetOpaque(enum_obj, it);
    return enum_obj;
fail1:
    JS_FreeValue(ctx, enum_obj);
fail:
    JS_FreeValue(ctx, arr);
    return JS_EXCEPTION;
}

static force_inline BOOL js_ta_get_fast(JSContext* ctx, JSObject* p, uint32_t idx, JSValue* pv)
{
    switch (p->class_id) {
    case JS_CLASS_INT8_ARRAY:
        *pv = JS_NewInt32(ctx, p->u.array.u.int8_ptr[idx]);
        return TRUE;
    case JS_CLASS_UINT8C_ARRAY:
    case JS_CLASS_UINT8_ARRAY:
        *pv = JS_NewInt32(ctx, p->u.array.u.uint8_ptr[idx]);
        return TRUE;
    case JS_CLASS_INT16_ARRAY:
        *pv = JS_NewInt32(ctx, p->u.array.u.int16_ptr[idx]);
        return TRUE;
    case JS_CLASS_UINT16_ARRAY:
        *pv = JS_NewInt32(ctx, p->u.array.u.uint16_ptr[idx]);
        return TRUE;
    case JS_CLASS_INT32_ARRAY:
        *pv = JS_NewInt32(ctx, p->u.array.u.int32_ptr[idx]);
        return TRUE;
    case JS_CLASS_UINT32_ARRAY:
        *pv = JS_NewUint32(ctx, p->u.array.u.uint32_ptr[idx]);
        return TRUE;
    case JS_CLASS_BIG_INT64_ARRAY:
        *pv = JS_NewBigInt64(ctx, p->u.array.u.int64_ptr[idx]);
        return TRUE;
    case JS_CLASS_BIG_UINT64_ARRAY:
        *pv = JS_NewBigUint64(ctx, p->u.array.u.uint64_ptr[idx]);
        return TRUE;
    case JS_CLASS_FLOAT16_ARRAY:
        *pv = __JS_NewFloat64(ctx, fromfp16(p->u.array.u.fp16_ptr[idx]));
        return TRUE;
    case JS_CLASS_FLOAT32_ARRAY:
        *pv = __JS_NewFloat64(ctx, (double)p->u.array.u.float_ptr[idx]);
        return TRUE;
    case JS_CLASS_FLOAT64_ARRAY:
        *pv = __JS_NewFloat64(ctx, p->u.array.u.double_ptr[idx]);
        return TRUE;
    default:
        return FALSE;
    }
}

JSValue js_array_iterator_next(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv,
    BOOL* pdone, int magic)
{
    JSArrayIteratorData* it;
    uint32_t len, idx;
    JSValue val, obj;
    JSObject* p;

    it = JS_GetOpaque2(ctx, this_val, JS_CLASS_ARRAY_ITERATOR);
    if (!it)
        goto fail1;
    if (JS_IsUndefined(it->obj))
        goto done;
    p = JS_VALUE_GET_OBJ(it->obj);
    if (p->class_id >= JS_CLASS_UINT8C_ARRAY && p->class_id <= JS_CLASS_FLOAT64_ARRAY) {
        if (typed_array_is_oob(p)) {
            JS_ThrowTypeErrorArrayBufferOOB(ctx);
            goto fail1;
        }
        len = p->u.array.count;
    } else if (p->class_id == JS_CLASS_ARRAY && p->fast_array && JS_VALUE_GET_TAG(p->prop[0].u.value) == JS_TAG_INT) {
        len = JS_VALUE_GET_INT(p->prop[0].u.value);
    } else {
        if (js_get_length32(ctx, &len, it->obj)) {
        fail1:
            *pdone = FALSE;
            return JS_EXCEPTION;
        }
    }
    idx = it->idx;
    if (idx >= len) {
        JS_FreeValue(ctx, it->obj);
        it->obj = JS_UNDEFINED;
    done:
        *pdone = TRUE;
        return JS_UNDEFINED;
    }
    it->idx = idx + 1;
    *pdone = FALSE;
    if (it->kind == JS_ITERATOR_KIND_KEY) {
        return JS_NewUint32(ctx, idx);
    } else {
        if (p->class_id == JS_CLASS_ARRAY && p->fast_array && idx < p->u.array.count) {
            val = JS_DupValue(ctx, p->u.array.u.values[idx]);
        } else if (p->class_id >= JS_CLASS_UINT8C_ARRAY && p->class_id <= JS_CLASS_FLOAT64_ARRAY && js_ta_get_fast(ctx, p, idx, &val)) {
            if (JS_IsException(val))
                return JS_EXCEPTION;
        } else {
            val = JS_GetPropertyUint32(ctx, it->obj, idx);
            if (JS_IsException(val))
                return JS_EXCEPTION;
        }
        if (it->kind == JS_ITERATOR_KIND_VALUE) {
            return val;
        } else {
            JSValueConst args[2];
            JSValue num;
            num = JS_NewUint32(ctx, idx);
            args[0] = num;
            args[1] = val;
            obj = js_create_array(ctx, 2, args);
            JS_FreeValue(ctx, val);
            JS_FreeValue(ctx, num);
            return obj;
        }
    }
}

BOOL js_for_of_next_fast_array(JSContext* ctx, JSValue* sp,
    int offset, JSValue* pvalue,
    int* pdone)
{
    JSValueConst iter, arr;
    JSArrayIteratorData* it;
    JSCFunctionType ft;
    JSObject *p, *arrp;
    uint32_t idx;

    iter = sp[offset];
    if (unlikely(JS_VALUE_GET_TAG(iter) != JS_TAG_OBJECT))
        return FALSE;
    p = JS_VALUE_GET_OBJ(iter);
    if (unlikely(p->class_id != JS_CLASS_ARRAY_ITERATOR))
        return FALSE;
    it = p->u.array_iterator_data;
    if (unlikely(!it))
        return FALSE;
    ft.iterator_next = js_array_iterator_next;
    if (unlikely(!JS_IsCFunction(ctx, sp[offset + 1], ft.generic, 0)))
        return FALSE;
    if (unlikely(it->kind != JS_ITERATOR_KIND_VALUE))
        return FALSE;
    arr = it->obj;
    if (unlikely(JS_VALUE_GET_TAG(arr) != JS_TAG_OBJECT)) {
        if (likely(JS_IsUndefined(arr))) {
            *pvalue = JS_UNDEFINED;
            *pdone = 1;
            return TRUE;
        }
        return FALSE;
    }
    arrp = JS_VALUE_GET_OBJ(arr);
    if (arrp->class_id == JS_CLASS_ARRAY) {
        uint32_t len;
        JSValueConst len_val;

        if (unlikely(!arrp->fast_array))
            return FALSE;
        idx = it->idx;
        if (likely(idx < arrp->u.array.count)) {
            it->idx = idx + 1;
            *pvalue = JS_DupValue(ctx, arrp->u.array.u.values[idx]);
            *pdone = 0;
            return TRUE;
        }
        len_val = arrp->prop[0].u.value;
        switch (JS_VALUE_GET_NORM_TAG(len_val)) {
        case JS_TAG_INT:
            len = (uint32_t)JS_VALUE_GET_INT(len_val);
            break;
        case JS_TAG_FLOAT64:
            len = (uint32_t)JS_VALUE_GET_FLOAT64(len_val);
            break;
        default:
            return FALSE;
        }
        if (unlikely(idx < len))
            return FALSE;
        goto done_iter;
    } else if (arrp->class_id >= JS_CLASS_UINT8C_ARRAY && arrp->class_id <= JS_CLASS_FLOAT64_ARRAY) {
        if (unlikely(typed_array_is_oob(arrp)))
            return FALSE;
        idx = it->idx;
        if (unlikely(idx >= arrp->u.array.count))
            goto done_iter;
        it->idx = idx + 1;
        if (!js_ta_get_fast(ctx, arrp, idx, pvalue)) {
            it->idx = idx;
            return FALSE;
        }
        if (unlikely(JS_IsException(*pvalue))) {
            *pdone = -1;
            return TRUE;
        }
        *pdone = 0;
        return TRUE;
    }
    return FALSE;
done_iter:
    JS_FreeValue(ctx, it->obj);
    it->obj = JS_UNDEFINED;
    *pvalue = JS_UNDEFINED;
    *pdone = 1;
    return TRUE;
}

void js_iterator_wrap_finalizer(JSRuntime* rt, JSValue val)
{
    JSObject* p = JS_VALUE_GET_OBJ(val);
    JSIteratorWrapData* it = p->u.iterator_wrap_data;
    if (it) {
        JS_FreeValueRT(rt, it->wrapped_iter);
        JS_FreeValueRT(rt, it->wrapped_next);
        js_free_rt(rt, it);
    }
}

void js_iterator_wrap_mark(JSRuntime* rt, JSValueConst val,
    JS_MarkFunc* mark_func)
{
    JSObject* p = JS_VALUE_GET_OBJ(val);
    JSIteratorWrapData* it = p->u.iterator_wrap_data;
    if (it) {
        JS_MarkValue(rt, it->wrapped_iter, mark_func);
        JS_MarkValue(rt, it->wrapped_next, mark_func);
    }
}

static JSValue js_iterator_wrap_next(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv,
    int* pdone, int magic)
{
    JSIteratorWrapData* it;
    JSValue method, ret;
    it = JS_GetOpaque2(ctx, this_val, JS_CLASS_ITERATOR_WRAP);
    if (!it)
        return JS_EXCEPTION;
    *pdone = FALSE;
    if (magic == GEN_MAGIC_NEXT) {
        ret = JS_Call(ctx, it->wrapped_next, it->wrapped_iter, 0, NULL);
    } else {
        method = JS_GetProperty(ctx, it->wrapped_iter, JS_ATOM_return);
        if (JS_IsException(method))
            return JS_EXCEPTION;
        if (JS_IsNull(method) || JS_IsUndefined(method)) {
            *pdone = TRUE;
            return JS_UNDEFINED;
        }
        ret = JS_CallFree(ctx, method, it->wrapped_iter, 0, NULL);
    }
    if (!JS_IsException(ret))
        *pdone = 2;
    return ret;
}

const JSCFunctionListEntry js_iterator_wrap_proto_funcs[] = {
    JS_ITERATOR_NEXT_DEF("next", 0, js_iterator_wrap_next, GEN_MAGIC_NEXT),
    JS_ITERATOR_NEXT_DEF("return", 0, js_iterator_wrap_next, GEN_MAGIC_RETURN),
};
const JSCFunctionListEntry js_array_funcs[] = {
    JS_CFUNC_DEF("isArray", 1, js_array_isArray),
    JS_CFUNC_DEF("from", 1, js_array_from),
    JS_CFUNC_DEF("fromAsync", 1, js_array_fromAsync),
    JS_CFUNC_DEF("of", 0, js_array_of),
    JS_CGETSET_DEF("[Symbol.species]", js_get_this, NULL),
};
const JSCFunctionListEntry js_error_funcs[] = {
    JS_CFUNC_DEF("isError", 1, js_error_isError),
};
const JSCFunctionListEntry js_native_error_proto_funcs[] = {
#define DEF(name)                                                            \
    JS_PROP_ATOM_DEF("name", name, JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE), \
        JS_PROP_STRING_DEF("message", "", JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE),

    DEF(JS_ATOM_EvalError)
        DEF(JS_ATOM_RangeError)
            DEF(JS_ATOM_ReferenceError)
                DEF(JS_ATOM_SyntaxError)
                    DEF(JS_ATOM_TypeError)
                        DEF(JS_ATOM_URIError)
                            DEF(JS_ATOM_InternalError)
                                DEF(JS_ATOM_AggregateError)
                                    DEF(JS_ATOM_SuppressedError)
#undef DEF
};
const JSCFunctionListEntry js_error_proto_funcs[] = {
    JS_CFUNC_DEF("toString", 0, js_error_toString),
    JS_PROP_STRING_DEF("name", "Error", JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE),
    JS_PROP_STRING_DEF("message", "", JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE),
};
const JSCFunctionListEntry js_function_static_ext_funcs[] = {
    JS_CFUNC_MAGIC_DEF("identity", 1, js_function_static_plain, 0),
    JS_CFUNC_MAGIC_DEF("of", 1, js_function_static_plain, 1),
    JS_CFUNC_MAGIC_DEF("not", 1, js_function_static_plain, 2),
    JS_CFUNC_MAGIC_DEF("negate", 1, js_function_static_plain, 3),
    JS_CFUNC_MAGIC_DEF("applyTo", 2, js_function_static_plain, 4),
    JS_CFUNC_MAGIC_DEF("always", 1, js_function_static_always, 0),
    JS_CFUNC_MAGIC_DEF("cond", 1, js_function_static_cond, 0),
    JS_CFUNC_MAGIC_DEF("uncurryN", 2, js_function_static_uncurryN, 0),
    JS_CFUNC_MAGIC_DEF("lift", 1, js_function_static_lift, 0),
    JS_CFUNC_MAGIC_DEF("liftN", 2, js_function_static_lift, 1),
    JS_CFUNC_MAGIC_DEF("ap", 2, js_function_static_ap, 0),
};
const JSCFunctionListEntry js_function_ext_funcs[] = {
    JS_CFUNC_MAGIC_DEF("pipe", 1, js_function_ext_chain, 0),
    JS_CFUNC_MAGIC_DEF("compose", 1, js_function_ext_chain, 1),
    JS_CFUNC_MAGIC_DEF("both", 1, js_function_ext_logical, 0),
    JS_CFUNC_MAGIC_DEF("allPass", 1, js_function_ext_logical, 0),
    JS_CFUNC_MAGIC_DEF("either", 1, js_function_ext_logical, 1),
    JS_CFUNC_MAGIC_DEF("anyPass", 1, js_function_ext_logical, 1),
    JS_CFUNC_MAGIC_DEF("complement", 0, js_function_ext_logical, 2),
    JS_CFUNC_MAGIC_DEF("juxt", 1, js_function_ext_juxt, 0),
    JS_CFUNC_MAGIC_DEF("converge", 1, js_function_ext_converge, 0),
    JS_CFUNC_MAGIC_DEF("useWith", 1, js_function_ext_useWith, 0),
    JS_CFUNC_MAGIC_DEF("flip", 0, js_function_ext_flip, 0),
    JS_CFUNC_MAGIC_DEF("nAry", 1, js_function_ext_nary, 0),
    JS_CFUNC_MAGIC_DEF("unary", 0, js_function_ext_nary, 1),
    JS_CFUNC_MAGIC_DEF("binary", 0, js_function_ext_nary, 2),
    JS_CFUNC_MAGIC_DEF("once", 0, js_function_ext_once, 0),
    JS_CFUNC_MAGIC_DEF("partial", 1, js_function_ext_partial, 0),
    JS_CFUNC_MAGIC_DEF("partialRight", 1, js_function_ext_partial, 1),
    JS_CFUNC_MAGIC_DEF("ifElse", 2, js_function_ext_ifElse, 0),
    JS_CFUNC_MAGIC_DEF("when", 1, js_function_ext_when, 0),
    JS_CFUNC_MAGIC_DEF("unless", 1, js_function_ext_when, 1),
    JS_CFUNC_MAGIC_DEF("tryCatch", 1, js_function_ext_tryCatch, 0),
    JS_CFUNC_MAGIC_DEF("curry", 0, js_function_ext_curry, 0),
    JS_CFUNC_MAGIC_DEF("curryN", 1, js_function_ext_curry, 1),
    JS_CFUNC_MAGIC_DEF("flow", 1, js_function_ext_chain, 0),
    JS_CFUNC_MAGIC_DEF("o", 1, js_function_ext_o, 0),
    JS_CFUNC_MAGIC_DEF("on", 1, js_function_ext_o, 1),
    JS_CFUNC_MAGIC_DEF("unapply", 0, js_function_ext_unapply, 0),
    JS_CFUNC_MAGIC_DEF("comparator", 0, js_function_ext_comparator, 0),
    JS_CFUNC_MAGIC_DEF("until", 1, js_function_ext_until, 0),
    JS_CFUNC_MAGIC_DEF("thunkify", 0, js_function_ext_thunkify, 0),
    JS_CFUNC_MAGIC_DEF("debounce", 1, js_function_ext_timed, 0),
    JS_CFUNC_MAGIC_DEF("throttle", 1, js_function_ext_timed, 1),
    JS_CFUNC_MAGIC_DEF("delay", 1, js_function_ext_delay, 0),
    JS_CFUNC_MAGIC_DEF("memoize", 0, js_function_ext_memoize, 0),
};
const JSCFunctionListEntry js_function_proto_funcs[] = {
    JS_CFUNC_DEF("call", 1, js_function_call),
    JS_CFUNC_MAGIC_DEF("apply", 2, js_function_apply, 0),
    JS_CFUNC_DEF("bind", 1, js_function_bind),
    JS_CFUNC_DEF("toString", 0, js_function_toString),
    JS_CFUNC_DEF("[Symbol.hasInstance]", 1, js_function_hasInstance),
    JS_CGETSET_DEF("fileName", js_function_proto_fileName, NULL),
    JS_CGETSET_MAGIC_DEF("lineNumber", js_function_proto_lineNumber, NULL, 0),
    JS_CGETSET_MAGIC_DEF("columnNumber", js_function_proto_lineNumber, NULL, 1),
};
const JSCFunctionListEntry js_object_proto_funcs[] = {
    JS_CFUNC_DEF("toString", 0, js_object_toString),
    JS_CFUNC_DEF("toLocaleString", 0, js_object_toLocaleString),
    JS_CFUNC_DEF("valueOf", 0, js_object_valueOf),
    JS_CFUNC_DEF("hasOwnProperty", 1, js_object_hasOwnProperty),
    JS_CFUNC_DEF("isPrototypeOf", 1, js_object_isPrototypeOf),
    JS_CFUNC_DEF("propertyIsEnumerable", 1, js_object_propertyIsEnumerable),
    JS_CGETSET_DEF("__proto__", js_object_get___proto__, js_object_set___proto__),
    JS_CFUNC_MAGIC_DEF("__defineGetter__", 2, js_object___defineGetter__, 0),
    JS_CFUNC_MAGIC_DEF("__defineSetter__", 2, js_object___defineGetter__, 1),
    JS_CFUNC_MAGIC_DEF("__lookupGetter__", 1, js_object___lookupGetter__, 0),
    JS_CFUNC_MAGIC_DEF("__lookupSetter__", 1, js_object___lookupGetter__, 1),
};
const JSCFunctionListEntry js_object_funcs[] = {
    JS_CFUNC_DEF("create", 2, js_object_create),
    JS_CFUNC_MAGIC_DEF("getPrototypeOf", 1, js_object_getPrototypeOf, 0),
    JS_CFUNC_DEF("setPrototypeOf", 2, js_object_setPrototypeOf),
    JS_CFUNC_MAGIC_DEF("defineProperty", 3, js_object_defineProperty, 0),
    JS_CFUNC_DEF("defineProperties", 2, js_object_defineProperties),
    JS_CFUNC_DEF("getOwnPropertyNames", 1, js_object_getOwnPropertyNames),
    JS_CFUNC_DEF("getOwnPropertySymbols", 1, js_object_getOwnPropertySymbols),
    JS_CFUNC_MAGIC_DEF("groupBy", 2, js_object_groupBy, 0),
    JS_CFUNC_MAGIC_DEF("keys", 1, js_object_keys, JS_ITERATOR_KIND_KEY),
    JS_CFUNC_MAGIC_DEF("values", 1, js_object_keys, JS_ITERATOR_KIND_VALUE),
    JS_CFUNC_MAGIC_DEF("entries", 1, js_object_keys, JS_ITERATOR_KIND_KEY_AND_VALUE),
    JS_CFUNC_MAGIC_DEF("isExtensible", 1, js_object_isExtensible, 0),
    JS_CFUNC_MAGIC_DEF("preventExtensions", 1, js_object_preventExtensions, 0),
    JS_CFUNC_MAGIC_DEF("getOwnPropertyDescriptor", 2, js_object_getOwnPropertyDescriptor, 0),
    JS_CFUNC_DEF("getOwnPropertyDescriptors", 1, js_object_getOwnPropertyDescriptors),
    JS_CFUNC_DEF("is", 2, js_object_is),
    JS_CFUNC_DEF("assign", 2, js_object_assign),
    JS_CFUNC_MAGIC_DEF("seal", 1, js_object_seal, 0),
    JS_CFUNC_MAGIC_DEF("freeze", 1, js_object_seal, 1),
    JS_CFUNC_MAGIC_DEF("isSealed", 1, js_object_isSealed, 0),
    JS_CFUNC_MAGIC_DEF("isFrozen", 1, js_object_isSealed, 1),
    JS_CFUNC_DEF("fromEntries", 1, js_object_fromEntries),
    JS_CFUNC_DEF("hasOwn", 2, js_object_hasOwn),
};
const JSCFunctionListEntry js_object_ext_funcs[] = {
    JS_CFUNC_MAGIC_DEF("isObject", 1, js_object_ext_istype, OTYPE_OBJECT),
    JS_CFUNC_DEF("isArray", 1, js_object_ext_isArray),
    JS_CFUNC_MAGIC_DEF("isBoolean", 1, js_object_ext_istype, OTYPE_BOOLEAN),
    JS_CFUNC_MAGIC_DEF("isNumber", 1, js_object_ext_istype, OTYPE_NUMBER),
    JS_CFUNC_MAGIC_DEF("isString", 1, js_object_ext_istype, OTYPE_STRING),
    JS_CFUNC_MAGIC_DEF("isFunction", 1, js_object_ext_istype, OTYPE_FUNCTION),
    JS_CFUNC_MAGIC_DEF("isDate", 1, js_object_ext_istype, OTYPE_DATE),
    JS_CFUNC_MAGIC_DEF("isRegExp", 1, js_object_ext_istype, OTYPE_REGEXP),
    JS_CFUNC_MAGIC_DEF("isError", 1, js_object_ext_istype, OTYPE_ERROR),
    JS_CFUNC_MAGIC_DEF("isSet", 1, js_object_ext_istype, OTYPE_SET),
    JS_CFUNC_MAGIC_DEF("isMap", 1, js_object_ext_istype, OTYPE_MAP),
    JS_CFUNC_MAGIC_DEF("isArguments", 1, js_object_ext_istype, OTYPE_ARGUMENTS),
    JS_CFUNC_MAGIC_DEF("isNil", 1, js_object_ext_isNil, 0),
    JS_CFUNC_MAGIC_DEF("isNotNil", 1, js_object_ext_isNil, 1),
    JS_CFUNC_DEF("type", 1, js_object_ext_type),
    JS_CFUNC_DEF("defaultTo", 2, js_object_ext_defaultTo),
    JS_CFUNC_MAGIC_DEF("size", 1, js_object_ext_size, 0),
    JS_CFUNC_MAGIC_DEF("isEmpty", 1, js_object_ext_size, 1),
    JS_CFUNC_DEF("invert", 1, js_object_ext_invert),
    JS_CFUNC_DEF("invertObj", 1, js_object_ext_invert),
    JS_CFUNC_DEF("objOf", 2, js_object_ext_objOf),
    JS_CFUNC_DEF("pick", 2, js_object_ext_pick),
    JS_CFUNC_DEF("omit", 2, js_object_ext_omit),
    JS_CFUNC_DEF("pickBy", 2, js_object_ext_pickBy),
    JS_CFUNC_DEF("toPairs", 1, js_object_ext_toPairs),
    JS_CFUNC_DEF("fromPairs", 1, js_object_ext_fromPairs),
    JS_CFUNC_DEF("assoc", 3, js_object_ext_assoc),
    JS_CFUNC_DEF("dissoc", 2, js_object_ext_dissoc),
    JS_CFUNC_DEF("tap", 2, js_object_ext_tap),
    JS_CFUNC_DEF("clone", 1, js_object_ext_clone),
    JS_CFUNC_DEF("equals", 2, js_object_ext_equals),
    JS_CFUNC_DEF("identical", 2, js_object_ext_identical),
    JS_CFUNC_MAGIC_DEF("prop", 2, js_object_ext_prop, 0),
    JS_CFUNC_MAGIC_DEF("propOr", 3, js_object_ext_prop, 1),
    JS_CFUNC_DEF("props", 2, js_object_ext_props),
    JS_CFUNC_MAGIC_DEF("path", 2, js_object_ext_path, 0),
    JS_CFUNC_MAGIC_DEF("pathOr", 3, js_object_ext_path, 1),
    JS_CFUNC_DEF("paths", 2, js_object_ext_paths),
    JS_CFUNC_DEF("assocPath", 3, js_object_ext_assocPath),
    JS_CFUNC_DEF("dissocPath", 2, js_object_ext_dissocPath),
    JS_CFUNC_DEF("hasPath", 2, js_object_ext_hasPath),
    JS_CFUNC_MAGIC_DEF("has", 2, js_object_ext_has, 0),
    JS_CFUNC_MAGIC_DEF("hasIn", 2, js_object_ext_has, 1),
    JS_CFUNC_MAGIC_DEF("keysIn", 1, js_object_ext_keysIn, 0),
    JS_CFUNC_MAGIC_DEF("valuesIn", 1, js_object_ext_keysIn, 1),
    JS_CFUNC_MAGIC_DEF("propEq", 3, js_object_ext_propEq, 0),
    JS_CFUNC_MAGIC_DEF("eqProps", 3, js_object_ext_propEq, 1),
    JS_CFUNC_DEF("pathEq", 3, js_object_ext_pathEq),
    JS_CFUNC_MAGIC_DEF("where", 2, js_object_ext_where, 0),
    JS_CFUNC_MAGIC_DEF("whereEq", 2, js_object_ext_where, 1),
    JS_CFUNC_MAGIC_DEF("mergeRight", 2, js_object_ext_merge, 0),
    JS_CFUNC_MAGIC_DEF("merge", 2, js_object_ext_merge, 0),
    JS_CFUNC_MAGIC_DEF("mergeLeft", 2, js_object_ext_merge, 1),
    JS_CFUNC_MAGIC_DEF("mergeDeepRight", 2, js_object_ext_mergeDeep, 0),
    JS_CFUNC_MAGIC_DEF("mergeDeepLeft", 2, js_object_ext_mergeDeep, 1),
    JS_CFUNC_DEF("get", 3, js_object_ext_get),
    JS_CFUNC_DEF("set", 3, js_object_ext_set),
    JS_CFUNC_DEF("defaults", 2, js_object_ext_defaults),
    JS_CFUNC_DEF("evolve", 2, js_object_ext_evolve),
    JS_CFUNC_MAGIC_DEF("mapObjIndexed", 2, js_object_ext_mapObj, 0),
    JS_CFUNC_MAGIC_DEF("forEachObjIndexed", 2, js_object_ext_mapObj, 1),
    JS_CFUNC_DEF("mapKeys", 2, js_object_ext_mapKeys),
    JS_CFUNC_MAGIC_DEF("mergeWith", 3, js_object_ext_mergeWith, 0),
    JS_CFUNC_MAGIC_DEF("mergeWithKey", 3, js_object_ext_mergeWith, 1),
    JS_CFUNC_DEF("modify", 3, js_object_ext_modify),
    JS_CFUNC_DEF("modifyPath", 3, js_object_ext_modifyPath),
    JS_CFUNC_DEF("pickAll", 2, js_object_ext_pickAll),
    JS_CFUNC_DEF("project", 2, js_object_ext_project),
    JS_CFUNC_MAGIC_DEF("propSatisfies", 3, js_object_ext_satisfies, 0),
    JS_CFUNC_MAGIC_DEF("pathSatisfies", 3, js_object_ext_satisfies, 1),
    JS_CFUNC_DEF("whereAny", 2, js_object_ext_whereAny),
    JS_CFUNC_DEF("renameKeys", 2, js_object_ext_renameKeys),
    JS_CFUNC_DEF("propIs", 3, js_object_ext_propIs),
};

JSValue JS_ReadObject(JSContext* ctx, const uint8_t* buf, size_t buf_len,
    int flags)
{
    return JS_ReadObject2(ctx, buf, buf_len, flags, NULL, NULL);
}
