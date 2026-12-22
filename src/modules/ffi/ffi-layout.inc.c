// StructLayout and UnionLayout: C ABI layouts computed from field specs.

static int ffi_ty_parse(JSContext* ctx, JSValueConst v, FTy* out, int allow_void, const char* what)
{
    FLayout* l;
    if (JS_IsString(v)) {
        size_t slen;
        const char* s = JS_ToCStringLen(ctx, &slen, v);
        int t, found = -1;
        if (!s)
            return -1;
        for (t = 0; t <= FT_CSTRING; t++) {
            if (strlen(ft_name[t]) == slen && memcmp(ft_name[t], s, slen) == 0) {
                found = t;
                break;
            }
        }
        JS_FreeCString(ctx, s);
        if (found < 0 || (found == FT_VOID && !allow_void)) {
            JS_ThrowTypeError(ctx, "dyna:ffi: %s is not a usable type", what);
            return -1;
        }
        out->t = (FType)found;
        out->lay = NULL;
        return 0;
    }
    l = JS_GetOpaque(v, ffi_struct_class);
    if (!l)
        l = JS_GetOpaque(v, ffi_union_class);
    if (!l) {
        JS_ThrowTypeError(ctx, "dyna:ffi: %s must be a type name or a layout", what);
        return -1;
    }
    out->t = FT_AGG;
    out->lay = l;
    return 0;
}

static void ffi_struct_fin(JSRuntime* rt, JSValue val)
{
    (void)rt;
    fl_unref(JS_GetOpaque(val, ffi_struct_class));
}

static void ffi_union_fin(JSRuntime* rt, JSValue val)
{
    (void)rt;
    fl_unref(JS_GetOpaque(val, ffi_union_class));
}

static const JSClassDef ffi_struct_def = { "StructLayout", .finalizer = ffi_struct_fin };
static const JSClassDef ffi_union_def = { "UnionLayout", .finalizer = ffi_union_fin };

static size_t ffi_align_up(size_t n, size_t a)
{
    return (n + a - 1) / a * a;
}

// Builds a layout from the field specs; the result has one reference, owned by the caller.
static FLayout* ffi_layout_build(JSContext* ctx, JSValueConst specs, int is_union, int packed)
{
    FLayout* l = NULL;
    JSValue lenv = JS_UNDEFINED;
    int32_t n = 0, i;
    size_t cur = 0, maxsz = 0;
    if (!JS_IsArray(ctx, specs)) {
        JS_ThrowTypeError(ctx, "dyna:ffi: fields must be an array");
        return NULL;
    }
    lenv = JS_GetPropertyStr(ctx, specs, "length");
    if (JS_IsException(lenv) || JS_ToInt32(ctx, &n, lenv)) {
        JS_FreeValue(ctx, lenv);
        return NULL;
    }
    JS_FreeValue(ctx, lenv);
    if (n < 1 || n > FFI_MAX_FIELDS) {
        JS_ThrowRangeError(ctx, "dyna:ffi: a layout needs 1..%d fields", FFI_MAX_FIELDS);
        return NULL;
    }
    l = calloc(1, sizeof *l);
    if (l)
        l->fields = calloc((size_t)n, sizeof *l->fields);
    if (!l || !l->fields) {
        free(l);
        JS_ThrowOutOfMemory(ctx);
        return NULL;
    }
    l->refs = 1;
    l->is_union = is_union;
    l->align = 1;
    for (i = 0; i < n; i++) {
        JSValue f = JS_GetPropertyUint32(ctx, specs, (uint32_t)i), nm, ty, ln;
        FField* fd = &l->fields[i];
        const char* name = NULL;
        size_t nl = 0, k;
        int64_t len = 1;
        int bad = JS_IsException(f);
        nm = ty = ln = JS_UNDEFINED;
        if (!bad && !JS_IsObject(f)) {
            JS_ThrowTypeError(ctx, "dyna:ffi: every field must be an object");
            bad = 1;
        }
        if (!bad) {
            nm = JS_GetPropertyStr(ctx, f, "name");
            ty = ffi_get_next(ctx, f, "type");
            ln = ffi_get_next(ctx, f, "length");
            bad = JS_IsException(nm) || JS_IsException(ty) || JS_IsException(ln);
        }
        if (!bad && (dyn_arg_str(ctx, nm, "dyna:ffi", "field name", &name, &nl) || ffi_ty_parse(ctx, ty, &fd->ty, 0, "field type")))
            bad = 1;
        if (!bad && (nl == 0 || nl > 256 || strlen(name) != nl)) {
            JS_ThrowRangeError(ctx, "dyna:ffi: a field name must be 1..256 bytes without NUL");
            bad = 1;
        }
        for (k = 0; !bad && k < (size_t)i; k++) {
            if (strcmp(l->fields[k].name, name) == 0) {
                JS_ThrowTypeError(ctx, "dyna:ffi: duplicate field name");
                bad = 1;
            }
        }
        if (!bad && !JS_IsUndefined(ln))
            bad = ffi_int(ctx, ln, 1, 65536, &len, "field length") != 0;
        if (!bad && !(fd->name = strdup(name))) {
            JS_ThrowOutOfMemory(ctx);
            bad = 1;
        }
        if (!bad && fd->ty.t == FT_AGG)
            fl_ref(fd->ty.lay);
        if (bad) {
            if (!fd->name)
                fd->ty.t = FT_VOID;
            if (name)
                JS_FreeCString(ctx, name);
            JS_FreeValue(ctx, f);
            JS_FreeValue(ctx, nm);
            JS_FreeValue(ctx, ty);
            JS_FreeValue(ctx, ln);
            l->nfields = (size_t)i;
            fl_unref(l);
            return NULL;
        }
        l->nfields = (size_t)i + 1;
        fd->length = (size_t)len;
        fd->align = packed ? 1 : ty_align(fd->ty);
        if (fd->align == 0)
            fd->align = 1;
        fd->size = ty_size(fd->ty) * fd->length;
        JS_FreeCString(ctx, name);
        JS_FreeValue(ctx, f);
        JS_FreeValue(ctx, nm);
        JS_FreeValue(ctx, ty);
        JS_FreeValue(ctx, ln);
        if (fd->align > l->align)
            l->align = fd->align;
        if (is_union) {
            fd->offset = 0;
            if (fd->size > maxsz)
                maxsz = fd->size;
        } else {
            cur = ffi_align_up(cur, fd->align);
            fd->offset = cur;
            cur += fd->size;
        }
        if (cur > FFI_MAX_BYTES || maxsz > FFI_MAX_BYTES) {
            JS_ThrowRangeError(ctx, "dyna:ffi: the layout is larger than 1 GiB");
            fl_unref(l);
            return NULL;
        }
    }
    l->size = ffi_align_up(is_union ? maxsz : cur, l->align);
    return l;
}

static JSValue ffi_layout_ctor_impl(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv, int is_union)
{
    FLayout* l;
    int packed = 0;
    JSValue obj;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "dyna:ffi: fields are required");
    if (argc > 1 && !JS_IsUndefined(argv[1])) {
        static const char* const keys[] = { "packed" };
        JSValue p;
        if (is_union || !JS_IsObject(argv[1]) || dyn_opts_strict(ctx, argv[1], keys, 1))
            return JS_HasException(ctx) ? JS_EXCEPTION : JS_ThrowTypeError(ctx, "dyna:ffi: options must be an object with packed");
        p = JS_GetPropertyStr(ctx, argv[1], "packed");
        if (JS_IsException(p))
            return p;
        if (!JS_IsUndefined(p) && !JS_IsBool(p)) {
            JS_FreeValue(ctx, p);
            return JS_ThrowTypeError(ctx, "dyna:ffi: packed must be a boolean");
        }
        packed = JS_IsBool(p) && JS_ToBool(ctx, p);
        JS_FreeValue(ctx, p);
    }
    l = ffi_layout_build(ctx, argv[0], is_union, packed);
    if (!l)
        return JS_EXCEPTION;
    obj = dyn_plain_wrap(ctx, new_target, is_union ? ffi_union_class : ffi_struct_class, l, fl_dispose);
    return obj;
}

static JSValue ffi_struct_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    return ffi_layout_ctor_impl(ctx, new_target, argc, argv, 0);
}

static JSValue ffi_union_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    return ffi_layout_ctor_impl(ctx, new_target, argc, argv, 1);
}

static FLayout* ffi_layout_of(JSContext* ctx, JSValueConst v)
{
    FLayout* l = JS_GetOpaque(v, ffi_struct_class);
    if (!l)
        l = JS_GetOpaque(v, ffi_union_class);
    if (!l)
        JS_ThrowTypeError(ctx, "dyna:ffi: not a layout");
    return l;
}

static JSValue ffi_layout_size(JSContext* ctx, JSValueConst this_val)
{
    FLayout* l = ffi_layout_of(ctx, this_val);
    return l ? JS_NewFloat64(ctx, (double)l->size) : JS_EXCEPTION;
}

static JSValue ffi_layout_align(JSContext* ctx, JSValueConst this_val)
{
    FLayout* l = ffi_layout_of(ctx, this_val);
    return l ? JS_NewFloat64(ctx, (double)l->align) : JS_EXCEPTION;
}

static JSValue ffi_layout_fields(JSContext* ctx, JSValueConst this_val)
{
    FLayout* l = ffi_layout_of(ctx, this_val);
    JSValue arr;
    size_t i;
    if (!l)
        return JS_EXCEPTION;
    arr = JS_NewArray(ctx);
    for (i = 0; !JS_IsException(arr) && i < l->nfields; i++) {
        FField* f = &l->fields[i];
        JSValue o = JS_NewObject(ctx);
        if (JS_IsException(o)) {
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
        if (def_cstr(ctx, o, "name", f->name, JS_PROP_C_W_E) < 0
            || (!l->is_union && JS_DefinePropertyValueStr(ctx, o, "offset", JS_NewFloat64(ctx, (double)f->offset), JS_PROP_C_W_E) < 0)
            || JS_DefinePropertyValueStr(ctx, o, "size", JS_NewFloat64(ctx, (double)f->size), JS_PROP_C_W_E) < 0
            || JS_DefinePropertyValueStr(ctx, o, "align", JS_NewFloat64(ctx, (double)f->align), JS_PROP_C_W_E) < 0
            || JS_DefinePropertyValueStr(ctx, o, "length", JS_NewFloat64(ctx, (double)f->length), JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, o);
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
        if (JS_SetPropertyUint32(ctx, arr, (uint32_t)i, o) < 0) {
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
    }
    return arr;
}

static FField* ffi_field_find(JSContext* ctx, FLayout* l, JSValueConst name)
{
    const char* s;
    size_t n, i;
    if (dyn_arg_str(ctx, name, "dyna:ffi", "field", &s, &n))
        return NULL;
    for (i = 0; i < l->nfields; i++) {
        if (strlen(l->fields[i].name) == n && memcmp(l->fields[i].name, s, n) == 0) {
            JS_FreeCString(ctx, s);
            return &l->fields[i];
        }
    }
    JS_FreeCString(ctx, s);
    JS_ThrowTypeError(ctx, "dyna:ffi: no such field");
    return NULL;
}

static JSValue ffi_field_get(JSContext* ctx, const FField* f, const uint8_t* base)
{
    JSValue arr;
    size_t i, es = ty_size(f->ty);
    if (f->length == 1)
        return ffi_get(ctx, f->ty, base + f->offset);
    if (f->ty.t == FT_U8)
        return dyn_nat_u8_copy(ctx, base + f->offset, f->length);
    arr = JS_NewArray(ctx);
    for (i = 0; !JS_IsException(arr) && i < f->length; i++) {
        JSValue v = ffi_get(ctx, f->ty, base + f->offset + i * es);
        if (JS_IsException(v) || JS_SetPropertyUint32(ctx, arr, (uint32_t)i, v) < 0) {
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
    }
    return arr;
}

static int ffi_field_put(JSContext* ctx, const FField* f, JSValueConst v, uint8_t* base)
{
    size_t i, es = ty_size(f->ty);
    if (f->length == 1)
        return ffi_put(ctx, f->ty, v, base + f->offset, f->name);
    if (f->ty.t == FT_U8 && !JS_IsArray(ctx, v)) {
        size_t len;
        const uint8_t* raw = dyn_arg_raw(ctx, v, "dyna:ffi", f->name, &len);
        if (!raw || len != f->length) {
            if (!JS_HasException(ctx))
                JS_ThrowTypeError(ctx, "dyna:ffi: field %s needs exactly %zu bytes", f->name, f->length);
            return -1;
        }
        memcpy(base + f->offset, raw, len);
        return 0;
    }
    if (!JS_IsArray(ctx, v)) {
        JS_ThrowTypeError(ctx, "dyna:ffi: field %s must be an array of %zu values", f->name, f->length);
        return -1;
    }
    {
        JSValue lv = JS_GetPropertyStr(ctx, v, "length");
        int32_t n = 0;
        if (JS_IsException(lv) || JS_ToInt32(ctx, &n, lv)) {
            JS_FreeValue(ctx, lv);
            return -1;
        }
        JS_FreeValue(ctx, lv);
        if ((size_t)n != f->length) {
            JS_ThrowRangeError(ctx, "dyna:ffi: field %s needs exactly %zu values", f->name, f->length);
            return -1;
        }
    }
    for (i = 0; i < f->length; i++) {
        JSValue e = JS_GetPropertyUint32(ctx, v, (uint32_t)i);
        int rc;
        if (JS_IsException(e))
            return -1;
        rc = ffi_put(ctx, f->ty, e, base + f->offset + i * es, f->name);
        JS_FreeValue(ctx, e);
        if (rc)
            return -1;
    }
    return 0;
}

static JSValue ffi_layout_offset_of(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    FLayout* l = ffi_layout_of(ctx, this_val);
    FField* f;
    if (!l)
        return JS_EXCEPTION;
    if (argc < 1 || !(f = ffi_field_find(ctx, l, argv[0])))
        return argc < 1 ? JS_ThrowTypeError(ctx, "offsetOf: field is required") : JS_EXCEPTION;
    return JS_NewFloat64(ctx, (double)f->offset);
}

static JSValue ffi_layout_alloc(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    FLayout* l = ffi_layout_of(ctx, this_val);
    int64_t n = 1;
    if (!l)
        return JS_EXCEPTION;
    if (argc > 0 && !JS_IsUndefined(argv[0]) && ffi_int(ctx, argv[0], 1, 1 << 24, &n, "count"))
        return JS_EXCEPTION;
    if (l->size && (size_t)n > FFI_MAX_BYTES / l->size)
        return JS_ThrowRangeError(ctx, "dyna:ffi: the allocation is larger than 1 GiB");
    return ffi_buf_new(ctx, l->size * (size_t)n, l->align < 16 ? 16 : l->align, 1, 0);
}

static JSValue ffi_layout_read(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    FLayout* l = ffi_layout_of(ctx, this_val);
    FMem m;
    size_t off, i;
    JSValue o;
    if (!l)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "read: source is required");
    if (ffi_off_arg(ctx, argc > 1 ? argv[1] : JS_UNDEFINED, &off) || ffi_mem(ctx, argv[0], 0, 1, off, l->size, "source", &m))
        return JS_EXCEPTION;
    o = JS_NewObject(ctx);
    for (i = 0; !JS_IsException(o) && i < l->nfields; i++) {
        JSValue v = ffi_field_get(ctx, &l->fields[i], m.base);
        if (JS_IsException(v) || JS_DefinePropertyValueStr(ctx, o, l->fields[i].name, v, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, o);
            return JS_EXCEPTION;
        }
    }
    return o;
}

static JSValue ffi_layout_write(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    FLayout* l = ffi_layout_of(ctx, this_val);
    FMem m;
    size_t off, i;
    uint8_t* tmp;
    JSPropertyEnum* tab = NULL;
    uint32_t n = 0, k;
    if (!l)
        return JS_EXCEPTION;
    if (argc < 2 || !JS_IsObject(argv[1]))
        return JS_ThrowTypeError(ctx, "write: (target, values) are required");
    if (ffi_off_arg(ctx, argc > 2 ? argv[2] : JS_UNDEFINED, &off) || ffi_mem(ctx, argv[0], 1, 1, off, l->size, "target", &m))
        return JS_EXCEPTION;
    tmp = malloc(l->size ? l->size : 1);
    if (!tmp)
        return JS_ThrowOutOfMemory(ctx);
    memcpy(tmp, m.base, l->size);
    if (JS_GetOwnPropertyNames(ctx, &tab, &n, argv[1], JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) < 0) {
        free(tmp);
        return JS_EXCEPTION;
    }
    for (k = 0; k < n; k++) {
        const char* key = JS_AtomToCString(ctx, tab[k].atom);
        JSValue v;
        int rc = -1;
        if (!key) {
            JS_FreePropertyEnum(ctx, tab, n);
            free(tmp);
            return JS_EXCEPTION;
        }
        {
            for (i = 0; i < l->nfields && strcmp(l->fields[i].name, key) != 0; i++) { }
            if (i == l->nfields)
                JS_ThrowTypeError(ctx, "dyna:ffi: no such field: %.64s", key);
            else {
                v = JS_GetProperty(ctx, argv[1], tab[k].atom);
                rc = JS_IsException(v) ? -1 : ffi_field_put(ctx, &l->fields[i], v, tmp);
                JS_FreeValue(ctx, v);
            }
            JS_FreeCString(ctx, key);
        }
        if (rc) {
            JS_FreePropertyEnum(ctx, tab, n);
            free(tmp);
            return JS_EXCEPTION;
        }
    }
    JS_FreePropertyEnum(ctx, tab, n);
    memcpy(m.base, tmp, l->size);
    free(tmp);
    return JS_UNDEFINED;
}

static JSValue ffi_union_read_field(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    FLayout* l = ffi_layout_of(ctx, this_val);
    FField* f;
    FMem m;
    size_t off;
    if (!l)
        return JS_EXCEPTION;
    if (argc < 2 && argc < 1)
        return JS_ThrowTypeError(ctx, "readField: (source, field) are required");
    if (argc < 2 || !(f = ffi_field_find(ctx, l, argv[1])))
        return argc < 2 ? JS_ThrowTypeError(ctx, "readField: (source, field) are required") : JS_EXCEPTION;
    if (ffi_off_arg(ctx, argc > 2 ? argv[2] : JS_UNDEFINED, &off) || ffi_mem(ctx, argv[0], 0, 1, off, l->size, "source", &m))
        return JS_EXCEPTION;
    return ffi_field_get(ctx, f, m.base);
}

static JSValue ffi_union_write_field(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    FLayout* l = ffi_layout_of(ctx, this_val);
    FField* f;
    FMem m;
    size_t off;
    if (!l)
        return JS_EXCEPTION;
    if (argc < 3 || !(f = ffi_field_find(ctx, l, argv[1])))
        return argc < 3 ? JS_ThrowTypeError(ctx, "writeField: (target, field, value) are required") : JS_EXCEPTION;
    if (ffi_off_arg(ctx, argc > 3 ? argv[3] : JS_UNDEFINED, &off) || ffi_mem(ctx, argv[0], 1, 1, off, l->size, "target", &m))
        return JS_EXCEPTION;
    return ffi_field_put(ctx, f, argv[2], m.base) ? JS_EXCEPTION : JS_UNDEFINED;
}

static const JSCFunctionListEntry ffi_struct_proto[] = {
    JS_CGETSET_DEF("size", ffi_layout_size, NULL),
    JS_CGETSET_DEF("align", ffi_layout_align, NULL),
    JS_CGETSET_DEF("fields", ffi_layout_fields, NULL),
    JS_CFUNC_DEF("offsetOf", 1, ffi_layout_offset_of),
    JS_CFUNC_DEF("alloc", 0, ffi_layout_alloc),
    JS_CFUNC_DEF("read", 1, ffi_layout_read),
    JS_CFUNC_DEF("write", 2, ffi_layout_write),
};

static const JSCFunctionListEntry ffi_union_proto[] = {
    JS_CGETSET_DEF("size", ffi_layout_size, NULL),
    JS_CGETSET_DEF("align", ffi_layout_align, NULL),
    JS_CGETSET_DEF("fields", ffi_layout_fields, NULL),
    JS_CFUNC_DEF("alloc", 0, ffi_layout_alloc),
    JS_CFUNC_DEF("readField", 2, ffi_union_read_field),
    JS_CFUNC_DEF("writeField", 3, ffi_union_write_field),
};

static JSValue ffi_fn_sizeof(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    FTy ty;
    (void)this_val;
    if (argc < 1 || ffi_ty_parse(ctx, argv[0], &ty, 0, "type"))
        return argc < 1 ? JS_ThrowTypeError(ctx, "sizeof: type is required") : JS_EXCEPTION;
    return JS_NewFloat64(ctx, (double)ty_size(ty));
}

static JSValue ffi_fn_alignof(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    FTy ty;
    (void)this_val;
    if (argc < 1 || ffi_ty_parse(ctx, argv[0], &ty, 0, "type"))
        return argc < 1 ? JS_ThrowTypeError(ctx, "alignof: type is required") : JS_EXCEPTION;
    return JS_NewFloat64(ctx, (double)ty_align(ty));
}
