// Pointer, OwnedBuffer, OwnedPointer, FFIArena and the free memory functions.

static JSValue ffi_cstring_value(JSContext* ctx, const char* s)
{
    size_t n;
    if (!s)
        return JS_NULL;
    n = strnlen(s, FFI_MAX_STR + 1);
    if (n > FFI_MAX_STR)
        return JS_ThrowRangeError(ctx, "dyna:ffi: the C string is longer than 64 MiB");
    return dyn_nat_new_string_wf(ctx, s, n);
}

static JSValue ffi_get(JSContext* ctx, FTy ty, const uint8_t* src)
{
    switch ((int)ty.t) {
    case FT_BOOL:
        return JS_NewBool(ctx, src[0] != 0);
    case FT_I8:
        return JS_NewInt32(ctx, (int8_t)src[0]);
    case FT_U8:
        return JS_NewInt32(ctx, src[0]);
    case FT_I16: {
        int16_t v;
        memcpy(&v, src, 2);
        return JS_NewInt32(ctx, v);
    }
    case FT_U16: {
        uint16_t v;
        memcpy(&v, src, 2);
        return JS_NewInt32(ctx, v);
    }
    case FT_I32: {
        int32_t v;
        memcpy(&v, src, 4);
        return JS_NewInt32(ctx, v);
    }
    case FT_U32: {
        uint32_t v;
        memcpy(&v, src, 4);
        return JS_NewUint32(ctx, v);
    }
    case FT_I64:
    case FT_ISIZE: {
        int64_t v;
        memcpy(&v, src, 8);
        return JS_NewBigInt64(ctx, v);
    }
    case FT_U64:
    case FT_USIZE: {
        uint64_t v;
        memcpy(&v, src, 8);
        return JS_NewBigUint64(ctx, v);
    }
    case FT_F32: {
        float v;
        memcpy(&v, src, 4);
        return JS_NewFloat64(ctx, (double)v);
    }
    case FT_F64: {
        double v;
        memcpy(&v, src, 8);
        return JS_NewFloat64(ctx, v);
    }
    case FT_PTR:
    case FT_MUTPTR: {
        uintptr_t v;
        memcpy(&v, src, sizeof v);
        return ffi_ptr_make(ctx, v, 0, 0, NULL);
    }
    case FT_CSTRING: {
        const char* v;
        memcpy(&v, src, sizeof v);
        return ffi_cstring_value(ctx, v);
    }
    case FT_AGG:
        return dyn_nat_u8_copy(ctx, src, ty.lay->size);
    default:
        return JS_ThrowTypeError(ctx, "dyna:ffi: void has no value");
    }
}

// A pointer argument; the owner, if any, is returned so a nonblocking call can keep the memory alive.
static int ffi_ptr_arg(JSContext* ctx, JSValueConst v, int writable, int view_ok, uintptr_t* addr, FOwner** owner, const char* what)
{
    FPtr* p;
    *owner = NULL;
    if (JS_IsNull(v)) {
        *addr = 0;
        return 0;
    }
    if ((p = JS_GetOpaque(v, ffi_ptr_class)) != NULL) {
        if (fptr_poisoned(p)) {
            JS_ThrowTypeError(ctx, "dyna:ffi: %s is a pointer whose owner is closed", what);
            return -1;
        }
        *addr = p->addr;
        *owner = p->owner;
        return 0;
    }
    if (JS_GetOpaque(v, ffi_buf_class) != NULL) {
        FBuf* b = dyn_res_native(ctx, v, ffi_buf_class);
        if (!b)
            return -1;
        *addr = (uintptr_t)b->owner->mem;
        *owner = b->owner;
        return 0;
    }
    if (JS_GetOpaque(v, ffi_optr_class) != NULL) {
        FOwnedPtr* op = dyn_res_native(ctx, v, ffi_optr_class);
        if (!op)
            return -1;
        if (fptr_poisoned(op->target)) {
            JS_ThrowTypeError(ctx, "dyna:ffi: %s is a pointer whose owner is closed", what);
            return -1;
        }
        *addr = op->target->addr;
        *owner = op->target->owner;
        return 0;
    }
    if (!view_ok) {
        JS_ThrowTypeError(ctx, "dyna:ffi: %s must be a Pointer, an OwnedBuffer or an OwnedPointer here, not a borrowed byte source", what);
        return -1;
    }
    {
        FMem m;
        if (ffi_mem(ctx, v, writable, 1, 0, 0, what, &m))
            return -1;
        *addr = (uintptr_t)m.base;
        return 0;
    }
}

static int ffi_put(JSContext* ctx, FTy ty, JSValueConst v, uint8_t* dst, const char* what)
{
    int64_t n;
    uint64_t u;
    double d;
    switch ((int)ty.t) {
    case FT_BOOL:
        if (!JS_IsBool(v)) {
            JS_ThrowTypeError(ctx, "dyna:ffi: %s must be a boolean", what);
            return -1;
        }
        dst[0] = (uint8_t)JS_ToBool(ctx, v);
        return 0;
    case FT_I8:
    case FT_U8:
        if (ffi_int(ctx, v, ty.t == FT_I8 ? -128 : 0, ty.t == FT_I8 ? 127 : 255, &n, what))
            return -1;
        dst[0] = (uint8_t)n;
        return 0;
    case FT_I16:
    case FT_U16: {
        int16_t s;
        uint16_t w;
        if (ffi_int(ctx, v, ty.t == FT_I16 ? -32768 : 0, ty.t == FT_I16 ? 32767 : 65535, &n, what))
            return -1;
        s = (int16_t)n;
        w = (uint16_t)n;
        memcpy(dst, ty.t == FT_I16 ? (void*)&s : (void*)&w, 2);
        return 0;
    }
    case FT_I32:
    case FT_U32: {
        uint32_t w;
        if (ffi_int(ctx, v, ty.t == FT_I32 ? INT32_MIN : 0, ty.t == FT_I32 ? INT32_MAX : UINT32_MAX, &n, what))
            return -1;
        w = (uint32_t)n;
        memcpy(dst, &w, 4);
        return 0;
    }
    case FT_I64:
    case FT_ISIZE:
    case FT_U64:
    case FT_USIZE:
        if (ffi_big(ctx, v, ty.t == FT_I64 || ty.t == FT_ISIZE, &u, what))
            return -1;
        memcpy(dst, &u, 8);
        return 0;
    case FT_F32:
    case FT_F64: {
        float f;
        if (!JS_IsNumber(v)) {
            JS_ThrowTypeError(ctx, "dyna:ffi: %s must be a number", what);
            return -1;
        }
        if (JS_ToFloat64(ctx, &d, v))
            return -1;
        f = (float)d;
        memcpy(dst, ty.t == FT_F32 ? (void*)&f : (void*)&d, ty.t == FT_F32 ? 4 : 8);
        return 0;
    }
    case FT_PTR:
    case FT_MUTPTR: {
        uintptr_t a;
        FOwner* o;
        if (ffi_ptr_arg(ctx, v, ty.t == FT_MUTPTR, 0, &a, &o, what))
            return -1;
        memcpy(dst, &a, sizeof a);
        return 0;
    }
    case FT_AGG: {
        size_t len;
        const uint8_t* raw = dyn_arg_raw(ctx, v, "dyna:ffi", what, &len);
        if (!raw || len != ty.lay->size) {
            if (!JS_HasException(ctx))
                JS_ThrowTypeError(ctx, "dyna:ffi: %s must be a byte source of exactly %zu bytes", what, ty.lay->size);
            return -1;
        }
        memcpy(dst, raw, len);
        return 0;
    }
    default:
        JS_ThrowTypeError(ctx, "dyna:ffi: a %s value cannot be stored", ty.t == FT_CSTRING ? "cstring" : "void");
        return -1;
    }
}

// ---- Pointer methods ----

static JSValue ffi_ptr_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    (void)new_target;
    (void)argc;
    (void)argv;
    return JS_ThrowTypeError(ctx, "dyna:ffi: a Pointer cannot be constructed; it comes from a call, a buffer or an arena");
}

static JSValue ffi_ptr_address(JSContext* ctx, JSValueConst this_val)
{
    FPtr* p = ffi_ptr_of(ctx, this_val);
    return p ? JS_NewBigUint64(ctx, (uint64_t)p->addr) : JS_EXCEPTION;
}

static JSValue ffi_ptr_is_null(JSContext* ctx, JSValueConst this_val)
{
    FPtr* p = ffi_ptr_of(ctx, this_val);
    return p ? JS_NewBool(ctx, p->addr == 0) : JS_EXCEPTION;
}

static JSValue ffi_ptr_byte_length(JSContext* ctx, JSValueConst this_val)
{
    FPtr* p = ffi_ptr_of(ctx, this_val);
    if (!p)
        return JS_EXCEPTION;
    return p->bounded ? JS_NewFloat64(ctx, (double)p->len) : JS_NULL;
}

static JSValue ffi_ptr_poisoned(JSContext* ctx, JSValueConst this_val)
{
    FPtr* p = ffi_ptr_of(ctx, this_val);
    return p ? JS_NewBool(ctx, fptr_poisoned(p)) : JS_EXCEPTION;
}

static JSValue ffi_ptr_offset(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    FPtr* p = ffi_ptr_of(ctx, this_val);
    int64_t off;
    uint64_t u;
    if (!p)
        return JS_EXCEPTION;
    if (argc < 1 || ffi_big(ctx, argv[0], 1, &u, "offset"))
        return argc < 1 ? JS_ThrowTypeError(ctx, "Pointer.offset: bytes is required") : JS_EXCEPTION;
    off = (int64_t)u;
    if (p->bounded) {
        if (off < 0 || (uint64_t)off > p->len)
            return JS_ThrowRangeError(ctx, "Pointer.offset: the offset leaves the pointer's %zu bytes", p->len);
        return ffi_ptr_make(ctx, p->addr + (size_t)off, p->len - (size_t)off, 1, p->owner);
    }
    return ffi_ptr_make(ctx, p->addr + (uintptr_t)off, 0, 0, p->owner);
}

static JSValue ffi_ptr_equals(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    FPtr *a = ffi_ptr_of(ctx, this_val), *b;
    if (!a)
        return JS_EXCEPTION;
    if (argc < 1 || !(b = ffi_ptr_of(ctx, argv[0])))
        return JS_EXCEPTION;
    return JS_NewBool(ctx, a->addr == b->addr);
}

// magic = the FType read or written.
static JSValue ffi_ptr_read(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    FPtr* p = ffi_ptr_of(ctx, this_val);
    FTy ty = { (FType)magic, NULL };
    size_t off, n = ft_sz[magic];
    uint8_t* a;
    if (!p)
        return JS_EXCEPTION;
    if (ffi_off_arg(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, &off))
        return JS_EXCEPTION;
    a = ffi_ptr_span(ctx, p, off, n);
    return a ? ffi_get(ctx, ty, a) : JS_EXCEPTION;
}

static JSValue ffi_ptr_write(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv, int magic)
{
    FPtr* p = ffi_ptr_of(ctx, this_val);
    FTy ty = { (FType)magic, NULL };
    size_t off;
    uint8_t* a;
    uint8_t tmp[8];
    if (!p)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "Pointer.write: value is required");
    if (ffi_off_arg(ctx, argc > 1 ? argv[1] : JS_UNDEFINED, &off))
        return JS_EXCEPTION;
    if (!(a = ffi_ptr_span(ctx, p, off, ft_sz[magic])))
        return JS_EXCEPTION;
    if (ffi_put(ctx, ty, argv[0], tmp, "value"))
        return JS_EXCEPTION;
    memcpy(a, tmp, ft_sz[magic]);
    return JS_UNDEFINED;
}

static JSValue ffi_ptr_read_cstring(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    FPtr* p = ffi_ptr_of(ctx, this_val);
    size_t off, max = 1 << 20, n;
    int64_t m;
    uint8_t* a;
    if (!p)
        return JS_EXCEPTION;
    if (ffi_off_arg(ctx, argc > 0 ? argv[0] : JS_UNDEFINED, &off))
        return JS_EXCEPTION;
    if (p->bounded && off <= p->len && p->len - off < max)
        max = p->len - off;
    if (argc > 1 && !JS_IsUndefined(argv[1])) {
        if (ffi_int(ctx, argv[1], 1, (int64_t)FFI_MAX_STR, &m, "maxBytes"))
            return JS_EXCEPTION;
        if ((size_t)m < max)
            max = (size_t)m;
    }
    if (!(a = ffi_ptr_span(ctx, p, off, p->bounded && max == 0 ? 0 : 1)))
        return JS_EXCEPTION;
    n = 0;
    while (n < max && a[n])
        n++;
    if (n == max)
        return JS_ThrowRangeError(ctx, "Pointer.readCString: no NUL within %zu bytes", max);
    return dyn_nat_new_string_wf(ctx, (const char*)a, n);
}

static JSValue ffi_ptr_copy_bytes(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    FPtr* p = ffi_ptr_of(ctx, this_val);
    int64_t n;
    size_t off;
    uint8_t* a;
    if (!p)
        return JS_EXCEPTION;
    if (argc < 1 || ffi_int(ctx, argv[0], 0, (int64_t)FFI_MAX_BYTES, &n, "byteLength"))
        return argc < 1 ? JS_ThrowTypeError(ctx, "Pointer.copyBytes: byteLength is required") : JS_EXCEPTION;
    if (ffi_off_arg(ctx, argc > 1 ? argv[1] : JS_UNDEFINED, &off))
        return JS_EXCEPTION;
    if (!(a = ffi_ptr_span(ctx, p, off, (size_t)n)))
        return JS_EXCEPTION;
    return dyn_nat_u8_copy(ctx, a, (size_t)n);
}

static JSValue ffi_ptr_copy_into(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    FPtr* p = ffi_ptr_of(ctx, this_val);
    uint8_t* dst;
    size_t len, off;
    uint8_t* a;
    if (!p)
        return JS_EXCEPTION;
    if (argc < 1 || dyn_arg_bytes_w(ctx, argv[0], "Pointer.copyInto", "dst", &dst, &len))
        return argc < 1 ? JS_ThrowTypeError(ctx, "Pointer.copyInto: dst is required") : JS_EXCEPTION;
    if (ffi_off_arg(ctx, argc > 1 ? argv[1] : JS_UNDEFINED, &off))
        return JS_EXCEPTION;
    if (len && !(a = ffi_ptr_span(ctx, p, off, len)))
        return JS_EXCEPTION;
    if (len)
        memmove(dst, (uint8_t*)(p->addr + off), len);
    return JS_NewFloat64(ctx, (double)len);
}

// The view is detached when fn returns or throws, so no dangling view can outlive the borrow.
static void ffi_with_view_free(JSRuntime* rt, void* opaque, void* ptr)
{
    FOwner* owner = opaque;
    (void)rt;
    // Keep owner->in_flight held until actual detach (after any deferred async RW-lock releases) before wiping.
    if (ptr && owner) {
        owner->in_flight--;
        if (owner->in_flight == 0 && owner->poisoned)
            fo_wipe_mem(owner);
        fo_unref(owner);
    }
}

static JSValue ffi_ptr_with_view(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    FPtr* p = ffi_ptr_of(ctx, this_val);
    int64_t n;
    size_t off;
    uint8_t* a;
    JSValue ab, view, res, targ[3];
    if (!p)
        return JS_EXCEPTION;
    if (argc < 2 || ffi_int(ctx, argv[0], 0, (int64_t)FFI_MAX_BYTES, &n, "byteLength") || !JS_IsFunction(ctx, argv[1]))
        return JS_HasException(ctx) ? JS_EXCEPTION : JS_ThrowTypeError(ctx, "Pointer.withView: (byteLength, fn) are required");
    if (ffi_off_arg(ctx, argc > 2 ? argv[2] : JS_UNDEFINED, &off))
        return JS_EXCEPTION;
    if (!(a = ffi_ptr_span(ctx, p, off, (size_t)n)))
        return JS_EXCEPTION;
    if (p->owner) {
        fo_ref(p->owner);
        p->owner->in_flight++;
    }
    ab = JS_NewArrayBuffer(ctx, a, (size_t)n, p->owner ? ffi_with_view_free : NULL, p->owner, 0);
    if (JS_IsException(ab)) {
        if (p->owner) {
            p->owner->in_flight--;
            if (p->owner->in_flight == 0 && p->owner->poisoned)
                fo_wipe_mem(p->owner);
            fo_unref(p->owner);
        }
        return ab;
    }
    targ[0] = ab;
    targ[1] = JS_NewInt32(ctx, 0);
    targ[2] = JS_NewFloat64(ctx, (double)n);
    view = JS_NewTypedArray(ctx, 3, targ, JS_TYPED_ARRAY_UINT8);
    if (JS_IsException(view)) {
        JS_DetachArrayBuffer(ctx, ab);
        JS_FreeValue(ctx, ab);
        return view;
    }
    {
        size_t bsz = 0;
        if (!JS_GetArrayBuffer(ctx, &bsz, ab) && JS_HasException(ctx)) {
            JS_DetachArrayBuffer(ctx, ab);
            JS_FreeValue(ctx, view);
            JS_FreeValue(ctx, ab);
            return JS_EXCEPTION;
        }
    }
    res = JS_Call(ctx, argv[1], JS_UNDEFINED, 1, (JSValueConst*)&view);
    JS_DetachArrayBuffer(ctx, ab);
    JS_FreeValue(ctx, view);
    JS_FreeValue(ctx, ab);
    return res;
}

static JSValue ffi_ptr_to_string(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    FPtr* p = ffi_ptr_of(ctx, this_val);
    char buf[48];
    if (!p)
        return JS_EXCEPTION;
    snprintf(buf, sizeof buf, "Pointer(0x%llx)", (unsigned long long)p->addr);
    return JS_NewString(ctx, buf);
}

#define FFI_RW(name, ft) \
    JS_CFUNC_MAGIC_DEF("read" name, 1, ffi_ptr_read, ft), JS_CFUNC_MAGIC_DEF("write" name, 2, ffi_ptr_write, ft)

static const JSCFunctionListEntry ffi_ptr_proto[] = {
    JS_CGETSET_DEF("address", ffi_ptr_address, NULL),
    JS_CGETSET_DEF("isNull", ffi_ptr_is_null, NULL),
    JS_CGETSET_DEF("byteLength", ffi_ptr_byte_length, NULL),
    JS_CGETSET_DEF("poisoned", ffi_ptr_poisoned, NULL),
    JS_CFUNC_DEF("offset", 1, ffi_ptr_offset),
    JS_CFUNC_DEF("equals", 1, ffi_ptr_equals),
    FFI_RW("I8", FT_I8),
    FFI_RW("U8", FT_U8),
    FFI_RW("I16", FT_I16),
    FFI_RW("U16", FT_U16),
    FFI_RW("I32", FT_I32),
    FFI_RW("U32", FT_U32),
    FFI_RW("I64", FT_I64),
    FFI_RW("U64", FT_U64),
    FFI_RW("F32", FT_F32),
    FFI_RW("F64", FT_F64),
    FFI_RW("Ptr", FT_PTR),
    JS_CFUNC_DEF("readCString", 0, ffi_ptr_read_cstring),
    JS_CFUNC_DEF("copyBytes", 1, ffi_ptr_copy_bytes),
    JS_CFUNC_DEF("copyInto", 1, ffi_ptr_copy_into),
    JS_CFUNC_DEF("withView", 2, ffi_ptr_with_view),
    JS_CFUNC_DEF("toString", 0, ffi_ptr_to_string),
};

// ---- OwnedBuffer ----

static void ffi_ab_free(JSRuntime* rt, void* opaque, void* ptr)
{
    (void)rt;
    // A detached buffer calls this again with ptr NULL when it is finalized: release the owner only once.
    if (ptr) {
        FOwner* o = (FOwner*)opaque;
        if (o->ab_deferred) {
            o->ab_deferred = 0;
            o->in_flight--;
        }
        if (o->poisoned && o->in_flight == 0)
            fo_wipe_mem(o);
        fo_unref(o);
    }
}

static void ffi_buf_dispose(void* native)
{
    FBuf* b = native;
    if (!b)
        return;
    fo_unref(b->owner);
    JS_FreeValueRT(b->rt, b->view);
    JS_FreeValueRT(b->rt, b->ab);
    free(b);
}

// close(): detach the bytes view and poison every pointer; collection alone keeps the memory for live pointers.
static JSValue ffi_buf_closing(JSContext* ctx, void* native)
{
    FBuf* b = native;
    int locked = !JS_IsUndefined(b->ab) && !JS_IsArrayBufferDetached(b->ab) && JS_IsArrayBufferBorrowed(ctx, b->ab);
    b->owner->poisoned = 1;
    if (locked) {
        // Hold in_flight until the deferred ArrayBuffer detach runs ffi_ab_free so concurrent FFI finishes do not wipe early.
        b->owner->ab_deferred = 1;
        b->owner->in_flight++;
    } else if (b->owner->in_flight == 0) {
        fo_wipe_mem(b->owner);
    }
    if (!JS_IsUndefined(b->ab)) {
        JS_DetachArrayBuffer(ctx, b->ab);
        JS_FreeValue(ctx, b->view);
        JS_FreeValue(ctx, b->ab);
        b->ab = b->view = JS_UNDEFINED;
    }
    return JS_UNDEFINED;
}

static void ffi_buf_gc_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark_func)
{
    FBuf* b = dyn_res_peek(val, ffi_buf_class);
    if (b) {
        JS_MarkValue(rt, b->ab, mark_func);
        JS_MarkValue(rt, b->view, mark_func);
    }
}

static const JSClassDef ffi_buf_def = { "OwnedBuffer", .finalizer = dyn_res_finalizer, .gc_mark = ffi_buf_gc_mark };

static JSValue ffi_buf_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    (void)new_target;
    (void)argc;
    (void)argv;
    return JS_ThrowTypeError(ctx, "dyna:ffi: an OwnedBuffer comes from alloc(), cstring() or a layout");
}

// A new buffer of n bytes; the object takes the owner.
static JSValue ffi_buf_new(JSContext* ctx, size_t n, size_t align, int zero, int wipe)
{
    FOwner* o = fo_new();
    FBuf* b;
    JSValue obj;
    DynResource* res;
    if (!o)
        return JS_ThrowOutOfMemory(ctx);
    o->mem = ffi_block(ctx, n, align, zero);
    if (!o->mem) {
        free(o);
        return JS_EXCEPTION;
    }
    o->len = n;
    o->tracked = n ? n : 1;
    o->wipe = wipe;
    b = calloc(1, sizeof *b);
    if (!b) {
        fo_unref(o);
        return JS_ThrowOutOfMemory(ctx);
    }
    b->owner = o;
    b->rt = JS_GetRuntime(ctx);
    b->ab = b->view = JS_UNDEFINED;
    obj = dyn_res_wrap(ctx, JS_UNDEFINED, ffi_buf_class, b, ffi_buf_dispose);
    if (JS_IsException(obj))
        return obj;
    res = JS_GetOpaque(obj, ffi_buf_class);
    if (res)
        res->closing = ffi_buf_closing;
    return obj;
}

static JSValue ffi_buf_pointer(JSContext* ctx, JSValueConst this_val)
{
    FBuf* b = dyn_res_native(ctx, this_val, ffi_buf_class);
    return b ? ffi_ptr_make(ctx, (uintptr_t)b->owner->mem, b->owner->len, 1, b->owner) : JS_EXCEPTION;
}

static JSValue ffi_buf_byte_length(JSContext* ctx, JSValueConst this_val)
{
    FBuf* b = dyn_res_native(ctx, this_val, ffi_buf_class);
    return b ? JS_NewFloat64(ctx, (double)b->owner->len) : JS_EXCEPTION;
}

static JSValue ffi_buf_bytes(JSContext* ctx, JSValueConst this_val)
{
    FBuf* b = dyn_res_native(ctx, this_val, ffi_buf_class);
    JSValue targ[3];
    if (!b)
        return JS_EXCEPTION;
    if (JS_IsUndefined(b->view)) {
        fo_ref(b->owner);
        b->ab = JS_NewArrayBuffer(ctx, b->owner->mem, b->owner->len, ffi_ab_free, b->owner, 0);
        if (JS_IsException(b->ab)) {
            fo_unref(b->owner);
            b->ab = JS_UNDEFINED;
            return JS_EXCEPTION;
        }
        targ[0] = b->ab;
        targ[1] = JS_NewInt32(ctx, 0);
        targ[2] = JS_NewFloat64(ctx, (double)b->owner->len);
        b->view = JS_NewTypedArray(ctx, 3, targ, JS_TYPED_ARRAY_UINT8);
        if (JS_IsException(b->view)) {
            JS_FreeValue(ctx, b->ab);
            b->ab = b->view = JS_UNDEFINED;
            return JS_EXCEPTION;
        }
    }
    return JS_DupValue(ctx, b->view);
}

static JSValue ffi_buf_wipe_on_close(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    FBuf* b = dyn_res_native(ctx, this_val, ffi_buf_class);
    (void)argc;
    (void)argv;
    if (!b)
        return JS_EXCEPTION;
    b->owner->wipe = 1;
    return JS_DupValue(ctx, this_val);
}

static const JSCFunctionListEntry ffi_buf_proto[] = {
    JS_CGETSET_DEF("pointer", ffi_buf_pointer, NULL),
    JS_CGETSET_DEF("byteLength", ffi_buf_byte_length, NULL),
    JS_CGETSET_DEF("bytes", ffi_buf_bytes, NULL),
    JS_CFUNC_DEF("wipeOnClose", 0, ffi_buf_wipe_on_close),
};

// ---- OwnedPointer ----

static void ffi_optr_dispose(void* native)
{
    FOwnedPtr* op = native;
    if (!op)
        return;
    if (op->owner)
        op->owner->poisoned = 1;
    fo_unref(op->owner);
    JS_FreeValueRT(op->rt, op->dtor);
    JS_FreeValueRT(op->rt, op->ptr_obj);
    free(op->target);
    free(op);
}

static void ffi_optr_gc_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark_func)
{
    FOwnedPtr* op = dyn_res_peek(val, ffi_optr_class);
    if (op) {
        JS_MarkValue(rt, op->ptr_obj, mark_func);
        JS_MarkValue(rt, op->dtor, mark_func);
    }
}

static const JSClassDef ffi_optr_def = { "OwnedPointer", .finalizer = dyn_res_finalizer, .gc_mark = ffi_optr_gc_mark };

static JSValue ffi_call_destructor(JSContext* ctx, uintptr_t fn, uintptr_t arg);
static JSValue ffi_optr_closing(JSContext* ctx, void* native);

static JSValue ffi_optr_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    FPtr* src;
    FOwnedPtr* op;
    FOwner* o;
    JSValue obj;
    if (argc < 2 || !(src = JS_GetOpaque(argv[0], ffi_ptr_class)))
        return JS_ThrowTypeError(ctx, "OwnedPointer: (pointer, destructor) are required and pointer must be a Pointer");
    if (!JS_GetOpaque(argv[1], ffi_ptr_class) && !JS_IsFunction(ctx, argv[1]))
        return JS_ThrowTypeError(ctx, "OwnedPointer: destructor must be a Pointer or a function");
    if (fptr_poisoned(src))
        return JS_ThrowTypeError(ctx, "OwnedPointer: the pointer's owner is closed");
    op = calloc(1, sizeof *op);
    o = fo_new();
    if (op)
        op->target = malloc(sizeof *op->target);
    if (!op || !o || !op->target) {
        if (op)
            free(op->target);
        free(op);
        fo_unref(o);
        return JS_ThrowOutOfMemory(ctx);
    }
    *op->target = *src;
    op->owner = o;
    op->rt = JS_GetRuntime(ctx);
    op->target->owner = o;
    op->target->gen = 0;
    op->ptr_obj = JS_UNDEFINED;
    op->dtor = JS_DupValue(ctx, argv[1]);
    obj = dyn_res_wrap(ctx, new_target, ffi_optr_class, op, ffi_optr_dispose);
    if (!JS_IsException(obj)) {
        DynResource* res = JS_GetOpaque(obj, ffi_optr_class);
        res->closing = ffi_optr_closing;
    }
    return obj;
}

static JSValue ffi_optr_pointer(JSContext* ctx, JSValueConst this_val)
{
    FOwnedPtr* op = dyn_res_native(ctx, this_val, ffi_optr_class);
    if (!op)
        return JS_EXCEPTION;
    return ffi_ptr_make(ctx, op->target->addr, op->target->len, op->target->bounded, op->owner);
}

// Releases ownership without running the destructor and returns the raw pointer; the owned view is poisoned.
static JSValue ffi_optr_release(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    FOwnedPtr* op = dyn_res_native(ctx, this_val, ffi_optr_class);
    JSValue out;
    (void)argc;
    (void)argv;
    if (!op)
        return JS_EXCEPTION;
    if (op->released)
        return JS_ThrowTypeError(ctx, "OwnedPointer.release: already released");
    out = ffi_ptr_make(ctx, op->target->addr, op->target->len, op->target->bounded, NULL);
    if (JS_IsException(out))
        return out;
    op->released = 1;
    op->owner->poisoned = 1;
    return out;
}

// close(): runs the destructor once unless released; a throwing destructor still closes the resource.
static JSValue ffi_optr_closing(JSContext* ctx, void* native)
{
    FOwnedPtr* op = native;
    JSValue res = JS_UNDEFINED;
    if (op->released || op->target->addr == 0)
        return JS_UNDEFINED;
    op->released = 1;
    if (JS_IsFunction(ctx, op->dtor)) {
        JSValue arg = ffi_ptr_make(ctx, op->target->addr, op->target->len, op->target->bounded, NULL);
        if (JS_IsException(arg))
            return arg;
        res = JS_Call(ctx, op->dtor, JS_UNDEFINED, 1, (JSValueConst*)&arg);
        JS_FreeValue(ctx, arg);
        if (!JS_IsException(res)) {
            JS_FreeValue(ctx, res);
            res = JS_UNDEFINED;
        }
    } else {
        FPtr* d = JS_GetOpaque(op->dtor, ffi_ptr_class);
        if (d && fptr_poisoned(d))
            res = JS_ThrowTypeError(ctx, "OwnedPointer: the destructor's library is closed");
        else
            res = d ? ffi_call_destructor(ctx, d->addr, op->target->addr) : JS_UNDEFINED;
    }
    op->owner->poisoned = 1;
    JS_FreeValue(ctx, op->dtor);
    op->dtor = JS_UNDEFINED;
    return res;
}

static const JSCFunctionListEntry ffi_optr_proto[] = {
    JS_CGETSET_DEF("pointer", ffi_optr_pointer, NULL),
    JS_CFUNC_DEF("release", 0, ffi_optr_release),
};

// ---- FFIArena ----

// Room for one more element: the array doubles when it is full (capacity 8, then 16, 32 ...).
static int ffi_grow(void** p, size_t n, size_t esz)
{
    void* np;
    size_t cap;
    if (n != 0 && (n < 8 || (n & (n - 1))))
        return 0;
    cap = n ? n * 2 : 8;
    if (n > SIZE_MAX / 2 || esz == 0 || cap > SIZE_MAX / esz)
        return -1;
    np = realloc(*p, cap * esz);
    if (!np)
        return -1;
    *p = np;
    return 0;
}

static void ffi_arena_dispose(void* native);
static JSValue ffi_arena_closing(JSContext* ctx, void* native);

static JSValue ffi_arena_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "initialBytes", "maxBytes", "wipeOnClose" };
    JSValueConst opts = argc > 0 ? argv[0] : JS_UNDEFINED;
    double init = 16384, max = 64.0 * 1048576;
    int wipe = 0;
    FOwner* o;
    JSValue w;
    if (!JS_IsUndefined(opts)) {
        double lo;
        if (!JS_IsObject(opts) || dyn_opts_strict(ctx, opts, keys, countof(keys)))
            return JS_HasException(ctx) ? JS_EXCEPTION : JS_ThrowTypeError(ctx, "FFIArena: options must be an object");
        for (int k = 0; k < 2; k++) {
            JSValue v = JS_GetPropertyStr(ctx, opts, keys[k]);
            double d;
            if (JS_IsException(v))
                return v;
            if (!JS_IsUndefined(v)) {
                if (!JS_IsNumber(v) || JS_ToFloat64(ctx, &d, v)) {
                    JS_FreeValue(ctx, v);
                    return JS_HasException(ctx) ? JS_EXCEPTION : JS_ThrowTypeError(ctx, "FFIArena: %s must be a number", keys[k]);
                }
                lo = 1024;
                if (!(d >= lo && d <= 64.0 * 1048576 && d == floor(d))) {
                    JS_FreeValue(ctx, v);
                    return JS_ThrowRangeError(ctx, "FFIArena: %s must be an integer between 1024 and 67108864", keys[k]);
                }
                if (k == 0)
                    init = d;
                else
                    max = d;
            }
            JS_FreeValue(ctx, v);
        }
        w = JS_GetPropertyStr(ctx, opts, "wipeOnClose");
        if (JS_IsException(w))
            return w;
        if (!JS_IsUndefined(w) && !JS_IsBool(w)) {
            JS_FreeValue(ctx, w);
            return JS_ThrowTypeError(ctx, "FFIArena: wipeOnClose must be a boolean");
        }
        wipe = JS_IsBool(w) && JS_ToBool(ctx, w);
        JS_FreeValue(ctx, w);
        if (init > max)
            return JS_ThrowRangeError(ctx, "FFIArena: initialBytes is larger than maxBytes");
    }
    o = fo_new();
    if (!o)
        return JS_ThrowOutOfMemory(ctx);
    o->is_arena = 1;
    o->wipe = wipe;
    o->initial = (size_t)init;
    o->max_bytes = (size_t)max;
    {
        JSValue obj = dyn_res_wrap(ctx, new_target, ffi_arena_class, o, ffi_arena_dispose);
        if (!JS_IsException(obj))
            ((DynResource*)JS_GetOpaque(obj, ffi_arena_class))->closing = ffi_arena_closing;
        return obj;
    }
}

static void ffi_arena_dispose(void* native)
{
    fo_unref(native);
}

static JSValue ffi_arena_closing(JSContext* ctx, void* native)
{
    FOwner* o = native;
    (void)ctx;
    o->poisoned = 1;
    if (o->in_flight == 0)
        fo_wipe_mem(o);
    return JS_UNDEFINED;
}

// A block of n bytes at the given alignment from the current chunk, adding a chunk when it does not fit.
static uint8_t* ffi_arena_take(JSContext* ctx, FOwner* o, size_t n, size_t align)
{
    size_t pos, want, need = align <= 64 ? n : n + align;
    if (o->nchunks) {
        size_t base = (size_t)(uintptr_t)o->chunks[o->cur];
        pos = (((base + o->chunk_used[o->cur] + align - 1) & ~(align - 1)) - base);
        if (pos <= o->chunk_len[o->cur] && n <= o->chunk_len[o->cur] - pos) {
            o->chunk_used[o->cur] = pos + n;
            o->used_total += n;
            return o->chunks[o->cur] + pos;
        }
        if (o->cur + 1 < o->nchunks) {
            size_t nx = o->cur + 1;
            if (need <= o->chunk_len[nx]) {
                o->cur = nx;
                o->chunk_used[nx] = 0;
                return ffi_arena_take(ctx, o, n, align);
            }
        }
    }
    want = o->nchunks ? o->chunk_len[o->nchunks - 1] * 2 : o->initial;
    if (o->cap_total <= o->max_bytes && want > o->max_bytes - o->cap_total)
        want = o->max_bytes - o->cap_total;
    if (want < need)
        want = need;
    if (o->cap_total > o->max_bytes || want > o->max_bytes - o->cap_total) {
        JS_ThrowRangeError(ctx, "FFIArena: the arena would grow past its maxBytes");
        return NULL;
    }
    {
        uint8_t* blk;
        if (ffi_grow((void**)&o->chunks, o->nchunks, sizeof *o->chunks) || ffi_grow((void**)&o->chunk_len, o->nchunks, sizeof *o->chunk_len)
            || ffi_grow((void**)&o->chunk_used, o->nchunks, sizeof *o->chunk_used)) {
            JS_ThrowOutOfMemory(ctx);
            return NULL;
        }
        blk = ffi_block(ctx, want, 64, 1);
        if (!blk)
            return NULL;
        o->chunks[o->nchunks] = blk;
        o->chunk_len[o->nchunks] = want;
        o->chunk_used[o->nchunks] = 0;
        o->cur = o->nchunks++;
        o->cap_total += want;
    }
    return ffi_arena_take(ctx, o, n, align);
}

static JSValue ffi_arena_alloc_n(JSContext* ctx, FOwner* o, size_t n, size_t align, int zero)
{
    uint8_t* a = ffi_arena_take(ctx, o, n, align);
    if (!a)
        return JS_EXCEPTION;
    if (zero)
        memset(a, 0, n);
    return ffi_ptr_make(ctx, (uintptr_t)a, n, 1, o);
}

static int ffi_align_arg(JSContext* ctx, JSValueConst opts, size_t* align, int* zero, int allow_wipe)
{
    static const char* const keys_a[] = { "zero", "align" };
    static const char* const keys_b[] = { "zero", "align", "wipeOnClose" };
    *align = 16;
    *zero = 1;
    if (JS_IsUndefined(opts))
        return 0;
    if (!JS_IsObject(opts) || dyn_opts_strict(ctx, opts, allow_wipe ? keys_b : keys_a, allow_wipe ? 3 : 2)) {
        if (!JS_HasException(ctx))
            JS_ThrowTypeError(ctx, "dyna:ffi: options must be an object");
        return -1;
    }
    {
        JSValue a = JS_GetPropertyStr(ctx, opts, "align"), z = ffi_get_next(ctx, opts, "zero");
        int64_t n;
        int bad = JS_IsException(a) || JS_IsException(z);
        if (!bad && !JS_IsUndefined(a)) {
            bad = ffi_int(ctx, a, 1, 65536, &n, "align") != 0;
            if (!bad && (n & (n - 1))) {
                JS_ThrowRangeError(ctx, "dyna:ffi: align must be a power of two");
                bad = 1;
            }
            if (!bad)
                *align = (size_t)n;
        }
        if (!bad && !JS_IsUndefined(z)) {
            if (!JS_IsBool(z)) {
                JS_ThrowTypeError(ctx, "dyna:ffi: zero must be a boolean");
                bad = 1;
            } else
                *zero = JS_ToBool(ctx, z);
        }
        JS_FreeValue(ctx, a);
        JS_FreeValue(ctx, z);
        return bad ? -1 : 0;
    }
}

static JSValue ffi_arena_alloc(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    FOwner* o = dyn_res_native(ctx, this_val, ffi_arena_class);
    int64_t n;
    size_t align;
    int zero;
    if (!o)
        return JS_EXCEPTION;
    if (argc < 1 || ffi_int(ctx, argv[0], 0, (int64_t)FFI_MAX_BYTES, &n, "byteLength"))
        return argc < 1 ? JS_ThrowTypeError(ctx, "FFIArena.alloc: byteLength is required") : JS_EXCEPTION;
    if (ffi_align_arg(ctx, argc > 1 ? argv[1] : JS_UNDEFINED, &align, &zero, 0))
        return JS_EXCEPTION;
    return ffi_arena_alloc_n(ctx, o, (size_t)n, align, zero);
}

static JSValue ffi_arena_cstring(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    FOwner* o = dyn_res_native(ctx, this_val, ffi_arena_class);
    const char* s;
    size_t n;
    JSValue p;
    if (!o)
        return JS_EXCEPTION;
    if (argc < 1 || dyn_arg_str(ctx, argv[0], "FFIArena.cstring", "text", &s, &n))
        return argc < 1 ? JS_ThrowTypeError(ctx, "FFIArena.cstring: text is required") : JS_EXCEPTION;
    if (memchr(s, 0, n)) {
        JS_FreeCString(ctx, s);
        return JS_ThrowTypeError(ctx, "FFIArena.cstring: text contains a NUL");
    }
    p = ffi_arena_alloc_n(ctx, o, n + 1, 1, 0);
    if (!JS_IsException(p)) {
        FPtr* fp = JS_GetOpaque(p, ffi_ptr_class);
        memcpy((void*)fp->addr, s, n);
        ((uint8_t*)fp->addr)[n] = 0;
    }
    JS_FreeCString(ctx, s);
    return p;
}

static JSValue ffi_arena_copy(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    FOwner* o = dyn_res_native(ctx, this_val, ffi_arena_class);
    size_t len;
    const uint8_t* raw;
    JSValue p;
    if (!o)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "FFIArena.copy: src is required");
    raw = dyn_arg_raw(ctx, argv[0], "FFIArena.copy", "src", &len);
    if (!raw)
        return JS_HasException(ctx) ? JS_EXCEPTION : JS_ThrowTypeError(ctx, "FFIArena.copy: src must be a byte source");
    p = ffi_arena_alloc_n(ctx, o, len, 16, 0);
    if (!JS_IsException(p) && len)
        memcpy((void*)((FPtr*)JS_GetOpaque(p, ffi_ptr_class))->addr, raw, len);
    return p;
}

// reset(): every pointer issued so far becomes poisoned; the chunks stay for reuse.
static JSValue ffi_arena_reset(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    FOwner* o = dyn_res_native(ctx, this_val, ffi_arena_class);
    size_t i;
    (void)argc;
    (void)argv;
    if (!o)
        return JS_EXCEPTION;
    if (o->in_flight > 0)
        return JS_ThrowTypeError(ctx, "FFIArena.reset: an async FFI call or view is still using this arena");
    fo_wipe_mem(o);
    o->gen++;
    o->cur = 0;
    o->used_total = 0;
    for (i = 0; i < o->nchunks; i++)
        o->chunk_used[i] = 0;
    return JS_UNDEFINED;
}

static JSValue ffi_arena_used(JSContext* ctx, JSValueConst this_val)
{
    FOwner* o = dyn_res_native(ctx, this_val, ffi_arena_class);
    return o ? JS_NewFloat64(ctx, (double)o->used_total) : JS_EXCEPTION;
}

static JSValue ffi_arena_capacity(JSContext* ctx, JSValueConst this_val)
{
    FOwner* o = dyn_res_native(ctx, this_val, ffi_arena_class);
    return o ? JS_NewFloat64(ctx, (double)o->cap_total) : JS_EXCEPTION;
}

static const JSClassDef ffi_arena_def = { "FFIArena", .finalizer = dyn_res_finalizer };

static const JSCFunctionListEntry ffi_arena_proto[] = {
    JS_CFUNC_DEF("alloc", 1, ffi_arena_alloc),
    JS_CFUNC_DEF("cstring", 1, ffi_arena_cstring),
    JS_CFUNC_DEF("copy", 1, ffi_arena_copy),
    JS_CFUNC_DEF("reset", 0, ffi_arena_reset),
    JS_CGETSET_DEF("usedBytes", ffi_arena_used, NULL),
    JS_CGETSET_DEF("capacityBytes", ffi_arena_capacity, NULL),
};

// ---- free functions ----

static JSValue ffi_fn_alloc(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    int64_t n;
    size_t align;
    int zero, wipe = 0;
    (void)this_val;
    if (argc < 1 || ffi_int(ctx, argv[0], 0, (int64_t)FFI_MAX_BYTES, &n, "byteLength"))
        return argc < 1 ? JS_ThrowTypeError(ctx, "alloc: byteLength is required") : JS_EXCEPTION;
    if (ffi_align_arg(ctx, argc > 1 ? argv[1] : JS_UNDEFINED, &align, &zero, 1))
        return JS_EXCEPTION;
    if (argc > 1 && JS_IsObject(argv[1])) {
        JSValue w = JS_GetPropertyStr(ctx, argv[1], "wipeOnClose");
        if (JS_IsException(w))
            return w;
        wipe = JS_ToBool(ctx, w) > 0;
        JS_FreeValue(ctx, w);
    }
    return ffi_buf_new(ctx, (size_t)n, align, zero, wipe);
}

static JSValue ffi_fn_cstring(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    const char* s;
    size_t n;
    int wipe = 0;
    JSValue b;
    (void)this_val;
    if (argc < 1 || dyn_arg_str(ctx, argv[0], "cstring", "text", &s, &n))
        return argc < 1 ? JS_ThrowTypeError(ctx, "cstring: text is required") : JS_EXCEPTION;
    if (memchr(s, 0, n)) {
        JS_FreeCString(ctx, s);
        return JS_ThrowTypeError(ctx, "cstring: text contains a NUL");
    }
    if (argc > 1 && !JS_IsUndefined(argv[1])) {
        static const char* const keys[] = { "wipeOnClose" };
        JSValue w;
        if (!JS_IsObject(argv[1]) || dyn_opts_strict(ctx, argv[1], keys, 1)) {
            JS_FreeCString(ctx, s);
            return JS_HasException(ctx) ? JS_EXCEPTION : JS_ThrowTypeError(ctx, "cstring: options must be an object");
        }
        w = JS_GetPropertyStr(ctx, argv[1], "wipeOnClose");
        if (JS_IsException(w)) {
            JS_FreeCString(ctx, s);
            return w;
        }
        wipe = JS_ToBool(ctx, w) > 0;
        JS_FreeValue(ctx, w);
    }
    b = ffi_buf_new(ctx, n + 1, 1, 0, wipe);
    if (!JS_IsException(b)) {
        FBuf* fb = dyn_res_peek(b, ffi_buf_class);
        memcpy(fb->owner->mem, s, n);
        fb->owner->mem[n] = 0;
    }
    JS_FreeCString(ctx, s);
    return b;
}

static JSValue ffi_fn_copy(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    int64_t n;
    FMem d, s;
    (void)this_val;
    if (argc < 3 || ffi_int(ctx, argv[2], 0, (int64_t)FFI_MAX_BYTES, &n, "byteLength"))
        return argc < 3 ? JS_ThrowTypeError(ctx, "copy: (dst, src, byteLength) are required") : JS_EXCEPTION;
    if (ffi_mem(ctx, argv[0], 1, 1, 0, (size_t)n, "dst", &d) || ffi_mem(ctx, argv[1], 0, 1, 0, (size_t)n, "src", &s))
        return JS_EXCEPTION;
    if (n)
        memmove(d.base, s.base, (size_t)n);
    return JS_UNDEFINED;
}
