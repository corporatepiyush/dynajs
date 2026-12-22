#include "compress-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_COMPRESS)

int dyn_read_input(JSContext* ctx, JSValueConst val, unsigned accept, uint8_t** pout,
    size_t* plen)
{
    const uint8_t* p;
    const char* owned;
    size_t n;
    uint8_t* copy;

    if (dyn_arg_bytes(ctx, val, accept, "dyna:compress", "data", &p, &n, &owned))
        return -1;
    copy = (uint8_t*)malloc(n ? n : 1);
    if (!copy) {
        if (owned)
            JS_FreeCString(ctx, owned);
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    if (n)
        memcpy(copy, p, n);
    if (owned)
        JS_FreeCString(ctx, owned);
    *pout = copy;
    *plen = n;
    return 0;
}

int dyn_cpr_in(JSContext* ctx, JSValueConst val, unsigned accept, int lock_if_live, DynCprIn* out)
{
    static const uint8_t empty = 0;
    const uint8_t* p = NULL;
    const char* owned = NULL;
    size_t n = 0;

    out->p = &empty;
    out->n = 0;
    out->cstr = NULL;
    out->lock.buf = JS_UNDEFINED;
    out->lock.write = 0;
    if (dyn_arg_bytes(ctx, val, accept, "dyna:compress", "data", &p, &n, &owned))
        return -1;
    if (!owned && lock_if_live && n > 0 && dyn_fiber_can_offload()) {
        if (JS_LockArrayBuffer(ctx, val, 0, &out->lock) < 0)
            return -1;
    }
    out->p = n ? p : &empty;
    out->n = n;
    out->cstr = owned;
    return 0;
}

void dyn_cpr_in_free(JSContext* ctx, DynCprIn* in)
{
    JS_UnlockArrayBuffer(ctx, &in->lock);
    if (in->cstr) {
        JS_FreeCString(ctx, in->cstr);
        in->cstr = NULL;
    }
    in->p = NULL;
    in->n = 0;
}

JSValue dyn_bytes_take_uint8(JSContext* ctx, uint8_t** pdata, size_t len, size_t cap)
{
    uint8_t* p = *pdata;
    JSValue ab, u8;
    JSValueConst args[3];
    *pdata = NULL;
    if (!p || len == 0) {
        free(p);
        return dyn_nat_u8_copy(ctx, (const uint8_t*)"", 0);
    }
    if (cap > len + (len >> 2) + 4096) {
        uint8_t* shrunk = (uint8_t*)realloc(p, len);
        if (shrunk)
            p = shrunk;
    }
    ab = dyn_nat_ab_take(ctx, p, len);
    if (JS_IsException(ab))
        return ab;
    args[0] = ab;
    args[1] = JS_UNDEFINED;
    args[2] = JS_UNDEFINED;
    u8 = JS_NewTypedArray(ctx, 3, args, JS_TYPED_ARRAY_UINT8);
    JS_FreeValue(ctx, ab);
    return u8;
}

JSValue dyn_bytes_to_uint8(JSContext* ctx, const uint8_t* data, size_t len)
{
    static const uint8_t empty = 0;
    JSValue ab, u8;
    JSValueConst args[3];

    ab = JS_NewArrayBufferCopy(ctx, len ? data : &empty, len);
    if (JS_IsException(ab))
        return ab;
    args[0] = ab;
    args[1] = JS_UNDEFINED;
    args[2] = JS_UNDEFINED;
    u8 = JS_NewTypedArray(ctx, 3, args, JS_TYPED_ARRAY_UINT8);
    JS_FreeValue(ctx, ab);
    return u8;
}

const char* const cpr_level_keys[] = { "level" };

const char* const cpr_asstring_keys[] = { "asString", "maxOutputBytes" };

static const char* const cpr_algo_keys[] = { "algo" };

int cpr_opts_arg(JSContext* ctx, int argc, JSValueConst* argv, int idx, const char* fn)
{
    if (argc <= idx || JS_IsUndefined(argv[idx]) || (JS_IsObject(argv[idx]) && !JS_IsFunction(ctx, argv[idx])))
        return 0;
    JS_ThrowTypeError(ctx, "%s: opts must be an object", fn);
    return -1;
}

int cpr_bool(JSContext* ctx, JSValueConst v)
{
    if (JS_IsUndefined(v))
        return 0;
    if (!JS_IsBool(v)) {
        JS_ThrowTypeError(ctx, "dyna:compress: asString, checksum and allowUnsafeNames must be a boolean");
        return -1;
    }
    return JS_ToBool(ctx, v);
}

int dyn_cpr_maxout(JSContext* ctx, JSValueConst opts, dyn_outbuf_t* o)
{
    JSValue v;
    int64_t n;
    if (!JS_IsObject(opts))
        return 0;
    v = JS_GetPropertyStr(ctx, opts, "maxOutputBytes");
    if (JS_IsException(v))
        return -1;
    if (!JS_IsUndefined(v)) {
        if (dyn_arg_int(ctx, v, "dyna:compress", "maxOutputBytes", DYN_ARG_SAFE_MIN, DYN_ARG_SAFE_MAX, &n) < 0) {
            JS_FreeValue(ctx, v);
            return -1;
        }
        if (n < 1 || (uint64_t)n > (uint64_t)DYN_MAX_OUTPUT) {
            JS_FreeValue(ctx, v);
            JS_ThrowRangeError(ctx,
                "maxOutputBytes must be an integer in [1, %llu]",
                (unsigned long long)DYN_MAX_OUTPUT);
            return -1;
        }
        o->limit = (size_t)n;
    }
    JS_FreeValue(ctx, v);
    return 0;
}

static JSValue dyn_gzip(JSContext* ctx, JSValueConst this_val, int argc,
    JSValueConst* argv)
{
    uint8_t* out = NULL;
    size_t out_len = 0;
    int level = 6;
    int rc;

    (void)this_val;

    if (argc > 1 && !JS_IsUndefined(argv[1])) {
        JSValueConst lv_arg = argv[1];
        JSValue prop;
        int32_t lv;
        if (JS_IsObject(argv[1])) {
            if (dyn_opts_strict(ctx, argv[1], cpr_level_keys, 1))
                return JS_EXCEPTION;
            prop = JS_GetPropertyStr(ctx, argv[1], "level");
            if (JS_IsException(prop))
                return JS_EXCEPTION;
            lv_arg = prop;
        } else {
            prop = JS_UNDEFINED;
        }
        if (!JS_IsUndefined(lv_arg)) {
            if (!JS_IsNumber(lv_arg)) {
                JS_FreeValue(ctx, prop);
                return JS_ThrowTypeError(ctx, "gzip: level must be a number");
            }
            if (dyn_arg_i32(ctx, lv_arg, "gzip", "level", &lv)) {
                JS_FreeValue(ctx, prop);
                return JS_EXCEPTION;
            }
            level = lv;
        }
        JS_FreeValue(ctx, prop);
    }

    {
        DynCprIn in;
        if (dyn_cpr_in(ctx, argv[0], DYN_ARG_BYTESINPUT, 1, &in) < 0)
            return JS_EXCEPTION;
        rc = DYN_OFFLOAD_CPU(dyn_gzip_build_ctx(in.p, in.n, level, NULL, &out, &out_len));
        dyn_cpr_in_free(ctx, &in);
    }
    if (rc < 0)
        return JS_ThrowOutOfMemory(ctx);
    return dyn_bytes_take_uint8(ctx, &out, out_len, out_len);
}

static JSValue dyn_gunzip(JSContext* ctx, JSValueConst this_val, int argc,
    JSValueConst* argv)
{
    DynCprIn in;
    dyn_outbuf_t o = { NULL, 0, 0 };
    int as_string = 0, rc;
    JSValue result;

    (void)this_val;

    if (cpr_opts_arg(ctx, argc, argv, 1, "gunzip") < 0)
        return JS_EXCEPTION;
    if (argc > 1 && JS_IsObject(argv[1])) {
        if (dyn_opts_strict(ctx, argv[1], cpr_asstring_keys, 2))
            return JS_EXCEPTION;
        JSValue v = JS_GetPropertyStr(ctx, argv[1], "asString");
        if (JS_IsException(v))
            return JS_EXCEPTION;
        as_string = cpr_bool(ctx, v);
        JS_FreeValue(ctx, v);
        if (as_string < 0)
            return JS_EXCEPTION;
    }
    if (dyn_cpr_maxout(ctx, argc > 1 ? argv[1] : JS_UNDEFINED, &o) < 0)
        return JS_EXCEPTION;

    if (dyn_cpr_in(ctx, argv[0], DYN_ARG_BYTEVIEW, 1, &in) < 0)
        return JS_EXCEPTION;
    rc = DYN_OFFLOAD_CPU(dyn_gunzip_decode(in.p, in.n, &o));
    dyn_cpr_in_free(ctx, &in);
    if (rc < 0) {
        free(o.buf);
        if (o.exceeded)
            return dyn_cpr_cap_error(ctx, &o, "dyna:compress gunzip");
        return JS_ThrowTypeError(ctx, "dyna:compress gunzip: invalid gzip data");
    }

    if (as_string) {
        result = JS_NewStringLen(ctx, o.len ? (const char*)o.buf : "", o.len);
        free(o.buf);
        return result;
    }
    return dyn_bytes_take_uint8(ctx, &o.buf, o.len, o.cap);
}

int dyn_out_grow(dyn_outbuf_t* o, size_t need, size_t cap)
{
    size_t nc;
    uint8_t* nb;
    if (need > cap) {
        o->exceeded = 1;
        return -1;
    }
    if (need <= o->cap)
        return 0;
    nc = o->cap ? o->cap * 2 : 65536;
    if (nc > cap)
        nc = cap;
    if (nc < need)
        nc = need;
    nb = (uint8_t*)realloc(o->buf, nc);
    if (!nb)
        return -1;
    o->buf = nb;
    o->cap = nc;
    return 0;
}

static JSValue dyn_unbrotli_js(JSContext* ctx, JSValueConst this_val, int argc,
    JSValueConst* argv)
{
    (void)this_val;
#if DYN_HAVE_BROTLI
    DynCprIn in;
    dyn_outbuf_t o = { NULL, 0, 0 };
    int as_string = 0, rc;
    const char* why = NULL;
    JSValue result;

    if (cpr_opts_arg(ctx, argc, argv, 1, "unbrotli") < 0)
        return JS_EXCEPTION;
    if (argc > 1 && JS_IsObject(argv[1])) {
        if (dyn_opts_strict(ctx, argv[1], cpr_asstring_keys, 2))
            return JS_EXCEPTION;
        JSValue v = JS_GetPropertyStr(ctx, argv[1], "asString");
        if (JS_IsException(v))
            return JS_EXCEPTION;
        as_string = cpr_bool(ctx, v);
        JS_FreeValue(ctx, v);
        if (as_string < 0)
            return JS_EXCEPTION;
    }
    if (dyn_cpr_maxout(ctx, argc > 1 ? argv[1] : JS_UNDEFINED, &o) < 0)
        return JS_EXCEPTION;
    if (dyn_cpr_in(ctx, argv[0], DYN_ARG_BYTEVIEW, 1, &in) < 0)
        return JS_EXCEPTION;
    rc = DYN_OFFLOAD_CPU(dyn_brotli_decode(in.p, in.n, dyn_cpr_cap(&o), &o, &why));
    dyn_cpr_in_free(ctx, &in);
    if (rc < 0) {
        free(o.buf);
        if (o.exceeded)
            return dyn_cpr_cap_error(ctx, &o, "dyna:compress unbrotli");
        return JS_ThrowTypeError(ctx, "dyna:compress unbrotli: %s",
            why ? why : "invalid brotli data");
    }
    if (as_string) {
        result = JS_NewStringLen(ctx, o.len ? (const char*)o.buf : "", o.len);
        free(o.buf);
        return result;
    }
    return dyn_bytes_take_uint8(ctx, &o.buf, o.len, o.cap);
#else
    (void)argc;
    (void)argv;
    return JS_ThrowTypeError(ctx,
        "dyna:compress brotli: support not compiled in");
#endif
}

static JSValue dyn_snappy_js(JSContext* ctx, JSValueConst this_val, int argc,
    JSValueConst* argv)
{
    DynCprIn in;
    uint8_t* out = NULL;
    size_t out_len = 0;
    int rc;

    (void)this_val;
    (void)argc;
    if (dyn_cpr_in(ctx, argv[0], DYN_ARG_BYTESINPUT, 1, &in) < 0)
        return JS_EXCEPTION;
    rc = DYN_OFFLOAD_CPU(dyn_snappy_compress(in.p, in.n, &out, &out_len));
    dyn_cpr_in_free(ctx, &in);
    if (rc < 0)
        return JS_ThrowOutOfMemory(ctx);
    return dyn_bytes_take_uint8(ctx, &out, out_len, out_len);
}

static JSValue dyn_unsnappy_js(JSContext* ctx, JSValueConst this_val, int argc,
    JSValueConst* argv)
{
    DynCprIn in;
    dyn_outbuf_t o = { NULL, 0, 0 };
    int as_string = 0, rc;
    JSValue result;

    (void)this_val;
    if (cpr_opts_arg(ctx, argc, argv, 1, "unsnappy") < 0)
        return JS_EXCEPTION;
    if (argc > 1 && JS_IsObject(argv[1])) {
        if (dyn_opts_strict(ctx, argv[1], cpr_asstring_keys, 2))
            return JS_EXCEPTION;
        JSValue v = JS_GetPropertyStr(ctx, argv[1], "asString");
        if (JS_IsException(v))
            return JS_EXCEPTION;
        as_string = cpr_bool(ctx, v);
        JS_FreeValue(ctx, v);
        if (as_string < 0)
            return JS_EXCEPTION;
    }
    if (dyn_cpr_maxout(ctx, argc > 1 ? argv[1] : JS_UNDEFINED, &o) < 0)
        return JS_EXCEPTION;
    if (dyn_cpr_in(ctx, argv[0], DYN_ARG_BYTEVIEW, 1, &in) < 0)
        return JS_EXCEPTION;
    rc = DYN_OFFLOAD_CPU(dyn_snappy_decompress(in.p, in.n, dyn_cpr_cap(&o), &o));
    dyn_cpr_in_free(ctx, &in);
    if (rc < 0) {
        free(o.buf);
        if (o.exceeded)
            return dyn_cpr_cap_error(ctx, &o, "dyna:compress unsnappy");
        return JS_ThrowTypeError(ctx,
            "dyna:compress unsnappy: invalid snappy data");
    }
    if (as_string) {
        result = JS_NewStringLen(ctx, o.len ? (const char*)o.buf : "", o.len);
        free(o.buf);
        return result;
    }
    return dyn_bytes_take_uint8(ctx, &o.buf, o.len, o.cap);
}

JSClassID dyn_compressor_class_id;

static const JSClassDef dyn_compressor_class = {
    "Compressor", .finalizer = dyn_res_finalizer
};

static const JSCFunctionListEntry dyn_compressor_proto[] = {
    JS_CFUNC_DEF("compress", 1, dyn_compressor_compress),
    JS_CFUNC_DEF("decompress", 1, dyn_compressor_decompress),
    JS_CGETSET_DEF("algo", dyn_compressor_get_algo, NULL),
    JS_CGETSET_DEF("dictId", dyn_compressor_get_dictid, NULL),
};

JSClassID dyn_jsdict_class_id;

static const JSClassDef dyn_jsdict_class = {
    "Dictionary",
    .finalizer = dyn_res_finalizer,
};

static const JSCFunctionListEntry dyn_jsdict_proto[] = {
    JS_CFUNC_MAGIC_DEF("compress", 1, dyn_jsdict_run, 0),
    JS_CFUNC_MAGIC_DEF("decompress", 1, dyn_jsdict_run, 1),
    JS_CGETSET_DEF("id", dyn_jsdict_get_id, NULL),
    JS_CGETSET_DEF("size", dyn_jsdict_get_size, NULL),
};

static JSValue dyn_compress_bound_js(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    const char* algo = NULL;
    int64_t n64;
    size_t n;
    JSValue av;
    (void)this_val;

    if (argc < 1 || dyn_arg_int(ctx, argv[0], "compressBound", "n", DYN_ARG_SAFE_MIN, DYN_ARG_SAFE_MAX, &n64))
        return JS_ThrowTypeError(ctx, "compressBound(n, { algo }): n required");
    if (n64 < 0)
        return JS_ThrowRangeError(ctx, "compressBound: n must be >= 0");
    if (n64 > (int64_t)(SIZE_MAX >> 9))
        return JS_ThrowRangeError(ctx, "compressBound: n out of range");
    n = (size_t)n64;

    if (argc < 2 || !JS_IsObject(argv[1]))
        return JS_ThrowTypeError(ctx,
            "compressBound(n, { algo }): algo must be \"gzip\", \"lz4\", "
            "\"lz4frame\", \"zstd\", \"brotli\" or \"snappy\"");
    if (dyn_opts_strict(ctx, argv[1], cpr_algo_keys, 1))
        return JS_EXCEPTION;
    av = JS_GetPropertyStr(ctx, argv[1], "algo");
    if (JS_IsException(av))
        return JS_EXCEPTION;
    algo = dyn_nat_cstring_nonul(ctx, av, "algo");
    JS_FreeValue(ctx, av);
    if (!algo)
        return JS_EXCEPTION;

    if (!strcmp(algo, "gzip")) {
        JS_FreeCString(ctx, algo);
        {
            size_t nblocks = n ? (n + 65534) / 65535 : 1;
            size_t stored = n ? nblocks * 5 + n : 5;
            if (stored > SIZE_MAX - 18)
                return JS_ThrowRangeError(ctx, "compressBound: n out of range");
            return JS_NewInt64(ctx, (int64_t)(18 + stored));
        }
    }
    if (!strcmp(algo, "lz4")) {
        JS_FreeCString(ctx, algo);
        return JS_NewInt64(ctx, (int64_t)(n + n / 255 + 16));
    }
    if (!strcmp(algo, "lz4frame")) {
        JS_FreeCString(ctx, algo);
        {
            size_t nblk = n ? (n + 4194304 - 1) / 4194304 : 1;
            size_t total = 7 + nblk * 4 + (n + n / 255 + 16) + 8;
            if (total > SIZE_MAX - 4)
                return JS_ThrowRangeError(ctx, "compressBound: n out of range");
            return JS_NewInt64(ctx, (int64_t)(total + 4));
        }
    }
    if (!strcmp(algo, "zstd")) {
        JS_FreeCString(ctx, algo);
#if DYN_HAVE_ZSTD
        return JS_NewInt64(ctx, (int64_t)ZSTD_compressBound(n));
#else
        return JS_ThrowTypeError(ctx, "dyna:compress zstd: support not compiled in");
#endif
    }
    if (!strcmp(algo, "brotli")) {
        JS_FreeCString(ctx, algo);
#if defined(__APPLE__)
        return JS_NewInt64(ctx, (int64_t)(n ? n + 2 + 4 * (n >> 14) + 4 : 2));
#elif DYN_HAVE_BROTLI
        return JS_NewInt64(ctx, (int64_t)BrotliEncoderMaxCompressedSize(n));
#else
        return JS_ThrowTypeError(ctx, "dyna:compress brotli: support not compiled in");
#endif
    }
    if (!strcmp(algo, "snappy")) {
        JS_FreeCString(ctx, algo);
        return JS_NewInt64(ctx, (int64_t)(n + n / 50 + 16));
    }
    JS_FreeCString(ctx, algo);
    return JS_ThrowTypeError(ctx,
        "compressBound(n, { algo }): algo must be \"gzip\", \"lz4\", "
        "\"lz4frame\", \"zstd\", \"brotli\" or \"snappy\"");
}

static const JSCFunctionListEntry dyn_compress_funcs[] = {
    JS_CFUNC_DEF("gzip", 1, dyn_gzip),
    JS_CFUNC_DEF("gunzip", 1, dyn_gunzip),
    JS_CFUNC_DEF("compressBound", 2, dyn_compress_bound_js),
    JS_CFUNC_DEF("lz4Compress", 1, dyn_lz4_compress_js),
    JS_CFUNC_DEF("lz4Decompress", 2, dyn_lz4_decompress_js),
    JS_CFUNC_DEF("lz4Frame", 1, dyn_lz4_frame_js),
    JS_CFUNC_DEF("lz4Unframe", 1, dyn_lz4_unframe_js),
    JS_CFUNC_DEF("zstd", 1, dyn_zstd_js),
    JS_CFUNC_DEF("unzstd", 1, dyn_unzstd_js),
    JS_CFUNC_DEF("brotli", 1, dyn_brotli_js),
    JS_CFUNC_DEF("unbrotli", 1, dyn_unbrotli_js),
    JS_CFUNC_DEF("snappy", 1, dyn_snappy_js),
    JS_CFUNC_DEF("unsnappy", 1, dyn_unsnappy_js),
    JS_CFUNC_MAGIC_DEF("tarList", 1, dyn_tar_read, 0),
    JS_CFUNC_MAGIC_DEF("tarExtract", 1, dyn_tar_read, 1),
    JS_CFUNC_DEF("tarPack", 1, dyn_tar_pack),
    JS_CFUNC_DEF("tarUnpackStream", 1, dyn_tar_unpack_stream),
    JS_CFUNC_DEF("tarPackStream", 1, dyn_tar_pack_stream),
    JS_CFUNC_MAGIC_DEF("zipList", 1, dyn_zip_read, 0),
    JS_CFUNC_MAGIC_DEF("zipRead", 2, dyn_zip_read, 1),
    JS_CFUNC_DEF("zipPack", 1, dyn_zip_pack),
    JS_CFUNC_DEF("zipReadAt", 2, dyn_zip_read_at),
    JS_CFUNC_DEF("zipExtractAll", 1, dyn_zip_extract_all),
    JS_CFUNC_DEF("deflate", 1, dyn_deflate_js),
    JS_CFUNC_DEF("inflate", 1, dyn_inflate_js),
};

static int dyn_compress_init_module(JSContext* ctx, JSModuleDef* m)
{
    if (dyn_tar_stream_init(ctx) < 0)
        return -1;
    if (JS_SetModuleExportList(ctx, m, dyn_compress_funcs,
            countof(dyn_compress_funcs))
        < 0)
        return -1;
    if (dyn_register_class(ctx, m, &dyn_jsdict_class_id, &dyn_jsdict_class,
            dyn_jsdict_proto, (int)countof(dyn_jsdict_proto),
            dyn_jsdict_ctor, "Dictionary")
        < 0)
        return -1;
    return dyn_register_class(ctx, m, &dyn_compressor_class_id,
        &dyn_compressor_class, dyn_compressor_proto,
        countof(dyn_compressor_proto),
        dyn_compressor_ctor, "Compressor");
}

int js_nat_init_compress(JSContext* ctx)
{
    JSModuleDef* m = JS_NewCModule(ctx, "dyna:compress", dyn_compress_init_module);
    if (!m)
        return -1;
    if (JS_AddModuleExportList(ctx, m, dyn_compress_funcs,
            countof(dyn_compress_funcs))
        < 0)
        return -1;
    if (JS_AddModuleExport(ctx, m, "Dictionary") < 0)
        return -1;
    return JS_AddModuleExport(ctx, m, "Compressor");
}

#endif
