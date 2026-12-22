static force_inline JSObject* js_fast_lookup_start(JSContext* ctx, JSValueConst obj, JSAtom atom)
{
    uint32_t tag = JS_VALUE_GET_TAG(obj);

    if (likely(tag == JS_TAG_OBJECT))
        return JS_VALUE_GET_OBJ(obj);
    if (tag == JS_TAG_STRING && !__JS_AtomIsTaggedInt(atom) && atom != JS_ATOM_length)
        return JS_VALUE_GET_OBJ(ctx->class_proto[JS_CLASS_STRING]);
    return NULL;
}

JSValue JS_GetPropertyInternal(JSContext* ctx, JSValueConst obj,
    JSAtom prop, JSValueConst this_obj,
    BOOL throw_ref_error)
{
    JSObject* p;
    JSProperty* pr;
    JSShapeProperty* prs;
    uint32_t tag;
    uint32_t proto_depth = 0;

    tag = JS_VALUE_GET_TAG(obj);
    if (unlikely(tag != JS_TAG_OBJECT)) {
        switch (tag) {
        case JS_TAG_NULL:
            return JS_ThrowTypeErrorAtom(ctx, "cannot read property '%s' of null", prop);
        case JS_TAG_UNDEFINED:
            return JS_ThrowTypeErrorAtom(ctx, "cannot read property '%s' of undefined", prop);
        case JS_TAG_EXCEPTION:
            return JS_EXCEPTION;
        case JS_TAG_STRING: {
            JSString* p1 = JS_VALUE_GET_STRING(obj);
            if (__JS_AtomIsTaggedInt(prop)) {
                uint32_t idx;
                idx = __JS_AtomToUInt32(prop);
                if (idx < p1->len) {
                    return js_new_string_char(ctx, string_get(p1, idx));
                }
            } else if (prop == JS_ATOM_length) {
                return JS_NewInt32(ctx, p1->len);
            }
        } break;
        case JS_TAG_STRING_ROPE: {
            JSStringRope* p1 = JS_VALUE_GET_STRING_ROPE(obj);
            if (__JS_AtomIsTaggedInt(prop)) {
                uint32_t idx;
                idx = __JS_AtomToUInt32(prop);
                if (idx < p1->len) {
                    return js_new_string_char(ctx, string_rope_get(obj, idx));
                }
            } else if (prop == JS_ATOM_length) {
                return JS_NewInt32(ctx, p1->len);
            }
        } break;
        default:
            break;
        }
        p = JS_VALUE_GET_OBJ(JS_GetPrototypePrimitive(ctx, obj));
        if (!p)
            return JS_UNDEFINED;
    } else {
        p = JS_VALUE_GET_OBJ(obj);
    }

    for (;;) {
        if (unlikely(proto_depth++ >= JS_PROTO_WALK_LIMIT))
            return JS_ThrowRangeError(ctx, "prototype chain too long");
        prs = find_own_property(&pr, p, prop);
        if (prs) {
            if (unlikely(prs->flags & JS_PROP_TMASK)) {
                if ((prs->flags & JS_PROP_TMASK) == JS_PROP_GETSET) {
                    if (unlikely(!pr->u.getset.getter)) {
                        return JS_UNDEFINED;
                    } else {
                        JSValue func = JS_MKPTR(JS_TAG_OBJECT, pr->u.getset.getter);
                        func = JS_DupValue(ctx, func);
                        return JS_CallFree(ctx, func, this_obj, 0, NULL);
                    }
                } else if ((prs->flags & JS_PROP_TMASK) == JS_PROP_VARREF) {
                    JSValue val = *pr->u.var_ref->pvalue;
                    if (unlikely(JS_IsUninitialized(val)))
                        return JS_ThrowReferenceErrorUninitialized(ctx, prs->atom);
                    return JS_DupValue(ctx, val);
                } else if ((prs->flags & JS_PROP_TMASK) == JS_PROP_AUTOINIT) {
                    if (JS_AutoInitProperty(ctx, p, prop, pr, prs))
                        return JS_EXCEPTION;
                    continue;
                }
            } else {
                return JS_DupValue(ctx, pr->u.value);
            }
        }
        if (unlikely(p->is_exotic)) {
            if (p->fast_array) {
                if (__JS_AtomIsTaggedInt(prop)) {
                    uint32_t idx = __JS_AtomToUInt32(prop);
                    if (idx < p->u.array.count) {
                        return JS_GetPropertyUint32(ctx, JS_MKPTR(JS_TAG_OBJECT, p), idx);
                    } else if (p->class_id >= JS_CLASS_UINT8C_ARRAY && p->class_id <= JS_CLASS_FLOAT64_ARRAY) {
                        if (unlikely(p->u.typed_array->buffer->u.array_buffer->lock_write))
                            return JS_ThrowTypeErrorLockedArrayBuffer(ctx);
                        return JS_UNDEFINED;
                    }
                } else if (p->class_id >= JS_CLASS_UINT8C_ARRAY && p->class_id <= JS_CLASS_FLOAT64_ARRAY) {
                    int ret;
                    ret = JS_AtomIsNumericIndex(ctx, prop);
                    if (ret != 0) {
                        if (ret < 0)
                            return JS_EXCEPTION;
                        if (unlikely(p->u.typed_array->buffer->u.array_buffer->lock_write))
                            return JS_ThrowTypeErrorLockedArrayBuffer(ctx);
                        return JS_UNDEFINED;
                    }
                }
            } else {
                const JSClassExoticMethods* em = ctx->rt->class_array[p->class_id].exotic;
                if (em) {
                    if (em->get_property) {
                        JSValue obj1, retval;
                        obj1 = JS_DupValue(ctx, JS_MKPTR(JS_TAG_OBJECT, p));
                        retval = em->get_property(ctx, obj1, prop, this_obj);
                        JS_FreeValue(ctx, obj1);
                        return retval;
                    }
                    if (em->get_own_property) {
                        JSPropertyDescriptor desc;
                        int ret;
                        JSValue obj1;

                        obj1 = JS_DupValue(ctx, JS_MKPTR(JS_TAG_OBJECT, p));
                        ret = em->get_own_property(ctx, &desc, obj1, prop);
                        JS_FreeValue(ctx, obj1);
                        if (ret < 0)
                            return JS_EXCEPTION;
                        if (ret) {
                            if (desc.flags & JS_PROP_GETSET) {
                                JS_FreeValue(ctx, desc.setter);
                                if (JS_IsUndefined(desc.getter))
                                    return JS_UNDEFINED;
                                return JS_CallFree(ctx, desc.getter, this_obj, 0, NULL);
                            } else {
                                return desc.value;
                            }
                        }
                    }
                }
            }
        }
        p = p->shape->proto;
        if (!p)
            break;
    }
    if (unlikely(throw_ref_error)) {
        return JS_ThrowReferenceErrorNotDefined(ctx, prop);
    } else {
        return JS_UNDEFINED;
    }
}

static JSValue JS_ThrowTypeErrorPrivateNotFound(JSContext* ctx, JSAtom atom)
{
    return JS_ThrowTypeErrorAtom(ctx, "private class field '%s' does not exist",
        atom);
}

static int JS_DefinePrivateField(JSContext* ctx, JSValueConst obj,
    JSValueConst name, JSValue val)
{
    JSObject* p;
    JSShapeProperty* prs;
    JSProperty* pr;
    JSAtom prop;

    if (unlikely(JS_VALUE_GET_TAG(obj) != JS_TAG_OBJECT)) {
        JS_ThrowTypeErrorNotAnObject(ctx);
        goto fail;
    }
    if (unlikely(JS_VALUE_GET_TAG(name) != JS_TAG_SYMBOL)) {
        JS_ThrowTypeErrorNotASymbol(ctx);
        goto fail;
    }
    prop = js_symbol_to_atom(ctx, (JSValue)name);
    p = JS_VALUE_GET_OBJ(obj);
    prs = find_own_property(&pr, p, prop);
    if (prs) {
        JS_ThrowTypeErrorAtom(ctx, "private class field '%s' already exists",
            prop);
        goto fail;
    }
    {
        int ext = JS_IsExtensible(ctx, obj);
        if (ext <= 0) {
            if (ext == 0)
                JS_ThrowTypeError(ctx, "cannot add a private field to a non-extensible object");
            goto fail;
        }
    }
    pr = add_property(ctx, p, prop, JS_PROP_C_W_E);
    if (unlikely(!pr)) {
    fail:
        JS_FreeValue(ctx, val);
        return -1;
    }
    pr->u.value = val;
    return 0;
}

static JSValue JS_GetPrivateField(JSContext* ctx, JSValueConst obj,
    JSValueConst name)
{
    JSObject* p;
    JSShapeProperty* prs;
    JSProperty* pr;
    JSAtom prop;

    if (unlikely(JS_VALUE_GET_TAG(obj) != JS_TAG_OBJECT))
        return JS_ThrowTypeErrorNotAnObject(ctx);
    if (unlikely(JS_VALUE_GET_TAG(name) != JS_TAG_SYMBOL))
        return JS_ThrowTypeErrorNotASymbol(ctx);
    prop = js_symbol_to_atom(ctx, (JSValue)name);
    p = JS_VALUE_GET_OBJ(obj);
    prs = find_own_property(&pr, p, prop);
    if (!prs) {
        JS_ThrowTypeErrorPrivateNotFound(ctx, prop);
        return JS_EXCEPTION;
    }
    return JS_DupValue(ctx, pr->u.value);
}

static int JS_SetPrivateField(JSContext* ctx, JSValueConst obj,
    JSValueConst name, JSValue val)
{
    JSObject* p;
    JSShapeProperty* prs;
    JSProperty* pr;
    JSAtom prop;

    if (unlikely(JS_VALUE_GET_TAG(obj) != JS_TAG_OBJECT)) {
        JS_ThrowTypeErrorNotAnObject(ctx);
        goto fail;
    }
    if (unlikely(JS_VALUE_GET_TAG(name) != JS_TAG_SYMBOL)) {
        JS_ThrowTypeErrorNotASymbol(ctx);
        goto fail;
    }
    prop = js_symbol_to_atom(ctx, (JSValue)name);
    p = JS_VALUE_GET_OBJ(obj);
    prs = find_own_property(&pr, p, prop);
    if (!prs) {
        JS_ThrowTypeErrorPrivateNotFound(ctx, prop);
    fail:
        JS_FreeValue(ctx, val);
        return -1;
    }
    set_value(ctx, &pr->u.value, val);
    return 0;
}

static int JS_AddBrand(JSContext* ctx, JSValueConst obj, JSValueConst home_obj)
{
    JSObject *p, *p1;
    JSShapeProperty* prs;
    JSProperty* pr;
    JSValue brand;
    JSAtom brand_atom;

    if (unlikely(JS_VALUE_GET_TAG(home_obj) != JS_TAG_OBJECT)) {
        JS_ThrowTypeErrorNotAnObject(ctx);
        return -1;
    }
    p = JS_VALUE_GET_OBJ(home_obj);
    prs = find_own_property(&pr, p, JS_ATOM_Private_brand);
    if (!prs) {
        brand = JS_NewSymbolFromAtom(ctx, JS_ATOM_brand, JS_ATOM_TYPE_PRIVATE);
        if (JS_IsException(brand))
            return -1;
        pr = add_property(ctx, p, JS_ATOM_Private_brand, JS_PROP_C_W_E);
        if (!pr) {
            JS_FreeValue(ctx, brand);
            return -1;
        }
        pr->u.value = JS_DupValue(ctx, brand);
    } else {
        brand = JS_DupValue(ctx, pr->u.value);
    }
    brand_atom = js_symbol_to_atom(ctx, brand);

    if (JS_IsObject(obj)) {
        p1 = JS_VALUE_GET_OBJ(obj);
        prs = find_own_property(&pr, p1, brand_atom);
        if (unlikely(prs)) {
            JS_FreeAtom(ctx, brand_atom);
            JS_ThrowTypeError(ctx, "private method is already present");
            return -1;
        }
        {
            int ext = JS_IsExtensible(ctx, obj);
            if (ext <= 0) {
                JS_FreeAtom(ctx, brand_atom);
                if (ext == 0)
                    JS_ThrowTypeError(ctx, "cannot add a private method to a non-extensible object");
                return -1;
            }
        }
        pr = add_property(ctx, p1, brand_atom, JS_PROP_C_W_E);
        JS_FreeAtom(ctx, brand_atom);
        if (!pr)
            return -1;
        pr->u.value = JS_UNDEFINED;
    } else {
        JS_FreeAtom(ctx, brand_atom);
    }
    return 0;
}

static int JS_CheckBrand(JSContext* ctx, JSValueConst obj, JSValueConst func)
{
    JSObject *p, *p1, *home_obj;
    JSShapeProperty* prs;
    JSProperty* pr;
    JSValueConst brand;

    if (unlikely(JS_VALUE_GET_TAG(func) != JS_TAG_OBJECT))
        goto not_obj;
    p1 = JS_VALUE_GET_OBJ(func);
    if (!js_class_has_bytecode(p1->class_id))
        goto not_obj;
    home_obj = p1->u.func.home_object;
    if (!home_obj)
        goto not_obj;
    prs = find_own_property(&pr, home_obj, JS_ATOM_Private_brand);
    if (!prs) {
        JS_ThrowTypeError(ctx, "expecting <brand> private field");
        return -1;
    }
    brand = pr->u.value;
    if (unlikely(JS_VALUE_GET_TAG(brand) != JS_TAG_SYMBOL))
        goto not_obj;

    if (unlikely(JS_VALUE_GET_TAG(obj) != JS_TAG_OBJECT)) {
    not_obj:
        JS_ThrowTypeErrorNotAnObject(ctx);
        return -1;
    }
    p = JS_VALUE_GET_OBJ(obj);
    prs = find_own_property(&pr, p, js_symbol_to_atom(ctx, (JSValue)brand));
    return (prs != NULL);
}

static uint32_t js_string_obj_get_length(JSContext* ctx,
    JSValueConst obj)
{
    JSObject* p;
    uint32_t len = 0;

    p = JS_VALUE_GET_OBJ(obj);
    if (JS_VALUE_GET_TAG(p->u.object_data) == JS_TAG_STRING) {
        JSString* p1 = JS_VALUE_GET_STRING(p->u.object_data);
        len = p1->len;
    }
    return len;
}

uint32_t js_string_obj_get_length__ext(JSContext* ctx,
    JSValueConst obj)
{
    return js_string_obj_get_length(ctx, obj);
}

static int num_keys_cmp(const void* p1, const void* p2, void* opaque)
{
    JSContext* ctx = opaque;
    JSAtom atom1 = ((const JSPropertyEnum*)p1)->atom;
    JSAtom atom2 = ((const JSPropertyEnum*)p2)->atom;
    uint32_t v1, v2;
    BOOL atom1_is_integer, atom2_is_integer;

    atom1_is_integer = JS_AtomIsArrayIndex(ctx, &v1, atom1);
    atom2_is_integer = JS_AtomIsArrayIndex(ctx, &v2, atom2);
    assert(atom1_is_integer && atom2_is_integer);
    if (v1 < v2)
        return -1;
    else if (v1 == v2)
        return 0;
    else
        return 1;
}

void JS_FreePropertyEnum(JSContext* ctx, JSPropertyEnum* tab, uint32_t len)
{
    uint32_t i;
    if (tab) {
        for (i = 0; i < len; i++)
            JS_FreeAtom(ctx, tab[i].atom);
        js_free(ctx, tab);
    }
}

int __exception JS_GetOwnPropertyNamesInternal(JSContext* ctx,
    JSPropertyEnum** ptab,
    uint32_t* plen,
    JSObject* p, int flags)
{
    int i, j;
    JSShape* sh;
    JSShapeProperty* prs;
    JSPropertyEnum *tab_atom, *tab_exotic;
    JSAtom atom;
    uint32_t num_keys_count, str_keys_count, sym_keys_count, atom_count;
    uint32_t num_index, str_index, sym_index, exotic_count, exotic_keys_count;
    BOOL is_enumerable, num_sorted;
    uint32_t num_key;
    JSAtomKindEnum kind;

    *ptab = NULL;
    *plen = 0;

    if ((flags & ~JS_GPN_SYMBOL_MASK) == (JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY)
        && !p->is_exotic && !p->fast_array) {
        JSShape* fsh = p->shape;
        JSShapeProperty* fprs = get_shape_prop(fsh);
        JSAtomStruct** atoms = ctx->rt->atom_array;
        int fi, ok = 1, fn = 0;
        for (fi = 0; fi < fsh->prop_count; fi++, fprs++) {
            JSAtom a = fprs->atom;
            JSAtomStruct* as;
            if (a == JS_ATOM_NULL)
                continue;
            if (__JS_AtomIsTaggedInt(a)
                || (fprs->flags & JS_PROP_TMASK) == JS_PROP_VARREF) {
                ok = 0;
                break;
            }
            as = atoms[a];
            if (as->atom_type != JS_ATOM_TYPE_STRING
                || (as->len != 0 && (uint8_t)(as->u.str8[0] - '0') < 10)) {
                ok = 0;
                break;
            }
            if (fprs->flags & JS_PROP_ENUMERABLE)
                fn++;
        }
        if (ok) {
            JSPropertyEnum* ft = js_malloc(ctx, sizeof(*ft) * max_int(fn, 1));
            int fk = 0;
            if (!ft)
                return -1;
            fprs = get_shape_prop(fsh);
            for (fi = 0; fi < fsh->prop_count; fi++, fprs++) {
                if (fprs->atom == JS_ATOM_NULL
                    || !(fprs->flags & JS_PROP_ENUMERABLE))
                    continue;
                ft[fk].is_enumerable = TRUE;
                ft[fk++].atom = JS_DupAtom(ctx, fprs->atom);
            }
            *ptab = ft;
            *plen = (uint32_t)fk;
            return 0;
        }
    }

    num_keys_count = 0;
    str_keys_count = 0;
    sym_keys_count = 0;
    exotic_keys_count = 0;
    exotic_count = 0;
    tab_exotic = NULL;
    sh = p->shape;
    for (i = 0, prs = get_shape_prop(sh); i < sh->prop_count; i++, prs++) {
        atom = prs->atom;
        if (atom != JS_ATOM_NULL) {
            is_enumerable = ((prs->flags & JS_PROP_ENUMERABLE) != 0);
            kind = JS_AtomGetKind(ctx, atom);
            if ((!(flags & JS_GPN_ENUM_ONLY) || is_enumerable) && ((flags >> kind) & 1) != 0) {
                if (unlikely((prs->flags & JS_PROP_TMASK) == JS_PROP_VARREF) && (flags & (JS_GPN_SET_ENUM | JS_GPN_ENUM_ONLY))) {
                    JSVarRef* var_ref = p->prop[i].u.var_ref;
                    if (unlikely(JS_IsUninitialized(*var_ref->pvalue))) {
                        JS_ThrowReferenceErrorUninitialized(ctx, prs->atom);
                        return -1;
                    }
                }
                if (JS_AtomIsArrayIndex(ctx, &num_key, atom)) {
                    num_keys_count++;
                } else if (kind == JS_ATOM_KIND_STRING) {
                    str_keys_count++;
                } else {
                    sym_keys_count++;
                }
            }
        }
    }

    if (p->is_exotic) {
        if (p->fast_array) {
            if (flags & JS_GPN_STRING_MASK) {
                num_keys_count += p->u.array.count;
            }
        } else if (p->class_id == JS_CLASS_STRING) {
            if (flags & JS_GPN_STRING_MASK) {
                num_keys_count += js_string_obj_get_length(ctx, JS_MKPTR(JS_TAG_OBJECT, p));
            }
        } else {
            const JSClassExoticMethods* em = ctx->rt->class_array[p->class_id].exotic;
            if (em && em->get_own_property_names) {
                if (em->get_own_property_names(ctx, &tab_exotic, &exotic_count,
                        JS_MKPTR(JS_TAG_OBJECT, p)))
                    return -1;
                for (i = 0; i < exotic_count; i++) {
                    atom = tab_exotic[i].atom;
                    kind = JS_AtomGetKind(ctx, atom);
                    if (((flags >> kind) & 1) != 0) {
                        is_enumerable = FALSE;
                        if (flags & (JS_GPN_SET_ENUM | JS_GPN_ENUM_ONLY)) {
                            JSPropertyDescriptor desc;
                            int res;
                            res = JS_GetOwnPropertyInternal(ctx, &desc, p, atom);
                            if (res < 0) {
                                JS_FreePropertyEnum(ctx, tab_exotic, exotic_count);
                                return -1;
                            }
                            if (res) {
                                is_enumerable = ((desc.flags & JS_PROP_ENUMERABLE) != 0);
                                js_free_desc(ctx, &desc);
                            }
                            tab_exotic[i].is_enumerable = is_enumerable;
                        }
                        if (!(flags & JS_GPN_ENUM_ONLY) || is_enumerable) {
                            exotic_keys_count++;
                        }
                    }
                }
            }
        }
    }

    atom_count = num_keys_count + str_keys_count;
    if (atom_count < str_keys_count)
        goto add_overflow;
    atom_count += sym_keys_count;
    if (atom_count < sym_keys_count)
        goto add_overflow;
    atom_count += exotic_keys_count;
    if (atom_count < exotic_keys_count || atom_count > INT32_MAX) {
    add_overflow:
        JS_ThrowOutOfMemory(ctx);
        JS_FreePropertyEnum(ctx, tab_exotic, exotic_count);
        return -1;
    }
    tab_atom = js_malloc(ctx, sizeof(tab_atom[0]) * max_int(atom_count, 1));
    if (!tab_atom) {
        JS_FreePropertyEnum(ctx, tab_exotic, exotic_count);
        return -1;
    }

    num_index = 0;
    str_index = num_keys_count;
    sym_index = str_index + str_keys_count;

    num_sorted = TRUE;
    sh = p->shape;
    for (i = 0, prs = get_shape_prop(sh); i < sh->prop_count; i++, prs++) {
        atom = prs->atom;
        if (atom != JS_ATOM_NULL) {
            is_enumerable = ((prs->flags & JS_PROP_ENUMERABLE) != 0);
            kind = JS_AtomGetKind(ctx, atom);
            if ((!(flags & JS_GPN_ENUM_ONLY) || is_enumerable) && ((flags >> kind) & 1) != 0) {
                if (JS_AtomIsArrayIndex(ctx, &num_key, atom)) {
                    j = num_index++;
                    num_sorted = FALSE;
                } else if (kind == JS_ATOM_KIND_STRING) {
                    j = str_index++;
                } else {
                    j = sym_index++;
                }
                tab_atom[j].atom = JS_DupAtom(ctx, atom);
                tab_atom[j].is_enumerable = is_enumerable;
            }
        }
    }

    if (p->is_exotic) {
        int len;
        if (p->fast_array) {
            if (flags & JS_GPN_STRING_MASK) {
                len = p->u.array.count;
                goto add_array_keys;
            }
        } else if (p->class_id == JS_CLASS_STRING) {
            if (flags & JS_GPN_STRING_MASK) {
                len = js_string_obj_get_length(ctx, JS_MKPTR(JS_TAG_OBJECT, p));
            add_array_keys:
                for (i = 0; i < len; i++) {
                    tab_atom[num_index].atom = __JS_AtomFromUInt32(i);
                    if (tab_atom[num_index].atom == JS_ATOM_NULL) {
                        uint32_t k;
                        for (k = 0; k < num_index; k++)
                            JS_FreeAtom(ctx, tab_atom[k].atom);
                        for (k = num_keys_count; k < sym_index; k++)
                            JS_FreeAtom(ctx, tab_atom[k].atom);
                        js_free(ctx, tab_atom);
                        return -1;
                    }
                    tab_atom[num_index].is_enumerable = TRUE;
                    num_index++;
                }
            }
        } else {
            for (i = 0; i < exotic_count; i++) {
                atom = tab_exotic[i].atom;
                is_enumerable = tab_exotic[i].is_enumerable;
                kind = JS_AtomGetKind(ctx, atom);
                if ((!(flags & JS_GPN_ENUM_ONLY) || is_enumerable) && ((flags >> kind) & 1) != 0) {
                    tab_atom[sym_index].atom = atom;
                    tab_atom[sym_index].is_enumerable = is_enumerable;
                    sym_index++;
                } else {
                    JS_FreeAtom(ctx, atom);
                }
            }
            js_free(ctx, tab_exotic);
        }
    }

    assert(num_index == num_keys_count);
    assert(str_index == num_keys_count + str_keys_count);
    assert(sym_index == atom_count);

    if (num_keys_count != 0 && !num_sorted) {
        rqsort(tab_atom, num_keys_count, sizeof(tab_atom[0]), num_keys_cmp,
            ctx);
    }
    *ptab = tab_atom;
    *plen = atom_count;
    return 0;
}

int JS_GetOwnFastProps(JSContext* ctx, JSValueConst obj, JSPropertyEnum* buf,
    uint32_t buf_size, uint32_t* plen)
{
    JSObject* p;
    JSShape* sh;
    JSShapeProperty* prs;
    uint32_t n = 0;
    int i;

    *plen = 0;
    if (JS_VALUE_GET_TAG(obj) != JS_TAG_OBJECT)
        return -1;
    p = JS_VALUE_GET_OBJ(obj);
    if (p->is_exotic || p->fast_array)
        return -1;
    sh = p->shape;
    if ((uint32_t)sh->prop_count > buf_size) {
        *plen = sh->prop_count;
        return -2;
    }
    for (i = 0, prs = get_shape_prop(sh); i < sh->prop_count; i++, prs++) {
        JSAtom atom = prs->atom;
        if (atom == JS_ATOM_NULL || !(prs->flags & JS_PROP_ENUMERABLE))
            continue;
        if (__JS_AtomIsTaggedInt(atom)) {
            while (n > 0)
                JS_FreeAtom(ctx, buf[--n].atom);
            return -1;
        }
        if (JS_AtomGetKind(ctx, atom) != JS_ATOM_KIND_STRING)
            continue;
        buf[n].atom = JS_DupAtom(ctx, atom);
        buf[n].is_enumerable = TRUE;
        n++;
    }
    *plen = n;
    return 0;
}

int JS_OwnKeysAmong(JSContext* ctx, JSValueConst obj, const char* const* keys, int nkeys)
{
    JSObject* p;
    JSShape* sh;
    JSShapeProperty* prs;
    int i, k;

    if (JS_VALUE_GET_TAG(obj) != JS_TAG_OBJECT)
        return 0;
    p = JS_VALUE_GET_OBJ(obj);
    if (p->class_id != JS_CLASS_OBJECT || p->is_exotic)
        return 0;
    sh = p->shape;
    prs = get_shape_prop(sh);
    for (i = 0; i < sh->prop_count; i++, prs++) {
        const JSString* s;
        const uint8_t* sd;
        uint32_t slen;
        if (prs->atom == JS_ATOM_NULL || !(prs->flags & JS_PROP_ENUMERABLE))
            continue;
        if (__JS_AtomIsTaggedInt(prs->atom))
            return 0;
        s = ctx->rt->atom_array[prs->atom];
        if (s->atom_type != JS_ATOM_TYPE_STRING)
            continue;
        if (s->is_wide_char)
            return 0;
        sd = js_str_data8(s);
        slen = s->len;
        for (k = 0; k < nkeys; k++) {
            const char* kk = keys[k];
            uint32_t m = 0;
            while (m < slen && (uint8_t)kk[m] == sd[m] && sd[m] != '\0')
                m++;
            if (m == slen && kk[m] == '\0')
                break;
        }
        if (k == nkeys)
            return 0;
    }
    return 1;
}

int JS_GetOwnPropertyNames(JSContext* ctx, JSPropertyEnum** ptab,
    uint32_t* plen, JSValueConst obj, int flags)
{
    if (JS_VALUE_GET_TAG(obj) != JS_TAG_OBJECT) {
        JS_ThrowTypeErrorNotAnObject(ctx);
        return -1;
    }
    return JS_GetOwnPropertyNamesInternal(ctx, ptab, plen,
        JS_VALUE_GET_OBJ(obj), flags);
}

int JS_GetOwnPropertyInternal(JSContext* ctx, JSPropertyDescriptor* desc,
    JSObject* p, JSAtom prop)
{
    JSShapeProperty* prs;
    JSProperty* pr;

retry:
    prs = find_own_property(&pr, p, prop);
    if (prs) {
        if (desc) {
            desc->flags = prs->flags & JS_PROP_C_W_E;
            desc->getter = JS_UNDEFINED;
            desc->setter = JS_UNDEFINED;
            desc->value = JS_UNDEFINED;
            if (unlikely(prs->flags & JS_PROP_TMASK)) {
                if ((prs->flags & JS_PROP_TMASK) == JS_PROP_GETSET) {
                    desc->flags |= JS_PROP_GETSET;
                    if (pr->u.getset.getter)
                        desc->getter = JS_DupValue(ctx, JS_MKPTR(JS_TAG_OBJECT, pr->u.getset.getter));
                    if (pr->u.getset.setter)
                        desc->setter = JS_DupValue(ctx, JS_MKPTR(JS_TAG_OBJECT, pr->u.getset.setter));
                } else if ((prs->flags & JS_PROP_TMASK) == JS_PROP_VARREF) {
                    JSValue val = *pr->u.var_ref->pvalue;
                    if (unlikely(JS_IsUninitialized(val))) {
                        JS_ThrowReferenceErrorUninitialized(ctx, prs->atom);
                        return -1;
                    }
                    desc->value = JS_DupValue(ctx, val);
                } else if ((prs->flags & JS_PROP_TMASK) == JS_PROP_AUTOINIT) {
                    if (JS_AutoInitProperty(ctx, p, prop, pr, prs))
                        return -1;
                    goto retry;
                }
            } else {
                desc->value = JS_DupValue(ctx, pr->u.value);
            }
        } else {
            if (unlikely((prs->flags & JS_PROP_TMASK) == JS_PROP_VARREF)) {
                if (unlikely(JS_IsUninitialized(*pr->u.var_ref->pvalue))) {
                    JS_ThrowReferenceErrorUninitialized(ctx, prs->atom);
                    return -1;
                }
            } else if ((prs->flags & JS_PROP_TMASK) == JS_PROP_AUTOINIT) {
            }
        }
        return TRUE;
    }
    if (p->is_exotic) {
        if (p->fast_array) {
            if (__JS_AtomIsTaggedInt(prop)) {
                uint32_t idx;
                idx = __JS_AtomToUInt32(prop);
                if (idx < p->u.array.count) {
                    if (desc) {
                        desc->flags = p->ta_immutable ? JS_PROP_ENUMERABLE : JS_PROP_WRITABLE | JS_PROP_ENUMERABLE | JS_PROP_CONFIGURABLE;
                        desc->getter = JS_UNDEFINED;
                        desc->setter = JS_UNDEFINED;
                        desc->value = JS_GetPropertyUint32(ctx, JS_MKPTR(JS_TAG_OBJECT, p), idx);
                    }
                    return TRUE;
                }
                if (p->class_id >= JS_CLASS_UINT8C_ARRAY && p->class_id <= JS_CLASS_FLOAT64_ARRAY) {
                    if (unlikely(p->u.typed_array->buffer->u.array_buffer->lock_write)) {
                        JS_ThrowTypeErrorLockedArrayBuffer(ctx);
                        return -1;
                    }
                }
            }
        } else {
            const JSClassExoticMethods* em = ctx->rt->class_array[p->class_id].exotic;
            if (em && em->get_own_property) {
                return em->get_own_property(ctx, desc,
                    JS_MKPTR(JS_TAG_OBJECT, p), prop);
            }
        }
    }
    return FALSE;
}

int JS_GetOwnProperty(JSContext* ctx, JSPropertyDescriptor* desc,
    JSValueConst obj, JSAtom prop)
{
    if (JS_VALUE_GET_TAG(obj) != JS_TAG_OBJECT) {
        JS_ThrowTypeErrorNotAnObject(ctx);
        return -1;
    }
    return JS_GetOwnPropertyInternal(ctx, desc, JS_VALUE_GET_OBJ(obj), prop);
}

int JS_IsExtensible(JSContext* ctx, JSValueConst obj)
{
    JSObject* p;

    if (unlikely(JS_VALUE_GET_TAG(obj) != JS_TAG_OBJECT))
        return FALSE;
    p = JS_VALUE_GET_OBJ(obj);
    if (unlikely(p->is_exotic)) {
        const JSClassExoticMethods* em = ctx->rt->class_array[p->class_id].exotic;
        if (em && em->is_extensible) {
            return em->is_extensible(ctx, obj);
        }
    }
    return p->extensible;
}

int JS_PreventExtensions(JSContext* ctx, JSValueConst obj)
{
    JSObject* p;

    if (unlikely(JS_VALUE_GET_TAG(obj) != JS_TAG_OBJECT))
        return FALSE;
    p = JS_VALUE_GET_OBJ(obj);
    if (unlikely(p->is_exotic)) {
        if (p->class_id >= JS_CLASS_UINT8C_ARRAY && p->class_id <= JS_CLASS_FLOAT64_ARRAY) {
            JSTypedArray* ta;
            JSArrayBuffer* abuf;
            ta = p->u.typed_array;
            abuf = ta->buffer->u.array_buffer;
            if (ta->track_rab || (array_buffer_is_resizable(abuf) && !abuf->shared))
                return FALSE;
        } else {
            const JSClassExoticMethods* em = ctx->rt->class_array[p->class_id].exotic;
            if (em && em->prevent_extensions) {
                return em->prevent_extensions(ctx, obj);
            }
        }
    }
    p->extensible = FALSE;
    return TRUE;
}

int JS_HasProperty(JSContext* ctx, JSValueConst obj, JSAtom prop)
{
    JSObject* p;
    int ret;
    JSValue obj1;
    uint32_t proto_depth = 0;

    if (unlikely(JS_VALUE_GET_TAG(obj) != JS_TAG_OBJECT))
        return FALSE;
    p = JS_VALUE_GET_OBJ(obj);
    for (;;) {
        if (unlikely(proto_depth++ >= JS_PROTO_WALK_LIMIT)) {
            JS_ThrowRangeError(ctx, "prototype chain too long");
            return -1;
        }
        if (p->is_exotic) {
            const JSClassExoticMethods* em = ctx->rt->class_array[p->class_id].exotic;
            if (em && em->has_property) {
                obj1 = JS_DupValue(ctx, JS_MKPTR(JS_TAG_OBJECT, p));
                ret = em->has_property(ctx, obj1, prop);
                JS_FreeValue(ctx, obj1);
                return ret;
            }
        }
        JS_DupValue(ctx, JS_MKPTR(JS_TAG_OBJECT, p));
        ret = JS_GetOwnPropertyInternal(ctx, NULL, p, prop);
        JS_FreeValue(ctx, JS_MKPTR(JS_TAG_OBJECT, p));
        if (ret != 0)
            return ret;
        if (p->class_id >= JS_CLASS_UINT8C_ARRAY && p->class_id <= JS_CLASS_FLOAT64_ARRAY) {
            ret = JS_AtomIsNumericIndex(ctx, prop);
            if (ret != 0) {
                if (ret < 0)
                    return -1;
                return FALSE;
            }
        }
        p = p->shape->proto;
        if (!p)
            break;
    }
    return FALSE;
}

static JSAtom js_symbol_to_atom(JSContext* ctx, JSValue val)
{
    JSAtomStruct* p = JS_VALUE_GET_PTR(val);
    return js_get_atom_index(ctx->rt, p);
}

static force_inline JSValue js_index_key(JSValue prop)
{
    if (JS_TAG_IS_FLOAT64(JS_VALUE_GET_TAG(prop))) {
        double d = JS_VALUE_GET_FLOAT64(prop);
        if (d >= 0 && d <= INT32_MAX && (double)(int32_t)d == d)
            return JS_MKVAL(JS_TAG_INT, (int32_t)d);
    }
    return prop;
}

JSAtom JS_ValueToAtom(JSContext* ctx, JSValueConst val)
{
    JSAtom atom;
    uint32_t tag;
    val = js_index_key(val);
    tag = JS_VALUE_GET_TAG(val);
    if (tag == JS_TAG_INT && (uint32_t)JS_VALUE_GET_INT(val) <= JS_ATOM_MAX_INT) {
        atom = __JS_AtomFromUInt32(JS_VALUE_GET_INT(val));
    } else if (tag == JS_TAG_SYMBOL) {
        JSAtomStruct* p = JS_VALUE_GET_PTR(val);
        atom = JS_DupAtom(ctx, js_get_atom_index(ctx->rt, p));
    } else {
        JSValue str;
        str = JS_ToPropertyKey(ctx, val);
        if (JS_IsException(str))
            return JS_ATOM_NULL;
        if (JS_VALUE_GET_TAG(str) == JS_TAG_SYMBOL) {
            atom = js_symbol_to_atom(ctx, str);
        } else {
            atom = JS_NewAtomStr(ctx, JS_VALUE_GET_STRING(str));
        }
    }
    return atom;
}

static inline uint32_t js_rope_flatten_hits(uint32_t len)
{
    uint32_t t = len >> 8;
    return t < 32 ? 32 : t > 65535 ? 65535 : t;
}

static force_inline int js_string_index_get(JSContext* ctx, JSValueConst obj, JSValueConst prop, JSValue* pval)
{
    uint32_t idx;
    int c;

    if (JS_VALUE_GET_TAG(prop) != JS_TAG_INT)
        return 0;
    idx = (uint32_t)JS_VALUE_GET_INT(prop);
    if (JS_VALUE_GET_TAG(obj) == JS_TAG_STRING) {
        JSString* p = JS_VALUE_GET_STRING(obj);
        if (idx >= p->len)
            return 0;
        c = string_get(p, idx);
    } else if (JS_VALUE_GET_TAG(obj) == JS_TAG_STRING_ROPE) {
        JSStringRope* r = JS_VALUE_GET_STRING_ROPE(obj);
        if (idx >= r->len)
            return 0;
        if (JS_VALUE_GET_TAG(r->left) == JS_TAG_STRING && JS_VALUE_GET_TAG(r->right) == JS_TAG_STRING && JS_VALUE_GET_STRING(r->right)->len == 0) {
            c = string_get(JS_VALUE_GET_STRING(r->left), idx);
        } else if (unlikely(++r->hits >= js_rope_flatten_hits(r->len))) {
            JSValue f = js_linearize_string_rope(ctx, JS_DupValue(ctx, obj));
            if (JS_IsException(f))
                return -1;
            c = string_get(JS_VALUE_GET_STRING(f), idx);
            JS_FreeValue(ctx, f);
        } else {
            c = string_rope_get(obj, idx);
        }
    } else {
        return 0;
    }
    *pval = js_new_string_char(ctx, (uint16_t)c);
    return JS_IsException(*pval) ? -1 : 1;
}

static inline int js_string_char_code_fast(JSValueConst this_val, JSValueConst arg, JSValue* pval)
{
    const JSString* p;
    uint32_t idx;

    if (JS_VALUE_GET_TAG(arg) != JS_TAG_INT)
        return 0;
    if (JS_VALUE_GET_TAG(this_val) == JS_TAG_STRING) {
        p = JS_VALUE_GET_STRING(this_val);
    } else if (JS_VALUE_GET_TAG(this_val) == JS_TAG_STRING_ROPE) {
        const JSStringRope* r = JS_VALUE_GET_STRING_ROPE(this_val);
        if (JS_VALUE_GET_TAG(r->left) != JS_TAG_STRING || JS_VALUE_GET_TAG(r->right) != JS_TAG_STRING || JS_VALUE_GET_STRING(r->right)->len != 0)
            return 0;
        p = JS_VALUE_GET_STRING(r->left);
    } else {
        return 0;
    }
    idx = (uint32_t)JS_VALUE_GET_INT(arg);
    *pval = idx < p->len ? JS_NewInt32(NULL, string_get(p, idx)) : JS_NAN;
    return 1;
}

JSValue JS_GetPropertyValue(JSContext* ctx, JSValueConst this_obj,
    JSValue prop)
{
    JSAtom atom;
    JSValue ret;

    prop = js_index_key(prop);
    if (likely(JS_VALUE_GET_TAG(this_obj) == JS_TAG_OBJECT && JS_VALUE_GET_TAG(prop) == JS_TAG_INT)) {
        JSObject* p;
        uint32_t idx;
        p = JS_VALUE_GET_OBJ(this_obj);
        idx = JS_VALUE_GET_INT(prop);
        switch (p->class_id) {
        case JS_CLASS_ARRAY:
        case JS_CLASS_ARGUMENTS:
            if (unlikely(idx >= p->u.array.count))
                goto int_slow_path;
            return JS_DupValue(ctx, p->u.array.u.values[idx]);
        case JS_CLASS_MAPPED_ARGUMENTS:
            if (unlikely(idx >= p->u.array.count))
                goto slow_path;
            return JS_DupValue(ctx, *p->u.array.u.var_refs[idx]->pvalue);
        case JS_CLASS_INT8_ARRAY:
            if (unlikely(idx >= p->u.array.count))
                goto slow_path;
            return JS_NewInt32(ctx, p->u.array.u.int8_ptr[idx]);
        case JS_CLASS_UINT8C_ARRAY:
        case JS_CLASS_UINT8_ARRAY:
            if (unlikely(idx >= p->u.array.count))
                goto slow_path;
            return JS_NewInt32(ctx, p->u.array.u.uint8_ptr[idx]);
        case JS_CLASS_INT16_ARRAY:
            if (unlikely(idx >= p->u.array.count))
                goto slow_path;
            return JS_NewInt32(ctx, p->u.array.u.int16_ptr[idx]);
        case JS_CLASS_UINT16_ARRAY:
            if (unlikely(idx >= p->u.array.count))
                goto slow_path;
            return JS_NewInt32(ctx, p->u.array.u.uint16_ptr[idx]);
        case JS_CLASS_INT32_ARRAY:
            if (unlikely(idx >= p->u.array.count))
                goto slow_path;
            return JS_NewInt32(ctx, p->u.array.u.int32_ptr[idx]);
        case JS_CLASS_UINT32_ARRAY:
            if (unlikely(idx >= p->u.array.count))
                goto slow_path;
            return JS_NewUint32(ctx, p->u.array.u.uint32_ptr[idx]);
        case JS_CLASS_BIG_INT64_ARRAY:
            if (unlikely(idx >= p->u.array.count))
                goto slow_path;
            return JS_NewBigInt64(ctx, p->u.array.u.int64_ptr[idx]);
        case JS_CLASS_BIG_UINT64_ARRAY:
            if (unlikely(idx >= p->u.array.count))
                goto slow_path;
            return JS_NewBigUint64(ctx, p->u.array.u.uint64_ptr[idx]);
        case JS_CLASS_FLOAT16_ARRAY:
            if (unlikely(idx >= p->u.array.count))
                goto slow_path;
            return __JS_NewFloat64(ctx, fromfp16(p->u.array.u.fp16_ptr[idx]));
        case JS_CLASS_FLOAT32_ARRAY:
            if (unlikely(idx >= p->u.array.count))
                goto slow_path;
            return __JS_NewFloat64(ctx, (double)p->u.array.u.float_ptr[idx]);
        case JS_CLASS_FLOAT64_ARRAY:
            if (unlikely(idx >= p->u.array.count))
                goto slow_path;
            return __JS_NewFloat64(ctx, p->u.array.u.double_ptr[idx]);
        default:
        int_slow_path:
            if (idx <= JS_ATOM_MAX_INT)
                return JS_GetPropertyInternal(ctx, this_obj, __JS_AtomFromUInt32(idx), this_obj, FALSE);
            goto slow_path;
        }
    } else if (js_string_index_get(ctx, this_obj, prop, &ret)) {
        return ret;
    } else {
    slow_path:
        if (JS_IsNull(this_obj) || JS_IsUndefined(this_obj)) {
            JS_FreeValue(ctx, prop);
            return JS_ThrowTypeError(ctx, "cannot read property of %s", JS_IsNull(this_obj) ? "null" : "undefined");
        }
        atom = JS_ValueToAtom(ctx, prop);
        JS_FreeValue(ctx, prop);
        if (unlikely(atom == JS_ATOM_NULL))
            return JS_EXCEPTION;
        ret = JS_GetProperty(ctx, this_obj, atom);
        JS_FreeAtom(ctx, atom);
        return ret;
    }
}

JSValue JS_GetPropertyUint32(JSContext* ctx, JSValueConst this_obj,
    uint32_t idx)
{
    return JS_GetPropertyValue(ctx, this_obj, JS_NewUint32(ctx, idx));
}

int JS_TryGetPropertyInt64(JSContext* ctx, JSValueConst obj, int64_t idx, JSValue* pval)
{
    JSValue val = JS_UNDEFINED;
    JSAtom prop;
    int present;

    if (likely(JS_VALUE_GET_TAG(obj) == JS_TAG_OBJECT)) {
        JSObject* p = JS_VALUE_GET_OBJ(obj);
        if (likely(p->class_id == JS_CLASS_ARRAY && (uint64_t)idx < p->u.array.count)) {
            *pval = JS_DupValue(ctx, p->u.array.u.values[idx]);
            return TRUE;
        }
    }

    if (likely((uint64_t)idx <= JS_ATOM_MAX_INT)) {
        present = JS_HasProperty(ctx, obj, __JS_AtomFromUInt32(idx));
        if (present > 0) {
            val = JS_GetPropertyValue(ctx, obj, JS_NewInt32(ctx, idx));
            if (unlikely(JS_IsException(val)))
                present = -1;
        }
    } else {
        prop = JS_NewAtomInt64(ctx, idx);
        present = -1;
        if (likely(prop != JS_ATOM_NULL)) {
            present = JS_HasProperty(ctx, obj, prop);
            if (present > 0) {
                val = JS_GetProperty(ctx, obj, prop);
                if (unlikely(JS_IsException(val)))
                    present = -1;
            }
            JS_FreeAtom(ctx, prop);
        }
    }
    *pval = val;
    return present;
}

JSValue JS_GetPropertyInt64(JSContext* ctx, JSValueConst obj, int64_t idx)
{
    JSAtom prop;
    JSValue val;

    if ((uint64_t)idx <= INT32_MAX) {
        return JS_GetPropertyValue(ctx, obj, JS_NewInt32(ctx, idx));
    }
    prop = JS_NewAtomInt64(ctx, idx);
    if (prop == JS_ATOM_NULL)
        return JS_EXCEPTION;

    val = JS_GetProperty(ctx, obj, prop);
    JS_FreeAtom(ctx, prop);
    return val;
}

JSValue JS_GetPropertyStr(JSContext* ctx, JSValueConst this_obj,
    const char* prop)
{
    JSAtom atom = js_str_atom_pin_lookup(ctx->rt, prop);
    JSValue ret;
    if (likely(atom != JS_ATOM_NULL)) {
        if (likely(JS_VALUE_GET_TAG(this_obj) == JS_TAG_OBJECT)) {
            JSObject* p = JS_VALUE_GET_OBJ(this_obj);
            if (likely(!p->is_exotic)) {
                JSProperty* pr;
                JSShapeProperty* prs = find_own_property(&pr, p, atom);
                if (prs) {
                    if (likely(!(prs->flags & JS_PROP_TMASK)))
                        return JS_DupValue(ctx, pr->u.value);
                } else {
                    JSObject* proto = p->shape->proto;
                    if (!proto)
                        return JS_UNDEFINED;
                    if (likely(!proto->is_exotic && proto->shape->proto == NULL)) {
                        prs = find_own_property(&pr, proto, atom);
                        if (likely(!prs))
                            return JS_UNDEFINED;
                        if (likely(!(prs->flags & JS_PROP_TMASK)))
                            return JS_DupValue(ctx, pr->u.value);
                    }
                }
            }
        }
        JS_DupAtomRT(ctx->rt, atom);
        ret = JS_GetProperty(ctx, this_obj, atom);
        JS_FreeAtom(ctx, atom);
        return ret;
    }
    atom = js_str_atom_get(ctx, prop, TRUE);
    if (atom == JS_ATOM_NULL)
        return JS_EXCEPTION;
    ret = JS_GetProperty(ctx, this_obj, atom);
    JS_FreeAtom(ctx, atom);
    return ret;
}

enum { JS_SHAPE_PROPS_PER_SHARER = 64 };

JSProperty* add_property(JSContext* ctx,
    JSObject* p, JSAtom prop, int prop_flags)
{
    JSShape *sh, *new_sh;

    if (unlikely(__JS_AtomIsTaggedInt(prop))) {
        if (unlikely(p->is_std_array_prototype)) {
            p->is_std_array_prototype = FALSE;
        } else if (unlikely(p->has_immutable_prototype)) {
            struct list_head* el;

            list_for_each(el, &ctx->rt->context_list)
            {
                JSContext* ctx1 = list_entry(el, JSContext, link);
                if (JS_IsObject(ctx1->class_proto[JS_CLASS_OBJECT]) && JS_VALUE_GET_OBJ(ctx1->class_proto[JS_CLASS_OBJECT]) == p) {
                    if (JS_IsObject(ctx1->class_proto[JS_CLASS_ARRAY])) {
                        JSObject* p1 = JS_VALUE_GET_OBJ(ctx1->class_proto[JS_CLASS_ARRAY]);
                        p1->is_std_array_prototype = FALSE;
                    }
                    break;
                }
            }
        }
    }
    sh = p->shape;
    if (sh->is_hashed) {
        new_sh = find_hashed_shape_prop(ctx->rt, sh, prop, prop_flags);
        if (new_sh) {
            if (new_sh->prop_size != sh->prop_size) {
                JSProperty* new_prop;
                new_prop = js_realloc(ctx, p->prop, sizeof(p->prop[0]) * new_sh->prop_size);
                if (!new_prop)
                    return NULL;
                p->prop = new_prop;
            }
            p->shape = js_dup_shape(new_sh);
            js_free_shape(ctx->rt, sh);
            return &p->prop[new_sh->prop_count - 1];
        } else if (js_rc(sh)->ref_count != 1) {
            new_sh = js_clone_shape(ctx, sh);
            if (!new_sh)
                return NULL;
            if (unlikely(js_rc(sh)->ref_count <= sh->prop_count / JS_SHAPE_PROPS_PER_SHARER))
                new_sh->hash = shape_hash(new_sh->hash, (uint32_t)new_sh->version | 1);
            new_sh->is_hashed = TRUE;
            js_shape_hash_link(ctx->rt, new_sh);
            js_free_shape(ctx->rt, p->shape);
            p->shape = new_sh;
        }
    }
    assert(js_rc(p->shape)->ref_count == 1);
    if (add_shape_property(ctx, &p->shape, p, prop, prop_flags))
        return NULL;
    return &p->prop[p->shape->prop_count - 1];
}

static no_inline __exception int convert_fast_array_to_array(JSContext* ctx,
    JSObject* p)
{
    JSProperty* pr;
    JSShape* sh;
    uint32_t i, len, new_count;

    if (js_shape_prepare_update(ctx, p, NULL))
        return -1;
    len = p->u.array.count;
    sh = p->shape;
    if ((uint64_t)sh->prop_count + len > UINT32_MAX) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    new_count = sh->prop_count + len;
    if (new_count > sh->prop_size) {
        if (resize_properties(ctx, &p->shape, p, new_count))
            return -1;
    }

    if (p->class_id == JS_CLASS_MAPPED_ARGUMENTS) {
        JSVarRef** tab = p->u.array.u.var_refs;
        for (i = 0; i < len; i++) {
            pr = add_property(ctx, p, __JS_AtomFromUInt32(i), JS_PROP_C_W_E | JS_PROP_VARREF);
            if (!pr)
                goto fail_convert;
            pr->u.var_ref = *tab++;
        }
    } else {
        JSValue* tab = p->u.array.u.values;
        for (i = 0; i < len; i++) {
            pr = add_property(ctx, p, __JS_AtomFromUInt32(i), JS_PROP_C_W_E);
            if (!pr)
                goto fail_convert;
            pr->u.value = *tab++;
        }
    }
    if (p->class_id == JS_CLASS_ARRAY)
        js_fast_array_unhead(p);
#ifdef CONFIG_OBJ_POOL
    js_array_pool_free(ctx->rt, p);
#else
    js_free(ctx, p->u.array.u.values);
#endif
    p->u.array.count = 0;
    p->u.array.u.values = NULL;
    p->u.array.u1.size = 0;
    p->fast_array = 0;
    p->is_std_array_prototype = FALSE;
    return 0;
fail_convert:
    {
        uint32_t k;
        for (k = 0; k < i; k++) {
            JSProperty* pq;
            if (find_own_property(&pq, p, __JS_AtomFromUInt32(k)))
                pq->u.value = JS_UNDEFINED;
            delete_property(ctx, p, __JS_AtomFromUInt32(k));
        }
    }
    JS_ThrowOutOfMemory(ctx);
    return -1;
}

static int remove_global_object_property(JSContext* ctx, JSObject* p,
    JSShapeProperty* prs, JSProperty* pr)
{
    JSVarRef* var_ref;
    JSObject* p1;
    JSProperty* pr1;

    var_ref = pr->u.var_ref;
    if (js_rc(var_ref)->ref_count == 1)
        return 0;
    p1 = JS_VALUE_GET_OBJ(p->u.global_object.uninitialized_vars);
    pr1 = add_property(ctx, p1, prs->atom, JS_PROP_C_W_E | JS_PROP_VARREF);
    if (!pr1)
        return -1;
    pr1->u.var_ref = var_ref;
    js_rc(var_ref)->ref_count++;
    JS_FreeValue(ctx, var_ref->value);
    var_ref->is_lexical = FALSE;
    var_ref->is_const = FALSE;
    var_ref->value = JS_UNINITIALIZED;
    return 0;
}

int delete_property(JSContext* ctx, JSObject* p, JSAtom atom)
{
    JSShape* sh;
    JSShapeProperty *pr, *lpr, *prop;
    JSProperty* pr1;
    uint32_t lpr_idx;
    intptr_t h, h1;

redo:
    sh = p->shape;
    h1 = prop_hash_bucket(atom, sh->prop_hash_mask);
    h = sh->hash_table[h1];
    prop = get_shape_prop(sh);
    lpr = NULL;
    lpr_idx = 0;
    while (h != 0) {
        pr = &prop[h - 1];
        if (likely(pr->atom == atom)) {
            if (!(pr->flags & JS_PROP_CONFIGURABLE))
                return FALSE;
            if (lpr)
                lpr_idx = lpr - get_shape_prop(sh);
            if (js_shape_prepare_update(ctx, p, &pr))
                return -1;
            sh = p->shape;
            if (lpr) {
                lpr = get_shape_prop(sh) + lpr_idx;
                lpr->hash_next = pr->hash_next;
            } else {
                sh->hash_table[h1] = pr->hash_next;
            }
            sh->deleted_prop_count++;
            pr1 = &p->prop[h - 1];
            if (unlikely(p->class_id == JS_CLASS_GLOBAL_OBJECT)) {
                if ((pr->flags & JS_PROP_TMASK) == JS_PROP_VARREF && remove_global_object_property(ctx, p, pr, pr1)) {
                    sh->deleted_prop_count--;
                    if (lpr)
                        lpr->hash_next = h;
                    else
                        sh->hash_table[h1] = h;
                    return -1;
                }
            }
            free_property(ctx->rt, pr1, pr->flags);
            JS_FreeAtom(ctx, pr->atom);
            pr->flags = 0;
            pr->atom = JS_ATOM_NULL;
            pr1->u.value = JS_UNDEFINED;

            if (sh->deleted_prop_count >= 8 && sh->deleted_prop_count >= ((unsigned)sh->prop_count / 2)) {
                if (compact_properties(ctx, p) < 0 && !js_exception_uncatchable(ctx))
                    JS_FreeValue(ctx, JS_GetException(ctx));
            }
            return TRUE;
        }
        lpr = pr;
        h = pr->hash_next;
    }

    if (p->is_exotic) {
        if (p->fast_array) {
            uint32_t idx;
            if (JS_AtomIsArrayIndex(ctx, &idx, atom) && idx < p->u.array.count) {
                if (p->class_id == JS_CLASS_ARRAY || p->class_id == JS_CLASS_ARGUMENTS || p->class_id == JS_CLASS_MAPPED_ARGUMENTS) {
                    if (idx == p->u.array.count - 1) {
                        if (p->class_id == JS_CLASS_MAPPED_ARGUMENTS) {
                            free_var_ref(ctx->rt, p->u.array.u.var_refs[idx]);
                        } else {
                            JS_FreeValue(ctx, p->u.array.u.values[idx]);
                        }
                        p->u.array.count = idx;
                        return TRUE;
                    }
                    if (convert_fast_array_to_array(ctx, p))
                        return -1;
                    goto redo;
                } else {
                    return FALSE;
                }
            }
        } else {
            const JSClassExoticMethods* em = ctx->rt->class_array[p->class_id].exotic;
            if (em && em->delete_property) {
                return em->delete_property(ctx, JS_MKPTR(JS_TAG_OBJECT, p), atom);
            }
        }
    }
    return TRUE;
}

static int call_setter(JSContext* ctx, JSObject* setter,
    JSValueConst this_obj, JSValue val, int flags)
{
    JSValue ret, func;
    if (likely(setter)) {
        func = JS_MKPTR(JS_TAG_OBJECT, setter);
        func = JS_DupValue(ctx, func);
        ret = JS_CallFree(ctx, func, this_obj, 1, (JSValueConst*)&val);
        JS_FreeValue(ctx, val);
        if (JS_IsException(ret))
            return -1;
        JS_FreeValue(ctx, ret);
        return TRUE;
    } else {
        JS_FreeValue(ctx, val);
        if ((flags & JS_PROP_THROW) || ((flags & JS_PROP_THROW_STRICT) && is_strict_mode(ctx))) {
            JS_ThrowTypeError(ctx, "no setter for property");
            return -1;
        }
        return FALSE;
    }
}

static int set_array_length(JSContext* ctx, JSObject* p, JSValue val,
    int flags)
{
    uint32_t len, idx, cur_len;
    int i, ret;

    ret = JS_ToArrayLengthFree(ctx, &len, val, FALSE);
    if (ret)
        return -1;
    if (unlikely(!(get_shape_prop(p->shape)[0].flags & JS_PROP_WRITABLE)))
        return JS_ThrowTypeErrorReadOnly(ctx, flags, JS_ATOM_length);

    if (likely(p->fast_array)) {
        uint32_t old_len = p->u.array.count;
        if (len < old_len) {
            for (i = len; i < old_len; i++) {
                JS_FreeValue(ctx, p->u.array.u.values[i]);
            }
            p->u.array.count = len;
        }
        p->prop[0].u.value = JS_NewUint32(ctx, len);
    } else {
        JS_ToUint32(ctx, &cur_len, p->prop[0].u.value);
        if (len < cur_len) {
            uint32_t d;
            JSShape* sh;
            JSShapeProperty* pr;

            d = cur_len - len;
            sh = p->shape;
            if (d <= sh->prop_count) {
                JSAtom atom;

                while (cur_len > len) {
                    atom = JS_NewAtomUInt32(ctx, cur_len - 1);
                    if (unlikely(atom == JS_ATOM_NULL)) {
                        set_value(ctx, &p->prop[0].u.value, JS_NewUint32(ctx, cur_len));
                        return -1;
                    }
                    ret = delete_property(ctx, p, atom);
                    JS_FreeAtom(ctx, atom);
                    if (unlikely(!ret)) {
                        break;
                    }
                    cur_len--;
                }
            } else {
                cur_len = len;
                for (i = 0, pr = get_shape_prop(sh); i < sh->prop_count;
                    i++, pr++) {
                    if (pr->atom != JS_ATOM_NULL && JS_AtomIsArrayIndex(ctx, &idx, pr->atom)) {
                        if (idx >= cur_len && !(pr->flags & JS_PROP_CONFIGURABLE)) {
                            cur_len = idx + 1;
                        }
                    }
                }

                {
                    JSAtom* dead = NULL;
                    uint32_t ndead = 0, j;
                    for (i = 0, pr = get_shape_prop(sh); i < sh->prop_count;
                        i++, pr++) {
                        if (pr->atom != JS_ATOM_NULL && JS_AtomIsArrayIndex(ctx, &idx, pr->atom)) {
                            if (idx >= cur_len) {
                                if (!dead) {
                                    dead = js_malloc(ctx, sizeof(dead[0]) * sh->prop_count);
                                    if (!dead) {
                                        JS_ThrowOutOfMemory(ctx);
                                        return -1;
                                    }
                                }
                                dead[ndead++] = JS_DupAtom(ctx, pr->atom);
                            }
                        }
                    }
                    for (j = 0; j < ndead; j++) {
                        delete_property(ctx, p, dead[j]);
                        JS_FreeAtom(ctx, dead[j]);
                    }
                    js_free(ctx, dead);
                }
            }
        } else {
            cur_len = len;
        }
        set_value(ctx, &p->prop[0].u.value, JS_NewUint32(ctx, cur_len));
        if (unlikely(cur_len > len)) {
            return JS_ThrowTypeErrorOrFalse(ctx, flags, "not configurable");
        }
    }
    return TRUE;
}

int expand_fast_array(JSContext* ctx, JSObject* p, uint32_t new_len)
{
    uint32_t new_size;
    size_t slack;
    JSValue* new_array_prop;
    if (unlikely(new_len > (uint32_t)INT32_MAX)) {
        JS_ThrowRangeError(ctx, "invalid array length");
        return -1;
    }
    if (new_len <= p->u.array.u1.size)
        return 0;
    if (p->u.array.head) {
        JSValue* base = js_fast_array_base(p);
        memmove(base, p->u.array.u.values, sizeof(JSValue) * p->u.array.count);
        js_fast_array_unhead(p);
        if (new_len <= p->u.array.u1.size)
            return 0;
    }
    new_size = max_uint32(new_len, p->u.array.u1.size + p->u.array.u1.size / 2);
    if (unlikely(new_size == 0)) {
        return 0;
    }
#ifdef CONFIG_OBJ_POOL
    if (p->u.array.u.values == NULL) {
        uint32_t pooled_size;
        JSValue* pooled = js_array_pool_alloc(ctx->rt, new_size, &pooled_size);
        if (pooled) {
            p->u.array.u.values = pooled;
            p->u.array.u1.size = pooled_size;
            return 0;
        }
    }
#endif
    new_array_prop = js_realloc2(ctx, p->u.array.u.values, sizeof(JSValue) * new_size, &slack);
    if (!new_array_prop)
        return -1;
    new_size += slack / sizeof(*new_array_prop);
    p->u.array.u.values = new_array_prop;
    p->u.array.u1.size = new_size;
    return 0;
}

int js_fast_array_grow_front(JSContext* ctx, JSObject* p, uint32_t need)
{
    uint32_t count = p->u.array.count;
    uint32_t back = p->u.array.u1.size - count;
    uint64_t gap = (uint64_t)need + ((uint64_t)count + need) / 2;
    uint64_t total = gap + count + (back < 4 ? 4 : back);
    JSValue* nb;
    if (total > INT32_MAX) {
        JS_ThrowRangeError(ctx, "invalid array length");
        return -1;
    }
    nb = js_malloc(ctx, (size_t)total * sizeof(JSValue));
    if (!nb)
        return -1;
    if (count)
        memcpy(nb + gap, p->u.array.u.values, sizeof(JSValue) * count);
    js_fast_array_unhead(p);
#ifdef CONFIG_OBJ_POOL
    js_array_pool_free(ctx->rt, p);
#else
    js_free(ctx, p->u.array.u.values);
#endif
    p->u.array.u.values = nb + gap;
    p->u.array.head = (uint32_t)gap;
    p->u.array.u1.size = (uint32_t)(total - gap);
    return 0;
}

JSValue js_allocate_fast_array(JSContext* ctx, int64_t len)
{
    JSValue arr;
    JSObject* p;
    int i;

    if (len < 0 || len > INT32_MAX)
        return JS_ThrowRangeError(ctx, "invalid array length");
    arr = JS_NewArray(ctx);
    if (JS_IsException(arr))
        return arr;
    if (len > 0) {
        p = JS_VALUE_GET_OBJ(arr);
        if (expand_fast_array(ctx, p, len) < 0) {
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
        for (i = 0; i < len; i++) {
            if (unlikely((i & (JS_FAST_ARRAY_FILL_POLL - 1)) == 0) && i != 0 && JS_CheckInterrupt(ctx)) {
                JS_FreeValue(ctx, arr);
                return JS_EXCEPTION;
            }
            p->u.array.u.values[i] = JS_UNDEFINED;
        }
        p->u.array.count = len;
        set_value(ctx, &p->prop[0].u.value, JS_NewInt32(ctx, len));
    }
    return arr;
}

JSValue JS_NewArrayFrom(JSContext* ctx, int count, const JSValue* values)
{
    JSValue arr;
    JSObject* p;
    int i;

    if (count < 0)
        return JS_ThrowRangeError(ctx, "invalid array length");
    arr = JS_NewArray(ctx);
    if (JS_IsException(arr) || count == 0) {
        if (JS_IsException(arr))
            for (i = 0; i < count; i++)
                JS_FreeValue(ctx, values[i]);
        return arr;
    }
    p = JS_VALUE_GET_OBJ(arr);
    if (expand_fast_array(ctx, p, count) < 0) {
        for (i = 0; i < count; i++)
            JS_FreeValue(ctx, values[i]);
        JS_FreeValue(ctx, arr);
        return JS_EXCEPTION;
    }
    memcpy(p->u.array.u.values, values, (size_t)count * sizeof(JSValue));
    p->u.array.count = count;
    set_value(ctx, &p->prop[0].u.value, JS_NewInt32(ctx, count));
    return arr;
}

JSValue js_create_array(JSContext* ctx, int len, JSValueConst* tab)
{
    JSValue obj;
    JSObject* p;
    int i;

    obj = JS_NewArray(ctx);
    if (JS_IsException(obj))
        return JS_EXCEPTION;
    if (len > 0) {
        p = JS_VALUE_GET_OBJ(obj);
        if (expand_fast_array(ctx, p, len) < 0) {
            JS_FreeValue(ctx, obj);
            return JS_EXCEPTION;
        }
        p->u.array.count = len;
        for (i = 0; i < len; i++)
            p->u.array.u.values[i] = JS_DupValue(ctx, tab[i]);
        set_value(ctx, &p->prop[0].u.value, JS_NewInt32(ctx, len));
    }
    return obj;
}

static JSValue js_create_array_free(JSContext* ctx, int len, JSValue* tab)
{
    JSValue obj;
    JSObject* p;
    int i;

    obj = JS_NewArray(ctx);
    if (JS_IsException(obj))
        goto fail;
    if (len > 0) {
        p = JS_VALUE_GET_OBJ(obj);
        if (expand_fast_array(ctx, p, len) < 0) {
            JS_FreeValue(ctx, obj);
        fail:
            for (i = 0; i < len; i++)
                JS_FreeValue(ctx, tab[i]);
            return JS_EXCEPTION;
        }
        p->u.array.count = len;
        for (i = 0; i < len; i++)
            p->u.array.u.values[i] = tab[i];
        set_value(ctx, &p->prop[0].u.value, JS_NewInt32(ctx, len));
    }
    return obj;
}

void js_free_desc(JSContext* ctx, JSPropertyDescriptor* desc)
{
    JS_FreeValue(ctx, desc->getter);
    JS_FreeValue(ctx, desc->setter);
    JS_FreeValue(ctx, desc->value);
}

static force_inline BOOL js_ta_length_fast(JSObject* p, JSValue* pval)
{
    JSObject* q = p->shape->proto;
    JSObject* g;
    JSProperty* pr;
    JSShapeProperty* prs;
    int depth;
    for (depth = 0; depth < 3; depth++) {
        if (!q || q->is_exotic)
            return FALSE;
        prs = find_own_property(&pr, q, JS_ATOM_length);
        if (prs) {
            if ((prs->flags & JS_PROP_TMASK) != JS_PROP_GETSET)
                return FALSE;
            g = pr->u.getset.getter;
            if (!g || g->class_id != JS_CLASS_C_FUNCTION || g->u.cfunc.c_function.getter != js_typed_array_get_length)
                return FALSE;
            *pval = JS_MKVAL(JS_TAG_INT, p->u.array.count);
            return TRUE;
        }
        q = q->shape->proto;
    }
    return FALSE;
}

static force_inline BOOL js_fast_array_get(JSContext* ctx, JSObject* p, uint32_t idx, JSValue* pv, BOOL fp16)
{
    switch (p->class_id) {
    case JS_CLASS_ARRAY:
    case JS_CLASS_ARGUMENTS:
        if (unlikely(idx >= p->u.array.count))
            return FALSE;
        *pv = JS_DupValue(ctx, p->u.array.u.values[idx]);
        return TRUE;
    case JS_CLASS_INT8_ARRAY:
        if (unlikely(idx >= p->u.array.count))
            return FALSE;
        *pv = JS_NewInt32(ctx, p->u.array.u.int8_ptr[idx]);
        return TRUE;
    case JS_CLASS_UINT8C_ARRAY:
    case JS_CLASS_UINT8_ARRAY:
        if (unlikely(idx >= p->u.array.count))
            return FALSE;
        *pv = JS_NewInt32(ctx, p->u.array.u.uint8_ptr[idx]);
        return TRUE;
    case JS_CLASS_INT16_ARRAY:
        if (unlikely(idx >= p->u.array.count))
            return FALSE;
        *pv = JS_NewInt32(ctx, p->u.array.u.int16_ptr[idx]);
        return TRUE;
    case JS_CLASS_UINT16_ARRAY:
        if (unlikely(idx >= p->u.array.count))
            return FALSE;
        *pv = JS_NewInt32(ctx, p->u.array.u.uint16_ptr[idx]);
        return TRUE;
    case JS_CLASS_INT32_ARRAY:
        if (unlikely(idx >= p->u.array.count))
            return FALSE;
        *pv = JS_NewInt32(ctx, p->u.array.u.int32_ptr[idx]);
        return TRUE;
    case JS_CLASS_UINT32_ARRAY:
        if (unlikely(idx >= p->u.array.count))
            return FALSE;
        *pv = JS_NewUint32(ctx, p->u.array.u.uint32_ptr[idx]);
        return TRUE;
    case JS_CLASS_FLOAT16_ARRAY:
        if (!fp16 || unlikely(idx >= p->u.array.count))
            return FALSE;
        *pv = __JS_NewFloat64(ctx, fromfp16(p->u.array.u.fp16_ptr[idx]));
        return TRUE;
    case JS_CLASS_FLOAT32_ARRAY:
        if (unlikely(idx >= p->u.array.count))
            return FALSE;
        *pv = __JS_NewFloat64(ctx, (double)p->u.array.u.float_ptr[idx]);
        return TRUE;
    case JS_CLASS_FLOAT64_ARRAY:
        if (unlikely(idx >= p->u.array.count))
            return FALSE;
        *pv = __JS_NewFloat64(ctx, p->u.array.u.double_ptr[idx]);
        return TRUE;
    default:
        return FALSE;
    }
}

static force_inline BOOL js_int_key_from_float(JSValue* pk)
{
    double d;
    int32_t i;
    if (!JS_TAG_IS_FLOAT64(JS_VALUE_GET_TAG(*pk)))
        return FALSE;
    d = JS_VALUE_GET_FLOAT64(*pk);
    if (!(d >= 0 && d <= INT32_MAX))
        return FALSE;
    i = (int32_t)d;
    if ((double)i != d)
        return FALSE;
    *pk = JS_MKVAL(JS_TAG_INT, i);
    return TRUE;
}
