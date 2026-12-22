#include "dyna-nat.h"
#include "dyna-class.h"
#include "../../core/arrowk/arrowk.h"

#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_ARROW)

#ifndef countof
#define countof(x) (sizeof(x) / sizeof((x)[0]))
#endif

typedef struct {
    // table: owned by this JS ArrowTable object; freed by arrow_table_finalizer
    arrowk_table_t table;
} ArrowTableObj;

static JSClassID arrow_table_class_id;

static const char* const arrow_type_names[19] = {
    "null",
    "bool",
    "int8",
    "int16",
    "int32",
    "int64",
    "uint8",
    "uint16",
    "uint32",
    "uint64",
    "float32",
    "float64",
    "utf8",
    "large_utf8",
    "binary",
    "large_binary",
    "date32",
    "date64",
    "timestamp",
};

static const char* const arrow_type_enum_keys[19] = {
    "NULL",
    "BOOL",
    "INT8",
    "INT16",
    "INT32",
    "INT64",
    "UINT8",
    "UINT16",
    "UINT32",
    "UINT64",
    "FLOAT32",
    "FLOAT64",
    "UTF8",
    "LARGE_UTF8",
    "BINARY",
    "LARGE_BINARY",
    "DATE32",
    "DATE64",
    "TIMESTAMP",
};

static const char* const arrow_unit_names[4] = {
    "s",
    "ms",
    "us",
    "ns",
};

static const char* const arrow_from_cols_opts_keys[] = {
    "schema",
    "nulls",
};

static const char* const arrow_field_desc_keys[] = {
    "name",
    "type",
    "nullable",
    "unit",
    "timezone",
};

static const char* const arrow_to_cols_opts_keys[] = {
    "withNulls",
    "typedArrays",
};

static const char* const arrow_read_opts_keys[] = {
    "maxBytes",
};

static const char* const arrow_table_write_opts_keys[] = {
    "compression",
};

static const char* const arrow_write_opts_keys[] = {
    "compression",
    "schema",
    "nulls",
};

static JSValue arrow_throw_err(JSContext* ctx, const char* fn, arrowk_err_t err)
{
    switch (err) {
    case ARROWK_ERR_NOMEM:
        return JS_ThrowOutOfMemory(ctx);
    case ARROWK_ERR_OVERFLOW:
        return JS_ThrowRangeError(ctx, "%s: integer or buffer overflow", fn);
    case ARROWK_ERR_LIMIT:
        return JS_ThrowRangeError(ctx, "%s: limit exceeded", fn);
    case ARROWK_ERR_PROTO:
        return JS_ThrowSyntaxError(ctx, "%s: malformed Arrow IPC data", fn);
    case ARROWK_ERR_COMPRESS:
        return JS_ThrowInternalError(ctx, "%s: compression or decompression failed", fn);
    case ARROWK_ERR_UNSUP:
        return JS_ThrowTypeError(ctx, "%s: unsupported Arrow feature or codec", fn);
    case ARROWK_OK:
    case ARROWK_ERR_INVAL:
    default:
        return JS_ThrowRangeError(ctx, "%s: invalid argument or table structure", fn);
    }
}

static int arrow_get_byte_view(JSContext* ctx, JSValueConst val, const char* what,
    const uint8_t** out_ptr, size_t* out_len, JSValue* out_keep)
{
    size_t off = 0, blen = 0, bpe = 0, ablen = 0;
    uint8_t* base = NULL;
    JSValue ab = JS_UNDEFINED;

    *out_ptr = NULL;
    *out_len = 0;
    *out_keep = JS_UNDEFINED;

    if (!JS_IsObject(val) || JS_GetBufferKind(val) == JS_BUFFER_KIND_NONE) {
        JS_ThrowTypeError(ctx, "%s: expected Uint8Array, ArrayBufferView, or ArrayBuffer", what);
        return -1;
    }
    if (JS_IsSharedArrayBuffer(val)) {
        JS_ThrowTypeError(ctx, "%s: SharedArrayBuffer is not supported", what);
        return -1;
    }
    if (JS_GetBufferKind(val) == JS_BUFFER_KIND_BUFFER) {
        base = JS_GetArrayBuffer(ctx, &blen, val);
        off = 0;
        ablen = blen;
    } else {
        ab = JS_GetArrayBufferView(ctx, val, &off, &blen, &bpe);
        if (JS_IsException(ab))
            return -1;
        if (JS_IsSharedArrayBuffer(ab)) {
            JS_FreeValue(ctx, ab);
            JS_ThrowTypeError(ctx, "%s: SharedArrayBuffer is not supported", what);
            return -1;
        }
        base = JS_GetArrayBuffer(ctx, &ablen, ab);
    }
    if (!base && (blen > 0 || JS_HasException(ctx))) {
        JS_FreeValue(ctx, ab);
        if (!JS_HasException(ctx))
            JS_ThrowTypeError(ctx, "%s: detached ArrayBuffer", what);
        return -1;
    }
    if (off > ablen || blen > ablen - off) {
        JS_FreeValue(ctx, ab);
        JS_ThrowRangeError(ctx, "%s: buffer view out of bounds", what);
        return -1;
    }
    *out_ptr = blen ? (base + off) : NULL;
    *out_len = blen;
    *out_keep = ab;
    return 0;
}

static int arrow_parse_type(JSContext* ctx, JSValueConst v, const char* what, arrowk_type_t* out)
{
    const char* s;
    size_t i;

    if (!JS_IsString(v)) {
        JS_ThrowTypeError(ctx, "%s: type must be a string", what);
        return -1;
    }
    s = dyn_nat_cstring_nonul(ctx, v, what);
    if (!s)
        return -1;
    for (i = 0; i < countof(arrow_type_names); i++) {
        if (strcmp(s, arrow_type_names[i]) == 0) {
            JS_FreeCString(ctx, s);
            *out = (arrowk_type_t)i;
            return 0;
        }
    }
    JS_FreeCString(ctx, s);
    JS_ThrowRangeError(ctx, "%s: unknown ArrowType", what);
    return -1;
}

static int arrow_parse_unit(JSContext* ctx, JSValueConst v, const char* what, arrowk_time_unit_t* out)
{
    const char* s;

    if (!JS_IsString(v)) {
        JS_ThrowTypeError(ctx, "%s: unit must be a string", what);
        return -1;
    }
    s = dyn_nat_cstring_nonul(ctx, v, what);
    if (!s)
        return -1;
    if (strcmp(s, "s") == 0 || strcmp(s, "second") == 0) {
        *out = ARROWK_UNIT_SECOND;
    } else if (strcmp(s, "ms") == 0 || strcmp(s, "millisecond") == 0) {
        *out = ARROWK_UNIT_MILLISECOND;
    } else if (strcmp(s, "us") == 0 || strcmp(s, "microsecond") == 0) {
        *out = ARROWK_UNIT_MICROSECOND;
    } else if (strcmp(s, "ns") == 0 || strcmp(s, "nanosecond") == 0) {
        *out = ARROWK_UNIT_NANOSECOND;
    } else {
        JS_FreeCString(ctx, s);
        JS_ThrowRangeError(ctx, "%s: unknown timestamp unit (expected s, ms, us, or ns)", what);
        return -1;
    }
    JS_FreeCString(ctx, s);
    return 0;
}

static int arrow_parse_comp(JSContext* ctx, JSValueConst opts, const char* fn, arrowk_comp_t* out)
{
    JSValue cv;
    const char* s;

    *out = ARROWK_COMP_NONE;
    if (JS_IsUndefined(opts))
        return 0;
    cv = JS_GetPropertyStr(ctx, opts, "compression");
    if (JS_IsException(cv))
        return -1;
    if (JS_IsUndefined(cv))
        return 0;
    if (!JS_IsString(cv)) {
        JS_FreeValue(ctx, cv);
        JS_ThrowTypeError(ctx, "%s: compression must be 'none', 'lz4', or 'zstd'", fn);
        return -1;
    }
    s = dyn_nat_cstring_nonul(ctx, cv, fn);
    JS_FreeValue(ctx, cv);
    if (!s)
        return -1;
    if (strcmp(s, "none") == 0) {
        *out = ARROWK_COMP_NONE;
    } else if (strcmp(s, "lz4") == 0) {
        *out = ARROWK_COMP_LZ4_FRAME;
    } else if (strcmp(s, "zstd") == 0) {
        *out = ARROWK_COMP_ZSTD;
    } else {
        JS_FreeCString(ctx, s);
        JS_ThrowRangeError(ctx, "%s: unknown compression (expected 'none', 'lz4', or 'zstd')", fn);
        return -1;
    }
    JS_FreeCString(ctx, s);
    return 0;
}

static int arrow_parse_read_opts(JSContext* ctx, int argc, JSValueConst* argv,
    const char* fn, size_t* out_max_bytes)
{
    JSValue mv;
    double d;

    *out_max_bytes = 0;
    if (argc < 2 || JS_IsUndefined(argv[1]))
        return 0;
    if (!JS_IsObject(argv[1]) || JS_IsArray(ctx, argv[1])) {
        JS_ThrowTypeError(ctx, "%s: options must be an object", fn);
        return -1;
    }
    if (dyn_opts_strict(ctx, argv[1], arrow_read_opts_keys, (int)countof(arrow_read_opts_keys)))
        return -1;
    mv = JS_GetPropertyStr(ctx, argv[1], "maxBytes");
    if (JS_IsException(mv))
        return -1;
    if (JS_IsUndefined(mv))
        return 0;
    if (!JS_IsNumber(mv)) {
        JS_FreeValue(ctx, mv);
        JS_ThrowTypeError(ctx, "%s: maxBytes must be a positive integer", fn);
        return -1;
    }
    if (JS_ToFloat64(ctx, &d, mv) < 0) {
        JS_FreeValue(ctx, mv);
        return -1;
    }
    JS_FreeValue(ctx, mv);
    if (!isfinite(d) || d <= 0.0 || floor(d) != d || d > 9007199254740991.0) {
        JS_ThrowRangeError(ctx, "%s: maxBytes must be a positive safe integer", fn);
        return -1;
    }
    *out_max_bytes = (size_t)d;
    return 0;
}

static void arrow_table_finalizer(JSRuntime* rt, JSValue val)
{
    ArrowTableObj* obj = (ArrowTableObj*)JS_GetOpaque(val, arrow_table_class_id);

    (void)rt;
    if (!obj)
        return;
    arrowk_table_free(&obj->table);
    free(obj);
}

static const JSClassDef arrow_table_class = {
    "ArrowTable",
    .finalizer = arrow_table_finalizer,
};

static ArrowTableObj* arrow_table_get(JSContext* ctx, JSValueConst val, const char* fn)
{
    ArrowTableObj* obj = (ArrowTableObj*)JS_GetOpaque2(ctx, val, arrow_table_class_id);

    if (!obj && !JS_HasException(ctx))
        JS_ThrowTypeError(ctx, "%s: expected an ArrowTable", fn);
    return obj;
}

static JSValue arrow_table_wrap(JSContext* ctx, arrowk_table_t* tbl)
{
    ArrowTableObj* obj;
    JSValue js_obj;

    obj = (ArrowTableObj*)calloc(1, sizeof(*obj));
    if (!obj) {
        arrowk_table_free(tbl);
        return JS_ThrowOutOfMemory(ctx);
    }
    obj->table = *tbl;
    arrowk_table_init(tbl);
    js_obj = JS_NewObjectClass(ctx, (int)arrow_table_class_id);
    if (JS_IsException(js_obj)) {
        arrowk_table_free(&obj->table);
        free(obj);
        return JS_EXCEPTION;
    }
    JS_SetOpaque(js_obj, obj);
    return js_obj;
}

static JSValue arrow_table_ctor(JSContext* ctx, JSValueConst new_target,
    int argc, JSValueConst* argv)
{
    (void)new_target;
    (void)argc;
    (void)argv;
    return JS_ThrowTypeError(ctx, "ArrowTable: use fromColumns(), readIPC(), or readStream()");
}

static int arrow_ta_view_info(JSContext* ctx, JSValueConst val, const char* what,
    int* out_vtype, const uint8_t** out_ptr, size_t* out_blen, size_t* out_bpe, JSValue* out_keep)
{
    JSValue ab = JS_UNDEFINED;
    double doff = 0.0, dlen = 0.0;
    int vtype = -1;
    int vr;
    size_t ablen = 0, off, blen, bpe = 0;
    uint8_t* base;

    *out_vtype = -1;
    *out_ptr = NULL;
    *out_blen = 0;
    *out_bpe = 0;
    *out_keep = JS_UNDEFINED;

    vr = JS_GetViewInfo(ctx, val, &ab, &doff, &dlen, &vtype);
    if (vr < 0)
        return -1;
    if (vr == 0)
        return 0;
    if (JS_IsSharedArrayBuffer(ab)) {
        JS_FreeValue(ctx, ab);
        JS_ThrowTypeError(ctx, "%s: SharedArrayBuffer is not supported", what);
        return -1;
    }
    if (vtype == JS_VIEW_TYPE_DATAVIEW || vtype == JS_TYPED_ARRAY_FLOAT16) {
        JS_FreeValue(ctx, ab);
        JS_ThrowTypeError(ctx, "%s: unsupported TypedArray or DataView type", what);
        return -1;
    }
    base = JS_GetArrayBuffer(ctx, &ablen, ab);
    off = (size_t)doff;
    blen = (size_t)dlen;
    if (!base && (blen > 0 || JS_HasException(ctx))) {
        JS_FreeValue(ctx, ab);
        if (!JS_HasException(ctx))
            JS_ThrowTypeError(ctx, "%s: detached ArrayBuffer", what);
        return -1;
    }
    if (off > ablen || blen > ablen - off) {
        JS_FreeValue(ctx, ab);
        JS_ThrowRangeError(ctx, "%s: TypedArray view out of bounds", what);
        return -1;
    }
    switch (vtype) {
    case JS_TYPED_ARRAY_INT8:
    case JS_TYPED_ARRAY_UINT8:
    case JS_TYPED_ARRAY_UINT8C:
        bpe = 1;
        break;
    case JS_TYPED_ARRAY_INT16:
    case JS_TYPED_ARRAY_UINT16:
        bpe = 2;
        break;
    case JS_TYPED_ARRAY_INT32:
    case JS_TYPED_ARRAY_UINT32:
    case JS_TYPED_ARRAY_FLOAT32:
        bpe = 4;
        break;
    case JS_TYPED_ARRAY_BIG_INT64:
    case JS_TYPED_ARRAY_BIG_UINT64:
    case JS_TYPED_ARRAY_FLOAT64:
        bpe = 8;
        break;
    default:
        JS_FreeValue(ctx, ab);
        JS_ThrowTypeError(ctx, "%s: unsupported TypedArray type", what);
        return -1;
    }
    *out_vtype = vtype;
    *out_ptr = blen ? (base + off) : NULL;
    *out_blen = blen;
    *out_bpe = bpe;
    *out_keep = ab;
    return 1;
}

static int arrow_type_from_vtype(int vtype, arrowk_type_t* out)
{
    switch (vtype) {
    case JS_TYPED_ARRAY_INT8:
        *out = ARROWK_INT8;
        return 0;
    case JS_TYPED_ARRAY_UINT8:
    case JS_TYPED_ARRAY_UINT8C:
        *out = ARROWK_UINT8;
        return 0;
    case JS_TYPED_ARRAY_INT16:
        *out = ARROWK_INT16;
        return 0;
    case JS_TYPED_ARRAY_UINT16:
        *out = ARROWK_UINT16;
        return 0;
    case JS_TYPED_ARRAY_INT32:
        *out = ARROWK_INT32;
        return 0;
    case JS_TYPED_ARRAY_UINT32:
        *out = ARROWK_UINT32;
        return 0;
    case JS_TYPED_ARRAY_BIG_INT64:
        *out = ARROWK_INT64;
        return 0;
    case JS_TYPED_ARRAY_BIG_UINT64:
        *out = ARROWK_UINT64;
        return 0;
    case JS_TYPED_ARRAY_FLOAT32:
        *out = ARROWK_FLOAT32;
        return 0;
    case JS_TYPED_ARRAY_FLOAT64:
        *out = ARROWK_FLOAT64;
        return 0;
    default:
        return -1;
    }
}

static int arrow_vtype_matches_type(int vtype, arrowk_type_t type)
{
    switch (type) {
    case ARROWK_INT8:
        return vtype == JS_TYPED_ARRAY_INT8;
    case ARROWK_UINT8:
        return vtype == JS_TYPED_ARRAY_UINT8 || vtype == JS_TYPED_ARRAY_UINT8C;
    case ARROWK_INT16:
        return vtype == JS_TYPED_ARRAY_INT16;
    case ARROWK_UINT16:
        return vtype == JS_TYPED_ARRAY_UINT16;
    case ARROWK_INT32:
    case ARROWK_DATE32:
        return vtype == JS_TYPED_ARRAY_INT32;
    case ARROWK_UINT32:
        return vtype == JS_TYPED_ARRAY_UINT32;
    case ARROWK_INT64:
    case ARROWK_DATE64:
    case ARROWK_TIMESTAMP:
        return vtype == JS_TYPED_ARRAY_BIG_INT64;
    case ARROWK_UINT64:
        return vtype == JS_TYPED_ARRAY_BIG_UINT64;
    case ARROWK_FLOAT32:
        return vtype == JS_TYPED_ARRAY_FLOAT32;
    case ARROWK_FLOAT64:
        return vtype == JS_TYPED_ARRAY_FLOAT64;
    case ARROWK_NULL:
    case ARROWK_BOOL:
    case ARROWK_UTF8:
    case ARROWK_LARGE_UTF8:
    case ARROWK_BINARY:
    case ARROWK_LARGE_BINARY:
    default:
        return 0;
    }
}

static int arrow_is_dict_col(JSContext* ctx, JSValueConst v)
{
    int hc, hv;
    JSAtom ac, av;

    if (!JS_IsObject(v) || JS_IsArray(ctx, v) || JS_IsFunction(ctx, v)
        || JS_GetBufferKind(v) != JS_BUFFER_KIND_NONE)
        return 0;
    ac = JS_NewAtom(ctx, "codes");
    if (ac == JS_ATOM_NULL)
        return -1;
    hc = JS_HasProperty(ctx, v, ac);
    JS_FreeAtom(ctx, ac);
    if (hc <= 0)
        return hc;
    av = JS_NewAtom(ctx, "values");
    if (av == JS_ATOM_NULL)
        return -1;
    hv = JS_HasProperty(ctx, v, av);
    JS_FreeAtom(ctx, av);
    return hv;
}

static int arrow_get_array_len(JSContext* ctx, JSValueConst v, int64_t* out)
{
    JSValue lv = JS_GetPropertyStr(ctx, v, "length");
    double d = 0.0;

    if (JS_IsException(lv))
        return -1;
    if (JS_ToFloat64(ctx, &d, lv) < 0) {
        JS_FreeValue(ctx, lv);
        return -1;
    }
    JS_FreeValue(ctx, lv);
    if (isnan(d) || d <= 0.0) {
        *out = 0;
        return 0;
    }
    if (!isfinite(d) || d > (double)INT32_MAX) {
        JS_ThrowRangeError(ctx, "dyna:arrow: array length out of range");
        return -1;
    }
    *out = (int64_t)d;
    return 0;
}

static int arrow_infer_col_type(JSContext* ctx, JSValueConst v, const char* col_name,
    arrowk_type_t* out_type, uint64_t* out_len)
{
    int vtype = -1;
    const uint8_t* ptr = NULL;
    size_t blen = 0, bpe = 0;
    JSValue keep = JS_UNDEFINED;
    int vr;

    vr = arrow_ta_view_info(ctx, v, col_name, &vtype, &ptr, &blen, &bpe, &keep);
    if (vr < 0)
        return -1;
    if (vr > 0) {
        JS_FreeValue(ctx, keep);
        if (arrow_type_from_vtype(vtype, out_type) < 0) {
            JS_ThrowTypeError(ctx, "fromColumns: unsupported TypedArray for column '%s'", col_name);
            return -1;
        }
        *out_len = (uint64_t)(blen / bpe);
        return 0;
    }
    if (JS_IsArray(ctx, v)) {
        JSValue* fvals = NULL;
        uint32_t fcnt = 0;
        int is_fast = JS_GetFastArray(ctx, v, &fvals, &fcnt);
        int64_t len = (int64_t)fcnt, i;
        if (!is_fast && arrow_get_array_len(ctx, v, &len) < 0)
            return -1;
        *out_len = (uint64_t)len;
        *out_type = ARROWK_NULL;
        for (i = 0; i < len; i++) {
            int owned = 0;
            JSValue el;
            if (is_fast && (uint64_t)i < (uint64_t)fcnt) {
                el = fvals[i];
            } else {
                el = JS_GetPropertyUint32(ctx, v, (uint32_t)i);
                if (JS_IsException(el))
                    return -1;
                owned = 1;
            }
            if (JS_IsNull(el) || JS_IsUndefined(el)) {
                if (owned)
                    JS_FreeValue(ctx, el);
                continue;
            }
            if (JS_IsBool(el)) {
                *out_type = ARROWK_BOOL;
            } else if (JS_IsString(el)) {
                *out_type = ARROWK_UTF8;
            } else if (JS_IsNumber(el)) {
                *out_type = ARROWK_FLOAT64;
            } else if (JS_IsBigInt(ctx, el)) {
                *out_type = ARROWK_INT64;
            } else if (JS_IsObject(el) && JS_GetBufferKind(el) != JS_BUFFER_KIND_NONE) {
                if (JS_IsSharedArrayBuffer(el)) {
                    if (owned)
                        JS_FreeValue(ctx, el);
                    JS_ThrowTypeError(ctx, "fromColumns: SharedArrayBuffer is not supported");
                    return -1;
                }
                *out_type = ARROWK_BINARY;
            } else {
                if (owned)
                    JS_FreeValue(ctx, el);
                JS_ThrowTypeError(ctx, "fromColumns: cannot infer ArrowType for column '%s'", col_name);
                return -1;
            }
            if (owned)
                JS_FreeValue(ctx, el);
            break;
        }
        return 0;
    }
    vr = arrow_is_dict_col(ctx, v);
    if (vr < 0)
        return -1;
    if (vr > 0) {
        JSValue codes = JS_GetPropertyStr(ctx, v, "codes");
        if (JS_IsException(codes))
            return -1;
        vr = arrow_ta_view_info(ctx, codes, col_name, &vtype, &ptr, &blen, &bpe, &keep);
        JS_FreeValue(ctx, codes);
        if (vr < 0)
            return -1;
        if (vr == 0 || vtype != JS_TYPED_ARRAY_INT32) {
            JS_FreeValue(ctx, keep);
            JS_ThrowTypeError(ctx, "fromColumns: dictionary column '%s'.codes must be Int32Array", col_name);
            return -1;
        }
        JS_FreeValue(ctx, keep);
        *out_type = ARROWK_UTF8;
        *out_len = (uint64_t)(blen / bpe);
        return 0;
    }
    JS_ThrowTypeError(ctx, "fromColumns: column '%s' must be a TypedArray, Array, or {codes, values}", col_name);
    return -1;
}

typedef struct {
    uint8_t* data;
    size_t len;
    size_t cap;
} ArrowBuf;

static int arrow_buf_append(ArrowBuf* b, const void* src, size_t n)
{
    size_t need, ncap;
    uint8_t* tmp;

    if (n == 0)
        return 0;
    if (n > SIZE_MAX - b->len)
        return -1;
    need = b->len + n;
    if (need > b->cap) {
        ncap = b->cap ? b->cap : 64u;
        while (ncap < need) {
            if (ncap > SIZE_MAX / 2u) {
                ncap = need;
                break;
            }
            ncap *= 2u;
        }
        tmp = (uint8_t*)realloc(b->data, ncap);
        if (!tmp)
            return -1;
        b->data = tmp;
        b->cap = ncap;
    }
    memcpy(b->data + b->len, src, n);
    b->len += n;
    return 0;
}

static int arrow_ensure_validity(arrowk_array_t* arr, uint64_t nrows)
{
    size_t vb;

    if (arr->validity)
        return 0;
    vb = arrowk_bitmap_bytes(nrows);
    if (vb == 0)
        return 0;
    arr->validity = (uint8_t*)malloc(vb);
    if (!arr->validity)
        return -1;
    memset(arr->validity, 0xff, vb);
    if ((nrows & 7u) != 0u)
        arr->validity[vb - 1u] = (uint8_t)((1u << (nrows & 7u)) - 1u);
    arr->validity_bytes = vb;
    return 0;
}

static int arrow_apply_nulls_opt(JSContext* ctx, JSValueConst nulls_obj, const char* col_name,
    arrowk_array_t* arr, uint64_t nrows)
{
    JSValue nv;
    const uint8_t* ptr = NULL;
    size_t len = 0, vb;
    JSValue keep = JS_UNDEFINED;
    size_t i;

    if (JS_IsUndefined(nulls_obj))
        return 0;
    nv = JS_GetPropertyStr(ctx, nulls_obj, col_name);
    if (JS_IsException(nv))
        return -1;
    if (JS_IsUndefined(nv))
        return 0;
    if (arrow_get_byte_view(ctx, nv, "fromColumns(nulls)", &ptr, &len, &keep) < 0) {
        JS_FreeValue(ctx, nv);
        return -1;
    }
    vb = arrowk_bitmap_bytes(nrows);
    if (len < vb) {
        JS_FreeValue(ctx, keep);
        JS_FreeValue(ctx, nv);
        JS_ThrowRangeError(ctx, "fromColumns: nulls bitmap for '%s' is too short (%zu < %zu)",
            col_name, len, vb);
        return -1;
    }
    if (vb > 0) {
        if (!arr->validity) {
            arr->validity = (uint8_t*)malloc(vb);
            if (!arr->validity) {
                JS_FreeValue(ctx, keep);
                JS_FreeValue(ctx, nv);
                JS_ThrowOutOfMemory(ctx);
                return -1;
            }
            memcpy(arr->validity, ptr, vb);
            arr->validity_bytes = vb;
        } else {
            for (i = 0; i < vb; i++)
                arr->validity[i] &= ptr[i];
        }
        if ((nrows & 7u) != 0u)
            arr->validity[vb - 1u] &= (uint8_t)((1u << (nrows & 7u)) - 1u);
        arr->null_count = arrowk_bitmap_count_nulls(arr->validity, nrows);
    }
    JS_FreeValue(ctx, keep);
    JS_FreeValue(ctx, nv);
    return 0;
}

static int arrow_to_i64_elem(JSContext* ctx, JSValueConst el, const char* col_name, int64_t* out)
{
    if (JS_IsBigInt(ctx, el)) {
        int64_t iv = 0;
        JSValue back;
        int same;
        if (JS_ToBigInt64(ctx, &iv, el) < 0)
            return -1;
        back = JS_NewBigInt64(ctx, iv);
        if (JS_IsException(back))
            return -1;
        same = JS_StrictEq(ctx, back, el);
        JS_FreeValue(ctx, back);
        if (!same) {
            JS_ThrowRangeError(ctx, "fromColumns: bigint out of int64 range in '%s'", col_name);
            return -1;
        }
        *out = iv;
        return 0;
    }
    if (JS_IsNumber(el)) {
        double d;
        if (JS_ToFloat64(ctx, &d, el) < 0)
            return -1;
        if (!isfinite(d) || d < -9223372036854775808.0 || d >= 9223372036854775808.0) {
            JS_ThrowRangeError(ctx, "fromColumns: integer out of int64 range in '%s'", col_name);
            return -1;
        }
        *out = (int64_t)d;
        return 0;
    }
    JS_ThrowTypeError(ctx, "fromColumns: expected bigint or number in '%s'", col_name);
    return -1;
}

static int arrow_to_u64_elem(JSContext* ctx, JSValueConst el, const char* col_name, uint64_t* out)
{
    if (JS_IsBigInt(ctx, el)) {
        int64_t iv = 0;
        JSValue back;
        int same;
        if (JS_ToBigInt64(ctx, &iv, el) < 0)
            return -1;
        back = JS_NewBigUint64(ctx, (uint64_t)iv);
        if (JS_IsException(back))
            return -1;
        same = JS_StrictEq(ctx, back, el);
        JS_FreeValue(ctx, back);
        if (!same) {
            JS_ThrowRangeError(ctx, "fromColumns: bigint out of uint64 range in '%s'", col_name);
            return -1;
        }
        *out = (uint64_t)iv;
        return 0;
    }
    if (JS_IsNumber(el)) {
        double d;
        if (JS_ToFloat64(ctx, &d, el) < 0)
            return -1;
        if (!isfinite(d) || d < 0.0 || d >= 18446744073709551616.0) {
            JS_ThrowRangeError(ctx, "fromColumns: integer out of uint64 range in '%s'", col_name);
            return -1;
        }
        *out = (uint64_t)d;
        return 0;
    }
    JS_ThrowTypeError(ctx, "fromColumns: expected bigint or number in '%s'", col_name);
    return -1;
}

static int arrow_fill_dict_utf8(JSContext* ctx, JSValueConst v, const char* col_name,
    uint64_t nrows, int is_large, arrowk_array_t* arr)
{
    JSValue codes_v = JS_UNDEFINED, vals_v = JS_UNDEFINED, keep = JS_UNDEFINED;
    const uint8_t* ptr = NULL;
    size_t blen = 0, bpe = 0;
    int vtype = -1, vr;
    int64_t nvals = 0, i;
    int32_t* codes = NULL;
    ArrowBuf data = { NULL, 0, 0 };
    uint8_t* offs = NULL;
    size_t elem_off_sz = is_large ? sizeof(int64_t) : sizeof(int32_t);
    size_t off_sz;
    int32_t* o32 = NULL;
    int64_t* o64 = NULL;

    codes_v = JS_GetPropertyStr(ctx, v, "codes");
    if (JS_IsException(codes_v))
        return -1;
    vals_v = JS_GetPropertyStr(ctx, v, "values");
    if (JS_IsException(vals_v)) {
        JS_FreeValue(ctx, codes_v);
        return -1;
    }
    vr = arrow_ta_view_info(ctx, codes_v, col_name, &vtype, &ptr, &blen, &bpe, &keep);
    JS_FreeValue(ctx, codes_v);
    if (vr < 0) {
        JS_FreeValue(ctx, vals_v);
        return -1;
    }
    if (vr == 0 || vtype != JS_TYPED_ARRAY_INT32) {
        JS_FreeValue(ctx, keep);
        JS_FreeValue(ctx, vals_v);
        JS_ThrowTypeError(ctx, "fromColumns: dictionary '%s'.codes must be Int32Array", col_name);
        return -1;
    }
    if ((uint64_t)(blen / bpe) != nrows) {
        JS_FreeValue(ctx, keep);
        JS_FreeValue(ctx, vals_v);
        JS_ThrowRangeError(ctx, "fromColumns: column '%s' length mismatch", col_name);
        return -1;
    }
    if (nrows > (uint64_t)(SIZE_MAX / elem_off_sz) - 1u) {
        JS_FreeValue(ctx, keep);
        JS_FreeValue(ctx, vals_v);
        JS_ThrowRangeError(ctx, "fromColumns: column '%s' length overflow", col_name);
        return -1;
    }
    if (blen > 0) {
        // Owned copy prevents UAF if a hostile vals_v getter detaches codes.buffer.
        codes = (int32_t*)malloc(blen);
        if (!codes) {
            JS_FreeValue(ctx, keep);
            JS_FreeValue(ctx, vals_v);
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        memcpy(codes, ptr, blen);
    }
    JS_FreeValue(ctx, keep);
    keep = JS_UNDEFINED;

    if (!JS_IsArray(ctx, vals_v) || arrow_get_array_len(ctx, vals_v, &nvals) < 0) {
        free(codes);
        JS_FreeValue(ctx, vals_v);
        if (!JS_HasException(ctx))
            JS_ThrowTypeError(ctx, "fromColumns: dictionary '%s'.values must be string[]", col_name);
        return -1;
    }
    off_sz = (size_t)(nrows + 1u) * elem_off_sz;
    offs = (uint8_t*)calloc(1, off_sz);
    if (!offs) {
        free(codes);
        JS_FreeValue(ctx, vals_v);
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    if (is_large)
        o64 = (int64_t*)(void*)offs;
    else
        o32 = (int32_t*)(void*)offs;

    for (i = 0; i < (int64_t)nrows; i++) {
        int32_t c = codes[i];
        if (c < 0) {
            if (arrow_ensure_validity(arr, nrows) < 0) {
                JS_ThrowOutOfMemory(ctx);
                goto fail;
            }
            arrowk_bitmap_set(arr->validity, (uint64_t)i, 0);
            arr->null_count++;
        } else {
            JSValue sv;
            const char* s;
            size_t slen = 0;
            if ((int64_t)c >= nvals) {
                JS_ThrowRangeError(ctx, "fromColumns: dictionary code out of bounds in '%s'", col_name);
                goto fail;
            }
            sv = JS_GetPropertyUint32(ctx, vals_v, (uint32_t)c);
            if (JS_IsException(sv))
                goto fail;
            if (!JS_IsString(sv)) {
                JS_FreeValue(ctx, sv);
                JS_ThrowTypeError(ctx, "fromColumns: dictionary '%s'.values must contain strings", col_name);
                goto fail;
            }
            s = JS_ToCStringLen(ctx, &slen, sv);
            JS_FreeValue(ctx, sv);
            if (!s)
                goto fail;
            if (!is_large && (slen > (size_t)INT32_MAX || data.len > (size_t)INT32_MAX - slen)) {
                JS_FreeCString(ctx, s);
                JS_ThrowRangeError(ctx, "fromColumns: utf8 column '%s' exceeds 32-bit offset limit", col_name);
                goto fail;
            }
            if (arrow_buf_append(&data, s, slen) < 0) {
                JS_FreeCString(ctx, s);
                JS_ThrowOutOfMemory(ctx);
                goto fail;
            }
            JS_FreeCString(ctx, s);
        }
        if (is_large)
            o64[i + 1] = (int64_t)data.len;
        else
            o32[i + 1] = (int32_t)data.len;
    }
    arr->offsets = offs;
    arr->offsets_bytes = off_sz;
    arr->values = data.data;
    arr->values_bytes = data.len;
    free(codes);
    JS_FreeValue(ctx, vals_v);
    return 0;

fail:
    free(codes);
    free(offs);
    free(data.data);
    JS_FreeValue(ctx, vals_v);
    return -1;
}

static int arrow_fill_varlen_array(JSContext* ctx, JSValueConst v, const char* col_name,
    uint64_t nrows, int is_utf8, int is_large, arrowk_array_t* arr)
{
    ArrowBuf data = { NULL, 0, 0 };
    uint8_t* offs = NULL;
    size_t elem_off_sz = is_large ? sizeof(int64_t) : sizeof(int32_t);
    size_t off_sz;
    int32_t* o32 = NULL;
    int64_t* o64 = NULL;
    uint64_t i;
    uint64_t nulls = 0;
    JSValue* fvals = NULL;
    uint32_t fcnt = 0;
    int is_fast = JS_GetFastArray(ctx, v, &fvals, &fcnt);

    if (nrows > (uint64_t)(SIZE_MAX / elem_off_sz) - 1u) {
        JS_ThrowRangeError(ctx, "fromColumns: column '%s' length overflow", col_name);
        return -1;
    }
    off_sz = (size_t)(nrows + 1u) * elem_off_sz;
    offs = (uint8_t*)calloc(1, off_sz);
    if (!offs) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    if (is_large)
        o64 = (int64_t*)(void*)offs;
    else
        o32 = (int32_t*)(void*)offs;

    for (i = 0; i < nrows; i++) {
        int owned = 0;
        JSValue el;
        if (is_fast && JS_GetFastArray(ctx, v, &fvals, &fcnt) && i < (uint64_t)fcnt) {
            el = fvals[i];
        } else {
            el = JS_GetPropertyUint32(ctx, v, (uint32_t)i);
            if (JS_IsException(el))
                goto fail;
            owned = 1;
        }
        if (JS_IsNull(el) || JS_IsUndefined(el)) {
            if (owned)
                JS_FreeValue(ctx, el);
            if (arrow_ensure_validity(arr, nrows) < 0) {
                JS_ThrowOutOfMemory(ctx);
                goto fail;
            }
            arrowk_bitmap_set(arr->validity, i, 0);
            nulls++;
        } else if (is_utf8) {
            const char* s;
            size_t slen = 0;
            if (!JS_IsString(el)) {
                if (owned)
                    JS_FreeValue(ctx, el);
                JS_ThrowTypeError(ctx, "fromColumns: expected string or null in '%s'", col_name);
                goto fail;
            }
            s = JS_ToCStringLen(ctx, &slen, el);
            if (owned)
                JS_FreeValue(ctx, el);
            if (!s)
                goto fail;
            if (!is_large && (slen > (size_t)INT32_MAX || data.len > (size_t)INT32_MAX - slen)) {
                JS_FreeCString(ctx, s);
                JS_ThrowRangeError(ctx, "fromColumns: utf8 column '%s' exceeds 32-bit offset limit", col_name);
                goto fail;
            }
            if (arrow_buf_append(&data, s, slen) < 0) {
                JS_FreeCString(ctx, s);
                JS_ThrowOutOfMemory(ctx);
                goto fail;
            }
            JS_FreeCString(ctx, s);
        } else {
            const uint8_t* ptr = NULL;
            size_t blen = 0;
            JSValue keep = JS_UNDEFINED;
            if (arrow_get_byte_view(ctx, el, col_name, &ptr, &blen, &keep) < 0) {
                if (owned)
                    JS_FreeValue(ctx, el);
                goto fail;
            }
            if (!is_large && (blen > (size_t)INT32_MAX || data.len > (size_t)INT32_MAX - blen)) {
                JS_FreeValue(ctx, keep);
                if (owned)
                    JS_FreeValue(ctx, el);
                JS_ThrowRangeError(ctx, "fromColumns: binary column '%s' exceeds 32-bit offset limit", col_name);
                goto fail;
            }
            if (arrow_buf_append(&data, ptr, blen) < 0) {
                JS_FreeValue(ctx, keep);
                if (owned)
                    JS_FreeValue(ctx, el);
                JS_ThrowOutOfMemory(ctx);
                goto fail;
            }
            JS_FreeValue(ctx, keep);
            if (owned)
                JS_FreeValue(ctx, el);
        }
        if (is_large)
            o64[i + 1u] = (int64_t)data.len;
        else
            o32[i + 1u] = (int32_t)data.len;
    }
    arr->null_count = nulls;
    arr->offsets = offs;
    arr->offsets_bytes = off_sz;
    arr->values = data.data;
    arr->values_bytes = data.len;
    return 0;

fail:
    free(offs);
    free(data.data);
    return -1;
}

static int arrow_fill_bool_array(JSContext* ctx, JSValueConst v, const char* col_name,
    uint64_t nrows, arrowk_array_t* arr)
{
    size_t bb = arrowk_bitmap_bytes(nrows);
    uint8_t* bits = NULL;
    uint64_t i;
    uint64_t nulls = 0;
    JSValue* fvals = NULL;
    uint32_t fcnt = 0;
    int is_fast = JS_GetFastArray(ctx, v, &fvals, &fcnt);

    if (bb > 0) {
        bits = (uint8_t*)calloc(1, bb);
        if (!bits) {
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
    }
    for (i = 0; i < nrows; i++) {
        int owned = 0;
        JSValue el;
        if (is_fast && i < (uint64_t)fcnt) {
            el = fvals[i];
        } else {
            el = JS_GetPropertyUint32(ctx, v, (uint32_t)i);
            if (JS_IsException(el)) {
                free(bits);
                return -1;
            }
            owned = 1;
        }
        if (JS_IsNull(el) || JS_IsUndefined(el)) {
            if (owned)
                JS_FreeValue(ctx, el);
            if (arrow_ensure_validity(arr, nrows) < 0) {
                free(bits);
                JS_ThrowOutOfMemory(ctx);
                return -1;
            }
            arrowk_bitmap_set(arr->validity, i, 0);
            nulls++;
        } else if (JS_IsBool(el)) {
            if (JS_ToBool(ctx, el))
                arrowk_bitmap_set(bits, i, 1);
            if (owned)
                JS_FreeValue(ctx, el);
        } else {
            if (owned)
                JS_FreeValue(ctx, el);
            free(bits);
            JS_ThrowTypeError(ctx, "fromColumns: expected boolean or null in '%s'", col_name);
            return -1;
        }
    }
    arr->null_count = nulls;
    arr->values = bits;
    arr->values_bytes = bb;
    return 0;
}

static int arrow_fill_fixed_from_js_array(JSContext* ctx, JSValueConst v, const char* col_name,
    arrowk_type_t type, uint64_t nrows, arrowk_array_t* arr)
{
    size_t esz = arrowk_type_fixed_size(type);
    size_t nb;
    uint8_t* vals = NULL;
    uint64_t i;
    uint64_t nulls = 0;
    JSValue* fvals = NULL;
    uint32_t fcnt = 0;
    int is_fast = JS_GetFastArray(ctx, v, &fvals, &fcnt);

    if (esz == 0)
        return -1;
    if (nrows == 0) {
        arr->values = NULL;
        arr->values_bytes = 0;
        arr->null_count = 0;
        return 0;
    }
    if (nrows > (uint64_t)(SIZE_MAX / esz)) {
        JS_ThrowRangeError(ctx, "fromColumns: column '%s' size overflow", col_name);
        return -1;
    }
    nb = (size_t)nrows * esz;
    vals = (uint8_t*)calloc(1, nb);
    if (!vals) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    arr->values = vals;
    arr->values_bytes = nb;

#define ARROW_GET_ELEM(el_var, owned_var) \
    do { \
        owned_var = 0; \
        if (is_fast && i < (uint64_t)fcnt) { \
            el_var = fvals[i]; \
        } else { \
            el_var = JS_GetPropertyUint32(ctx, v, (uint32_t)i); \
            if (JS_IsException(el_var)) \
                return -1; \
            owned_var = 1; \
        } \
    } while (0)

    if (type == ARROWK_FLOAT64) {
        double* dst = (double*)(void*)vals;
        for (i = 0; i < nrows; i++) {
            int owned;
            JSValue el;
            ARROW_GET_ELEM(el, owned);
            if (JS_IsNull(el) || JS_IsUndefined(el)) {
                if (owned)
                    JS_FreeValue(ctx, el);
                if (arrow_ensure_validity(arr, nrows) < 0) {
                    JS_ThrowOutOfMemory(ctx);
                    return -1;
                }
                arrowk_bitmap_set(arr->validity, i, 0);
                nulls++;
            } else if (JS_IsNumber(el)) {
                double d = 0.0;
                if (JS_ToFloat64(ctx, &d, el) < 0) {
                    if (owned)
                        JS_FreeValue(ctx, el);
                    return -1;
                }
                if (owned)
                    JS_FreeValue(ctx, el);
                dst[i] = d;
            } else {
                if (owned)
                    JS_FreeValue(ctx, el);
                JS_ThrowTypeError(ctx, "fromColumns: expected number or null in '%s'", col_name);
                return -1;
            }
        }
        arr->null_count = nulls;
        return 0;
    }

    if (type == ARROWK_FLOAT32) {
        float* dst = (float*)(void*)vals;
        for (i = 0; i < nrows; i++) {
            int owned;
            JSValue el;
            ARROW_GET_ELEM(el, owned);
            if (JS_IsNull(el) || JS_IsUndefined(el)) {
                if (owned)
                    JS_FreeValue(ctx, el);
                if (arrow_ensure_validity(arr, nrows) < 0) {
                    JS_ThrowOutOfMemory(ctx);
                    return -1;
                }
                arrowk_bitmap_set(arr->validity, i, 0);
                nulls++;
            } else if (JS_IsNumber(el)) {
                double d = 0.0;
                if (JS_ToFloat64(ctx, &d, el) < 0) {
                    if (owned)
                        JS_FreeValue(ctx, el);
                    return -1;
                }
                if (owned)
                    JS_FreeValue(ctx, el);
                dst[i] = (float)d;
            } else {
                if (owned)
                    JS_FreeValue(ctx, el);
                JS_ThrowTypeError(ctx, "fromColumns: expected number or null in '%s'", col_name);
                return -1;
            }
        }
        arr->null_count = nulls;
        return 0;
    }

    if (type == ARROWK_INT64 || type == ARROWK_DATE64 || type == ARROWK_TIMESTAMP) {
        int64_t* dst = (int64_t*)(void*)vals;
        for (i = 0; i < nrows; i++) {
            int owned;
            JSValue el;
            ARROW_GET_ELEM(el, owned);
            if (JS_IsNull(el) || JS_IsUndefined(el)) {
                if (owned)
                    JS_FreeValue(ctx, el);
                if (arrow_ensure_validity(arr, nrows) < 0) {
                    JS_ThrowOutOfMemory(ctx);
                    return -1;
                }
                arrowk_bitmap_set(arr->validity, i, 0);
                nulls++;
            } else {
                int64_t iv = 0;
                int rc = arrow_to_i64_elem(ctx, el, col_name, &iv);
                if (owned)
                    JS_FreeValue(ctx, el);
                if (rc < 0)
                    return -1;
                dst[i] = iv;
            }
        }
        arr->null_count = nulls;
        return 0;
    }

    if (type == ARROWK_UINT64) {
        uint64_t* dst = (uint64_t*)(void*)vals;
        for (i = 0; i < nrows; i++) {
            int owned;
            JSValue el;
            ARROW_GET_ELEM(el, owned);
            if (JS_IsNull(el) || JS_IsUndefined(el)) {
                if (owned)
                    JS_FreeValue(ctx, el);
                if (arrow_ensure_validity(arr, nrows) < 0) {
                    JS_ThrowOutOfMemory(ctx);
                    return -1;
                }
                arrowk_bitmap_set(arr->validity, i, 0);
                nulls++;
            } else {
                uint64_t uv = 0;
                int rc = arrow_to_u64_elem(ctx, el, col_name, &uv);
                if (owned)
                    JS_FreeValue(ctx, el);
                if (rc < 0)
                    return -1;
                dst[i] = uv;
            }
        }
        arr->null_count = nulls;
        return 0;
    }

    if (type == ARROWK_INT32 || type == ARROWK_DATE32) {
        int32_t* dst = (int32_t*)(void*)vals;
        for (i = 0; i < nrows; i++) {
            int owned;
            JSValue el;
            ARROW_GET_ELEM(el, owned);
            if (JS_IsNull(el) || JS_IsUndefined(el)) {
                if (owned)
                    JS_FreeValue(ctx, el);
                if (arrow_ensure_validity(arr, nrows) < 0) {
                    JS_ThrowOutOfMemory(ctx);
                    return -1;
                }
                arrowk_bitmap_set(arr->validity, i, 0);
                nulls++;
            } else if (JS_IsNumber(el)) {
                int32_t iv = 0;
                if (JS_ToInt32(ctx, &iv, el) < 0) {
                    if (owned)
                        JS_FreeValue(ctx, el);
                    return -1;
                }
                if (owned)
                    JS_FreeValue(ctx, el);
                dst[i] = iv;
            } else {
                if (owned)
                    JS_FreeValue(ctx, el);
                JS_ThrowTypeError(ctx, "fromColumns: expected number or null in '%s'", col_name);
                return -1;
            }
        }
        arr->null_count = nulls;
        return 0;
    }

    if (type == ARROWK_UINT32) {
        uint32_t* dst = (uint32_t*)(void*)vals;
        for (i = 0; i < nrows; i++) {
            int owned;
            JSValue el;
            ARROW_GET_ELEM(el, owned);
            if (JS_IsNull(el) || JS_IsUndefined(el)) {
                if (owned)
                    JS_FreeValue(ctx, el);
                if (arrow_ensure_validity(arr, nrows) < 0) {
                    JS_ThrowOutOfMemory(ctx);
                    return -1;
                }
                arrowk_bitmap_set(arr->validity, i, 0);
                nulls++;
            } else if (JS_IsNumber(el)) {
                uint32_t uv = 0;
                if (JS_ToUint32(ctx, &uv, el) < 0) {
                    if (owned)
                        JS_FreeValue(ctx, el);
                    return -1;
                }
                if (owned)
                    JS_FreeValue(ctx, el);
                dst[i] = uv;
            } else {
                if (owned)
                    JS_FreeValue(ctx, el);
                JS_ThrowTypeError(ctx, "fromColumns: expected number or null in '%s'", col_name);
                return -1;
            }
        }
        arr->null_count = nulls;
        return 0;
    }

    if (type == ARROWK_INT16) {
        int16_t* dst = (int16_t*)(void*)vals;
        for (i = 0; i < nrows; i++) {
            int owned;
            JSValue el;
            ARROW_GET_ELEM(el, owned);
            if (JS_IsNull(el) || JS_IsUndefined(el)) {
                if (owned)
                    JS_FreeValue(ctx, el);
                if (arrow_ensure_validity(arr, nrows) < 0) {
                    JS_ThrowOutOfMemory(ctx);
                    return -1;
                }
                arrowk_bitmap_set(arr->validity, i, 0);
                nulls++;
            } else if (JS_IsNumber(el)) {
                int32_t iv = 0;
                if (JS_ToInt32(ctx, &iv, el) < 0) {
                    if (owned)
                        JS_FreeValue(ctx, el);
                    return -1;
                }
                if (owned)
                    JS_FreeValue(ctx, el);
                dst[i] = (int16_t)iv;
            } else {
                if (owned)
                    JS_FreeValue(ctx, el);
                JS_ThrowTypeError(ctx, "fromColumns: expected number or null in '%s'", col_name);
                return -1;
            }
        }
        arr->null_count = nulls;
        return 0;
    }

    if (type == ARROWK_UINT16) {
        uint16_t* dst = (uint16_t*)(void*)vals;
        for (i = 0; i < nrows; i++) {
            int owned;
            JSValue el;
            ARROW_GET_ELEM(el, owned);
            if (JS_IsNull(el) || JS_IsUndefined(el)) {
                if (owned)
                    JS_FreeValue(ctx, el);
                if (arrow_ensure_validity(arr, nrows) < 0) {
                    JS_ThrowOutOfMemory(ctx);
                    return -1;
                }
                arrowk_bitmap_set(arr->validity, i, 0);
                nulls++;
            } else if (JS_IsNumber(el)) {
                uint32_t uv = 0;
                if (JS_ToUint32(ctx, &uv, el) < 0) {
                    if (owned)
                        JS_FreeValue(ctx, el);
                    return -1;
                }
                if (owned)
                    JS_FreeValue(ctx, el);
                dst[i] = (uint16_t)uv;
            } else {
                if (owned)
                    JS_FreeValue(ctx, el);
                JS_ThrowTypeError(ctx, "fromColumns: expected number or null in '%s'", col_name);
                return -1;
            }
        }
        arr->null_count = nulls;
        return 0;
    }

    if (type == ARROWK_INT8) {
        int8_t* dst = (int8_t*)vals;
        for (i = 0; i < nrows; i++) {
            int owned;
            JSValue el;
            ARROW_GET_ELEM(el, owned);
            if (JS_IsNull(el) || JS_IsUndefined(el)) {
                if (owned)
                    JS_FreeValue(ctx, el);
                if (arrow_ensure_validity(arr, nrows) < 0) {
                    JS_ThrowOutOfMemory(ctx);
                    return -1;
                }
                arrowk_bitmap_set(arr->validity, i, 0);
                nulls++;
            } else if (JS_IsNumber(el)) {
                int32_t iv = 0;
                if (JS_ToInt32(ctx, &iv, el) < 0) {
                    if (owned)
                        JS_FreeValue(ctx, el);
                    return -1;
                }
                if (owned)
                    JS_FreeValue(ctx, el);
                dst[i] = (int8_t)iv;
            } else {
                if (owned)
                    JS_FreeValue(ctx, el);
                JS_ThrowTypeError(ctx, "fromColumns: expected number or null in '%s'", col_name);
                return -1;
            }
        }
        arr->null_count = nulls;
        return 0;
    }

    {
        uint8_t* dst = vals;
        for (i = 0; i < nrows; i++) {
            int owned;
            JSValue el;
            ARROW_GET_ELEM(el, owned);
            if (JS_IsNull(el) || JS_IsUndefined(el)) {
                if (owned)
                    JS_FreeValue(ctx, el);
                if (arrow_ensure_validity(arr, nrows) < 0) {
                    JS_ThrowOutOfMemory(ctx);
                    return -1;
                }
                arrowk_bitmap_set(arr->validity, i, 0);
                nulls++;
            } else if (JS_IsNumber(el)) {
                uint32_t uv = 0;
                if (JS_ToUint32(ctx, &uv, el) < 0) {
                    if (owned)
                        JS_FreeValue(ctx, el);
                    return -1;
                }
                if (owned)
                    JS_FreeValue(ctx, el);
                dst[i] = (uint8_t)uv;
            } else {
                if (owned)
                    JS_FreeValue(ctx, el);
                JS_ThrowTypeError(ctx, "fromColumns: expected number or null in '%s'", col_name);
                return -1;
            }
        }
    }
#undef ARROW_GET_ELEM
    arr->null_count = nulls;
    return 0;
}

static int arrow_fill_column(JSContext* ctx, JSValueConst v, const arrowk_field_t* field,
    uint64_t nrows, JSValueConst nulls_obj, arrowk_array_t* arr)
{
    int vtype = -1, vr;
    const uint8_t* ptr = NULL;
    size_t blen = 0, bpe = 0;
    JSValue keep = JS_UNDEFINED;

    arr->type = field->type;
    arr->len = nrows;

    if (field->type == ARROWK_NULL) {
        arr->null_count = nrows;
        if (JS_IsArray(ctx, v)) {
            JSValue* fvals = NULL;
            uint32_t fcnt = 0;
            int is_fast = JS_GetFastArray(ctx, v, &fvals, &fcnt);
            int64_t len = (int64_t)fcnt;
            if (!is_fast && arrow_get_array_len(ctx, v, &len) < 0)
                return -1;
            if ((uint64_t)len != nrows) {
                JS_ThrowRangeError(ctx, "fromColumns: column '%s' length mismatch", field->name);
                return -1;
            }
            for (int64_t i = 0; i < len; i++) {
                int owned = 0;
                JSValue el;
                if (is_fast && (uint64_t)i < (uint64_t)fcnt) {
                    el = fvals[i];
                } else {
                    el = JS_GetPropertyUint32(ctx, v, (uint32_t)i);
                    if (JS_IsException(el))
                        return -1;
                    owned = 1;
                }
                if (!JS_IsNull(el) && !JS_IsUndefined(el)) {
                    if (owned)
                        JS_FreeValue(ctx, el);
                    JS_ThrowTypeError(ctx, "fromColumns: null column '%s' contains non-null value", field->name);
                    return -1;
                }
                if (owned)
                    JS_FreeValue(ctx, el);
            }
        } else {
            JS_ThrowTypeError(ctx, "fromColumns: null column '%s' must be an Array", field->name);
            return -1;
        }
        return 0;
    }

    vr = arrow_ta_view_info(ctx, v, field->name, &vtype, &ptr, &blen, &bpe, &keep);
    if (vr < 0)
        return -1;
    if (vr > 0) {
        if (!arrow_vtype_matches_type(vtype, field->type)) {
            JS_FreeValue(ctx, keep);
            JS_ThrowTypeError(ctx, "fromColumns: TypedArray type mismatch for column '%s'", field->name);
            return -1;
        }
        if ((uint64_t)(blen / bpe) != nrows) {
            JS_FreeValue(ctx, keep);
            JS_ThrowRangeError(ctx, "fromColumns: column '%s' length mismatch", field->name);
            return -1;
        }
        if (blen > 0) {
            arr->values = (uint8_t*)malloc(blen);
            if (!arr->values) {
                JS_FreeValue(ctx, keep);
                JS_ThrowOutOfMemory(ctx);
                return -1;
            }
            memcpy(arr->values, ptr, blen);
            arr->values_bytes = blen;
        }
        JS_FreeValue(ctx, keep);
    } else if (JS_IsArray(ctx, v)) {
        int64_t len = 0;
        if (arrow_get_array_len(ctx, v, &len) < 0)
            return -1;
        if ((uint64_t)len != nrows) {
            JS_ThrowRangeError(ctx, "fromColumns: column '%s' length mismatch", field->name);
            return -1;
        }
        if (field->type == ARROWK_BOOL) {
            if (arrow_fill_bool_array(ctx, v, field->name, nrows, arr) < 0)
                return -1;
        } else if (arrowk_type_is_varlen(field->type)) {
            int is_utf8 = (field->type == ARROWK_UTF8 || field->type == ARROWK_LARGE_UTF8);
            int is_large = arrowk_type_is_large_varlen(field->type);
            if (arrow_fill_varlen_array(ctx, v, field->name, nrows, is_utf8, is_large, arr) < 0)
                return -1;
        } else {
            if (arrow_fill_fixed_from_js_array(ctx, v, field->name, field->type, nrows, arr) < 0)
                return -1;
        }
    } else {
        vr = arrow_is_dict_col(ctx, v);
        if (vr < 0)
            return -1;
        if (vr > 0 && (field->type == ARROWK_UTF8 || field->type == ARROWK_LARGE_UTF8)) {
            int is_large = (field->type == ARROWK_LARGE_UTF8);
            if (arrow_fill_dict_utf8(ctx, v, field->name, nrows, is_large, arr) < 0)
                return -1;
        } else {
            JS_ThrowTypeError(ctx, "fromColumns: unsupported value for column '%s'", field->name);
            return -1;
        }
    }

    if (arrow_apply_nulls_opt(ctx, nulls_obj, field->name, arr, nrows) < 0)
        return -1;
    if (!field->nullable && arr->null_count > 0) {
        JS_ThrowTypeError(ctx, "fromColumns: column '%s' is non-nullable but contains nulls", field->name);
        return -1;
    }
    return 0;
}

static int arrow_parse_schema_opt(JSContext* ctx, JSValueConst schema_val, arrowk_schema_t* out)
{
    JSValue* fvals = NULL;
    uint32_t fcnt = 0;
    int is_fast;
    int64_t len = 0, i;

    if (!JS_IsArray(ctx, schema_val)) {
        JS_ThrowTypeError(ctx, "fromColumns: schema must be an Array");
        return -1;
    }
    is_fast = JS_GetFastArray(ctx, schema_val, &fvals, &fcnt);
    if (is_fast) {
        len = (int64_t)fcnt;
    } else if (arrow_get_array_len(ctx, schema_val, &len) < 0) {
        return -1;
    }
    if (len > (int64_t)ARROWK_MAX_FIELDS) {
        JS_ThrowRangeError(ctx, "fromColumns: too many schema fields");
        return -1;
    }
    for (i = 0; i < len; i++) {
        JSValue fd = (is_fast && JS_GetFastArray(ctx, schema_val, &fvals, &fcnt) && (uint64_t)i < (uint64_t)fcnt)
            ? JS_DupValue(ctx, fvals[i])
            : JS_GetPropertyUint32(ctx, schema_val, (uint32_t)i);
        JSValue nv = JS_UNDEFINED, tv = JS_UNDEFINED, nulv = JS_UNDEFINED;
        JSValue uv = JS_UNDEFINED, tzv = JS_UNDEFINED;
        const char* name = NULL;
        const char* tz = NULL;
        arrowk_type_t type = ARROWK_NULL;
        arrowk_time_unit_t unit = ARROWK_UNIT_MICROSECOND;
        int nullable = 1;
        arrowk_err_t err;

        if (JS_IsException(fd))
            return -1;
        if (!JS_IsObject(fd) || JS_IsArray(ctx, fd)) {
            JS_FreeValue(ctx, fd);
            JS_ThrowTypeError(ctx, "fromColumns: schema entry must be an object");
            return -1;
        }
        if (dyn_opts_strict(ctx, fd, arrow_field_desc_keys, (int)countof(arrow_field_desc_keys))) {
            JS_FreeValue(ctx, fd);
            return -1;
        }
        nv = JS_GetPropertyStr(ctx, fd, "name");
        if (JS_IsException(nv)) {
            JS_FreeValue(ctx, fd);
            return -1;
        }
        if (!JS_IsString(nv)) {
            JS_FreeValue(ctx, nv);
            JS_FreeValue(ctx, fd);
            JS_ThrowTypeError(ctx, "fromColumns: schema field name must be a string");
            return -1;
        }
        name = dyn_nat_cstring_nonul(ctx, nv, "fromColumns(schema.name)");
        JS_FreeValue(ctx, nv);
        if (!name) {
            JS_FreeValue(ctx, fd);
            return -1;
        }
        tv = JS_GetPropertyStr(ctx, fd, "type");
        if (JS_IsException(tv) || arrow_parse_type(ctx, tv, "fromColumns(schema.type)", &type) < 0) {
            JS_FreeValue(ctx, tv);
            JS_FreeCString(ctx, name);
            JS_FreeValue(ctx, fd);
            return -1;
        }
        JS_FreeValue(ctx, tv);

        nulv = JS_GetPropertyStr(ctx, fd, "nullable");
        if (JS_IsException(nulv)) {
            JS_FreeCString(ctx, name);
            JS_FreeValue(ctx, fd);
            return -1;
        }
        if (!JS_IsUndefined(nulv)) {
            if (!JS_IsBool(nulv)) {
                JS_FreeValue(ctx, nulv);
                JS_FreeCString(ctx, name);
                JS_FreeValue(ctx, fd);
                JS_ThrowTypeError(ctx, "fromColumns: schema field nullable must be a boolean");
                return -1;
            }
            nullable = JS_ToBool(ctx, nulv);
        }
        JS_FreeValue(ctx, nulv);

        uv = JS_GetPropertyStr(ctx, fd, "unit");
        if (JS_IsException(uv)) {
            JS_FreeCString(ctx, name);
            JS_FreeValue(ctx, fd);
            return -1;
        }
        if (!JS_IsUndefined(uv)) {
            if (arrow_parse_unit(ctx, uv, "fromColumns(schema.unit)", &unit) < 0) {
                JS_FreeValue(ctx, uv);
                JS_FreeCString(ctx, name);
                JS_FreeValue(ctx, fd);
                return -1;
            }
        }
        JS_FreeValue(ctx, uv);

        tzv = JS_GetPropertyStr(ctx, fd, "timezone");
        if (JS_IsException(tzv)) {
            JS_FreeCString(ctx, name);
            JS_FreeValue(ctx, fd);
            return -1;
        }
        if (!JS_IsUndefined(tzv) && !JS_IsNull(tzv)) {
            if (!JS_IsString(tzv)) {
                JS_FreeValue(ctx, tzv);
                JS_FreeCString(ctx, name);
                JS_FreeValue(ctx, fd);
                JS_ThrowTypeError(ctx, "fromColumns: schema field timezone must be a string");
                return -1;
            }
            tz = dyn_nat_cstring_nonul(ctx, tzv, "fromColumns(schema.timezone)");
            if (!tz) {
                JS_FreeValue(ctx, tzv);
                JS_FreeCString(ctx, name);
                JS_FreeValue(ctx, fd);
                return -1;
            }
        }
        JS_FreeValue(ctx, tzv);
        JS_FreeValue(ctx, fd);

        err = arrowk_schema_add(out, name, type, nullable, unit, tz);
        JS_FreeCString(ctx, name);
        if (tz)
            JS_FreeCString(ctx, tz);
        if (err != ARROWK_OK) {
            arrow_throw_err(ctx, "fromColumns", err);
            return -1;
        }
    }
    return 0;
}

static int arrow_col_length(JSContext* ctx, JSValueConst v, const char* col_name, uint64_t* out_len)
{
    int vtype = -1, vr;
    const uint8_t* ptr = NULL;
    size_t blen = 0, bpe = 0;
    JSValue keep = JS_UNDEFINED;

    vr = arrow_ta_view_info(ctx, v, col_name, &vtype, &ptr, &blen, &bpe, &keep);
    if (vr < 0)
        return -1;
    if (vr > 0) {
        JS_FreeValue(ctx, keep);
        *out_len = (uint64_t)(blen / bpe);
        return 0;
    }
    if (JS_IsArray(ctx, v)) {
        int64_t len = 0;
        if (arrow_get_array_len(ctx, v, &len) < 0)
            return -1;
        *out_len = (uint64_t)len;
        return 0;
    }
    vr = arrow_is_dict_col(ctx, v);
    if (vr < 0)
        return -1;
    if (vr > 0) {
        JSValue codes = JS_GetPropertyStr(ctx, v, "codes");
        if (JS_IsException(codes))
            return -1;
        vr = arrow_ta_view_info(ctx, codes, col_name, &vtype, &ptr, &blen, &bpe, &keep);
        JS_FreeValue(ctx, codes);
        if (vr < 0)
            return -1;
        if (vr == 0 || vtype != JS_TYPED_ARRAY_INT32) {
            JS_FreeValue(ctx, keep);
            JS_ThrowTypeError(ctx, "fromColumns: dictionary '%s'.codes must be Int32Array", col_name);
            return -1;
        }
        JS_FreeValue(ctx, keep);
        *out_len = (uint64_t)(blen / bpe);
        return 0;
    }
    JS_ThrowTypeError(ctx, "fromColumns: column '%s' must be a TypedArray, Array, or {codes, values}", col_name);
    return -1;
}

static int arrow_build_table_from_columns(JSContext* ctx, JSValueConst cols_obj,
    JSValueConst schema_val, JSValueConst nulls_val, arrowk_table_t* out_tbl)
{
    arrowk_schema_t schema;
    arrowk_batch_t batch;
    JSValue* col_vals = NULL;
    uint32_t ncols = 0, i;
    uint64_t nrows = 0;
    int has_nrows = 0;
    arrowk_err_t err;

    arrowk_schema_init(&schema);
    arrowk_batch_init(&batch);
    arrowk_table_init(out_tbl);

    if (!JS_IsObject(cols_obj) || JS_IsArray(ctx, cols_obj) || JS_IsFunction(ctx, cols_obj)) {
        JS_ThrowTypeError(ctx, "fromColumns: columns must be a plain object");
        return -1;
    }
    if (!JS_IsUndefined(nulls_val) && (!JS_IsObject(nulls_val) || JS_IsArray(ctx, nulls_val))) {
        JS_ThrowTypeError(ctx, "fromColumns: nulls must be a plain object");
        return -1;
    }

    if (!JS_IsUndefined(schema_val)) {
        if (arrow_parse_schema_opt(ctx, schema_val, &schema) < 0)
            goto fail;
        ncols = schema.nfields;
        if (ncols > 0) {
            col_vals = (JSValue*)malloc((size_t)ncols * sizeof(JSValue));
            if (!col_vals) {
                JS_ThrowOutOfMemory(ctx);
                goto fail;
            }
            for (i = 0; i < ncols; i++)
                col_vals[i] = JS_UNDEFINED;
            for (i = 0; i < ncols; i++) {
                uint64_t clen = 0;
                col_vals[i] = JS_GetPropertyStr(ctx, cols_obj, schema.fields[i].name);
                if (JS_IsException(col_vals[i]))
                    goto fail;
                if (JS_IsUndefined(col_vals[i])) {
                    JS_ThrowRangeError(ctx, "fromColumns: missing column '%s'", schema.fields[i].name);
                    goto fail;
                }
                if (arrow_col_length(ctx, col_vals[i], schema.fields[i].name, &clen) < 0)
                    goto fail;
                if (!has_nrows) {
                    nrows = clen;
                    has_nrows = 1;
                } else if (clen != nrows) {
                    JS_ThrowRangeError(ctx, "fromColumns: column '%s' length mismatch", schema.fields[i].name);
                    goto fail;
                }
            }
        }
    } else {
        JSPropertyEnum* tab = NULL;
        uint32_t ntab = 0;
        if (JS_GetOwnPropertyNames(ctx, &tab, &ntab, cols_obj,
                JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY)
            < 0)
            goto fail;
        if (ntab > ARROWK_MAX_FIELDS) {
            JS_FreePropertyEnum(ctx, tab, ntab);
            JS_ThrowRangeError(ctx, "fromColumns: too many columns");
            goto fail;
        }
        ncols = ntab;
        if (ncols > 0) {
            col_vals = (JSValue*)malloc((size_t)ncols * sizeof(JSValue));
            if (!col_vals) {
                JS_FreePropertyEnum(ctx, tab, ntab);
                JS_ThrowOutOfMemory(ctx);
                goto fail;
            }
            for (i = 0; i < ncols; i++)
                col_vals[i] = JS_UNDEFINED;
            for (i = 0; i < ncols; i++) {
                JSValue kstr = JS_AtomToString(ctx, tab[i].atom);
                const char* cname;
                arrowk_type_t ctype = ARROWK_NULL;
                uint64_t clen = 0;

                if (JS_IsException(kstr)) {
                    JS_FreePropertyEnum(ctx, tab, ntab);
                    goto fail;
                }
                cname = dyn_nat_cstring_nonul(ctx, kstr, "fromColumns(column name)");
                JS_FreeValue(ctx, kstr);
                if (!cname) {
                    JS_FreePropertyEnum(ctx, tab, ntab);
                    goto fail;
                }
                col_vals[i] = JS_GetProperty(ctx, cols_obj, tab[i].atom);
                if (JS_IsException(col_vals[i])) {
                    JS_FreeCString(ctx, cname);
                    JS_FreePropertyEnum(ctx, tab, ntab);
                    goto fail;
                }
                if (arrow_infer_col_type(ctx, col_vals[i], cname, &ctype, &clen) < 0) {
                    JS_FreeCString(ctx, cname);
                    JS_FreePropertyEnum(ctx, tab, ntab);
                    goto fail;
                }
                if (!has_nrows) {
                    nrows = clen;
                    has_nrows = 1;
                } else if (clen != nrows) {
                    JS_FreeCString(ctx, cname);
                    JS_FreePropertyEnum(ctx, tab, ntab);
                    JS_ThrowRangeError(ctx, "fromColumns: column length mismatch");
                    goto fail;
                }
                err = arrowk_schema_add(&schema, cname, ctype, 1, ARROWK_UNIT_MICROSECOND, NULL);
                JS_FreeCString(ctx, cname);
                if (err != ARROWK_OK) {
                    JS_FreePropertyEnum(ctx, tab, ntab);
                    arrow_throw_err(ctx, "fromColumns", err);
                    goto fail;
                }
            }
        }
        JS_FreePropertyEnum(ctx, tab, ntab);
    }

    if (nrows > (uint64_t)INT32_MAX) {
        JS_ThrowRangeError(ctx, "fromColumns: row count out of range");
        goto fail;
    }

    err = arrowk_schema_clone(&schema, &out_tbl->schema);
    if (err != ARROWK_OK) {
        arrow_throw_err(ctx, "fromColumns", err);
        goto fail;
    }

    if (nrows > 0) {
        err = arrowk_batch_alloc(&batch, &schema, nrows);
        if (err != ARROWK_OK) {
            arrow_throw_err(ctx, "fromColumns", err);
            goto fail;
        }
        for (i = 0; i < ncols; i++) {
            if (arrow_fill_column(ctx, col_vals[i], &schema.fields[i], nrows, nulls_val, &batch.cols[i]) < 0)
                goto fail;
        }
        err = arrowk_table_add_batch(out_tbl, &batch);
        if (err != ARROWK_OK) {
            arrow_throw_err(ctx, "fromColumns", err);
            goto fail;
        }
    } else if (ncols > 0) {
        for (i = 0; i < ncols; i++) {
            arrowk_array_t tmp_arr;
            int rc;
            memset(&tmp_arr, 0, sizeof(tmp_arr));
            rc = arrow_fill_column(ctx, col_vals[i], &schema.fields[i], 0, nulls_val, &tmp_arr);
            arrowk_array_free(&tmp_arr);
            if (rc < 0)
                goto fail;
        }
    }

    if (col_vals) {
        for (i = 0; i < ncols; i++)
            JS_FreeValue(ctx, col_vals[i]);
        free(col_vals);
    }
    arrowk_batch_free(&batch);
    arrowk_schema_free(&schema);
    return 0;

fail:
    if (col_vals) {
        for (i = 0; i < ncols; i++)
            JS_FreeValue(ctx, col_vals[i]);
        free(col_vals);
    }
    arrowk_batch_free(&batch);
    arrowk_schema_free(&schema);
    arrowk_table_free(out_tbl);
    return -1;
}

static JSValue arrow_new_typed_array_copy(JSContext* ctx, const uint8_t* data, size_t nbytes,
    JSTypedArrayEnum ta_type)
{
    static const uint8_t zero = 0;
    JSValueConst args[3];
    JSValue ab, ta;

    ab = JS_NewArrayBufferCopy(ctx, nbytes ? data : &zero, nbytes);
    if (JS_IsException(ab))
        return JS_EXCEPTION;
    args[0] = ab;
    args[1] = JS_UNDEFINED;
    args[2] = JS_UNDEFINED;
    ta = JS_NewTypedArray(ctx, 3, args, ta_type);
    JS_FreeValue(ctx, ab);
    return ta;
}

static JSTypedArrayEnum arrow_ta_enum_for_type(arrowk_type_t type)
{
    switch (type) {
    case ARROWK_INT8:
        return JS_TYPED_ARRAY_INT8;
    case ARROWK_UINT8:
        return JS_TYPED_ARRAY_UINT8;
    case ARROWK_INT16:
        return JS_TYPED_ARRAY_INT16;
    case ARROWK_UINT16:
        return JS_TYPED_ARRAY_UINT16;
    case ARROWK_INT32:
    case ARROWK_DATE32:
        return JS_TYPED_ARRAY_INT32;
    case ARROWK_UINT32:
        return JS_TYPED_ARRAY_UINT32;
    case ARROWK_INT64:
    case ARROWK_DATE64:
    case ARROWK_TIMESTAMP:
        return JS_TYPED_ARRAY_BIG_INT64;
    case ARROWK_UINT64:
        return JS_TYPED_ARRAY_BIG_UINT64;
    case ARROWK_FLOAT32:
        return JS_TYPED_ARRAY_FLOAT32;
    case ARROWK_FLOAT64:
    case ARROWK_NULL:
    case ARROWK_BOOL:
    case ARROWK_UTF8:
    case ARROWK_LARGE_UTF8:
    case ARROWK_BINARY:
    case ARROWK_LARGE_BINARY:
    default:
        return JS_TYPED_ARRAY_FLOAT64;
    }
}

static JSValue arrow_materialize_fixed_ta(JSContext* ctx, const arrowk_table_t* t, uint32_t col_idx)
{
    arrowk_type_t type = t->schema.fields[col_idx].type;
    size_t esz = arrowk_type_fixed_size(type);
    JSTypedArrayEnum ta_type = arrow_ta_enum_for_type(type);
    size_t total_bytes;
    uint8_t* tmp;
    size_t pos = 0;
    uint32_t b;
    JSValue out;

    if (t->total_rows == 0)
        return arrow_new_typed_array_copy(ctx, NULL, 0, ta_type);
    if (t->total_rows > (uint64_t)(SIZE_MAX / esz))
        return JS_ThrowRangeError(ctx, "ArrowTable.toColumns: column size overflow");
    total_bytes = (size_t)t->total_rows * esz;
    if (t->nbatches == 1 && t->batches[0].cols[col_idx].values) {
        return arrow_new_typed_array_copy(ctx, t->batches[0].cols[col_idx].values, total_bytes, ta_type);
    }
    tmp = (uint8_t*)calloc(1, total_bytes);
    if (!tmp)
        return JS_ThrowOutOfMemory(ctx);
    for (b = 0; b < t->nbatches; b++) {
        const arrowk_array_t* a = &t->batches[b].cols[col_idx];
        size_t nb = (size_t)a->len * esz;
        if (nb > 0 && a->values)
            memcpy(tmp + pos, a->values, nb);
        pos += nb;
    }
    out = arrow_new_typed_array_copy(ctx, tmp, total_bytes, ta_type);
    free(tmp);
    return out;
}

static JSValue arrow_materialize_validity(JSContext* ctx, const arrowk_table_t* t, uint32_t col_idx)
{
    size_t vb = arrowk_bitmap_bytes(t->total_rows);
    uint8_t* bm;
    uint64_t row = 0;
    uint32_t b;
    JSValue out;

    if (vb == 0)
        return dyn_nat_u8_copy(ctx, NULL, 0);
    bm = (uint8_t*)malloc(vb);
    if (!bm)
        return JS_ThrowOutOfMemory(ctx);
    memset(bm, 0xff, vb);
    if ((t->total_rows & 7u) != 0u)
        bm[vb - 1u] = (uint8_t)((1u << (t->total_rows & 7u)) - 1u);
    for (b = 0; b < t->nbatches; b++) {
        const arrowk_array_t* a = &t->batches[b].cols[col_idx];
        if (a->validity) {
            if ((row & 7u) == 0u) {
                size_t nb = (size_t)(a->len >> 3);
                size_t dst_off = (size_t)(row >> 3);
                if (nb > 0)
                    memcpy(bm + dst_off, a->validity, nb);
                if ((a->len & 7u) != 0u) {
                    uint8_t mask = (uint8_t)((1u << (a->len & 7u)) - 1u);
                    bm[dst_off + nb] = (uint8_t)((bm[dst_off + nb] & (uint8_t)~mask) | (a->validity[nb] & mask));
                }
            } else {
                uint64_t i;
                for (i = 0; i < a->len; i++) {
                    if (!arrowk_bitmap_get(a->validity, i))
                        arrowk_bitmap_set(bm, row + i, 0);
                }
            }
        } else if (a->type == ARROWK_NULL) {
            if ((row & 7u) == 0u) {
                size_t nb = (size_t)(a->len >> 3);
                size_t dst_off = (size_t)(row >> 3);
                if (nb > 0)
                    memset(bm + dst_off, 0, nb);
                if ((a->len & 7u) != 0u) {
                    uint8_t mask = (uint8_t)((1u << (a->len & 7u)) - 1u);
                    bm[dst_off + nb] &= (uint8_t)~mask;
                }
            } else {
                uint64_t i;
                for (i = 0; i < a->len; i++)
                    arrowk_bitmap_set(bm, row + i, 0);
            }
        }
        row += a->len;
    }
    out = dyn_nat_u8_copy(ctx, bm, vb);
    free(bm);
    return out;
}

static JSValue arrow_array_elem_to_js(JSContext* ctx, const arrowk_array_t* a, uint64_t i)
{
    if (a->type == ARROWK_NULL || (a->validity && !arrowk_bitmap_get(a->validity, i)))
        return JS_NULL;
    switch (a->type) {
    case ARROWK_NULL:
        return JS_NULL;
    case ARROWK_BOOL:
        return JS_NewBool(ctx, a->values ? arrowk_bitmap_get(a->values, i) : 0);
    case ARROWK_INT8:
        return JS_NewInt32(ctx, (int32_t)((const int8_t*)a->values)[i]);
    case ARROWK_UINT8:
        return JS_NewUint32(ctx, (uint32_t)a->values[i]);
    case ARROWK_INT16: {
        int16_t v;
        memcpy(&v, a->values + i * 2u, 2u);
        return JS_NewInt32(ctx, (int32_t)v);
    }
    case ARROWK_UINT16: {
        uint16_t v;
        memcpy(&v, a->values + i * 2u, 2u);
        return JS_NewUint32(ctx, (uint32_t)v);
    }
    case ARROWK_INT32:
    case ARROWK_DATE32: {
        int32_t v;
        memcpy(&v, a->values + i * 4u, 4u);
        return JS_NewInt32(ctx, v);
    }
    case ARROWK_UINT32: {
        uint32_t v;
        memcpy(&v, a->values + i * 4u, 4u);
        return JS_NewUint32(ctx, v);
    }
    case ARROWK_INT64:
    case ARROWK_DATE64:
    case ARROWK_TIMESTAMP: {
        int64_t v;
        memcpy(&v, a->values + i * 8u, 8u);
        return JS_NewBigInt64(ctx, v);
    }
    case ARROWK_UINT64: {
        uint64_t v;
        memcpy(&v, a->values + i * 8u, 8u);
        return JS_NewBigUint64(ctx, v);
    }
    case ARROWK_FLOAT32: {
        float v;
        memcpy(&v, a->values + i * 4u, 4u);
        return JS_NewFloat64(ctx, (double)v);
    }
    case ARROWK_FLOAT64: {
        double v;
        memcpy(&v, a->values + i * 8u, 8u);
        return JS_NewFloat64(ctx, v);
    }
    case ARROWK_UTF8: {
        int32_t s, e;
        memcpy(&s, a->offsets + i * 4u, 4u);
        memcpy(&e, a->offsets + (i + 1u) * 4u, 4u);
        return JS_NewStringLen(ctx, e > s ? (const char*)(a->values + (size_t)s) : "", (size_t)(e - s));
    }
    case ARROWK_LARGE_UTF8: {
        int64_t s, e;
        memcpy(&s, a->offsets + i * 8u, 8u);
        memcpy(&e, a->offsets + (i + 1u) * 8u, 8u);
        return JS_NewStringLen(ctx, e > s ? (const char*)(a->values + (size_t)s) : "", (size_t)(e - s));
    }
    case ARROWK_BINARY: {
        int32_t s, e;
        memcpy(&s, a->offsets + i * 4u, 4u);
        memcpy(&e, a->offsets + (i + 1u) * 4u, 4u);
        return dyn_nat_u8_copy(ctx, e > s ? (a->values + (size_t)s) : NULL, (size_t)(e - s));
    }
    case ARROWK_LARGE_BINARY: {
        int64_t s, e;
        memcpy(&s, a->offsets + i * 8u, 8u);
        memcpy(&e, a->offsets + (i + 1u) * 8u, 8u);
        return dyn_nat_u8_copy(ctx, e > s ? (a->values + (size_t)s) : NULL, (size_t)(e - s));
    }
    default:
        return JS_NULL;
    }
}

static JSValue arrow_materialize_js_array(JSContext* ctx, const arrowk_table_t* t, uint32_t col_idx)
{
    JSValue out = JS_NewArray(ctx);
    uint64_t row = 0;
    uint32_t b;

    if (JS_IsException(out))
        return JS_EXCEPTION;
    for (b = 0; b < t->nbatches; b++) {
        const arrowk_array_t* a = &t->batches[b].cols[col_idx];
        const uint8_t* val_bm = a->validity;
        uint64_t i;

        switch (a->type) {
        case ARROWK_NULL:
            for (i = 0; i < a->len; i++) {
                if (JS_SetPropertyInt64(ctx, out, (int64_t)(row + i), JS_NULL) < 0) {
                    JS_FreeValue(ctx, out);
                    return JS_EXCEPTION;
                }
            }
            break;
        case ARROWK_BOOL:
            for (i = 0; i < a->len; i++) {
                JSValue v = (val_bm && !arrowk_bitmap_get(val_bm, i))
                    ? JS_NULL
                    : JS_NewBool(ctx, a->values ? arrowk_bitmap_get(a->values, i) : 0);
                if (JS_SetPropertyInt64(ctx, out, (int64_t)(row + i), v) < 0) {
                    JS_FreeValue(ctx, out);
                    return JS_EXCEPTION;
                }
            }
            break;
        case ARROWK_UTF8:
            for (i = 0; i < a->len; i++) {
                JSValue v;
                if (val_bm && !arrowk_bitmap_get(val_bm, i)) {
                    v = JS_NULL;
                } else {
                    int32_t s, e;
                    memcpy(&s, a->offsets + i * 4u, 4u);
                    memcpy(&e, a->offsets + (i + 1u) * 4u, 4u);
                    v = JS_NewStringLen(ctx, e > s ? (const char*)(a->values + (size_t)s) : "", (size_t)(e - s));
                }
                if (JS_IsException(v) || JS_SetPropertyInt64(ctx, out, (int64_t)(row + i), v) < 0) {
                    JS_FreeValue(ctx, out);
                    return JS_EXCEPTION;
                }
            }
            break;
        case ARROWK_LARGE_UTF8:
            for (i = 0; i < a->len; i++) {
                JSValue v;
                if (val_bm && !arrowk_bitmap_get(val_bm, i)) {
                    v = JS_NULL;
                } else {
                    int64_t s, e;
                    memcpy(&s, a->offsets + i * 8u, 8u);
                    memcpy(&e, a->offsets + (i + 1u) * 8u, 8u);
                    v = JS_NewStringLen(ctx, e > s ? (const char*)(a->values + (size_t)s) : "", (size_t)(e - s));
                }
                if (JS_IsException(v) || JS_SetPropertyInt64(ctx, out, (int64_t)(row + i), v) < 0) {
                    JS_FreeValue(ctx, out);
                    return JS_EXCEPTION;
                }
            }
            break;
        case ARROWK_BINARY:
            for (i = 0; i < a->len; i++) {
                JSValue v;
                if (val_bm && !arrowk_bitmap_get(val_bm, i)) {
                    v = JS_NULL;
                } else {
                    int32_t s, e;
                    memcpy(&s, a->offsets + i * 4u, 4u);
                    memcpy(&e, a->offsets + (i + 1u) * 4u, 4u);
                    v = dyn_nat_u8_copy(ctx, e > s ? (a->values + (size_t)s) : NULL, (size_t)(e - s));
                }
                if (JS_IsException(v) || JS_SetPropertyInt64(ctx, out, (int64_t)(row + i), v) < 0) {
                    JS_FreeValue(ctx, out);
                    return JS_EXCEPTION;
                }
            }
            break;
        case ARROWK_LARGE_BINARY:
            for (i = 0; i < a->len; i++) {
                JSValue v;
                if (val_bm && !arrowk_bitmap_get(val_bm, i)) {
                    v = JS_NULL;
                } else {
                    int64_t s, e;
                    memcpy(&s, a->offsets + i * 8u, 8u);
                    memcpy(&e, a->offsets + (i + 1u) * 8u, 8u);
                    v = dyn_nat_u8_copy(ctx, e > s ? (a->values + (size_t)s) : NULL, (size_t)(e - s));
                }
                if (JS_IsException(v) || JS_SetPropertyInt64(ctx, out, (int64_t)(row + i), v) < 0) {
                    JS_FreeValue(ctx, out);
                    return JS_EXCEPTION;
                }
            }
            break;
        case ARROWK_INT8:
        case ARROWK_INT16:
        case ARROWK_INT32:
        case ARROWK_INT64:
        case ARROWK_UINT8:
        case ARROWK_UINT16:
        case ARROWK_UINT32:
        case ARROWK_UINT64:
        case ARROWK_FLOAT32:
        case ARROWK_FLOAT64:
        case ARROWK_DATE32:
        case ARROWK_DATE64:
        case ARROWK_TIMESTAMP:
        default:
            for (i = 0; i < a->len; i++) {
                JSValue v = arrow_array_elem_to_js(ctx, a, i);
                if (JS_IsException(v) || JS_SetPropertyInt64(ctx, out, (int64_t)(row + i), v) < 0) {
                    JS_FreeValue(ctx, out);
                    return JS_EXCEPTION;
                }
            }
            break;
        }
        row += a->len;
    }
    return out;
}

static uint64_t arrow_col_total_nulls(const arrowk_table_t* t, uint32_t col_idx)
{
    uint64_t nulls = 0;
    uint32_t b;

    for (b = 0; b < t->nbatches; b++)
        nulls += t->batches[b].cols[col_idx].null_count;
    return nulls;
}

static JSValue arrow_table_get_num_rows(JSContext* ctx, JSValueConst this_val)
{
    ArrowTableObj* obj = arrow_table_get(ctx, this_val, "ArrowTable.numRows");
    if (!obj)
        return JS_EXCEPTION;
    return JS_NewInt64(ctx, (int64_t)obj->table.total_rows);
}

static JSValue arrow_table_get_num_cols(JSContext* ctx, JSValueConst this_val)
{
    ArrowTableObj* obj = arrow_table_get(ctx, this_val, "ArrowTable.numCols");
    if (!obj)
        return JS_EXCEPTION;
    return JS_NewUint32(ctx, obj->table.schema.nfields);
}

static JSValue arrow_table_get_num_batches(JSContext* ctx, JSValueConst this_val)
{
    ArrowTableObj* obj = arrow_table_get(ctx, this_val, "ArrowTable.numBatches");
    if (!obj)
        return JS_EXCEPTION;
    return JS_NewUint32(ctx, obj->table.nbatches);
}

static JSValue arrow_table_get_schema(JSContext* ctx, JSValueConst this_val)
{
    ArrowTableObj* obj = arrow_table_get(ctx, this_val, "ArrowTable.schema");
    JSValue arr;
    uint32_t i;

    if (!obj)
        return JS_EXCEPTION;
    arr = JS_NewArray(ctx);
    if (JS_IsException(arr))
        return JS_EXCEPTION;
    for (i = 0; i < obj->table.schema.nfields; i++) {
        const arrowk_field_t* f = &obj->table.schema.fields[i];
        JSValue fd = JS_NewObject(ctx);
        JSValue sname, stype;

        if (JS_IsException(fd)) {
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
        sname = JS_NewString(ctx, f->name ? f->name : "");
        if (JS_IsException(sname) || JS_DefinePropertyValueStr(ctx, fd, "name", sname, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, fd);
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
        stype = JS_NewString(ctx, (size_t)f->type < countof(arrow_type_names) ? arrow_type_names[f->type] : "null");
        if (JS_IsException(stype) || JS_DefinePropertyValueStr(ctx, fd, "type", stype, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, fd);
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
        if (JS_DefinePropertyValueStr(ctx, fd, "nullable", JS_NewBool(ctx, f->nullable), JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, fd);
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
        if (f->type == ARROWK_TIMESTAMP) {
            JSValue sunit = JS_NewString(ctx,
                (size_t)f->unit < countof(arrow_unit_names) ? arrow_unit_names[f->unit] : "us");
            if (JS_IsException(sunit) || JS_DefinePropertyValueStr(ctx, fd, "unit", sunit, JS_PROP_C_W_E) < 0) {
                JS_FreeValue(ctx, fd);
                JS_FreeValue(ctx, arr);
                return JS_EXCEPTION;
            }
            if (f->timezone) {
                JSValue stz = JS_NewString(ctx, f->timezone);
                if (JS_IsException(stz) || JS_DefinePropertyValueStr(ctx, fd, "timezone", stz, JS_PROP_C_W_E) < 0) {
                    JS_FreeValue(ctx, fd);
                    JS_FreeValue(ctx, arr);
                    return JS_EXCEPTION;
                }
            }
        }
        if (JS_SetPropertyUint32(ctx, arr, i, fd) < 0) {
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
    }
    return arr;
}

static JSValue arrow_table_get_column_names(JSContext* ctx, JSValueConst this_val)
{
    ArrowTableObj* obj = arrow_table_get(ctx, this_val, "ArrowTable.columnNames");
    JSValue arr;
    uint32_t i;

    if (!obj)
        return JS_EXCEPTION;
    arr = JS_NewArray(ctx);
    if (JS_IsException(arr))
        return JS_EXCEPTION;
    for (i = 0; i < obj->table.schema.nfields; i++) {
        JSValue s = JS_NewString(ctx, obj->table.schema.fields[i].name ? obj->table.schema.fields[i].name : "");
        if (JS_IsException(s) || JS_SetPropertyUint32(ctx, arr, i, s) < 0) {
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
    }
    return arr;
}

static JSValue arrow_table_to_columns(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    ArrowTableObj* obj = arrow_table_get(ctx, this_val, "ArrowTable.toColumns");
    int with_nulls = 0;
    int force_ta = 0;
    JSValue cols, nulls = JS_UNDEFINED;
    uint32_t i;

    if (!obj)
        return JS_EXCEPTION;
    if (argc >= 1 && !JS_IsUndefined(argv[0])) {
        if (!JS_IsObject(argv[0]) || JS_IsArray(ctx, argv[0]))
            return JS_ThrowTypeError(ctx, "ArrowTable.toColumns: options must be an object");
        if (dyn_opts_strict(ctx, argv[0], arrow_to_cols_opts_keys, (int)countof(arrow_to_cols_opts_keys)))
            return JS_EXCEPTION;
        if (dyn_opt_bool(ctx, argv[0], "withNulls", "ArrowTable.toColumns", &with_nulls) < 0)
            return JS_EXCEPTION;
        if (dyn_opt_bool(ctx, argv[0], "typedArrays", "ArrowTable.toColumns", &force_ta) < 0)
            return JS_EXCEPTION;
    }

    cols = JS_NewObject(ctx);
    if (JS_IsException(cols))
        return JS_EXCEPTION;
    if (with_nulls) {
        nulls = JS_NewObject(ctx);
        if (JS_IsException(nulls)) {
            JS_FreeValue(ctx, cols);
            return JS_EXCEPTION;
        }
    }

    for (i = 0; i < obj->table.schema.nfields; i++) {
        const arrowk_field_t* f = &obj->table.schema.fields[i];
        uint64_t total_nulls = arrow_col_total_nulls(&obj->table, i);
        JSValue cv;

        if (arrowk_type_fixed_size(f->type) > 0 && (total_nulls == 0 || with_nulls || force_ta)) {
            cv = arrow_materialize_fixed_ta(ctx, &obj->table, i);
        } else {
            cv = arrow_materialize_js_array(ctx, &obj->table, i);
        }
        if (JS_IsException(cv) || JS_DefinePropertyValueStr(ctx, cols, f->name, cv, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, nulls);
            JS_FreeValue(ctx, cols);
            return JS_EXCEPTION;
        }
        if (with_nulls && total_nulls > 0) {
            JSValue bm = arrow_materialize_validity(ctx, &obj->table, i);
            if (JS_IsException(bm) || JS_DefinePropertyValueStr(ctx, nulls, f->name, bm, JS_PROP_C_W_E) < 0) {
                JS_FreeValue(ctx, nulls);
                JS_FreeValue(ctx, cols);
                return JS_EXCEPTION;
            }
        }
    }

    if (with_nulls) {
        JSValue wrap = JS_NewObject(ctx);
        if (JS_IsException(wrap)) {
            JS_FreeValue(ctx, nulls);
            JS_FreeValue(ctx, cols);
            return JS_EXCEPTION;
        }
        if (JS_DefinePropertyValueStr(ctx, wrap, "columns", cols, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, nulls);
            JS_FreeValue(ctx, wrap);
            return JS_EXCEPTION;
        }
        if (JS_DefinePropertyValueStr(ctx, wrap, "nulls", nulls, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, wrap);
            return JS_EXCEPTION;
        }
        return wrap;
    }
    return cols;
}

static JSValue arrow_table_to_rows(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    ArrowTableObj* obj = arrow_table_get(ctx, this_val, "ArrowTable.toRows");
    JSValue out;
    uint32_t ncols, b, c;
    uint64_t row_idx = 0;

    JSAtom* atoms = NULL;

    (void)argc;
    (void)argv;
    if (!obj)
        return JS_EXCEPTION;
    out = JS_NewArray(ctx);
    if (JS_IsException(out))
        return JS_EXCEPTION;
    ncols = obj->table.schema.nfields;
    if (ncols > 0) {
        atoms = (JSAtom*)malloc((size_t)ncols * sizeof(JSAtom));
        if (!atoms) {
            JS_FreeValue(ctx, out);
            return JS_ThrowOutOfMemory(ctx);
        }
        for (c = 0; c < ncols; c++)
            atoms[c] = JS_ATOM_NULL;
        for (c = 0; c < ncols; c++) {
            atoms[c] = JS_NewAtom(ctx, obj->table.schema.fields[c].name);
            if (atoms[c] == JS_ATOM_NULL)
                goto fail;
        }
    }
    for (b = 0; b < obj->table.nbatches; b++) {
        const arrowk_batch_t* batch = &obj->table.batches[b];
        uint64_t r;
        for (r = 0; r < batch->nrows; r++) {
            JSValue row = JS_NewObject(ctx);
            if (JS_IsException(row))
                goto fail;
            for (c = 0; c < ncols; c++) {
                JSValue val = arrow_array_elem_to_js(ctx, &batch->cols[c], r);
                if (JS_IsException(val)
                    || JS_DefinePropertyValue(ctx, row, atoms[c], val, JS_PROP_C_W_E) < 0) {
                    JS_FreeValue(ctx, row);
                    goto fail;
                }
            }
            if (JS_SetPropertyInt64(ctx, out, (int64_t)row_idx, row) < 0)
                goto fail;
            row_idx++;
        }
    }
    if (atoms) {
        for (c = 0; c < ncols; c++) {
            if (atoms[c] != JS_ATOM_NULL)
                JS_FreeAtom(ctx, atoms[c]);
        }
        free(atoms);
    }
    return out;

fail:
    if (atoms) {
        for (c = 0; c < ncols; c++) {
            if (atoms[c] != JS_ATOM_NULL)
                JS_FreeAtom(ctx, atoms[c]);
        }
        free(atoms);
    }
    JS_FreeValue(ctx, out);
    return JS_EXCEPTION;
}

static JSValue arrow_table_slice(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    ArrowTableObj* obj = arrow_table_get(ctx, this_val, "ArrowTable.slice");
    double doff = 0.0, dlen = 0.0;
    uint64_t off, len;
    arrowk_table_t out;
    arrowk_err_t err;

    if (!obj)
        return JS_EXCEPTION;
    if (argc < 1 || !JS_IsNumber(argv[0]))
        return JS_ThrowTypeError(ctx, "ArrowTable.slice: offset must be a non-negative integer");
    if (JS_ToFloat64(ctx, &doff, argv[0]) < 0)
        return JS_EXCEPTION;
    if (!isfinite(doff) || doff < 0.0 || floor(doff) != doff || doff > 9007199254740991.0)
        return JS_ThrowRangeError(ctx, "ArrowTable.slice: offset must be a non-negative safe integer");
    off = (uint64_t)doff;
    if (off > obj->table.total_rows)
        off = obj->table.total_rows;

    if (argc < 2 || JS_IsUndefined(argv[1])) {
        len = obj->table.total_rows - off;
    } else {
        if (!JS_IsNumber(argv[1]))
            return JS_ThrowTypeError(ctx, "ArrowTable.slice: length must be a non-negative integer");
        if (JS_ToFloat64(ctx, &dlen, argv[1]) < 0)
            return JS_EXCEPTION;
        if (!isfinite(dlen) || dlen < 0.0 || floor(dlen) != dlen || dlen > 9007199254740991.0)
            return JS_ThrowRangeError(ctx, "ArrowTable.slice: length must be a non-negative safe integer");
        len = (uint64_t)dlen;
        if (len > obj->table.total_rows - off)
            len = obj->table.total_rows - off;
    }

    arrowk_table_init(&out);
    err = arrowk_table_slice(&obj->table, off, len, &out);
    if (err != ARROWK_OK)
        return arrow_throw_err(ctx, "ArrowTable.slice", err);
    return arrow_table_wrap(ctx, &out);
}

static JSValue arrow_table_select(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    ArrowTableObj* obj = arrow_table_get(ctx, this_val, "ArrowTable.select");
    JSValue* fvals = NULL;
    uint32_t fcnt = 0;
    int is_fast;
    int64_t len = 0, i;
    uint32_t* indices = NULL;
    arrowk_table_t out;
    arrowk_err_t err;

    if (!obj)
        return JS_EXCEPTION;
    if (argc < 1 || !JS_IsArray(ctx, argv[0]))
        return JS_ThrowTypeError(ctx, "ArrowTable.select: names must be an Array of strings");
    is_fast = JS_GetFastArray(ctx, argv[0], &fvals, &fcnt);
    if (is_fast) {
        len = (int64_t)fcnt;
    } else if (arrow_get_array_len(ctx, argv[0], &len) < 0) {
        return JS_EXCEPTION;
    }
    if (len > (int64_t)ARROWK_MAX_FIELDS)
        return JS_ThrowRangeError(ctx, "ArrowTable.select: too many columns");
    if (len > 0) {
        indices = (uint32_t*)malloc((size_t)len * sizeof(uint32_t));
        if (!indices)
            return JS_ThrowOutOfMemory(ctx);
    }
    for (i = 0; i < len; i++) {
        int owned = 0;
        JSValue nv;
        const char* name;
        uint32_t j;
        int found = 0;

        if (is_fast && JS_GetFastArray(ctx, argv[0], &fvals, &fcnt) && (uint64_t)i < (uint64_t)fcnt) {
            nv = fvals[i];
        } else {
            nv = JS_GetPropertyUint32(ctx, argv[0], (uint32_t)i);
            if (JS_IsException(nv)) {
                free(indices);
                return JS_EXCEPTION;
            }
            owned = 1;
        }
        if (!JS_IsString(nv)) {
            if (owned)
                JS_FreeValue(ctx, nv);
            free(indices);
            return JS_ThrowTypeError(ctx, "ArrowTable.select: column name must be a string");
        }
        name = dyn_nat_cstring_nonul(ctx, nv, "ArrowTable.select");
        if (owned)
            JS_FreeValue(ctx, nv);
        if (!name) {
            free(indices);
            return JS_EXCEPTION;
        }
        for (j = 0; j < obj->table.schema.nfields; j++) {
            if (strcmp(obj->table.schema.fields[j].name, name) == 0) {
                indices[i] = j;
                found = 1;
                break;
            }
        }
        if (!found) {
            JS_ThrowRangeError(ctx, "ArrowTable.select: unknown column '%s'", name);
            JS_FreeCString(ctx, name);
            free(indices);
            return JS_EXCEPTION;
        }
        JS_FreeCString(ctx, name);
    }
    arrowk_table_init(&out);
    err = arrowk_table_select(&obj->table, indices, (uint32_t)len, &out);
    free(indices);
    if (err != ARROWK_OK)
        return arrow_throw_err(ctx, "ArrowTable.select", err);
    return arrow_table_wrap(ctx, &out);
}

static JSValue arrow_table_concat(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    ArrowTableObj* a = arrow_table_get(ctx, this_val, "ArrowTable.concat");
    ArrowTableObj* b;
    arrowk_table_t out;
    arrowk_err_t err;

    if (!a)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "ArrowTable.concat: other ArrowTable is required");
    b = arrow_table_get(ctx, argv[0], "ArrowTable.concat");
    if (!b)
        return JS_EXCEPTION;
    arrowk_table_init(&out);
    err = arrowk_table_concat(&a->table, &b->table, &out);
    if (err != ARROWK_OK)
        return arrow_throw_err(ctx, "ArrowTable.concat", err);
    return arrow_table_wrap(ctx, &out);
}

static JSValue arrow_table_encode(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int is_stream, const char* fn)
{
    ArrowTableObj* obj = arrow_table_get(ctx, this_val, fn);
    arrowk_comp_t comp = ARROWK_COMP_NONE;
    uint8_t* buf = NULL;
    size_t len = 0;
    arrowk_err_t err;
    JSValue out;

    if (!obj)
        return JS_EXCEPTION;
    if (argc >= 1 && !JS_IsUndefined(argv[0])) {
        if (!JS_IsObject(argv[0]) || JS_IsArray(ctx, argv[0]))
            return JS_ThrowTypeError(ctx, "%s: options must be an object", fn);
        if (dyn_opts_strict(ctx, argv[0], arrow_table_write_opts_keys, (int)countof(arrow_table_write_opts_keys)))
            return JS_EXCEPTION;
        if (arrow_parse_comp(ctx, argv[0], fn, &comp) < 0)
            return JS_EXCEPTION;
    }
    err = DYN_OFFLOAD_CPU(is_stream
            ? arrowk_ipc_write_stream(&obj->table, comp, &buf, &len)
            : arrowk_ipc_write_file(&obj->table, comp, &buf, &len));
    if (err != ARROWK_OK)
        return arrow_throw_err(ctx, fn, err);
    out = dyn_nat_u8_copy(ctx, buf, len);
    free(buf);
    return out;
}

static JSValue arrow_table_to_ipc_impl(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    return arrow_table_encode(ctx, this_val, argc, argv, 0, "ArrowTable.toIPC");
}

static JSValue arrow_table_to_ipc(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    return dyn_fiber_call(ctx, arrow_table_to_ipc_impl, this_val, argc, argv);
}

static JSValue arrow_table_to_stream_impl(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    return arrow_table_encode(ctx, this_val, argc, argv, 1, "ArrowTable.toStream");
}

static JSValue arrow_table_to_stream(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    return dyn_fiber_call(ctx, arrow_table_to_stream_impl, this_val, argc, argv);
}

static const JSCFunctionListEntry arrow_table_proto[] = {
    JS_CGETSET_DEF("numRows", arrow_table_get_num_rows, NULL),
    JS_CGETSET_DEF("numCols", arrow_table_get_num_cols, NULL),
    JS_CGETSET_DEF("numBatches", arrow_table_get_num_batches, NULL),
    JS_CGETSET_DEF("schema", arrow_table_get_schema, NULL),
    JS_CGETSET_DEF("columnNames", arrow_table_get_column_names, NULL),
    JS_CFUNC_DEF("toColumns", 1, arrow_table_to_columns),
    JS_CFUNC_DEF("toRows", 0, arrow_table_to_rows),
    JS_CFUNC_DEF("slice", 2, arrow_table_slice),
    JS_CFUNC_DEF("select", 1, arrow_table_select),
    JS_CFUNC_DEF("concat", 1, arrow_table_concat),
    JS_CFUNC_DEF("toIPC", 1, arrow_table_to_ipc),
    JS_CFUNC_DEF("toStream", 1, arrow_table_to_stream),
};

static JSValue arrow_fn_from_columns(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSValue schema_val = JS_UNDEFINED;
    JSValue nulls_val = JS_UNDEFINED;
    arrowk_table_t tbl;

    (void)this_val;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "fromColumns: columns object is required");
    if (argc >= 2 && !JS_IsUndefined(argv[1])) {
        if (!JS_IsObject(argv[1]) || JS_IsArray(ctx, argv[1]))
            return JS_ThrowTypeError(ctx, "fromColumns: options must be an object");
        if (dyn_opts_strict(ctx, argv[1], arrow_from_cols_opts_keys, (int)countof(arrow_from_cols_opts_keys)))
            return JS_EXCEPTION;
        schema_val = JS_GetPropertyStr(ctx, argv[1], "schema");
        if (JS_IsException(schema_val))
            return JS_EXCEPTION;
        nulls_val = JS_GetPropertyStr(ctx, argv[1], "nulls");
        if (JS_IsException(nulls_val)) {
            JS_FreeValue(ctx, schema_val);
            return JS_EXCEPTION;
        }
    }
    if (arrow_build_table_from_columns(ctx, argv[0], schema_val, nulls_val, &tbl) < 0) {
        JS_FreeValue(ctx, schema_val);
        JS_FreeValue(ctx, nulls_val);
        return JS_EXCEPTION;
    }
    JS_FreeValue(ctx, schema_val);
    JS_FreeValue(ctx, nulls_val);
    return arrow_table_wrap(ctx, &tbl);
}

static JSValue arrow_fn_read_common(JSContext* ctx, int argc, JSValueConst* argv,
    int is_stream, const char* fn)
{
    const uint8_t* ptr = NULL;
    size_t len = 0, max_bytes = 0;
    JSValue keep = JS_UNDEFINED;
    arrowk_table_t tbl;
    arrowk_err_t err;

    if (argc < 1)
        return JS_ThrowTypeError(ctx, "%s: binary input is required", fn);
    if (arrow_parse_read_opts(ctx, argc, argv, fn, &max_bytes) < 0)
        return JS_EXCEPTION;
    if (arrow_get_byte_view(ctx, argv[0], fn, &ptr, &len, &keep) < 0)
        return JS_EXCEPTION;
    static const uint8_t empty_byte = 0;
    const uint8_t* input;
    JSBufferLock lock = { JS_UNDEFINED, 0 };

    arrowk_table_init(&tbl);
    if (JS_LockArrayBuffer(ctx, argv[0], 0, &lock) < 0) {
        JS_FreeValue(ctx, keep);
        return JS_EXCEPTION;
    }
    JS_FreeValue(ctx, keep);
    input = len ? ptr : &empty_byte;
    err = DYN_OFFLOAD_CPU(is_stream
            ? arrowk_ipc_read_stream(input, len, max_bytes, &tbl)
            : arrowk_ipc_read_file(input, len, max_bytes, &tbl));
    JS_UnlockArrayBuffer(ctx, &lock);
    if (err != ARROWK_OK)
        return arrow_throw_err(ctx, fn, err);
    return arrow_table_wrap(ctx, &tbl);
}

static JSValue arrow_fn_read_ipc_impl(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    (void)this_val;
    return arrow_fn_read_common(ctx, argc, argv, 0, "readIPC");
}

static JSValue arrow_fn_read_ipc(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    return dyn_fiber_call(ctx, arrow_fn_read_ipc_impl, this_val, argc, argv);
}

static JSValue arrow_fn_read_stream_impl(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    (void)this_val;
    return arrow_fn_read_common(ctx, argc, argv, 1, "readStream");
}

static JSValue arrow_fn_read_stream(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    return dyn_fiber_call(ctx, arrow_fn_read_stream_impl, this_val, argc, argv);
}

static JSValue arrow_fn_write_common(JSContext* ctx, int argc, JSValueConst* argv,
    int is_stream, const char* fn)
{
    ArrowTableObj* existing = NULL;
    arrowk_table_t tmp_tbl;
    const arrowk_table_t* src_tbl = NULL;
    arrowk_comp_t comp = ARROWK_COMP_NONE;
    JSValue schema_val = JS_UNDEFINED;
    JSValue nulls_val = JS_UNDEFINED;
    uint8_t* buf = NULL;
    size_t len = 0;
    arrowk_err_t err;
    JSValue out;

    if (argc < 1)
        return JS_ThrowTypeError(ctx, "%s: ArrowTable or columns object is required", fn);
    if (argc >= 2 && !JS_IsUndefined(argv[1])) {
        if (!JS_IsObject(argv[1]) || JS_IsArray(ctx, argv[1]))
            return JS_ThrowTypeError(ctx, "%s: options must be an object", fn);
        if (dyn_opts_strict(ctx, argv[1], arrow_write_opts_keys, (int)countof(arrow_write_opts_keys)))
            return JS_EXCEPTION;
        if (arrow_parse_comp(ctx, argv[1], fn, &comp) < 0)
            return JS_EXCEPTION;
        schema_val = JS_GetPropertyStr(ctx, argv[1], "schema");
        if (JS_IsException(schema_val))
            return JS_EXCEPTION;
        nulls_val = JS_GetPropertyStr(ctx, argv[1], "nulls");
        if (JS_IsException(nulls_val)) {
            JS_FreeValue(ctx, schema_val);
            return JS_EXCEPTION;
        }
    }

    arrowk_table_init(&tmp_tbl);
    existing = (ArrowTableObj*)JS_GetOpaque(argv[0], arrow_table_class_id);
    if (existing) {
        if (!JS_IsUndefined(schema_val) || !JS_IsUndefined(nulls_val)) {
            JS_FreeValue(ctx, schema_val);
            JS_FreeValue(ctx, nulls_val);
            return JS_ThrowTypeError(ctx, "%s: schema/nulls options cannot be used with an ArrowTable", fn);
        }
        src_tbl = &existing->table;
    } else {
        if (arrow_build_table_from_columns(ctx, argv[0], schema_val, nulls_val, &tmp_tbl) < 0) {
            JS_FreeValue(ctx, schema_val);
            JS_FreeValue(ctx, nulls_val);
            return JS_EXCEPTION;
        }
        src_tbl = &tmp_tbl;
    }
    JS_FreeValue(ctx, schema_val);
    JS_FreeValue(ctx, nulls_val);

    err = DYN_OFFLOAD_CPU(is_stream
            ? arrowk_ipc_write_stream(src_tbl, comp, &buf, &len)
            : arrowk_ipc_write_file(src_tbl, comp, &buf, &len));
    arrowk_table_free(&tmp_tbl);
    if (err != ARROWK_OK)
        return arrow_throw_err(ctx, fn, err);
    out = dyn_nat_u8_copy(ctx, buf, len);
    free(buf);
    return out;
}

static JSValue arrow_fn_write_ipc_impl(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    (void)this_val;
    return arrow_fn_write_common(ctx, argc, argv, 0, "writeIPC");
}

static JSValue arrow_fn_write_ipc(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    return dyn_fiber_call(ctx, arrow_fn_write_ipc_impl, this_val, argc, argv);
}

static JSValue arrow_fn_write_stream_impl(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    (void)this_val;
    return arrow_fn_write_common(ctx, argc, argv, 1, "writeStream");
}

static JSValue arrow_fn_write_stream(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    return dyn_fiber_call(ctx, arrow_fn_write_stream_impl, this_val, argc, argv);
}

static JSValue arrow_build_type_enum(JSContext* ctx)
{
    JSValue obj = JS_NewObject(ctx);
    size_t i;

    if (JS_IsException(obj))
        return JS_EXCEPTION;
    for (i = 0; i < countof(arrow_type_enum_keys); i++) {
        JSValue sv = JS_NewString(ctx, arrow_type_names[i]);
        if (JS_IsException(sv)
            || JS_DefinePropertyValueStr(ctx, obj, arrow_type_enum_keys[i], sv, JS_PROP_ENUMERABLE) < 0) {
            JS_FreeValue(ctx, obj);
            return JS_EXCEPTION;
        }
    }
    if (JS_PreventExtensions(ctx, obj) < 0) {
        JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    return obj;
}

static int dyn_arrow_register(JSContext* ctx, JSModuleDef* m)
{
    JSValue type_enum, proto, ctor, fn;

    type_enum = arrow_build_type_enum(ctx);
    if (JS_IsException(type_enum) || JS_SetModuleExport(ctx, m, "ArrowType", type_enum) < 0)
        return -1;

    if (dyn_class_ensure(ctx, &arrow_table_class_id, &arrow_table_class) < 0)
        return -1;
    proto = JS_NewObject(ctx);
    if (JS_IsException(proto))
        return -1;
    if (JS_SetPropertyFunctionList(ctx, proto, arrow_table_proto, (int)countof(arrow_table_proto)) < 0) {
        JS_FreeValue(ctx, proto);
        return -1;
    }
    ctor = JS_NewCFunction2(ctx, arrow_table_ctor, "ArrowTable", 0, JS_CFUNC_constructor, 0);
    if (JS_IsException(ctor)) {
        JS_FreeValue(ctx, proto);
        return -1;
    }
    if (JS_SetConstructor(ctx, ctor, proto) < 0) {
        JS_FreeValue(ctx, proto);
        JS_FreeValue(ctx, ctor);
        return -1;
    }
    JS_SetClassProto(ctx, arrow_table_class_id, proto);
    if (JS_SetModuleExport(ctx, m, "ArrowTable", ctor) < 0)
        return -1;

    fn = JS_NewCFunction(ctx, arrow_fn_from_columns, "fromColumns", 2);
    if (JS_IsException(fn) || JS_SetModuleExport(ctx, m, "fromColumns", fn) < 0)
        return -1;
    fn = JS_NewCFunction(ctx, arrow_fn_read_ipc, "readIPC", 2);
    if (JS_IsException(fn) || JS_SetModuleExport(ctx, m, "readIPC", fn) < 0)
        return -1;
    fn = JS_NewCFunction(ctx, arrow_fn_write_ipc, "writeIPC", 2);
    if (JS_IsException(fn) || JS_SetModuleExport(ctx, m, "writeIPC", fn) < 0)
        return -1;
    fn = JS_NewCFunction(ctx, arrow_fn_read_stream, "readStream", 2);
    if (JS_IsException(fn) || JS_SetModuleExport(ctx, m, "readStream", fn) < 0)
        return -1;
    fn = JS_NewCFunction(ctx, arrow_fn_write_stream, "writeStream", 2);
    if (JS_IsException(fn) || JS_SetModuleExport(ctx, m, "writeStream", fn) < 0)
        return -1;

    return 0;
}

int js_nat_init_arrow(JSContext* ctx)
{
    JSModuleDef* m = JS_NewCModule(ctx, "dyna:arrow", dyn_arrow_register);

    if (!m)
        return -1;
    if (JS_AddModuleExport(ctx, m, "ArrowType") < 0
        || JS_AddModuleExport(ctx, m, "ArrowTable") < 0
        || JS_AddModuleExport(ctx, m, "fromColumns") < 0
        || JS_AddModuleExport(ctx, m, "readIPC") < 0
        || JS_AddModuleExport(ctx, m, "writeIPC") < 0
        || JS_AddModuleExport(ctx, m, "readStream") < 0
        || JS_AddModuleExport(ctx, m, "writeStream") < 0)
        return -1;
    return 0;
}

#endif
