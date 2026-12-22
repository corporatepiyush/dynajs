#include "dyna-nat.h"
#include "dyna-class.h"
#include "core/parquetk/parquetk.h"

#include <ctype.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_PARQUET)

static JSClassID parquet_reader_class_id;
static JSClassID parquet_table_class_id;

typedef struct {
    // data: owned copy of Parquet file bytes; freed in parquet_reader_finalizer
    uint8_t* data;
    size_t len;
    parquetk_meta_t meta;
} ParquetReaderNative;

typedef struct {
    // columns, nulls, schema, column_names: owned JSValues marked in gc_mark and freed in finalizer
    JSValue columns;
    JSValue nulls;
    JSValue schema;
    JSValue column_names;
    // col_names: owned array of ncols NUL-terminated strings; freed in finalizer
    char** col_names;
    uint32_t ncols;
    uint64_t nrows;
} ParquetTableNative;

static const char* const parquet_read_opts_keys[] = {
    "columns",
    "rowGroups",
    "maxBytes",
};

static const char* const parquet_read_rg_opts_keys[] = {
    "columns",
    "maxBytes",
};

static const char* const parquet_write_opts_keys[] = {
    "schema",
    "nulls",
    "compression",
    "rowGroupSize",
    "dictionary",
};

static const char* const parquet_schema_item_keys[] = {
    "name",
    "physicalType",
    "logicalType",
    "nullable",
    "fixedLen",
};

static const char* const parquet_dict_keys[] = {
    "codes",
    "values",
};

static JSValue parquet_throw_err(JSContext* ctx, parquetk_err_t err, const char* op)
{
    switch (err) {
    case PARQUETK_ERR_NOMEM:
        return JS_ThrowOutOfMemory(ctx);
    case PARQUETK_ERR_LIMIT:
        return JS_ThrowRangeError(ctx, "dyna:parquet: %s: resource limit exceeded", op);
    case PARQUETK_ERR_OVERFLOW:
        return JS_ThrowRangeError(ctx, "dyna:parquet: %s: integer overflow", op);
    case PARQUETK_ERR_INVAL:
        return JS_ThrowRangeError(ctx, "dyna:parquet: %s: invalid argument", op);
    case PARQUETK_ERR_UNSUP:
        return JS_ThrowTypeError(ctx, "dyna:parquet: %s: unsupported codec or encoding", op);
    case PARQUETK_ERR_COMPRESS:
        return JS_ThrowInternalError(ctx, "dyna:parquet: %s: compression failed", op);
    case PARQUETK_OK:
    case PARQUETK_ERR_PROTO:
    default:
        return JS_ThrowRangeError(ctx, "dyna:parquet: %s: malformed Parquet data", op);
    }
}

static const char* parquet_phys_name(parquetk_phys_t p)
{
    switch (p) {
    case PARQUETK_BOOL:
        return "BOOLEAN";
    case PARQUETK_INT32:
        return "INT32";
    case PARQUETK_INT64:
        return "INT64";
    case PARQUETK_FLOAT:
        return "FLOAT";
    case PARQUETK_DOUBLE:
        return "DOUBLE";
    case PARQUETK_BYTE_ARRAY:
        return "BYTE_ARRAY";
    case PARQUETK_FIXED_LEN_BYTE_ARRAY:
        return "FIXED_LEN_BYTE_ARRAY";
    default:
        return "UNKNOWN";
    }
}

static const char* parquet_logical_name(parquetk_logical_t l)
{
    switch (l) {
    case PARQUETK_LOG_UTF8:
        return "UTF8";
    case PARQUETK_LOG_DATE:
        return "DATE";
    case PARQUETK_LOG_TIMESTAMP_MS:
        return "TIMESTAMP_MS";
    case PARQUETK_LOG_TIMESTAMP_US:
        return "TIMESTAMP_US";
    case PARQUETK_LOG_TIMESTAMP_NS:
        return "TIMESTAMP_NS";
    case PARQUETK_LOG_JSON:
        return "JSON";
    case PARQUETK_LOG_UUID:
        return "UUID";
    case PARQUETK_LOG_INT8:
        return "INT8";
    case PARQUETK_LOG_INT16:
        return "INT16";
    case PARQUETK_LOG_INT32:
        return "INT32";
    case PARQUETK_LOG_INT64:
        return "INT64";
    case PARQUETK_LOG_UINT8:
        return "UINT8";
    case PARQUETK_LOG_UINT16:
        return "UINT16";
    case PARQUETK_LOG_UINT32:
        return "UINT32";
    case PARQUETK_LOG_UINT64:
        return "UINT64";
    case PARQUETK_LOG_NONE:
    default:
        return NULL;
    }
}

static const char* parquet_codec_name(parquetk_codec_t c)
{
    switch (c) {
    case PARQUETK_CODEC_UNCOMPRESSED:
        return "uncompressed";
    case PARQUETK_CODEC_SNAPPY:
        return "snappy";
    case PARQUETK_CODEC_GZIP:
        return "gzip";
    case PARQUETK_CODEC_ZSTD:
        return "zstd";
    case PARQUETK_CODEC_LZ4_RAW:
        return "lz4_raw";
    default:
        return "unknown";
    }
}

static int parquet_eq_ci(const char* a, const char* b)
{
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b))
            return 0;
        a++;
        b++;
    }
    return *a == '\0' && *b == '\0';
}

static int parquet_parse_phys(JSContext* ctx, JSValueConst v, parquetk_phys_t* out)
{
    if (JS_IsNumber(v)) {
        int32_t n = 0;
        double d = 0.0;
        if (JS_ToFloat64(ctx, &d, v) < 0)
            return -1;
        if (!isfinite(d) || d != floor(d) || d < 0.0 || d > 7.0) {
            JS_ThrowRangeError(ctx, "dyna:parquet: invalid physicalType");
            return -1;
        }
        n = (int32_t)d;
        switch (n) {
        case PARQUETK_BOOL:
        case PARQUETK_INT32:
        case PARQUETK_INT64:
        case PARQUETK_FLOAT:
        case PARQUETK_DOUBLE:
        case PARQUETK_BYTE_ARRAY:
        case PARQUETK_FIXED_LEN_BYTE_ARRAY:
            *out = (parquetk_phys_t)n;
            return 0;
        default:
            JS_ThrowRangeError(ctx, "dyna:parquet: invalid physicalType");
            return -1;
        }
    }
    if (JS_IsString(v)) {
        const char* s = dyn_nat_cstring_nonul(ctx, v, "physicalType");
        if (!s)
            return -1;
        if (parquet_eq_ci(s, "BOOLEAN") || parquet_eq_ci(s, "BOOL"))
            *out = PARQUETK_BOOL;
        else if (parquet_eq_ci(s, "INT32"))
            *out = PARQUETK_INT32;
        else if (parquet_eq_ci(s, "INT64"))
            *out = PARQUETK_INT64;
        else if (parquet_eq_ci(s, "FLOAT"))
            *out = PARQUETK_FLOAT;
        else if (parquet_eq_ci(s, "DOUBLE"))
            *out = PARQUETK_DOUBLE;
        else if (parquet_eq_ci(s, "BYTE_ARRAY"))
            *out = PARQUETK_BYTE_ARRAY;
        else if (parquet_eq_ci(s, "FIXED_LEN_BYTE_ARRAY"))
            *out = PARQUETK_FIXED_LEN_BYTE_ARRAY;
        else {
            JS_FreeCString(ctx, s);
            JS_ThrowRangeError(ctx, "dyna:parquet: unknown physicalType");
            return -1;
        }
        JS_FreeCString(ctx, s);
        return 0;
    }
    JS_ThrowTypeError(ctx, "dyna:parquet: physicalType must be a string or ParquetType");
    return -1;
}

static int parquet_parse_logical(JSContext* ctx, JSValueConst v, parquetk_logical_t* out)
{
    const char* s;
    if (JS_IsUndefined(v) || JS_IsNull(v)) {
        *out = PARQUETK_LOG_NONE;
        return 0;
    }
    if (!JS_IsString(v)) {
        JS_ThrowTypeError(ctx, "dyna:parquet: logicalType must be a string or null");
        return -1;
    }
    s = dyn_nat_cstring_nonul(ctx, v, "logicalType");
    if (!s)
        return -1;
    if (parquet_eq_ci(s, "UTF8") || parquet_eq_ci(s, "STRING"))
        *out = PARQUETK_LOG_UTF8;
    else if (parquet_eq_ci(s, "DATE"))
        *out = PARQUETK_LOG_DATE;
    else if (parquet_eq_ci(s, "TIMESTAMP_MS"))
        *out = PARQUETK_LOG_TIMESTAMP_MS;
    else if (parquet_eq_ci(s, "TIMESTAMP_US"))
        *out = PARQUETK_LOG_TIMESTAMP_US;
    else if (parquet_eq_ci(s, "TIMESTAMP_NS"))
        *out = PARQUETK_LOG_TIMESTAMP_NS;
    else if (parquet_eq_ci(s, "JSON"))
        *out = PARQUETK_LOG_JSON;
    else if (parquet_eq_ci(s, "UUID"))
        *out = PARQUETK_LOG_UUID;
    else if (parquet_eq_ci(s, "INT8"))
        *out = PARQUETK_LOG_INT8;
    else if (parquet_eq_ci(s, "INT16"))
        *out = PARQUETK_LOG_INT16;
    else if (parquet_eq_ci(s, "INT32"))
        *out = PARQUETK_LOG_INT32;
    else if (parquet_eq_ci(s, "INT64"))
        *out = PARQUETK_LOG_INT64;
    else if (parquet_eq_ci(s, "UINT8"))
        *out = PARQUETK_LOG_UINT8;
    else if (parquet_eq_ci(s, "UINT16"))
        *out = PARQUETK_LOG_UINT16;
    else if (parquet_eq_ci(s, "UINT32"))
        *out = PARQUETK_LOG_UINT32;
    else if (parquet_eq_ci(s, "UINT64"))
        *out = PARQUETK_LOG_UINT64;
    else if (parquet_eq_ci(s, "NONE"))
        *out = PARQUETK_LOG_NONE;
    else {
        JS_FreeCString(ctx, s);
        JS_ThrowRangeError(ctx, "dyna:parquet: unknown logicalType");
        return -1;
    }
    JS_FreeCString(ctx, s);
    return 0;
}

static int parquet_parse_codec(JSContext* ctx, JSValueConst v, parquetk_codec_t* out)
{
    if (JS_IsUndefined(v)) {
        *out = PARQUETK_CODEC_UNCOMPRESSED;
        return 0;
    }
    if (JS_IsNumber(v)) {
        double d = 0.0;
        int32_t n;
        if (JS_ToFloat64(ctx, &d, v) < 0)
            return -1;
        if (!isfinite(d) || d != floor(d) || d < 0.0 || d > 7.0) {
            JS_ThrowRangeError(ctx, "dyna:parquet: invalid compression codec");
            return -1;
        }
        n = (int32_t)d;
        switch (n) {
        case PARQUETK_CODEC_UNCOMPRESSED:
        case PARQUETK_CODEC_SNAPPY:
        case PARQUETK_CODEC_GZIP:
        case PARQUETK_CODEC_ZSTD:
        case PARQUETK_CODEC_LZ4_RAW:
            *out = (parquetk_codec_t)n;
            return 0;
        default:
            JS_ThrowRangeError(ctx, "dyna:parquet: invalid compression codec");
            return -1;
        }
    }
    if (JS_IsString(v)) {
        const char* s = dyn_nat_cstring_nonul(ctx, v, "compression");
        if (!s)
            return -1;
        if (parquet_eq_ci(s, "uncompressed"))
            *out = PARQUETK_CODEC_UNCOMPRESSED;
        else if (parquet_eq_ci(s, "snappy"))
            *out = PARQUETK_CODEC_SNAPPY;
        else if (parquet_eq_ci(s, "gzip"))
            *out = PARQUETK_CODEC_GZIP;
        else if (parquet_eq_ci(s, "zstd"))
            *out = PARQUETK_CODEC_ZSTD;
        else if (parquet_eq_ci(s, "lz4_raw"))
            *out = PARQUETK_CODEC_LZ4_RAW;
        else {
            JS_FreeCString(ctx, s);
            JS_ThrowRangeError(ctx, "dyna:parquet: unknown compression codec");
            return -1;
        }
        JS_FreeCString(ctx, s);
        return 0;
    }
    JS_ThrowTypeError(ctx, "dyna:parquet: compression must be a string or ParquetCodec");
    return -1;
}

// Extracts raw byte view from ArrayBufferView or ArrayBuffer; caller must JS_FreeValue(*out_keep)
static int parquet_get_bytes(JSContext* ctx, JSValueConst val,
    const uint8_t** out_ptr, size_t* out_len, JSValue* out_keep, const char* what)
{
    int kind;
    size_t off = 0, blen = 0, bpe = 0, ablen = 0;
    uint8_t* base = NULL;
    JSValue ab = JS_UNDEFINED;

    *out_ptr = NULL;
    *out_len = 0;
    *out_keep = JS_UNDEFINED;

    if (!JS_IsObject(val)) {
        JS_ThrowTypeError(ctx, "dyna:parquet: %s must be a Uint8Array, ArrayBufferView, or ArrayBuffer", what);
        return -1;
    }
    kind = JS_GetBufferKind(val);
    if (kind == JS_BUFFER_KIND_NONE) {
        JS_ThrowTypeError(ctx, "dyna:parquet: %s must be a Uint8Array, ArrayBufferView, or ArrayBuffer", what);
        return -1;
    }
    if (JS_IsSharedArrayBuffer(val)) {
        JS_ThrowTypeError(ctx, "dyna:parquet: %s cannot use SharedArrayBuffer", what);
        return -1;
    }
    if (kind == JS_BUFFER_KIND_BUFFER) {
        base = JS_GetArrayBuffer(ctx, &blen, val);
        if (!base && (blen > 0 || JS_HasException(ctx))) {
            if (!JS_HasException(ctx))
                JS_ThrowTypeError(ctx, "dyna:parquet: %s has a detached ArrayBuffer", what);
            return -1;
        }
        *out_ptr = base;
        *out_len = blen;
        return 0;
    }
    ab = JS_GetArrayBufferView(ctx, val, &off, &blen, &bpe);
    if (JS_IsException(ab))
        return -1;
    if (JS_IsSharedArrayBuffer(ab)) {
        JS_FreeValue(ctx, ab);
        JS_ThrowTypeError(ctx, "dyna:parquet: %s cannot use SharedArrayBuffer", what);
        return -1;
    }
    base = JS_GetArrayBuffer(ctx, &ablen, ab);
    if (!base && (blen > 0 || JS_HasException(ctx))) {
        JS_FreeValue(ctx, ab);
        if (!JS_HasException(ctx))
            JS_ThrowTypeError(ctx, "dyna:parquet: %s has a detached ArrayBuffer", what);
        return -1;
    }
    if (off > ablen || blen > ablen - off) {
        JS_FreeValue(ctx, ab);
        JS_ThrowRangeError(ctx, "dyna:parquet: %s view is out of bounds", what);
        return -1;
    }
    *out_ptr = base ? (base + off) : NULL;
    *out_len = blen;
    *out_keep = ab;
    return 0;
}

static JSValue parquet_arr_get(JSContext* ctx, JSValueConst arr, uint32_t idx)
{
    JSValue* fe = NULL;
    uint32_t fc = 0;
    if (JS_GetFastArray(ctx, arr, &fe, &fc) && idx < fc)
        return JS_DupValue(ctx, fe[idx]);
    return JS_GetPropertyUint32(ctx, arr, idx);
}

static JSValue parquet_new_typed_array_copy(JSContext* ctx, const void* data, size_t byte_len,
    JSTypedArrayEnum ta_type)
{
    JSValue ab, ta;
    JSValueConst args[3];

    ab = JS_NewArrayBufferCopy(ctx, (const uint8_t*)(data ? data : ""), byte_len);
    if (JS_IsException(ab))
        return ab;
    args[0] = ab;
    args[1] = JS_UNDEFINED;
    args[2] = JS_UNDEFINED;
    ta = JS_NewTypedArray(ctx, 3, args, ta_type);
    JS_FreeValue(ctx, ab);
    return ta;
}

static JSValue parquet_u8_take(JSContext* ctx, uint8_t* p, size_t len)
{
    JSValue ab, ta;
    JSValueConst args[3];

    ab = dyn_nat_ab_take(ctx, p, len);
    if (JS_IsException(ab))
        return ab;
    args[0] = ab;
    args[1] = JS_UNDEFINED;
    args[2] = JS_UNDEFINED;
    ta = JS_NewTypedArray(ctx, 3, args, JS_TYPED_ARRAY_UINT8);
    JS_FreeValue(ctx, ab);
    return ta;
}

static JSValue parquet_build_schema_array(JSContext* ctx, const parquetk_col_schema_t* schema, uint32_t ncols)
{
    JSValue arr = JS_NewArray(ctx);
    uint32_t i;

    if (JS_IsException(arr))
        return arr;
    for (i = 0; i < ncols; i++) {
        const parquetk_col_schema_t* sc = &schema[i];
        const char* lname = parquet_logical_name(sc->logical);
        JSValue item = JS_NewObject(ctx);
        JSValue name_v, phys_v, log_v;

        if (JS_IsException(item)) {
            JS_FreeValue(ctx, arr);
            return item;
        }
        name_v = JS_NewString(ctx, sc->name ? sc->name : "");
        if (JS_IsException(name_v)
            || JS_DefinePropertyValueStr(ctx, item, "name", name_v, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, item);
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
        phys_v = JS_NewString(ctx, parquet_phys_name(sc->phys));
        if (JS_IsException(phys_v)
            || JS_DefinePropertyValueStr(ctx, item, "physicalType", phys_v, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, item);
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
        log_v = lname ? JS_NewString(ctx, lname) : JS_NULL;
        if (JS_IsException(log_v)
            || JS_DefinePropertyValueStr(ctx, item, "logicalType", log_v, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, item);
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
        if (JS_DefinePropertyValueStr(ctx, item, "nullable", JS_NewBool(ctx, sc->nullable != 0), JS_PROP_C_W_E) < 0
            || JS_DefinePropertyValueStr(ctx, item, "fixedLen", JS_NewInt32(ctx, sc->fixed_len), JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, item);
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
        if (JS_DefinePropertyValueUint32(ctx, arr, i, item, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
    }
    return arr;
}

static JSValue parquet_build_meta_obj(JSContext* ctx, const parquetk_meta_t* meta)
{
    JSValue obj = JS_NewObject(ctx);
    JSValue schema_arr, rgs_arr;
    uint32_t rgi, ci;

    if (JS_IsException(obj))
        return obj;
    if (JS_DefinePropertyValueStr(ctx, obj, "version", JS_NewInt32(ctx, meta->version), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, obj, "numRows", JS_NewFloat64(ctx, (double)meta->num_rows), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, obj, "numRowGroups", JS_NewUint32(ctx, meta->num_row_groups), JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }

    schema_arr = parquet_build_schema_array(ctx, meta->schema, meta->num_cols);
    if (JS_IsException(schema_arr)
        || JS_DefinePropertyValueStr(ctx, obj, "schema", schema_arr, JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }

    rgs_arr = JS_NewArray(ctx);
    if (JS_IsException(rgs_arr)) {
        JS_FreeValue(ctx, obj);
        return rgs_arr;
    }
    for (rgi = 0; rgi < meta->num_row_groups; rgi++) {
        const parquetk_rg_meta_t* rg = &meta->row_groups[rgi];
        JSValue rg_obj = JS_NewObject(ctx);
        JSValue cols_arr;

        if (JS_IsException(rg_obj)) {
            JS_FreeValue(ctx, rgs_arr);
            JS_FreeValue(ctx, obj);
            return rg_obj;
        }
        if (JS_DefinePropertyValueStr(ctx, rg_obj, "numRows", JS_NewFloat64(ctx, (double)rg->num_rows), JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, rg_obj);
            JS_FreeValue(ctx, rgs_arr);
            JS_FreeValue(ctx, obj);
            return JS_EXCEPTION;
        }
        cols_arr = JS_NewArray(ctx);
        if (JS_IsException(cols_arr)) {
            JS_FreeValue(ctx, rg_obj);
            JS_FreeValue(ctx, rgs_arr);
            JS_FreeValue(ctx, obj);
            return cols_arr;
        }
        for (ci = 0; ci < rg->num_cols; ci++) {
            const parquetk_chunk_meta_t* cm = &rg->cols[ci];
            const char* cname = (ci < meta->num_cols && meta->schema[ci].name) ? meta->schema[ci].name : "";
            JSValue c_obj = JS_NewObject(ctx);
            JSValue name_v, codec_v, null_v;

            if (JS_IsException(c_obj)) {
                JS_FreeValue(ctx, cols_arr);
                JS_FreeValue(ctx, rg_obj);
                JS_FreeValue(ctx, rgs_arr);
                JS_FreeValue(ctx, obj);
                return c_obj;
            }
            name_v = JS_NewString(ctx, cname);
            if (JS_IsException(name_v)
                || JS_DefinePropertyValueStr(ctx, c_obj, "name", name_v, JS_PROP_C_W_E) < 0) {
                JS_FreeValue(ctx, c_obj);
                JS_FreeValue(ctx, cols_arr);
                JS_FreeValue(ctx, rg_obj);
                JS_FreeValue(ctx, rgs_arr);
                JS_FreeValue(ctx, obj);
                return JS_EXCEPTION;
            }
            codec_v = JS_NewString(ctx, parquet_codec_name(cm->codec));
            if (JS_IsException(codec_v)
                || JS_DefinePropertyValueStr(ctx, c_obj, "codec", codec_v, JS_PROP_C_W_E) < 0) {
                JS_FreeValue(ctx, c_obj);
                JS_FreeValue(ctx, cols_arr);
                JS_FreeValue(ctx, rg_obj);
                JS_FreeValue(ctx, rgs_arr);
                JS_FreeValue(ctx, obj);
                return JS_EXCEPTION;
            }
            null_v = cm->has_null_count ? JS_NewFloat64(ctx, (double)cm->null_count) : JS_NULL;
            if (JS_DefinePropertyValueStr(ctx, c_obj, "compressedSize", JS_NewFloat64(ctx, (double)cm->compressed_size), JS_PROP_C_W_E) < 0
                || JS_DefinePropertyValueStr(ctx, c_obj, "uncompressedSize", JS_NewFloat64(ctx, (double)cm->uncompressed_size), JS_PROP_C_W_E) < 0
                || JS_DefinePropertyValueStr(ctx, c_obj, "numValues", JS_NewFloat64(ctx, (double)cm->num_values), JS_PROP_C_W_E) < 0) {
                JS_FreeValue(ctx, null_v);
                JS_FreeValue(ctx, c_obj);
                JS_FreeValue(ctx, cols_arr);
                JS_FreeValue(ctx, rg_obj);
                JS_FreeValue(ctx, rgs_arr);
                JS_FreeValue(ctx, obj);
                return JS_EXCEPTION;
            }
            if (JS_DefinePropertyValueStr(ctx, c_obj, "nullCount", null_v, JS_PROP_C_W_E) < 0) {
                JS_FreeValue(ctx, c_obj);
                JS_FreeValue(ctx, cols_arr);
                JS_FreeValue(ctx, rg_obj);
                JS_FreeValue(ctx, rgs_arr);
                JS_FreeValue(ctx, obj);
                return JS_EXCEPTION;
            }
            if (JS_DefinePropertyValueUint32(ctx, cols_arr, ci, c_obj, JS_PROP_C_W_E) < 0) {
                JS_FreeValue(ctx, cols_arr);
                JS_FreeValue(ctx, rg_obj);
                JS_FreeValue(ctx, rgs_arr);
                JS_FreeValue(ctx, obj);
                return JS_EXCEPTION;
            }
        }
        if (JS_DefinePropertyValueStr(ctx, rg_obj, "columns", cols_arr, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, rg_obj);
            JS_FreeValue(ctx, rgs_arr);
            JS_FreeValue(ctx, obj);
            return JS_EXCEPTION;
        }
        if (JS_DefinePropertyValueUint32(ctx, rgs_arr, rgi, rg_obj, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, rgs_arr);
            JS_FreeValue(ctx, obj);
            return JS_EXCEPTION;
        }
    }
    if (JS_DefinePropertyValueStr(ctx, obj, "rowGroups", rgs_arr, JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    return obj;
}

static JSValue parquet_decode_col_to_js(JSContext* ctx, const parquetk_col_schema_t* sc,
    const parquetk_col_data_t* col, uint64_t nrows)
{
    uint64_t r;

    switch (sc->phys) {
    case PARQUETK_BOOL: {
        JSValue arr = JS_NewArray(ctx);
        if (JS_IsException(arr))
            return arr;
        if (col->validity) {
            for (r = 0; r < nrows; r++) {
                JSValue v = parquetk_validity_get(col->validity, (size_t)r)
                    ? JS_NewBool(ctx, col->v.bools[r] != 0)
                    : JS_NULL;
                if (JS_DefinePropertyValueUint32(ctx, arr, (uint32_t)r, v, JS_PROP_C_W_E) < 0) {
                    JS_FreeValue(ctx, arr);
                    return JS_EXCEPTION;
                }
            }
        } else {
            for (r = 0; r < nrows; r++) {
                if (JS_DefinePropertyValueUint32(ctx, arr, (uint32_t)r,
                        JS_NewBool(ctx, col->v.bools[r] != 0), JS_PROP_C_W_E)
                    < 0) {
                    JS_FreeValue(ctx, arr);
                    return JS_EXCEPTION;
                }
            }
        }
        return arr;
    }
    case PARQUETK_INT32: {
        if (sc->logical == PARQUETK_LOG_UINT8) {
            uint8_t* tmp = nrows ? (uint8_t*)malloc((size_t)nrows) : NULL;
            JSValue ta;
            if (nrows && !tmp)
                return JS_ThrowOutOfMemory(ctx);
            for (r = 0; r < nrows; r++)
                tmp[r] = (uint8_t)col->v.i32[r];
            ta = parquet_new_typed_array_copy(ctx, tmp, (size_t)nrows, JS_TYPED_ARRAY_UINT8);
            free(tmp);
            return ta;
        }
        if (sc->logical == PARQUETK_LOG_INT8) {
            int8_t* tmp = nrows ? (int8_t*)malloc((size_t)nrows) : NULL;
            JSValue ta;
            if (nrows && !tmp)
                return JS_ThrowOutOfMemory(ctx);
            for (r = 0; r < nrows; r++)
                tmp[r] = (int8_t)col->v.i32[r];
            ta = parquet_new_typed_array_copy(ctx, tmp, (size_t)nrows, JS_TYPED_ARRAY_INT8);
            free(tmp);
            return ta;
        }
        if (sc->logical == PARQUETK_LOG_UINT16) {
            uint16_t* tmp = nrows ? (uint16_t*)malloc((size_t)nrows * sizeof(uint16_t)) : NULL;
            JSValue ta;
            if (nrows && !tmp)
                return JS_ThrowOutOfMemory(ctx);
            for (r = 0; r < nrows; r++)
                tmp[r] = (uint16_t)col->v.i32[r];
            ta = parquet_new_typed_array_copy(ctx, tmp, (size_t)nrows * sizeof(uint16_t), JS_TYPED_ARRAY_UINT16);
            free(tmp);
            return ta;
        }
        if (sc->logical == PARQUETK_LOG_INT16) {
            int16_t* tmp = nrows ? (int16_t*)malloc((size_t)nrows * sizeof(int16_t)) : NULL;
            JSValue ta;
            if (nrows && !tmp)
                return JS_ThrowOutOfMemory(ctx);
            for (r = 0; r < nrows; r++)
                tmp[r] = (int16_t)col->v.i32[r];
            ta = parquet_new_typed_array_copy(ctx, tmp, (size_t)nrows * sizeof(int16_t), JS_TYPED_ARRAY_INT16);
            free(tmp);
            return ta;
        }
        if (sc->logical == PARQUETK_LOG_UINT32) {
            return parquet_new_typed_array_copy(ctx, col->v.i32, (size_t)nrows * sizeof(uint32_t),
                JS_TYPED_ARRAY_UINT32);
        }
        return parquet_new_typed_array_copy(ctx, col->v.i32, (size_t)nrows * sizeof(int32_t),
            JS_TYPED_ARRAY_INT32);
    }
    case PARQUETK_INT64: {
        JSTypedArrayEnum tt = (sc->logical == PARQUETK_LOG_UINT64)
            ? JS_TYPED_ARRAY_BIG_UINT64
            : JS_TYPED_ARRAY_BIG_INT64;
        return parquet_new_typed_array_copy(ctx, col->v.i64, (size_t)nrows * sizeof(int64_t), tt);
    }
    case PARQUETK_FLOAT:
        return parquet_new_typed_array_copy(ctx, col->v.f32, (size_t)nrows * sizeof(float),
            JS_TYPED_ARRAY_FLOAT32);
    case PARQUETK_DOUBLE:
        return parquet_new_typed_array_copy(ctx, col->v.f64, (size_t)nrows * sizeof(double),
            JS_TYPED_ARRAY_FLOAT64);
    case PARQUETK_BYTE_ARRAY: {
        JSValue arr = JS_NewArray(ctx);
        int is_str = (sc->logical == PARQUETK_LOG_UTF8 || sc->logical == PARQUETK_LOG_JSON);
        if (JS_IsException(arr))
            return arr;
        if (is_str) {
            if (col->validity) {
                for (r = 0; r < nrows; r++) {
                    JSValue v;
                    if (!parquetk_validity_get(col->validity, (size_t)r)) {
                        v = JS_NULL;
                    } else {
                        uint32_t s = col->offsets[r];
                        uint32_t e = col->offsets[r + 1u];
                        v = JS_NewStringLen(ctx, (const char*)(col->bytes ? col->bytes + s : (const uint8_t*)""),
                            (size_t)(e - s));
                        if (JS_IsException(v)) {
                            JS_FreeValue(ctx, arr);
                            return v;
                        }
                    }
                    if (JS_DefinePropertyValueUint32(ctx, arr, (uint32_t)r, v, JS_PROP_C_W_E) < 0) {
                        JS_FreeValue(ctx, arr);
                        return JS_EXCEPTION;
                    }
                }
            } else {
                for (r = 0; r < nrows; r++) {
                    uint32_t s = col->offsets[r];
                    uint32_t e = col->offsets[r + 1u];
                    JSValue v = JS_NewStringLen(ctx,
                        (const char*)(col->bytes ? col->bytes + s : (const uint8_t*)""),
                        (size_t)(e - s));
                    if (JS_IsException(v)
                        || JS_DefinePropertyValueUint32(ctx, arr, (uint32_t)r, v, JS_PROP_C_W_E) < 0) {
                        JS_FreeValue(ctx, arr);
                        return JS_EXCEPTION;
                    }
                }
            }
        } else {
            if (col->validity) {
                for (r = 0; r < nrows; r++) {
                    JSValue v;
                    if (!parquetk_validity_get(col->validity, (size_t)r)) {
                        v = JS_NULL;
                    } else {
                        uint32_t s = col->offsets[r];
                        uint32_t e = col->offsets[r + 1u];
                        v = dyn_nat_u8_copy(ctx, col->bytes ? col->bytes + s : NULL, (size_t)(e - s));
                        if (JS_IsException(v)) {
                            JS_FreeValue(ctx, arr);
                            return v;
                        }
                    }
                    if (JS_DefinePropertyValueUint32(ctx, arr, (uint32_t)r, v, JS_PROP_C_W_E) < 0) {
                        JS_FreeValue(ctx, arr);
                        return JS_EXCEPTION;
                    }
                }
            } else {
                for (r = 0; r < nrows; r++) {
                    uint32_t s = col->offsets[r];
                    uint32_t e = col->offsets[r + 1u];
                    JSValue v = dyn_nat_u8_copy(ctx, col->bytes ? col->bytes + s : NULL, (size_t)(e - s));
                    if (JS_IsException(v)
                        || JS_DefinePropertyValueUint32(ctx, arr, (uint32_t)r, v, JS_PROP_C_W_E) < 0) {
                        JS_FreeValue(ctx, arr);
                        return JS_EXCEPTION;
                    }
                }
            }
        }
        return arr;
    }
    case PARQUETK_FIXED_LEN_BYTE_ARRAY: {
        JSValue arr = JS_NewArray(ctx);
        size_t fl = (size_t)sc->fixed_len;
        if (JS_IsException(arr))
            return arr;
        if (col->validity) {
            for (r = 0; r < nrows; r++) {
                JSValue v;
                if (!parquetk_validity_get(col->validity, (size_t)r)) {
                    v = JS_NULL;
                } else {
                    v = dyn_nat_u8_copy(ctx, col->v.fixed + (size_t)r * fl, fl);
                    if (JS_IsException(v)) {
                        JS_FreeValue(ctx, arr);
                        return v;
                    }
                }
                if (JS_DefinePropertyValueUint32(ctx, arr, (uint32_t)r, v, JS_PROP_C_W_E) < 0) {
                    JS_FreeValue(ctx, arr);
                    return JS_EXCEPTION;
                }
            }
        } else {
            for (r = 0; r < nrows; r++) {
                JSValue v = dyn_nat_u8_copy(ctx, col->v.fixed + (size_t)r * fl, fl);
                if (JS_IsException(v)
                    || JS_DefinePropertyValueUint32(ctx, arr, (uint32_t)r, v, JS_PROP_C_W_E) < 0) {
                    JS_FreeValue(ctx, arr);
                    return JS_EXCEPTION;
                }
            }
        }
        return arr;
    }
    default:
        return JS_ThrowTypeError(ctx, "dyna:parquet: unsupported physical column type");
    }
}

static void parquet_table_finalizer(JSRuntime* rt, JSValue val)
{
    ParquetTableNative* t = (ParquetTableNative*)JS_GetOpaque(val, parquet_table_class_id);
    uint32_t i;
    if (!t)
        return;
    JS_FreeValueRT(rt, t->columns);
    JS_FreeValueRT(rt, t->nulls);
    JS_FreeValueRT(rt, t->schema);
    JS_FreeValueRT(rt, t->column_names);
    if (t->col_names) {
        for (i = 0; i < t->ncols; i++)
            free(t->col_names[i]);
        free(t->col_names);
    }
    free(t);
}

static void parquet_table_gc_mark(JSRuntime* rt, JSValueConst val, JS_MarkFunc* mark_func)
{
    ParquetTableNative* t = (ParquetTableNative*)JS_GetOpaque(val, parquet_table_class_id);
    if (!t)
        return;
    JS_MarkValue(rt, t->columns, mark_func);
    JS_MarkValue(rt, t->nulls, mark_func);
    JS_MarkValue(rt, t->schema, mark_func);
    JS_MarkValue(rt, t->column_names, mark_func);
}

static JSValue parquet_table_ctor_disabled(JSContext* ctx, JSValueConst new_target,
    int argc, JSValueConst* argv)
{
    (void)new_target;
    (void)argc;
    (void)argv;
    return JS_ThrowTypeError(ctx, "dyna:parquet: ParquetTable cannot be constructed directly");
}

static JSValue parquet_table_to_columns(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    ParquetTableNative* t = (ParquetTableNative*)JS_GetOpaque2(ctx, this_val, parquet_table_class_id);
    JSValue out;
    uint32_t i;

    (void)argc;
    (void)argv;
    if (!t)
        return JS_EXCEPTION;
    out = JS_NewObject(ctx);
    if (JS_IsException(out))
        return out;
    for (i = 0; i < t->ncols; i++) {
        JSValue col = JS_GetPropertyStr(ctx, t->columns, t->col_names[i]);
        if (JS_IsException(col)
            || JS_DefinePropertyValueStr(ctx, out, t->col_names[i], col, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, out);
            return JS_EXCEPTION;
        }
    }
    return out;
}

static JSValue parquet_table_to_rows(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    ParquetTableNative* t = (ParquetTableNative*)JS_GetOpaque2(ctx, this_val, parquet_table_class_id);
    JSValue rows = JS_UNDEFINED;
    JSValue* col_arrs = NULL;
    uint8_t** null_bufs = NULL;
    size_t* null_lens = NULL;
    JSAtom* atoms = NULL;
    uint32_t c;
    uint64_t r;

    (void)argc;
    (void)argv;
    if (!t)
        return JS_EXCEPTION;
    if (t->nrows > (uint64_t)UINT32_MAX)
        return JS_ThrowRangeError(ctx, "dyna:parquet: too many rows for toRows()");

    rows = JS_NewArray(ctx);
    if (JS_IsException(rows))
        return rows;
    if (t->nrows == 0)
        return rows;

    if (t->ncols > 0) {
        col_arrs = (JSValue*)malloc((size_t)t->ncols * sizeof(JSValue));
        null_bufs = (uint8_t**)calloc(t->ncols, sizeof(uint8_t*));
        null_lens = (size_t*)calloc(t->ncols, sizeof(size_t));
        atoms = (JSAtom*)malloc((size_t)t->ncols * sizeof(JSAtom));
        if (!col_arrs || !null_bufs || !null_lens || !atoms) {
            free(col_arrs);
            free(null_bufs);
            free(null_lens);
            free(atoms);
            JS_FreeValue(ctx, rows);
            return JS_ThrowOutOfMemory(ctx);
        }
        for (c = 0; c < t->ncols; c++) {
            col_arrs[c] = JS_UNDEFINED;
            atoms[c] = JS_ATOM_NULL;
        }
        for (c = 0; c < t->ncols; c++) {
            JSValue nv;
            atoms[c] = JS_NewAtom(ctx, t->col_names[c]);
            if (atoms[c] == JS_ATOM_NULL)
                goto fail;
            col_arrs[c] = JS_GetProperty(ctx, t->columns, atoms[c]);
            if (JS_IsException(col_arrs[c]))
                goto fail;
            nv = JS_GetProperty(ctx, t->nulls, atoms[c]);
            if (JS_IsException(nv))
                goto fail;
            if (!JS_IsNull(nv) && !JS_IsUndefined(nv)) {
                const uint8_t* nptr = NULL;
                size_t nlen = 0;
                JSValue nkeep = JS_UNDEFINED;
                int rc = parquet_get_bytes(ctx, nv, &nptr, &nlen, &nkeep, "nulls");
                JS_FreeValue(ctx, nv);
                if (rc < 0)
                    goto fail;
                if (nlen > 0) {
                    // Owned copy prevents UAF if a hostile column Proxy detaches nulls.buffer.
                    null_bufs[c] = (uint8_t*)malloc(nlen);
                    if (!null_bufs[c]) {
                        JS_FreeValue(ctx, nkeep);
                        JS_ThrowOutOfMemory(ctx);
                        goto fail;
                    }
                    memcpy(null_bufs[c], nptr, nlen);
                    null_lens[c] = nlen;
                }
                JS_FreeValue(ctx, nkeep);
            } else {
                JS_FreeValue(ctx, nv);
            }
        }
    }

    for (r = 0; r < t->nrows; r++) {
        JSValue row = JS_NewObject(ctx);
        if (JS_IsException(row))
            goto fail;
        for (c = 0; c < t->ncols; c++) {
            JSValue v;
            size_t byte_idx = (size_t)(r >> 3);
            if (null_bufs && null_bufs[c] && byte_idx < null_lens[c]
                && !parquetk_validity_get(null_bufs[c], (size_t)r)) {
                v = JS_NULL;
            } else {
                v = parquet_arr_get(ctx, col_arrs[c], (uint32_t)r);
                if (JS_IsException(v)) {
                    JS_FreeValue(ctx, row);
                    goto fail;
                }
            }
            if (JS_DefinePropertyValue(ctx, row, atoms[c], v, JS_PROP_C_W_E) < 0) {
                JS_FreeValue(ctx, row);
                goto fail;
            }
        }
        if (JS_DefinePropertyValueUint32(ctx, rows, (uint32_t)r, row, JS_PROP_C_W_E) < 0)
            goto fail;
    }

    if (t->ncols > 0) {
        for (c = 0; c < t->ncols; c++) {
            JS_FreeValue(ctx, col_arrs[c]);
            free(null_bufs[c]);
            if (atoms[c] != JS_ATOM_NULL)
                JS_FreeAtom(ctx, atoms[c]);
        }
        free(col_arrs);
        free(null_bufs);
        free(null_lens);
        free(atoms);
    }
    return rows;

fail:
    if (t->ncols > 0) {
        for (c = 0; c < t->ncols; c++) {
            JS_FreeValue(ctx, col_arrs[c]);
            free(null_bufs[c]);
            if (atoms[c] != JS_ATOM_NULL)
                JS_FreeAtom(ctx, atoms[c]);
        }
        free(col_arrs);
        free(null_bufs);
        free(null_lens);
        free(atoms);
    }
    JS_FreeValue(ctx, rows);
    return JS_EXCEPTION;
}

static JSValue parquet_build_table_obj(JSContext* ctx,
    const parquetk_col_schema_t* schema, const parquetk_col_data_t* cols,
    uint32_t ncols, uint64_t nrows)
{
    JSValue tbl = JS_NewObjectClass(ctx, (int)parquet_table_class_id);
    ParquetTableNative* tn = NULL;
    JSValue columns_obj = JS_UNDEFINED;
    JSValue nulls_obj = JS_UNDEFINED;
    JSValue schema_arr = JS_UNDEFINED;
    JSValue names_arr = JS_UNDEFINED;
    uint32_t i;

    if (JS_IsException(tbl))
        return tbl;

    tn = (ParquetTableNative*)calloc(1u, sizeof(ParquetTableNative));
    if (!tn) {
        JS_FreeValue(ctx, tbl);
        return JS_ThrowOutOfMemory(ctx);
    }
    tn->columns = JS_UNDEFINED;
    tn->nulls = JS_UNDEFINED;
    tn->schema = JS_UNDEFINED;
    tn->column_names = JS_UNDEFINED;
    tn->ncols = ncols;
    tn->nrows = nrows;
    JS_SetOpaque(tbl, tn);

    if (ncols > 0) {
        tn->col_names = (char**)calloc(ncols, sizeof(char*));
        if (!tn->col_names) {
            JS_FreeValue(ctx, tbl);
            return JS_ThrowOutOfMemory(ctx);
        }
        for (i = 0; i < ncols; i++) {
            const char* nm = schema[i].name ? schema[i].name : "";
            size_t nlen = strlen(nm);
            tn->col_names[i] = (char*)malloc(nlen + 1u);
            if (!tn->col_names[i]) {
                JS_FreeValue(ctx, tbl);
                return JS_ThrowOutOfMemory(ctx);
            }
            memcpy(tn->col_names[i], nm, nlen + 1u);
        }
    }

    columns_obj = JS_NewObject(ctx);
    nulls_obj = JS_NewObject(ctx);
    names_arr = JS_NewArray(ctx);
    schema_arr = parquet_build_schema_array(ctx, schema, ncols);
    if (JS_IsException(columns_obj) || JS_IsException(nulls_obj)
        || JS_IsException(names_arr) || JS_IsException(schema_arr)) {
        JS_FreeValue(ctx, columns_obj);
        JS_FreeValue(ctx, nulls_obj);
        JS_FreeValue(ctx, names_arr);
        JS_FreeValue(ctx, schema_arr);
        JS_FreeValue(ctx, tbl);
        return JS_EXCEPTION;
    }

    for (i = 0; i < ncols; i++) {
        JSValue col_val = parquet_decode_col_to_js(ctx, &schema[i], &cols[i], nrows);
        JSValue null_val;
        JSValue name_val;

        if (JS_IsException(col_val)
            || JS_DefinePropertyValueStr(ctx, columns_obj, tn->col_names[i], col_val, JS_PROP_C_W_E) < 0) {
            goto fail;
        }
        if (cols[i].validity && nrows > 0) {
            size_t vbytes = (size_t)((nrows + 7u) / 8u);
            null_val = dyn_nat_u8_copy(ctx, cols[i].validity, vbytes);
            if (JS_IsException(null_val))
                goto fail;
        } else {
            null_val = JS_NULL;
        }
        if (JS_DefinePropertyValueStr(ctx, nulls_obj, tn->col_names[i], null_val, JS_PROP_C_W_E) < 0)
            goto fail;

        name_val = JS_NewString(ctx, tn->col_names[i]);
        if (JS_IsException(name_val)
            || JS_DefinePropertyValueUint32(ctx, names_arr, i, name_val, JS_PROP_C_W_E) < 0) {
            goto fail;
        }
    }

    tn->columns = JS_DupValue(ctx, columns_obj);
    tn->nulls = JS_DupValue(ctx, nulls_obj);
    tn->schema = JS_DupValue(ctx, schema_arr);
    tn->column_names = JS_DupValue(ctx, names_arr);

    if (JS_DefinePropertyValueStr(ctx, tbl, "numRows", JS_NewFloat64(ctx, (double)nrows), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, tbl, "numCols", JS_NewUint32(ctx, ncols), JS_PROP_C_W_E) < 0) {
        goto fail;
    }
    if (JS_DefinePropertyValueStr(ctx, tbl, "columnNames", names_arr, JS_PROP_C_W_E) < 0) {
        names_arr = JS_UNDEFINED;
        goto fail;
    }
    names_arr = JS_UNDEFINED;
    if (JS_DefinePropertyValueStr(ctx, tbl, "schema", schema_arr, JS_PROP_C_W_E) < 0) {
        schema_arr = JS_UNDEFINED;
        goto fail;
    }
    schema_arr = JS_UNDEFINED;
    if (JS_DefinePropertyValueStr(ctx, tbl, "columns", columns_obj, JS_PROP_C_W_E) < 0) {
        columns_obj = JS_UNDEFINED;
        goto fail;
    }
    columns_obj = JS_UNDEFINED;
    if (JS_DefinePropertyValueStr(ctx, tbl, "nulls", nulls_obj, JS_PROP_C_W_E) < 0) {
        nulls_obj = JS_UNDEFINED;
        goto fail;
    }
    return tbl;

fail:
    JS_FreeValue(ctx, columns_obj);
    JS_FreeValue(ctx, nulls_obj);
    JS_FreeValue(ctx, names_arr);
    JS_FreeValue(ctx, schema_arr);
    JS_FreeValue(ctx, tbl);
    return JS_EXCEPTION;
}

typedef struct {
    // col_names: owned array of ncolumns NUL-terminated strings; freed by parquet_read_opts_free
    char** col_names;
    uint32_t* rg_list;
    parquetk_read_opts_t ropts;
    int has_columns;
    int has_row_groups;
} ParquetReadOptsHolder;

static void parquet_read_opts_free(ParquetReadOptsHolder* h)
{
    uint32_t i;
    if (h->col_names) {
        for (i = 0; i < h->ropts.ncolumns; i++)
            free(h->col_names[i]);
        free(h->col_names);
    }
    free(h->rg_list);
    memset(h, 0, sizeof(*h));
}

static int parquet_parse_read_opts(JSContext* ctx, JSValueConst opts, int allow_row_groups,
    ParquetReadOptsHolder* out)
{
    JSValue v;

    memset(out, 0, sizeof(*out));
    if (JS_IsUndefined(opts))
        return 0;

    if (allow_row_groups) {
        if (dyn_opts_strict(ctx, opts, parquet_read_opts_keys,
                (int)(sizeof(parquet_read_opts_keys) / sizeof(parquet_read_opts_keys[0])))
            < 0)
            return -1;
    } else {
        if (dyn_opts_strict(ctx, opts, parquet_read_rg_opts_keys,
                (int)(sizeof(parquet_read_rg_opts_keys) / sizeof(parquet_read_rg_opts_keys[0])))
            < 0)
            return -1;
    }

    v = JS_GetPropertyStr(ctx, opts, "columns");
    if (JS_IsException(v))
        return -1;
    if (!JS_IsUndefined(v)) {
        int64_t len = 0;
        int64_t i;
        if (!JS_IsArray(ctx, v)) {
            JS_FreeValue(ctx, v);
            JS_ThrowTypeError(ctx, "dyna:parquet: options.columns must be an array of strings");
            return -1;
        }
        if (dyn_js_len(ctx, v, &len) < 0) {
            JS_FreeValue(ctx, v);
            return -1;
        }
        if (len < 0 || len > 16384) {
            JS_FreeValue(ctx, v);
            JS_ThrowRangeError(ctx, "dyna:parquet: options.columns length out of range");
            return -1;
        }
        out->has_columns = 1;
        if (len > 0) {
            out->col_names = (char**)calloc((size_t)len, sizeof(char*));
            if (!out->col_names) {
                JS_FreeValue(ctx, v);
                JS_ThrowOutOfMemory(ctx);
                return -1;
            }
            for (i = 0; i < len; i++) {
                JSValue elem = parquet_arr_get(ctx, v, (uint32_t)i);
                const char* s;
                size_t slen = 0;
                if (JS_IsException(elem)) {
                    JS_FreeValue(ctx, v);
                    out->ropts.ncolumns = (uint32_t)i;
                    parquet_read_opts_free(out);
                    return -1;
                }
                if (!JS_IsString(elem)) {
                    JS_FreeValue(ctx, elem);
                    JS_FreeValue(ctx, v);
                    out->ropts.ncolumns = (uint32_t)i;
                    parquet_read_opts_free(out);
                    JS_ThrowTypeError(ctx, "dyna:parquet: options.columns entries must be strings");
                    return -1;
                }
                s = dyn_nat_cstring_nonul_len(ctx, &slen, elem, "options.columns");
                JS_FreeValue(ctx, elem);
                if (!s) {
                    JS_FreeValue(ctx, v);
                    out->ropts.ncolumns = (uint32_t)i;
                    parquet_read_opts_free(out);
                    return -1;
                }
                out->col_names[i] = (char*)malloc(slen + 1u);
                if (!out->col_names[i]) {
                    JS_FreeCString(ctx, s);
                    JS_FreeValue(ctx, v);
                    out->ropts.ncolumns = (uint32_t)i;
                    parquet_read_opts_free(out);
                    JS_ThrowOutOfMemory(ctx);
                    return -1;
                }
                memcpy(out->col_names[i], s, slen + 1u);
                JS_FreeCString(ctx, s);
            }
            out->ropts.columns = (const char* const*)out->col_names;
            out->ropts.ncolumns = (uint32_t)len;
        }
    }
    JS_FreeValue(ctx, v);

    if (allow_row_groups) {
        v = JS_GetPropertyStr(ctx, opts, "rowGroups");
        if (JS_IsException(v)) {
            parquet_read_opts_free(out);
            return -1;
        }
        if (!JS_IsUndefined(v)) {
            int64_t len = 0;
            int64_t i;
            if (!JS_IsArray(ctx, v)) {
                JS_FreeValue(ctx, v);
                parquet_read_opts_free(out);
                JS_ThrowTypeError(ctx, "dyna:parquet: options.rowGroups must be an array of integers");
                return -1;
            }
            if (dyn_js_len(ctx, v, &len) < 0) {
                JS_FreeValue(ctx, v);
                parquet_read_opts_free(out);
                return -1;
            }
            if (len < 0 || len > 65536) {
                JS_FreeValue(ctx, v);
                parquet_read_opts_free(out);
                JS_ThrowRangeError(ctx, "dyna:parquet: options.rowGroups length out of range");
                return -1;
            }
            out->has_row_groups = 1;
            if (len > 0) {
                out->rg_list = (uint32_t*)malloc((size_t)len * sizeof(uint32_t));
                if (!out->rg_list) {
                    JS_FreeValue(ctx, v);
                    parquet_read_opts_free(out);
                    JS_ThrowOutOfMemory(ctx);
                    return -1;
                }
                for (i = 0; i < len; i++) {
                    JSValue elem = parquet_arr_get(ctx, v, (uint32_t)i);
                    double d = 0.0;
                    if (JS_IsException(elem)) {
                        JS_FreeValue(ctx, v);
                        parquet_read_opts_free(out);
                        return -1;
                    }
                    if (!JS_IsNumber(elem) || JS_ToFloat64(ctx, &d, elem) < 0) {
                        JS_FreeValue(ctx, elem);
                        JS_FreeValue(ctx, v);
                        parquet_read_opts_free(out);
                        if (!JS_HasException(ctx))
                            JS_ThrowTypeError(ctx, "dyna:parquet: options.rowGroups entries must be integers");
                        return -1;
                    }
                    JS_FreeValue(ctx, elem);
                    if (!isfinite(d) || d != floor(d) || d < 0.0 || d > (double)UINT32_MAX) {
                        JS_FreeValue(ctx, v);
                        parquet_read_opts_free(out);
                        JS_ThrowRangeError(ctx, "dyna:parquet: options.rowGroups index out of range");
                        return -1;
                    }
                    out->rg_list[i] = (uint32_t)d;
                }
                out->ropts.row_groups = out->rg_list;
                out->ropts.nrow_groups = (uint32_t)len;
            }
        }
        JS_FreeValue(ctx, v);
    }

    v = JS_GetPropertyStr(ctx, opts, "maxBytes");
    if (JS_IsException(v)) {
        parquet_read_opts_free(out);
        return -1;
    }
    if (!JS_IsUndefined(v)) {
        double d = 0.0;
        if (!JS_IsNumber(v) || JS_ToFloat64(ctx, &d, v) < 0) {
            JS_FreeValue(ctx, v);
            parquet_read_opts_free(out);
            if (!JS_HasException(ctx))
                JS_ThrowTypeError(ctx, "dyna:parquet: options.maxBytes must be a positive integer");
            return -1;
        }
        JS_FreeValue(ctx, v);
        if (!isfinite(d) || d != floor(d) || d < 1.0 || d > 9007199254740991.0) {
            parquet_read_opts_free(out);
            JS_ThrowRangeError(ctx, "dyna:parquet: options.maxBytes must be a positive safe integer");
            return -1;
        }
        out->ropts.max_bytes = (size_t)d;
    } else {
        JS_FreeValue(ctx, v);
    }

    return 0;
}

static JSValue parquet_do_read(JSContext* ctx, const uint8_t* ptr, size_t len,
    const ParquetReadOptsHolder* holder)
{
    parquetk_col_schema_t* schema = NULL;
    parquetk_col_data_t* cols = NULL;
    uint32_t ncols = 0;
    uint64_t nrows = 0;
    parquetk_err_t err;
    JSValue tbl;

    if (holder->has_columns && holder->ropts.ncolumns == 0) {
        parquetk_meta_t meta;
        err = parquetk_read_metadata(ptr, len, &meta);
        if (err != PARQUETK_OK)
            return parquet_throw_err(ctx, err, "readParquet");
        nrows = meta.num_rows;
        if (holder->has_row_groups) {
            uint32_t i;
            nrows = 0;
            for (i = 0; i < holder->ropts.nrow_groups; i++) {
                uint64_t rg_rows;
                if (holder->ropts.row_groups[i] >= meta.num_row_groups) {
                    parquetk_meta_free(&meta);
                    return JS_ThrowRangeError(ctx, "dyna:parquet: row group index out of range");
                }
                rg_rows = meta.row_groups[holder->ropts.row_groups[i]].num_rows;
                if (rg_rows > UINT64_MAX - nrows) {
                    parquetk_meta_free(&meta);
                    return JS_ThrowRangeError(ctx, "dyna:parquet: row count overflow");
                }
                nrows += rg_rows;
            }
        }
        parquetk_meta_free(&meta);
        return parquet_build_table_obj(ctx, NULL, NULL, 0, nrows);
    }

    if (holder->has_row_groups && holder->ropts.nrow_groups == 0) {
        parquetk_meta_t meta;
        parquetk_col_schema_t* sel_sc = NULL;
        parquetk_col_data_t* sel_cols = NULL;
        uint32_t sel_n = 0;
        uint32_t i;

        err = parquetk_read_metadata(ptr, len, &meta);
        if (err != PARQUETK_OK)
            return parquet_throw_err(ctx, err, "readParquet");
        if (holder->has_columns) {
            sel_n = holder->ropts.ncolumns;
            sel_sc = (parquetk_col_schema_t*)calloc(sel_n, sizeof(parquetk_col_schema_t));
            sel_cols = (parquetk_col_data_t*)calloc(sel_n, sizeof(parquetk_col_data_t));
            if (!sel_sc || !sel_cols) {
                free(sel_sc);
                free(sel_cols);
                parquetk_meta_free(&meta);
                return JS_ThrowOutOfMemory(ctx);
            }
            for (i = 0; i < sel_n; i++) {
                uint32_t k;
                int found = 0;
                for (k = 0; k < meta.num_cols; k++) {
                    if (strcmp(meta.schema[k].name, holder->ropts.columns[i]) == 0) {
                        sel_sc[i] = meta.schema[k];
                        found = 1;
                        break;
                    }
                }
                if (!found) {
                    free(sel_sc);
                    free(sel_cols);
                    parquetk_meta_free(&meta);
                    return JS_ThrowRangeError(ctx, "dyna:parquet: unknown column in projection");
                }
            }
            tbl = parquet_build_table_obj(ctx, sel_sc, sel_cols, sel_n, 0);
            free(sel_sc);
            free(sel_cols);
        } else {
            sel_cols = meta.num_cols ? (parquetk_col_data_t*)calloc(meta.num_cols, sizeof(parquetk_col_data_t)) : NULL;
            if (meta.num_cols && !sel_cols) {
                parquetk_meta_free(&meta);
                return JS_ThrowOutOfMemory(ctx);
            }
            tbl = parquet_build_table_obj(ctx, meta.schema, sel_cols, meta.num_cols, 0);
            free(sel_cols);
        }
        parquetk_meta_free(&meta);
        return tbl;
    }

    err = DYN_OFFLOAD_CPU(parquetk_read(ptr, len, &holder->ropts, &schema, &cols, &ncols, &nrows));
    if (err != PARQUETK_OK)
        return parquet_throw_err(ctx, err, "readParquet");

    tbl = parquet_build_table_obj(ctx, schema, cols, ncols, nrows);
    parquetk_table_free(schema, cols, ncols);
    return tbl;
}

static JSValue parquet_fn_read_metadata(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    const uint8_t* ptr = NULL;
    size_t len = 0;
    JSValue keep = JS_UNDEFINED;
    parquetk_meta_t meta;
    parquetk_err_t err;
    JSValue res;

    (void)this_val;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "dyna:parquet: readParquetMetadata requires bytes argument");
    if (argc >= 2 && !JS_IsUndefined(argv[1])) {
        if (dyn_opts_strict(ctx, argv[1], NULL, 0) < 0)
            return JS_EXCEPTION;
    }
    if (parquet_get_bytes(ctx, argv[0], &ptr, &len, &keep, "bytes") < 0)
        return JS_EXCEPTION;

    memset(&meta, 0, sizeof(meta));
    err = parquetk_read_metadata(ptr ? ptr : (const uint8_t*)"", len, &meta);
    JS_FreeValue(ctx, keep);
    if (err != PARQUETK_OK)
        return parquet_throw_err(ctx, err, "readParquetMetadata");

    res = parquet_build_meta_obj(ctx, &meta);
    parquetk_meta_free(&meta);
    return res;
}

static JSValue parquet_fn_read_impl(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    const uint8_t* ptr = NULL;
    size_t len = 0;
    JSValue keep = JS_UNDEFINED;
    ParquetReadOptsHolder holder;
    JSBufferLock lock = { JS_UNDEFINED, 0 };
    JSValue res;

    (void)this_val;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "dyna:parquet: readParquet requires bytes argument");
    if (parquet_parse_read_opts(ctx, argc >= 2 ? argv[1] : JS_UNDEFINED, 1, &holder) < 0)
        return JS_EXCEPTION;
    if (parquet_get_bytes(ctx, argv[0], &ptr, &len, &keep, "bytes") < 0) {
        parquet_read_opts_free(&holder);
        return JS_EXCEPTION;
    }
    if (JS_LockArrayBuffer(ctx, argv[0], 0, &lock) < 0) {
        parquet_read_opts_free(&holder);
        JS_FreeValue(ctx, keep);
        return JS_EXCEPTION;
    }
    JS_FreeValue(ctx, keep);

    res = parquet_do_read(ctx, ptr ? ptr : (const uint8_t*)"", len, &holder);
    JS_UnlockArrayBuffer(ctx, &lock);
    parquet_read_opts_free(&holder);
    return res;
}

static JSValue parquet_fn_read(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    return dyn_fiber_call(ctx, parquet_fn_read_impl, this_val, argc, argv);
}

typedef struct {
    char* name;
    parquetk_phys_t phys;
    parquetk_logical_t logical;
    int32_t fixed_len;
    int nullable;
    int has_phys;
    int has_logical;
    int has_nullable;
    int has_fixed_len;
} ParquetSchemaOverride;

static void parquet_overrides_free(ParquetSchemaOverride* ov, uint32_t n)
{
    uint32_t i;
    if (!ov)
        return;
    for (i = 0; i < n; i++)
        free(ov[i].name);
    free(ov);
}

static int parquet_parse_schema_overrides(JSContext* ctx, JSValueConst arr,
    ParquetSchemaOverride** out_ov, uint32_t* out_n)
{
    int64_t len = 0;
    int64_t i;
    ParquetSchemaOverride* ov = NULL;

    *out_ov = NULL;
    *out_n = 0;
    if (JS_IsUndefined(arr))
        return 0;
    if (!JS_IsArray(ctx, arr)) {
        JS_ThrowTypeError(ctx, "dyna:parquet: options.schema must be an array");
        return -1;
    }
    if (dyn_js_len(ctx, arr, &len) < 0)
        return -1;
    if (len < 0 || len > 16384) {
        JS_ThrowRangeError(ctx, "dyna:parquet: options.schema length out of range");
        return -1;
    }
    if (len == 0)
        return 0;

    ov = (ParquetSchemaOverride*)calloc((size_t)len, sizeof(ParquetSchemaOverride));
    if (!ov) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }

    for (i = 0; i < len; i++) {
        JSValue item = parquet_arr_get(ctx, arr, (uint32_t)i);
        JSValue v;
        const char* s;
        size_t slen = 0;
        int64_t j;

        if (JS_IsException(item))
            goto fail;
        if (dyn_opts_strict(ctx, item, parquet_schema_item_keys,
                (int)(sizeof(parquet_schema_item_keys) / sizeof(parquet_schema_item_keys[0])))
            < 0) {
            JS_FreeValue(ctx, item);
            goto fail;
        }
        v = JS_GetPropertyStr(ctx, item, "name");
        if (JS_IsException(v)) {
            JS_FreeValue(ctx, item);
            goto fail;
        }
        if (!JS_IsString(v)) {
            JS_FreeValue(ctx, v);
            JS_FreeValue(ctx, item);
            JS_ThrowTypeError(ctx, "dyna:parquet: schema entry name must be a string");
            goto fail;
        }
        s = dyn_nat_cstring_nonul_len(ctx, &slen, v, "schema.name");
        JS_FreeValue(ctx, v);
        if (!s) {
            JS_FreeValue(ctx, item);
            goto fail;
        }
        ov[i].name = (char*)malloc(slen + 1u);
        if (!ov[i].name) {
            JS_FreeCString(ctx, s);
            JS_FreeValue(ctx, item);
            JS_ThrowOutOfMemory(ctx);
            goto fail;
        }
        memcpy(ov[i].name, s, slen + 1u);
        JS_FreeCString(ctx, s);

        for (j = 0; j < i; j++) {
            if (strcmp(ov[j].name, ov[i].name) == 0) {
                JS_FreeValue(ctx, item);
                JS_ThrowRangeError(ctx, "dyna:parquet: duplicate column name in options.schema");
                goto fail;
            }
        }

        v = JS_GetPropertyStr(ctx, item, "physicalType");
        if (JS_IsException(v)) {
            JS_FreeValue(ctx, item);
            goto fail;
        }
        if (!JS_IsUndefined(v)) {
            int rc = parquet_parse_phys(ctx, v, &ov[i].phys);
            JS_FreeValue(ctx, v);
            if (rc < 0) {
                JS_FreeValue(ctx, item);
                goto fail;
            }
            ov[i].has_phys = 1;
        } else {
            JS_FreeValue(ctx, v);
        }

        v = JS_GetPropertyStr(ctx, item, "logicalType");
        if (JS_IsException(v)) {
            JS_FreeValue(ctx, item);
            goto fail;
        }
        if (!JS_IsUndefined(v)) {
            int rc = parquet_parse_logical(ctx, v, &ov[i].logical);
            JS_FreeValue(ctx, v);
            if (rc < 0) {
                JS_FreeValue(ctx, item);
                goto fail;
            }
            ov[i].has_logical = 1;
        } else {
            JS_FreeValue(ctx, v);
        }

        v = JS_GetPropertyStr(ctx, item, "nullable");
        if (JS_IsException(v)) {
            JS_FreeValue(ctx, item);
            goto fail;
        }
        if (!JS_IsUndefined(v)) {
            if (!JS_IsBool(v)) {
                JS_FreeValue(ctx, v);
                JS_FreeValue(ctx, item);
                JS_ThrowTypeError(ctx, "dyna:parquet: schema.nullable must be a boolean");
                goto fail;
            }
            ov[i].nullable = JS_ToBool(ctx, v);
            ov[i].has_nullable = 1;
        }
        JS_FreeValue(ctx, v);

        v = JS_GetPropertyStr(ctx, item, "fixedLen");
        if (JS_IsException(v)) {
            JS_FreeValue(ctx, item);
            goto fail;
        }
        if (!JS_IsUndefined(v)) {
            double d = 0.0;
            if (!JS_IsNumber(v) || JS_ToFloat64(ctx, &d, v) < 0) {
                JS_FreeValue(ctx, v);
                JS_FreeValue(ctx, item);
                if (!JS_HasException(ctx))
                    JS_ThrowTypeError(ctx, "dyna:parquet: schema.fixedLen must be a positive integer");
                goto fail;
            }
            JS_FreeValue(ctx, v);
            if (!isfinite(d) || d != floor(d) || d < 0.0 || d > (double)INT32_MAX) {
                JS_FreeValue(ctx, item);
                JS_ThrowRangeError(ctx, "dyna:parquet: schema.fixedLen out of range");
                goto fail;
            }
            ov[i].fixed_len = (int32_t)d;
            ov[i].has_fixed_len = 1;
        } else {
            JS_FreeValue(ctx, v);
        }

        JS_FreeValue(ctx, item);
    }

    *out_ov = ov;
    *out_n = (uint32_t)len;
    return 0;

fail:
    parquet_overrides_free(ov, (uint32_t)len);
    return -1;
}

static int parquet_ensure_validity(parquetk_col_data_t* col, uint64_t nrows)
{
    size_t vbytes;
    if (col->validity || nrows == 0)
        return 0;
    vbytes = (size_t)((nrows + 7u) / 8u);
    col->validity = (uint8_t*)malloc(vbytes);
    if (!col->validity)
        return -1;
    memset(col->validity, 0xFF, vbytes);
    return 0;
}

static int parquet_extract_typed_array_col(JSContext* ctx, JSValueConst col_val,
    const ParquetSchemaOverride* ov, parquetk_col_schema_t* sc,
    parquetk_col_data_t* col, uint64_t* out_nrows)
{
    JSValue ab = JS_UNDEFINED;
    double doff = 0.0, dlen = 0.0;
    int vtype = -1;
    size_t ab_len = 0, off, blen;
    uint8_t* base;
    const uint8_t* ptr;
    uint64_t n = 0;
    uint64_t r;

    if (JS_GetViewInfo(ctx, col_val, &ab, &doff, &dlen, &vtype) <= 0) {
        if (!JS_HasException(ctx))
            JS_ThrowTypeError(ctx, "dyna:parquet: invalid TypedArray column");
        return -1;
    }
    if (JS_IsSharedArrayBuffer(ab)) {
        JS_FreeValue(ctx, ab);
        JS_ThrowTypeError(ctx, "dyna:parquet: SharedArrayBuffer is not supported");
        return -1;
    }
    if (vtype == JS_VIEW_TYPE_DATAVIEW || vtype == JS_TYPED_ARRAY_FLOAT16) {
        JS_FreeValue(ctx, ab);
        JS_ThrowTypeError(ctx, "dyna:parquet: unsupported view type for column");
        return -1;
    }
    off = (size_t)doff;
    blen = (size_t)dlen;
    base = JS_GetArrayBuffer(ctx, &ab_len, ab);
    if (!base && (blen > 0 || JS_HasException(ctx))) {
        JS_FreeValue(ctx, ab);
        if (!JS_HasException(ctx))
            JS_ThrowTypeError(ctx, "dyna:parquet: detached ArrayBuffer in column");
        return -1;
    }
    if (off > ab_len || blen > ab_len - off) {
        JS_FreeValue(ctx, ab);
        JS_ThrowRangeError(ctx, "dyna:parquet: TypedArray view out of bounds");
        return -1;
    }
    ptr = base ? (base + off) : NULL;

    switch (vtype) {
    case JS_TYPED_ARRAY_INT32:
        n = (uint64_t)(blen / 4u);
        sc->phys = ov && ov->has_phys ? ov->phys : PARQUETK_INT32;
        sc->logical = ov && ov->has_logical ? ov->logical : PARQUETK_LOG_NONE;
        if (sc->phys == PARQUETK_INT32) {
            if (n > 0) {
                col->v.i32 = (int32_t*)malloc((size_t)n * sizeof(int32_t));
                if (!col->v.i32) {
                    JS_FreeValue(ctx, ab);
                    JS_ThrowOutOfMemory(ctx);
                    return -1;
                }
                memcpy(col->v.i32, ptr, (size_t)n * sizeof(int32_t));
            }
        } else if (sc->phys == PARQUETK_INT64) {
            const int32_t* src = (const int32_t*)(const void*)ptr;
            if (n > 0) {
                col->v.i64 = (int64_t*)malloc((size_t)n * sizeof(int64_t));
                if (!col->v.i64) {
                    JS_FreeValue(ctx, ab);
                    JS_ThrowOutOfMemory(ctx);
                    return -1;
                }
                for (r = 0; r < n; r++)
                    col->v.i64[r] = (int64_t)src[r];
            }
        } else {
            JS_FreeValue(ctx, ab);
            JS_ThrowTypeError(ctx, "dyna:parquet: incompatible physicalType for Int32Array");
            return -1;
        }
        break;
    case JS_TYPED_ARRAY_UINT32:
        n = (uint64_t)(blen / 4u);
        sc->phys = ov && ov->has_phys ? ov->phys : PARQUETK_INT32;
        sc->logical = ov && ov->has_logical ? ov->logical : PARQUETK_LOG_UINT32;
        if (sc->phys == PARQUETK_INT32) {
            if (n > 0) {
                col->v.i32 = (int32_t*)malloc((size_t)n * sizeof(int32_t));
                if (!col->v.i32) {
                    JS_FreeValue(ctx, ab);
                    JS_ThrowOutOfMemory(ctx);
                    return -1;
                }
                memcpy(col->v.i32, ptr, (size_t)n * sizeof(int32_t));
            }
        } else if (sc->phys == PARQUETK_INT64) {
            const uint32_t* src = (const uint32_t*)(const void*)ptr;
            if (n > 0) {
                col->v.i64 = (int64_t*)malloc((size_t)n * sizeof(int64_t));
                if (!col->v.i64) {
                    JS_FreeValue(ctx, ab);
                    JS_ThrowOutOfMemory(ctx);
                    return -1;
                }
                for (r = 0; r < n; r++)
                    col->v.i64[r] = (int64_t)src[r];
            }
        } else {
            JS_FreeValue(ctx, ab);
            JS_ThrowTypeError(ctx, "dyna:parquet: incompatible physicalType for Uint32Array");
            return -1;
        }
        break;
    case JS_TYPED_ARRAY_INT16: {
        const int16_t* src = (const int16_t*)(const void*)ptr;
        n = (uint64_t)(blen / 2u);
        sc->phys = ov && ov->has_phys ? ov->phys : PARQUETK_INT32;
        sc->logical = ov && ov->has_logical ? ov->logical : PARQUETK_LOG_INT16;
        if (sc->phys != PARQUETK_INT32) {
            JS_FreeValue(ctx, ab);
            JS_ThrowTypeError(ctx, "dyna:parquet: incompatible physicalType for Int16Array");
            return -1;
        }
        if (n > 0) {
            col->v.i32 = (int32_t*)malloc((size_t)n * sizeof(int32_t));
            if (!col->v.i32) {
                JS_FreeValue(ctx, ab);
                JS_ThrowOutOfMemory(ctx);
                return -1;
            }
            for (r = 0; r < n; r++)
                col->v.i32[r] = (int32_t)src[r];
        }
        break;
    }
    case JS_TYPED_ARRAY_UINT16: {
        const uint16_t* src = (const uint16_t*)(const void*)ptr;
        n = (uint64_t)(blen / 2u);
        sc->phys = ov && ov->has_phys ? ov->phys : PARQUETK_INT32;
        sc->logical = ov && ov->has_logical ? ov->logical : PARQUETK_LOG_UINT16;
        if (sc->phys != PARQUETK_INT32) {
            JS_FreeValue(ctx, ab);
            JS_ThrowTypeError(ctx, "dyna:parquet: incompatible physicalType for Uint16Array");
            return -1;
        }
        if (n > 0) {
            col->v.i32 = (int32_t*)malloc((size_t)n * sizeof(int32_t));
            if (!col->v.i32) {
                JS_FreeValue(ctx, ab);
                JS_ThrowOutOfMemory(ctx);
                return -1;
            }
            for (r = 0; r < n; r++)
                col->v.i32[r] = (int32_t)src[r];
        }
        break;
    }
    case JS_TYPED_ARRAY_INT8: {
        const int8_t* src = (const int8_t*)ptr;
        n = (uint64_t)blen;
        sc->phys = ov && ov->has_phys ? ov->phys : PARQUETK_INT32;
        sc->logical = ov && ov->has_logical ? ov->logical : PARQUETK_LOG_INT8;
        if (sc->phys != PARQUETK_INT32) {
            JS_FreeValue(ctx, ab);
            JS_ThrowTypeError(ctx, "dyna:parquet: incompatible physicalType for Int8Array");
            return -1;
        }
        if (n > 0) {
            col->v.i32 = (int32_t*)malloc((size_t)n * sizeof(int32_t));
            if (!col->v.i32) {
                JS_FreeValue(ctx, ab);
                JS_ThrowOutOfMemory(ctx);
                return -1;
            }
            for (r = 0; r < n; r++)
                col->v.i32[r] = (int32_t)src[r];
        }
        break;
    }
    case JS_TYPED_ARRAY_UINT8:
    case JS_TYPED_ARRAY_UINT8C:
        if (ov && ov->has_phys && ov->phys == PARQUETK_BOOL) {
            n = (uint64_t)blen;
            sc->phys = PARQUETK_BOOL;
            sc->logical = ov->has_logical ? ov->logical : PARQUETK_LOG_NONE;
            if (n > 0) {
                col->v.bools = (uint8_t*)malloc((size_t)n);
                if (!col->v.bools) {
                    JS_FreeValue(ctx, ab);
                    JS_ThrowOutOfMemory(ctx);
                    return -1;
                }
                for (r = 0; r < n; r++)
                    col->v.bools[r] = ptr[r] ? 1u : 0u;
            }
        } else if (ov && ov->has_phys && ov->phys == PARQUETK_FIXED_LEN_BYTE_ARRAY) {
            int32_t fl = ov->has_fixed_len ? ov->fixed_len
                : (ov->has_logical && ov->logical == PARQUETK_LOG_UUID ? 16 : 0);
            if (fl <= 0 || (blen % (size_t)fl) != 0) {
                JS_FreeValue(ctx, ab);
                JS_ThrowRangeError(ctx, "dyna:parquet: Uint8Array length must be a multiple of fixedLen");
                return -1;
            }
            n = (uint64_t)(blen / (size_t)fl);
            sc->phys = PARQUETK_FIXED_LEN_BYTE_ARRAY;
            sc->logical = ov->has_logical ? ov->logical : PARQUETK_LOG_NONE;
            sc->fixed_len = fl;
            if (blen > 0) {
                col->v.fixed = (uint8_t*)malloc(blen);
                if (!col->v.fixed) {
                    JS_FreeValue(ctx, ab);
                    JS_ThrowOutOfMemory(ctx);
                    return -1;
                }
                memcpy(col->v.fixed, ptr, blen);
            }
        } else {
            n = (uint64_t)blen;
            sc->phys = ov && ov->has_phys ? ov->phys : PARQUETK_INT32;
            sc->logical = ov && ov->has_logical ? ov->logical : PARQUETK_LOG_UINT8;
            if (sc->phys != PARQUETK_INT32) {
                JS_FreeValue(ctx, ab);
                JS_ThrowTypeError(ctx, "dyna:parquet: incompatible physicalType for Uint8Array");
                return -1;
            }
            if (n > 0) {
                col->v.i32 = (int32_t*)malloc((size_t)n * sizeof(int32_t));
                if (!col->v.i32) {
                    JS_FreeValue(ctx, ab);
                    JS_ThrowOutOfMemory(ctx);
                    return -1;
                }
                for (r = 0; r < n; r++)
                    col->v.i32[r] = (int32_t)ptr[r];
            }
        }
        break;
    case JS_TYPED_ARRAY_BIG_INT64:
    case JS_TYPED_ARRAY_BIG_UINT64:
        n = (uint64_t)(blen / 8u);
        sc->phys = ov && ov->has_phys ? ov->phys : PARQUETK_INT64;
        sc->logical = ov && ov->has_logical ? ov->logical
            : (vtype == JS_TYPED_ARRAY_BIG_UINT64 ? PARQUETK_LOG_UINT64 : PARQUETK_LOG_NONE);
        if (sc->phys != PARQUETK_INT64) {
            JS_FreeValue(ctx, ab);
            JS_ThrowTypeError(ctx, "dyna:parquet: incompatible physicalType for BigInt64Array");
            return -1;
        }
        if (n > 0) {
            col->v.i64 = (int64_t*)malloc((size_t)n * sizeof(int64_t));
            if (!col->v.i64) {
                JS_FreeValue(ctx, ab);
                JS_ThrowOutOfMemory(ctx);
                return -1;
            }
            memcpy(col->v.i64, ptr, (size_t)n * sizeof(int64_t));
        }
        break;
    case JS_TYPED_ARRAY_FLOAT32:
        n = (uint64_t)(blen / 4u);
        sc->phys = ov && ov->has_phys ? ov->phys : PARQUETK_FLOAT;
        sc->logical = ov && ov->has_logical ? ov->logical : PARQUETK_LOG_NONE;
        if (sc->phys == PARQUETK_FLOAT) {
            if (n > 0) {
                col->v.f32 = (float*)malloc((size_t)n * sizeof(float));
                if (!col->v.f32) {
                    JS_FreeValue(ctx, ab);
                    JS_ThrowOutOfMemory(ctx);
                    return -1;
                }
                memcpy(col->v.f32, ptr, (size_t)n * sizeof(float));
            }
        } else if (sc->phys == PARQUETK_DOUBLE) {
            const float* src = (const float*)(const void*)ptr;
            if (n > 0) {
                col->v.f64 = (double*)malloc((size_t)n * sizeof(double));
                if (!col->v.f64) {
                    JS_FreeValue(ctx, ab);
                    JS_ThrowOutOfMemory(ctx);
                    return -1;
                }
                for (r = 0; r < n; r++)
                    col->v.f64[r] = (double)src[r];
            }
        } else {
            JS_FreeValue(ctx, ab);
            JS_ThrowTypeError(ctx, "dyna:parquet: incompatible physicalType for Float32Array");
            return -1;
        }
        break;
    case JS_TYPED_ARRAY_FLOAT64: {
        const double* src = (const double*)(const void*)ptr;
        n = (uint64_t)(blen / 8u);
        sc->phys = ov && ov->has_phys ? ov->phys : PARQUETK_DOUBLE;
        sc->logical = ov && ov->has_logical ? ov->logical : PARQUETK_LOG_NONE;
        if (sc->phys == PARQUETK_DOUBLE) {
            if (n > 0) {
                col->v.f64 = (double*)malloc((size_t)n * sizeof(double));
                if (!col->v.f64) {
                    JS_FreeValue(ctx, ab);
                    JS_ThrowOutOfMemory(ctx);
                    return -1;
                }
                memcpy(col->v.f64, ptr, (size_t)n * sizeof(double));
            }
        } else if (sc->phys == PARQUETK_FLOAT) {
            if (n > 0) {
                col->v.f32 = (float*)malloc((size_t)n * sizeof(float));
                if (!col->v.f32) {
                    JS_FreeValue(ctx, ab);
                    JS_ThrowOutOfMemory(ctx);
                    return -1;
                }
                for (r = 0; r < n; r++)
                    col->v.f32[r] = (float)src[r];
            }
        } else if (sc->phys == PARQUETK_INT64) {
            if (n > 0) {
                col->v.i64 = (int64_t*)malloc((size_t)n * sizeof(int64_t));
                if (!col->v.i64) {
                    JS_FreeValue(ctx, ab);
                    JS_ThrowOutOfMemory(ctx);
                    return -1;
                }
                for (r = 0; r < n; r++) {
                    double d = src[r];
                    if (!isfinite(d) || d < -9223372036854775808.0 || d >= 9223372036854775808.0) {
                        JS_FreeValue(ctx, ab);
                        JS_ThrowRangeError(ctx, "dyna:parquet: Float64Array value out of INT64 range");
                        return -1;
                    }
                    col->v.i64[r] = (int64_t)d;
                }
            }
        } else if (sc->phys == PARQUETK_INT32) {
            if (n > 0) {
                col->v.i32 = (int32_t*)malloc((size_t)n * sizeof(int32_t));
                if (!col->v.i32) {
                    JS_FreeValue(ctx, ab);
                    JS_ThrowOutOfMemory(ctx);
                    return -1;
                }
                for (r = 0; r < n; r++) {
                    double d = src[r];
                    if (!isfinite(d) || d < (double)INT32_MIN || d > (double)INT32_MAX) {
                        JS_FreeValue(ctx, ab);
                        JS_ThrowRangeError(ctx, "dyna:parquet: Float64Array value out of INT32 range");
                        return -1;
                    }
                    col->v.i32[r] = (int32_t)d;
                }
            }
        } else {
            JS_FreeValue(ctx, ab);
            JS_ThrowTypeError(ctx, "dyna:parquet: incompatible physicalType for Float64Array");
            return -1;
        }
        break;
    }
    default:
        JS_FreeValue(ctx, ab);
        JS_ThrowTypeError(ctx, "dyna:parquet: unsupported TypedArray column type");
        return -1;
    }

    JS_FreeValue(ctx, ab);
    col->nrows = n;
    *out_nrows = n;
    return 0;
}

static int parquet_extract_dict_col(JSContext* ctx, JSValueConst col_val,
    const ParquetSchemaOverride* ov, parquetk_col_schema_t* sc,
    parquetk_col_data_t* col, uint64_t* out_nrows)
{
    JSValue codes_v = JS_UNDEFINED;
    JSValue values_v = JS_UNDEFINED;
    JSValue ab = JS_UNDEFINED;
    double doff = 0.0, dlen = 0.0;
    int vtype = -1;
    size_t ab_len = 0, off, blen;
    uint8_t* base;
    const int32_t* codes;
    uint64_t nrows;
    int64_t nvals = 0;
    const char** strs = NULL;
    size_t* slens = NULL;
    int64_t i;
    uint64_t r;
    parquetk_buf_t bbuf;

    parquetk_buf_init(&bbuf);
    if (dyn_opts_strict(ctx, col_val, parquet_dict_keys, 2) < 0)
        return -1;

    codes_v = JS_GetPropertyStr(ctx, col_val, "codes");
    if (JS_IsException(codes_v))
        return -1;
    values_v = JS_GetPropertyStr(ctx, col_val, "values");
    if (JS_IsException(values_v)) {
        JS_FreeValue(ctx, codes_v);
        return -1;
    }
    if (!JS_IsArray(ctx, values_v) || dyn_js_len(ctx, values_v, &nvals) < 0) {
        JS_FreeValue(ctx, codes_v);
        JS_FreeValue(ctx, values_v);
        if (!JS_HasException(ctx))
            JS_ThrowTypeError(ctx, "dyna:parquet: dictionary column values must be a string array");
        return -1;
    }
    if (nvals < 0 || nvals > INT32_MAX) {
        JS_FreeValue(ctx, codes_v);
        JS_FreeValue(ctx, values_v);
        JS_ThrowRangeError(ctx, "dyna:parquet: dictionary values length out of range");
        return -1;
    }

    if (nvals > 0) {
        strs = (const char**)calloc((size_t)nvals, sizeof(const char*));
        slens = (size_t*)calloc((size_t)nvals, sizeof(size_t));
        if (!strs || !slens) {
            JS_ThrowOutOfMemory(ctx);
            goto fail;
        }
        for (i = 0; i < nvals; i++) {
            JSValue sv = parquet_arr_get(ctx, values_v, (uint32_t)i);
            if (JS_IsException(sv))
                goto fail;
            if (!JS_IsString(sv)) {
                JS_FreeValue(ctx, sv);
                JS_ThrowTypeError(ctx, "dyna:parquet: dictionary values entries must be strings");
                goto fail;
            }
            strs[i] = JS_ToCStringLen(ctx, &slens[i], sv);
            JS_FreeValue(ctx, sv);
            if (!strs[i])
                goto fail;
        }
    }

    if (JS_GetBufferKind(codes_v) != JS_BUFFER_KIND_VIEW
        || JS_GetViewInfo(ctx, codes_v, &ab, &doff, &dlen, &vtype) <= 0
        || vtype != JS_TYPED_ARRAY_INT32) {
        if (!JS_HasException(ctx))
            JS_ThrowTypeError(ctx, "dyna:parquet: dictionary column codes must be an Int32Array");
        goto fail;
    }
    if (JS_IsSharedArrayBuffer(ab)) {
        JS_ThrowTypeError(ctx, "dyna:parquet: SharedArrayBuffer is not supported");
        goto fail;
    }
    off = (size_t)doff;
    blen = (size_t)dlen;
    base = JS_GetArrayBuffer(ctx, &ab_len, ab);
    if (!base && (blen > 0 || JS_HasException(ctx))) {
        if (!JS_HasException(ctx))
            JS_ThrowTypeError(ctx, "dyna:parquet: detached ArrayBuffer in dictionary codes");
        goto fail;
    }
    if (off > ab_len || blen > ab_len - off) {
        JS_ThrowRangeError(ctx, "dyna:parquet: dictionary codes view out of bounds");
        goto fail;
    }
    codes = (const int32_t*)(const void*)(base ? (base + off) : NULL);
    nrows = (uint64_t)(blen / sizeof(int32_t));

    sc->phys = ov && ov->has_phys ? ov->phys : PARQUETK_BYTE_ARRAY;
    sc->logical = ov && ov->has_logical ? ov->logical : PARQUETK_LOG_UTF8;
    if (sc->phys != PARQUETK_BYTE_ARRAY) {
        JS_ThrowTypeError(ctx, "dyna:parquet: dictionary column requires BYTE_ARRAY physicalType");
        goto fail;
    }

    col->offsets = (uint32_t*)calloc((size_t)nrows + 1u, sizeof(uint32_t));
    if (!col->offsets) {
        JS_ThrowOutOfMemory(ctx);
        goto fail;
    }
    for (r = 0; r < nrows; r++) {
        int32_t code = codes[r];
        if (code < 0 || (int64_t)code >= nvals) {
            JS_ThrowRangeError(ctx, "dyna:parquet: dictionary code out of range");
            goto fail;
        }
        if (bbuf.len > (size_t)UINT32_MAX - slens[code]) {
            JS_ThrowRangeError(ctx, "dyna:parquet: string column exceeds 4 GiB limit");
            goto fail;
        }
        col->offsets[r] = (uint32_t)bbuf.len;
        if (slens[code] > 0) {
            parquetk_err_t err = parquetk_buf_put_bytes(&bbuf, strs[code], slens[code]);
            if (err != PARQUETK_OK) {
                parquet_throw_err(ctx, err, "writeParquet");
                goto fail;
            }
        }
    }
    col->offsets[nrows] = (uint32_t)bbuf.len;
    col->bytes = bbuf.p;
    col->bytes_len = bbuf.len;
    bbuf.p = NULL;
    col->nrows = nrows;
    *out_nrows = nrows;

    for (i = 0; i < nvals; i++) {
        if (strs[i])
            JS_FreeCString(ctx, strs[i]);
    }
    free(strs);
    free(slens);
    JS_FreeValue(ctx, ab);
    JS_FreeValue(ctx, codes_v);
    JS_FreeValue(ctx, values_v);
    return 0;

fail:
    parquetk_buf_free(&bbuf);
    if (strs) {
        for (i = 0; i < nvals; i++) {
            if (strs[i])
                JS_FreeCString(ctx, strs[i]);
        }
        free(strs);
    }
    free(slens);
    JS_FreeValue(ctx, ab);
    JS_FreeValue(ctx, codes_v);
    JS_FreeValue(ctx, values_v);
    return -1;
}

static int parquet_extract_array_col(JSContext* ctx, JSValueConst col_val,
    const ParquetSchemaOverride* ov, parquetk_col_schema_t* sc,
    parquetk_col_data_t* col, uint64_t* out_nrows)
{
    int64_t len64 = 0;
    uint64_t nrows, r;
    int inferred = 0;
    int bytes_as_str = 0;
    parquetk_buf_t bbuf;

    parquetk_buf_init(&bbuf);
    if (dyn_js_len(ctx, col_val, &len64) < 0)
        return -1;
    if (len64 < 0 || len64 > (int64_t)UINT32_MAX) {
        JS_ThrowRangeError(ctx, "dyna:parquet: column length out of range");
        return -1;
    }
    nrows = (uint64_t)len64;

    if (ov && ov->has_phys) {
        sc->phys = ov->phys;
        sc->logical = ov->has_logical ? ov->logical : PARQUETK_LOG_NONE;
        if (sc->phys == PARQUETK_FIXED_LEN_BYTE_ARRAY) {
            sc->fixed_len = ov->has_fixed_len ? ov->fixed_len
                : (sc->logical == PARQUETK_LOG_UUID ? 16 : 0);
            if (sc->fixed_len <= 0) {
                JS_ThrowRangeError(ctx, "dyna:parquet: FIXED_LEN_BYTE_ARRAY requires fixedLen > 0");
                return -1;
            }
        }
        bytes_as_str = (sc->logical == PARQUETK_LOG_UTF8 || sc->logical == PARQUETK_LOG_JSON);
    } else {
        for (r = 0; r < nrows; r++) {
            JSValue elem = parquet_arr_get(ctx, col_val, (uint32_t)r);
            if (JS_IsException(elem))
                return -1;
            if (JS_IsNull(elem) || JS_IsUndefined(elem)) {
                JS_FreeValue(ctx, elem);
                continue;
            }
            if (JS_IsBool(elem)) {
                sc->phys = PARQUETK_BOOL;
                sc->logical = ov && ov->has_logical ? ov->logical : PARQUETK_LOG_NONE;
            } else if (JS_IsString(elem)) {
                sc->phys = PARQUETK_BYTE_ARRAY;
                sc->logical = ov && ov->has_logical ? ov->logical : PARQUETK_LOG_UTF8;
                bytes_as_str = 1;
            } else if (JS_IsBigInt(ctx, elem)) {
                sc->phys = PARQUETK_INT64;
                sc->logical = ov && ov->has_logical ? ov->logical : PARQUETK_LOG_NONE;
            } else if (JS_IsNumber(elem)) {
                sc->phys = PARQUETK_DOUBLE;
                sc->logical = ov && ov->has_logical ? ov->logical : PARQUETK_LOG_NONE;
            } else if (JS_IsObject(elem) && JS_GetBufferKind(elem) != JS_BUFFER_KIND_NONE) {
                if (ov && ov->has_logical && ov->logical == PARQUETK_LOG_UUID) {
                    sc->phys = PARQUETK_FIXED_LEN_BYTE_ARRAY;
                    sc->logical = PARQUETK_LOG_UUID;
                    sc->fixed_len = ov->has_fixed_len ? ov->fixed_len : 16;
                } else {
                    sc->phys = PARQUETK_BYTE_ARRAY;
                    sc->logical = ov && ov->has_logical ? ov->logical : PARQUETK_LOG_NONE;
                }
            } else {
                JS_FreeValue(ctx, elem);
                JS_ThrowTypeError(ctx, "dyna:parquet: unsupported array element type");
                return -1;
            }
            JS_FreeValue(ctx, elem);
            inferred = 1;
            break;
        }
        if (!inferred) {
            sc->phys = PARQUETK_DOUBLE;
            sc->logical = ov && ov->has_logical ? ov->logical : PARQUETK_LOG_NONE;
            if (ov && ov->has_logical && (ov->logical == PARQUETK_LOG_UTF8 || ov->logical == PARQUETK_LOG_JSON)) {
                sc->phys = PARQUETK_BYTE_ARRAY;
                bytes_as_str = 1;
            } else if (ov && ov->has_logical && ov->logical == PARQUETK_LOG_UUID) {
                sc->phys = PARQUETK_FIXED_LEN_BYTE_ARRAY;
                sc->fixed_len = ov->has_fixed_len ? ov->fixed_len : 16;
            }
        }
    }

    if (sc->phys == PARQUETK_BYTE_ARRAY) {
        col->offsets = (uint32_t*)calloc((size_t)nrows + 1u, sizeof(uint32_t));
        if (!col->offsets) {
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
    } else if (nrows > 0) {
        size_t esz = 1u;
        if (sc->phys == PARQUETK_INT32 || sc->phys == PARQUETK_FLOAT)
            esz = 4u;
        else if (sc->phys == PARQUETK_INT64 || sc->phys == PARQUETK_DOUBLE)
            esz = 8u;
        else if (sc->phys == PARQUETK_FIXED_LEN_BYTE_ARRAY)
            esz = (size_t)sc->fixed_len;
        if (nrows > (uint64_t)(SIZE_MAX / esz)) {
            JS_ThrowRangeError(ctx, "dyna:parquet: column allocation overflow");
            return -1;
        }
        col->v.raw = calloc((size_t)nrows, esz);
        if (!col->v.raw) {
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
    }

    switch (sc->phys) {
    case PARQUETK_BOOL:
        for (r = 0; r < nrows; r++) {
            JSValue elem = parquet_arr_get(ctx, col_val, (uint32_t)r);
            if (JS_IsException(elem))
                goto fail;
            if (JS_IsNull(elem) || JS_IsUndefined(elem)) {
                JS_FreeValue(ctx, elem);
                if (ov && ov->has_nullable && !ov->nullable) {
                    JS_ThrowTypeError(ctx, "dyna:parquet: null value in non-nullable column");
                    goto fail;
                }
                if (parquet_ensure_validity(col, nrows) < 0) {
                    JS_ThrowOutOfMemory(ctx);
                    goto fail;
                }
                parquetk_validity_set(col->validity, (size_t)r, 0);
                col->null_count++;
                sc->nullable = 1;
                continue;
            }
            if (!JS_IsBool(elem)) {
                JS_FreeValue(ctx, elem);
                JS_ThrowTypeError(ctx, "dyna:parquet: expected boolean element");
                goto fail;
            }
            col->v.bools[r] = JS_ToBool(ctx, elem) ? 1u : 0u;
            JS_FreeValue(ctx, elem);
        }
        break;
    case PARQUETK_INT32:
        for (r = 0; r < nrows; r++) {
            JSValue elem = parquet_arr_get(ctx, col_val, (uint32_t)r);
            double d = 0.0;
            if (JS_IsException(elem))
                goto fail;
            if (JS_IsNull(elem) || JS_IsUndefined(elem)) {
                JS_FreeValue(ctx, elem);
                if (ov && ov->has_nullable && !ov->nullable) {
                    JS_ThrowTypeError(ctx, "dyna:parquet: null value in non-nullable column");
                    goto fail;
                }
                if (parquet_ensure_validity(col, nrows) < 0) {
                    JS_ThrowOutOfMemory(ctx);
                    goto fail;
                }
                parquetk_validity_set(col->validity, (size_t)r, 0);
                col->null_count++;
                sc->nullable = 1;
                continue;
            }
            if (!JS_IsNumber(elem) || JS_ToFloat64(ctx, &d, elem) < 0) {
                JS_FreeValue(ctx, elem);
                if (!JS_HasException(ctx))
                    JS_ThrowTypeError(ctx, "dyna:parquet: expected number element for INT32");
                goto fail;
            }
            JS_FreeValue(ctx, elem);
            if (!isfinite(d) || d != floor(d) || d < (double)INT32_MIN || d > (double)UINT32_MAX) {
                JS_ThrowRangeError(ctx, "dyna:parquet: INT32 element out of range");
                goto fail;
            }
            col->v.i32[r] = (d > (double)INT32_MAX) ? (int32_t)(uint32_t)d : (int32_t)d;
        }
        break;
    case PARQUETK_INT64:
        for (r = 0; r < nrows; r++) {
            JSValue elem = parquet_arr_get(ctx, col_val, (uint32_t)r);
            if (JS_IsException(elem))
                goto fail;
            if (JS_IsNull(elem) || JS_IsUndefined(elem)) {
                JS_FreeValue(ctx, elem);
                if (ov && ov->has_nullable && !ov->nullable) {
                    JS_ThrowTypeError(ctx, "dyna:parquet: null value in non-nullable column");
                    goto fail;
                }
                if (parquet_ensure_validity(col, nrows) < 0) {
                    JS_ThrowOutOfMemory(ctx);
                    goto fail;
                }
                parquetk_validity_set(col->validity, (size_t)r, 0);
                col->null_count++;
                sc->nullable = 1;
                continue;
            }
            if (JS_IsBigInt(ctx, elem)) {
                int64_t v64 = 0;
                JSValue back;
                int same;
                if (JS_ToBigInt64(ctx, &v64, elem) < 0) {
                    JS_FreeValue(ctx, elem);
                    goto fail;
                }
                back = (sc->logical == PARQUETK_LOG_UINT64)
                    ? JS_NewBigUint64(ctx, (uint64_t)v64)
                    : JS_NewBigInt64(ctx, v64);
                if (JS_IsException(back)) {
                    JS_FreeValue(ctx, elem);
                    goto fail;
                }
                same = JS_StrictEq(ctx, back, elem);
                JS_FreeValue(ctx, back);
                JS_FreeValue(ctx, elem);
                if (!same) {
                    JS_ThrowRangeError(ctx, "dyna:parquet: BigInt value out of 64-bit integer range");
                    goto fail;
                }
                col->v.i64[r] = v64;
            } else if (JS_IsNumber(elem)) {
                double d = 0.0;
                int rc = JS_ToFloat64(ctx, &d, elem);
                JS_FreeValue(ctx, elem);
                if (rc < 0)
                    goto fail;
                if (!isfinite(d) || d != floor(d) || d < -9007199254740991.0 || d > 9007199254740991.0) {
                    JS_ThrowRangeError(ctx, "dyna:parquet: INT64 numeric element out of safe integer range");
                    goto fail;
                }
                col->v.i64[r] = (int64_t)d;
            } else {
                JS_FreeValue(ctx, elem);
                JS_ThrowTypeError(ctx, "dyna:parquet: expected bigint or number for INT64");
                goto fail;
            }
        }
        break;
    case PARQUETK_FLOAT:
        for (r = 0; r < nrows; r++) {
            JSValue elem = parquet_arr_get(ctx, col_val, (uint32_t)r);
            double d = 0.0;
            if (JS_IsException(elem))
                goto fail;
            if (JS_IsNull(elem) || JS_IsUndefined(elem)) {
                JS_FreeValue(ctx, elem);
                if (ov && ov->has_nullable && !ov->nullable) {
                    JS_ThrowTypeError(ctx, "dyna:parquet: null value in non-nullable column");
                    goto fail;
                }
                if (parquet_ensure_validity(col, nrows) < 0) {
                    JS_ThrowOutOfMemory(ctx);
                    goto fail;
                }
                parquetk_validity_set(col->validity, (size_t)r, 0);
                col->null_count++;
                sc->nullable = 1;
                continue;
            }
            if (!JS_IsNumber(elem) || JS_ToFloat64(ctx, &d, elem) < 0) {
                JS_FreeValue(ctx, elem);
                if (!JS_HasException(ctx))
                    JS_ThrowTypeError(ctx, "dyna:parquet: expected number element for FLOAT");
                goto fail;
            }
            JS_FreeValue(ctx, elem);
            col->v.f32[r] = (float)d;
        }
        break;
    case PARQUETK_DOUBLE:
        for (r = 0; r < nrows; r++) {
            JSValue elem = parquet_arr_get(ctx, col_val, (uint32_t)r);
            double d = 0.0;
            if (JS_IsException(elem))
                goto fail;
            if (JS_IsNull(elem) || JS_IsUndefined(elem)) {
                JS_FreeValue(ctx, elem);
                if (ov && ov->has_nullable && !ov->nullable) {
                    JS_ThrowTypeError(ctx, "dyna:parquet: null value in non-nullable column");
                    goto fail;
                }
                if (parquet_ensure_validity(col, nrows) < 0) {
                    JS_ThrowOutOfMemory(ctx);
                    goto fail;
                }
                parquetk_validity_set(col->validity, (size_t)r, 0);
                col->null_count++;
                sc->nullable = 1;
                continue;
            }
            if (!JS_IsNumber(elem) || JS_ToFloat64(ctx, &d, elem) < 0) {
                JS_FreeValue(ctx, elem);
                if (!JS_HasException(ctx))
                    JS_ThrowTypeError(ctx, "dyna:parquet: expected number element for DOUBLE");
                goto fail;
            }
            JS_FreeValue(ctx, elem);
            col->v.f64[r] = d;
        }
        break;
    case PARQUETK_BYTE_ARRAY:
        for (r = 0; r < nrows; r++) {
            JSValue elem = parquet_arr_get(ctx, col_val, (uint32_t)r);
            if (JS_IsException(elem))
                goto fail;
            col->offsets[r] = (uint32_t)bbuf.len;
            if (JS_IsNull(elem) || JS_IsUndefined(elem)) {
                JS_FreeValue(ctx, elem);
                if (ov && ov->has_nullable && !ov->nullable) {
                    JS_ThrowTypeError(ctx, "dyna:parquet: null value in non-nullable column");
                    goto fail;
                }
                if (parquet_ensure_validity(col, nrows) < 0) {
                    JS_ThrowOutOfMemory(ctx);
                    goto fail;
                }
                parquetk_validity_set(col->validity, (size_t)r, 0);
                col->null_count++;
                sc->nullable = 1;
                continue;
            }
            if (bytes_as_str || JS_IsString(elem)) {
                size_t slen = 0;
                const char* s;
                if (!JS_IsString(elem)) {
                    JS_FreeValue(ctx, elem);
                    JS_ThrowTypeError(ctx, "dyna:parquet: expected string element");
                    goto fail;
                }
                s = JS_ToCStringLen(ctx, &slen, elem);
                JS_FreeValue(ctx, elem);
                if (!s)
                    goto fail;
                if (bbuf.len > (size_t)UINT32_MAX - slen) {
                    JS_FreeCString(ctx, s);
                    JS_ThrowRangeError(ctx, "dyna:parquet: BYTE_ARRAY column exceeds 4 GiB limit");
                    goto fail;
                }
                if (slen > 0) {
                    parquetk_err_t err = parquetk_buf_put_bytes(&bbuf, s, slen);
                    if (err != PARQUETK_OK) {
                        JS_FreeCString(ctx, s);
                        parquet_throw_err(ctx, err, "writeParquet");
                        goto fail;
                    }
                }
                JS_FreeCString(ctx, s);
            } else {
                const uint8_t* ptr = NULL;
                size_t blen = 0;
                JSValue keep = JS_UNDEFINED;
                int rc = parquet_get_bytes(ctx, elem, &ptr, &blen, &keep, "BYTE_ARRAY element");
                JS_FreeValue(ctx, elem);
                if (rc < 0)
                    goto fail;
                if (bbuf.len > (size_t)UINT32_MAX - blen) {
                    JS_FreeValue(ctx, keep);
                    JS_ThrowRangeError(ctx, "dyna:parquet: BYTE_ARRAY column exceeds 4 GiB limit");
                    goto fail;
                }
                if (blen > 0) {
                    parquetk_err_t err = parquetk_buf_put_bytes(&bbuf, ptr, blen);
                    if (err != PARQUETK_OK) {
                        JS_FreeValue(ctx, keep);
                        parquet_throw_err(ctx, err, "writeParquet");
                        goto fail;
                    }
                }
                JS_FreeValue(ctx, keep);
            }
        }
        col->offsets[nrows] = (uint32_t)bbuf.len;
        col->bytes = bbuf.p;
        col->bytes_len = bbuf.len;
        bbuf.p = NULL;
        break;
    case PARQUETK_FIXED_LEN_BYTE_ARRAY: {
        size_t fl = (size_t)sc->fixed_len;
        for (r = 0; r < nrows; r++) {
            JSValue elem = parquet_arr_get(ctx, col_val, (uint32_t)r);
            const uint8_t* ptr = NULL;
            size_t blen = 0;
            JSValue keep = JS_UNDEFINED;
            int rc;
            if (JS_IsException(elem))
                goto fail;
            if (JS_IsNull(elem) || JS_IsUndefined(elem)) {
                JS_FreeValue(ctx, elem);
                if (ov && ov->has_nullable && !ov->nullable) {
                    JS_ThrowTypeError(ctx, "dyna:parquet: null value in non-nullable column");
                    goto fail;
                }
                if (parquet_ensure_validity(col, nrows) < 0) {
                    JS_ThrowOutOfMemory(ctx);
                    goto fail;
                }
                parquetk_validity_set(col->validity, (size_t)r, 0);
                col->null_count++;
                sc->nullable = 1;
                continue;
            }
            rc = parquet_get_bytes(ctx, elem, &ptr, &blen, &keep, "FIXED_LEN_BYTE_ARRAY element");
            JS_FreeValue(ctx, elem);
            if (rc < 0)
                goto fail;
            if (blen != fl) {
                JS_FreeValue(ctx, keep);
                JS_ThrowRangeError(ctx, "dyna:parquet: FIXED_LEN_BYTE_ARRAY element length mismatch");
                goto fail;
            }
            memcpy(col->v.fixed + (size_t)r * fl, ptr, fl);
            JS_FreeValue(ctx, keep);
        }
        break;
    }
    default:
        JS_ThrowTypeError(ctx, "dyna:parquet: unsupported physicalType");
        goto fail;
    }

    col->nrows = nrows;
    *out_nrows = nrows;
    return 0;

fail:
    parquetk_buf_free(&bbuf);
    return -1;
}

static JSValue parquet_fn_write_impl(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    JSPropertyEnum* ptab = NULL;
    uint32_t plen = 0;
    parquetk_col_schema_t* schema = NULL;
    parquetk_col_data_t* cols = NULL;
    ParquetSchemaOverride* overrides = NULL;
    uint32_t noverrides = 0;
    parquetk_write_opts_t wopts;
    JSValue nulls_opt = JS_UNDEFINED;
    uint64_t nrows = 0;
    int has_nrows = 0;
    uint32_t i, j;
    uint8_t* out_buf = NULL;
    size_t out_len = 0;
    parquetk_err_t err;

    (void)this_val;
    memset(&wopts, 0, sizeof(wopts));
    wopts.codec = PARQUETK_CODEC_UNCOMPRESSED;
    wopts.row_group_size = PARQUETK_DEFAULT_ROW_GROUP_SIZE;

    if (argc < 1 || !JS_IsObject(argv[0]) || JS_IsArray(ctx, argv[0]) || JS_IsNull(argv[0]))
        return JS_ThrowTypeError(ctx, "dyna:parquet: writeParquet columns must be a plain object");

    if (argc >= 2 && !JS_IsUndefined(argv[1])) {
        JSValue v;
        if (dyn_opts_strict(ctx, argv[1], parquet_write_opts_keys,
                (int)(sizeof(parquet_write_opts_keys) / sizeof(parquet_write_opts_keys[0])))
            < 0)
            return JS_EXCEPTION;

        v = JS_GetPropertyStr(ctx, argv[1], "compression");
        if (JS_IsException(v))
            return JS_EXCEPTION;
        if (parquet_parse_codec(ctx, v, &wopts.codec) < 0) {
            JS_FreeValue(ctx, v);
            return JS_EXCEPTION;
        }
        JS_FreeValue(ctx, v);

        v = JS_GetPropertyStr(ctx, argv[1], "rowGroupSize");
        if (JS_IsException(v))
            return JS_EXCEPTION;
        if (!JS_IsUndefined(v)) {
            double d = 0.0;
            if (!JS_IsNumber(v) || JS_ToFloat64(ctx, &d, v) < 0) {
                JS_FreeValue(ctx, v);
                if (!JS_HasException(ctx))
                    JS_ThrowTypeError(ctx, "dyna:parquet: options.rowGroupSize must be a positive integer");
                return JS_EXCEPTION;
            }
            JS_FreeValue(ctx, v);
            if (!isfinite(d) || d != floor(d) || d < 1.0 || d > (double)UINT32_MAX)
                return JS_ThrowRangeError(ctx, "dyna:parquet: options.rowGroupSize out of range");
            wopts.row_group_size = (uint32_t)d;
        } else {
            JS_FreeValue(ctx, v);
        }

        if (dyn_opt_bool(ctx, argv[1], "dictionary", "writeParquet", &wopts.use_dictionary) < 0)
            return JS_EXCEPTION;

        v = JS_GetPropertyStr(ctx, argv[1], "schema");
        if (JS_IsException(v))
            return JS_EXCEPTION;
        if (parquet_parse_schema_overrides(ctx, v, &overrides, &noverrides) < 0) {
            JS_FreeValue(ctx, v);
            return JS_EXCEPTION;
        }
        JS_FreeValue(ctx, v);

        nulls_opt = JS_GetPropertyStr(ctx, argv[1], "nulls");
        if (JS_IsException(nulls_opt)) {
            parquet_overrides_free(overrides, noverrides);
            return JS_EXCEPTION;
        }
        if (!JS_IsUndefined(nulls_opt) && (!JS_IsObject(nulls_opt) || JS_IsArray(ctx, nulls_opt) || JS_IsNull(nulls_opt))) {
            JS_FreeValue(ctx, nulls_opt);
            parquet_overrides_free(overrides, noverrides);
            return JS_ThrowTypeError(ctx, "dyna:parquet: options.nulls must be a plain object");
        }
    }

    if (JS_GetOwnPropertyNames(ctx, &ptab, &plen, argv[0], JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) < 0)
        goto fail;
    if (plen > 16384u) {
        JS_ThrowRangeError(ctx, "dyna:parquet: too many columns");
        goto fail;
    }

    if (plen > 0) {
        schema = (parquetk_col_schema_t*)calloc(plen, sizeof(parquetk_col_schema_t));
        cols = (parquetk_col_data_t*)calloc(plen, sizeof(parquetk_col_data_t));
        if (!schema || !cols) {
            JS_ThrowOutOfMemory(ctx);
            goto fail;
        }
    }

    for (i = 0; i < plen; i++) {
        JSValue kstr = JS_AtomToString(ctx, ptab[i].atom);
        const char* cname;
        size_t clen = 0;
        if (JS_IsException(kstr))
            goto fail;
        cname = dyn_nat_cstring_nonul_len(ctx, &clen, kstr, "column name");
        JS_FreeValue(ctx, kstr);
        if (!cname)
            goto fail;
        schema[i].name = (char*)malloc(clen + 1u);
        if (!schema[i].name) {
            JS_FreeCString(ctx, cname);
            JS_ThrowOutOfMemory(ctx);
            goto fail;
        }
        memcpy(schema[i].name, cname, clen + 1u);
        JS_FreeCString(ctx, cname);
    }

    for (j = 0; j < noverrides; j++) {
        int found = 0;
        for (i = 0; i < plen; i++) {
            if (strcmp(schema[i].name, overrides[j].name) == 0) {
                found = 1;
                break;
            }
        }
        if (!found) {
            JS_ThrowRangeError(ctx, "dyna:parquet: options.schema references unknown column");
            goto fail;
        }
    }

    for (i = 0; i < plen; i++) {
        JSValue col_val = JS_GetProperty(ctx, argv[0], ptab[i].atom);
        const ParquetSchemaOverride* ov = NULL;
        uint64_t col_nrows = 0;
        int rc;

        if (JS_IsException(col_val))
            goto fail;
        for (j = 0; j < noverrides; j++) {
            if (strcmp(schema[i].name, overrides[j].name) == 0) {
                ov = &overrides[j];
                break;
            }
        }
        if (ov && ov->has_nullable)
            schema[i].nullable = ov->nullable;

        if (JS_IsArray(ctx, col_val)) {
            rc = parquet_extract_array_col(ctx, col_val, ov, &schema[i], &cols[i], &col_nrows);
        } else if (JS_IsObject(col_val) && JS_GetBufferKind(col_val) == JS_BUFFER_KIND_VIEW) {
            rc = parquet_extract_typed_array_col(ctx, col_val, ov, &schema[i], &cols[i], &col_nrows);
        } else if (JS_IsObject(col_val) && !JS_IsNull(col_val)) {
            rc = parquet_extract_dict_col(ctx, col_val, ov, &schema[i], &cols[i], &col_nrows);
        } else {
            JS_FreeValue(ctx, col_val);
            JS_ThrowTypeError(ctx, "dyna:parquet: column value must be a TypedArray, Array, or dictionary object");
            goto fail;
        }
        JS_FreeValue(ctx, col_val);
        if (rc < 0)
            goto fail;

        if (!has_nrows) {
            nrows = col_nrows;
            has_nrows = 1;
        } else if (col_nrows != nrows) {
            JS_ThrowRangeError(ctx, "dyna:parquet: all columns must have the same row count");
            goto fail;
        }
    }

    if (!JS_IsUndefined(nulls_opt)) {
        JSPropertyEnum* ntab = NULL;
        uint32_t nlen = 0;
        if (JS_GetOwnPropertyNames(ctx, &ntab, &nlen, nulls_opt, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) < 0)
            goto fail;
        for (j = 0; j < nlen; j++) {
            JSValue kstr = JS_AtomToString(ctx, ntab[j].atom);
            const char* cname;
            int found = -1;
            JSValue bval;

            if (JS_IsException(kstr)) {
                JS_FreePropertyEnum(ctx, ntab, nlen);
                goto fail;
            }
            cname = dyn_nat_cstring_nonul(ctx, kstr, "options.nulls");
            JS_FreeValue(ctx, kstr);
            if (!cname) {
                JS_FreePropertyEnum(ctx, ntab, nlen);
                goto fail;
            }
            for (i = 0; i < plen; i++) {
                if (strcmp(schema[i].name, cname) == 0) {
                    found = (int)i;
                    break;
                }
            }
            JS_FreeCString(ctx, cname);
            if (found < 0) {
                JS_FreePropertyEnum(ctx, ntab, nlen);
                JS_ThrowRangeError(ctx, "dyna:parquet: options.nulls references unknown column");
                goto fail;
            }

            bval = JS_GetProperty(ctx, nulls_opt, ntab[j].atom);
            if (JS_IsException(bval)) {
                JS_FreePropertyEnum(ctx, ntab, nlen);
                goto fail;
            }
            if (!JS_IsNull(bval) && !JS_IsUndefined(bval)) {
                const uint8_t* ptr = NULL;
                size_t blen = 0;
                JSValue keep = JS_UNDEFINED;
                size_t need = (size_t)((nrows + 7u) / 8u);
                int rc = parquet_get_bytes(ctx, bval, &ptr, &blen, &keep, "options.nulls");
                JS_FreeValue(ctx, bval);
                if (rc < 0) {
                    JS_FreePropertyEnum(ctx, ntab, nlen);
                    goto fail;
                }
                if (blen < need) {
                    JS_FreeValue(ctx, keep);
                    JS_FreePropertyEnum(ctx, ntab, nlen);
                    JS_ThrowRangeError(ctx, "dyna:parquet: validity bitmap too short for row count");
                    goto fail;
                }
                schema[found].nullable = 1;
                if (nrows > 0) {
                    size_t nbytes = (size_t)((nrows + 7u) >> 3);
                    size_t bi;
                    uint64_t valid_cnt = 0;
                    if (parquet_ensure_validity(&cols[found], nrows) < 0) {
                        JS_FreeValue(ctx, keep);
                        JS_FreePropertyEnum(ctx, ntab, nlen);
                        JS_ThrowOutOfMemory(ctx);
                        goto fail;
                    }
                    for (bi = 0; bi < nbytes; bi++) {
                        uint8_t v = cols[found].validity[bi] & ptr[bi];
                        if (bi + 1u == nbytes && (nrows & 7u) != 0u)
                            v &= (uint8_t)((1u << (nrows & 7u)) - 1u);
                        cols[found].validity[bi] = v;
                        valid_cnt += (uint64_t)__builtin_popcount((unsigned)v);
                    }
                    cols[found].null_count = nrows - valid_cnt;
                }
                JS_FreeValue(ctx, keep);
            } else {
                JS_FreeValue(ctx, bval);
            }
        }
        JS_FreePropertyEnum(ctx, ntab, nlen);
    }

    err = DYN_OFFLOAD_CPU(parquetk_write(schema, cols, plen, nrows, &wopts, &out_buf, &out_len));
    parquetk_table_free(schema, cols, plen);
    schema = NULL;
    cols = NULL;
    if (ptab) {
        JS_FreePropertyEnum(ctx, ptab, plen);
        ptab = NULL;
    }
    parquet_overrides_free(overrides, noverrides);
    overrides = NULL;
    JS_FreeValue(ctx, nulls_opt);

    if (err != PARQUETK_OK) {
        free(out_buf);
        return parquet_throw_err(ctx, err, "writeParquet");
    }
    return parquet_u8_take(ctx, out_buf, out_len);

fail:
    parquetk_table_free(schema, cols, plen);
    if (ptab)
        JS_FreePropertyEnum(ctx, ptab, plen);
    parquet_overrides_free(overrides, noverrides);
    JS_FreeValue(ctx, nulls_opt);
    return JS_EXCEPTION;
}

static JSValue parquet_fn_write(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    return dyn_fiber_call(ctx, parquet_fn_write_impl, this_val, argc, argv);
}

static void parquet_reader_finalizer(JSRuntime* rt, JSValue val)
{
    ParquetReaderNative* r = (ParquetReaderNative*)JS_GetOpaque(val, parquet_reader_class_id);
    (void)rt;
    if (!r)
        return;
    parquetk_meta_free(&r->meta);
    free(r->data);
    free(r);
}

static JSValue parquet_reader_ctor(JSContext* ctx, JSValueConst new_target,
    int argc, JSValueConst* argv)
{
    const uint8_t* ptr = NULL;
    size_t len = 0;
    JSValue keep = JS_UNDEFINED;
    JSValue proto, obj;
    ParquetReaderNative* rn;
    parquetk_err_t err;

    if (JS_IsUndefined(new_target))
        return JS_ThrowTypeError(ctx, "dyna:parquet: ParquetReader must be called with new");
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "dyna:parquet: ParquetReader requires bytes argument");
    if (parquet_get_bytes(ctx, argv[0], &ptr, &len, &keep, "bytes") < 0)
        return JS_EXCEPTION;

    rn = (ParquetReaderNative*)calloc(1u, sizeof(ParquetReaderNative));
    if (!rn) {
        JS_FreeValue(ctx, keep);
        return JS_ThrowOutOfMemory(ctx);
    }
    rn->data = (uint8_t*)malloc(len ? len : 1u);
    if (!rn->data) {
        free(rn);
        JS_FreeValue(ctx, keep);
        return JS_ThrowOutOfMemory(ctx);
    }
    if (len > 0 && ptr)
        memcpy(rn->data, ptr, len);
    rn->len = len;
    JS_FreeValue(ctx, keep);

    err = parquetk_read_metadata(rn->data, rn->len, &rn->meta);
    if (err != PARQUETK_OK) {
        parquetk_meta_free(&rn->meta);
        free(rn->data);
        free(rn);
        return parquet_throw_err(ctx, err, "ParquetReader");
    }

    proto = dyn_ctor_proto(ctx, new_target, parquet_reader_class_id);
    if (JS_IsException(proto)) {
        parquetk_meta_free(&rn->meta);
        free(rn->data);
        free(rn);
        return proto;
    }
    obj = JS_NewObjectProtoClass(ctx, proto, parquet_reader_class_id);
    JS_FreeValue(ctx, proto);
    if (JS_IsException(obj)) {
        parquetk_meta_free(&rn->meta);
        free(rn->data);
        free(rn);
        return obj;
    }
    JS_SetOpaque(obj, rn);
    return obj;
}

static JSValue parquet_reader_get_metadata(JSContext* ctx, JSValueConst this_val)
{
    ParquetReaderNative* rn = (ParquetReaderNative*)JS_GetOpaque2(ctx, this_val, parquet_reader_class_id);
    if (!rn)
        return JS_EXCEPTION;
    return parquet_build_meta_obj(ctx, &rn->meta);
}

static JSValue parquet_reader_get_num_rows(JSContext* ctx, JSValueConst this_val)
{
    ParquetReaderNative* rn = (ParquetReaderNative*)JS_GetOpaque2(ctx, this_val, parquet_reader_class_id);
    if (!rn)
        return JS_EXCEPTION;
    return JS_NewFloat64(ctx, (double)rn->meta.num_rows);
}

static JSValue parquet_reader_get_num_row_groups(JSContext* ctx, JSValueConst this_val)
{
    ParquetReaderNative* rn = (ParquetReaderNative*)JS_GetOpaque2(ctx, this_val, parquet_reader_class_id);
    if (!rn)
        return JS_EXCEPTION;
    return JS_NewUint32(ctx, rn->meta.num_row_groups);
}

static JSValue parquet_reader_get_schema(JSContext* ctx, JSValueConst this_val)
{
    ParquetReaderNative* rn = (ParquetReaderNative*)JS_GetOpaque2(ctx, this_val, parquet_reader_class_id);
    if (!rn)
        return JS_EXCEPTION;
    return parquet_build_schema_array(ctx, rn->meta.schema, rn->meta.num_cols);
}

static JSValue parquet_reader_read_impl(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    ParquetReaderNative* rn = (ParquetReaderNative*)JS_GetOpaque2(ctx, this_val, parquet_reader_class_id);
    ParquetReadOptsHolder holder;
    JSValue res;

    if (!rn)
        return JS_EXCEPTION;
    if (parquet_parse_read_opts(ctx, argc >= 1 ? argv[0] : JS_UNDEFINED, 1, &holder) < 0)
        return JS_EXCEPTION;

    res = parquet_do_read(ctx, rn->data, rn->len, &holder);
    parquet_read_opts_free(&holder);
    return res;
}

static JSValue parquet_reader_read(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    return dyn_fiber_call(ctx, parquet_reader_read_impl, this_val, argc, argv);
}

static JSValue parquet_reader_read_row_group_impl(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    ParquetReaderNative* rn = (ParquetReaderNative*)JS_GetOpaque2(ctx, this_val, parquet_reader_class_id);
    ParquetReadOptsHolder holder;
    double d = 0.0;
    uint32_t rg_idx;
    JSValue res;

    if (!rn)
        return JS_EXCEPTION;
    if (argc < 1 || !JS_IsNumber(argv[0]))
        return JS_ThrowTypeError(ctx, "dyna:parquet: readRowGroup index must be an integer");
    if (JS_ToFloat64(ctx, &d, argv[0]) < 0)
        return JS_EXCEPTION;
    if (!isfinite(d) || d != floor(d) || d < 0.0 || d >= (double)rn->meta.num_row_groups)
        return JS_ThrowRangeError(ctx, "dyna:parquet: row group index out of range");
    rg_idx = (uint32_t)d;

    if (parquet_parse_read_opts(ctx, argc >= 2 ? argv[1] : JS_UNDEFINED, 0, &holder) < 0)
        return JS_EXCEPTION;

    holder.has_row_groups = 1;
    holder.ropts.row_groups = &rg_idx;
    holder.ropts.nrow_groups = 1u;

    res = parquet_do_read(ctx, rn->data, rn->len, &holder);
    holder.ropts.row_groups = NULL;
    holder.ropts.nrow_groups = 0;
    parquet_read_opts_free(&holder);
    return res;
}

static JSValue parquet_reader_read_row_group(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    return dyn_fiber_call(ctx, parquet_reader_read_row_group_impl, this_val, argc, argv);
}

static JSClassDef parquet_reader_class = {
    "ParquetReader",
    .finalizer = parquet_reader_finalizer,
};

static JSClassDef parquet_table_class = {
    "ParquetTable",
    .finalizer = parquet_table_finalizer,
    .gc_mark = parquet_table_gc_mark,
};

static const JSCFunctionListEntry parquet_reader_proto[] = {
    JS_CGETSET_DEF("metadata", parquet_reader_get_metadata, NULL),
    JS_CGETSET_DEF("numRows", parquet_reader_get_num_rows, NULL),
    JS_CGETSET_DEF("numRowGroups", parquet_reader_get_num_row_groups, NULL),
    JS_CGETSET_DEF("schema", parquet_reader_get_schema, NULL),
    JS_CFUNC_DEF("read", 1, parquet_reader_read),
    JS_CFUNC_DEF("readRowGroup", 2, parquet_reader_read_row_group),
};

static const JSCFunctionListEntry parquet_table_proto[] = {
    JS_CFUNC_DEF("toColumns", 0, parquet_table_to_columns),
    JS_CFUNC_DEF("toRows", 0, parquet_table_to_rows),
};

static JSValue parquet_build_codec_enum(JSContext* ctx)
{
    JSValue obj = JS_NewObject(ctx);
    if (JS_IsException(obj))
        return obj;
    if (JS_DefinePropertyValueStr(ctx, obj, "UNCOMPRESSED", JS_NewInt32(ctx, PARQUETK_CODEC_UNCOMPRESSED), JS_PROP_ENUMERABLE) < 0
        || JS_DefinePropertyValueStr(ctx, obj, "SNAPPY", JS_NewInt32(ctx, PARQUETK_CODEC_SNAPPY), JS_PROP_ENUMERABLE) < 0
        || JS_DefinePropertyValueStr(ctx, obj, "GZIP", JS_NewInt32(ctx, PARQUETK_CODEC_GZIP), JS_PROP_ENUMERABLE) < 0
        || JS_DefinePropertyValueStr(ctx, obj, "ZSTD", JS_NewInt32(ctx, PARQUETK_CODEC_ZSTD), JS_PROP_ENUMERABLE) < 0
        || JS_DefinePropertyValueStr(ctx, obj, "LZ4_RAW", JS_NewInt32(ctx, PARQUETK_CODEC_LZ4_RAW), JS_PROP_ENUMERABLE) < 0
        || JS_PreventExtensions(ctx, obj) < 0) {
        JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    return obj;
}

static JSValue parquet_build_type_enum(JSContext* ctx)
{
    JSValue obj = JS_NewObject(ctx);
    if (JS_IsException(obj))
        return obj;
    if (JS_DefinePropertyValueStr(ctx, obj, "BOOLEAN", JS_NewInt32(ctx, PARQUETK_BOOL), JS_PROP_ENUMERABLE) < 0
        || JS_DefinePropertyValueStr(ctx, obj, "INT32", JS_NewInt32(ctx, PARQUETK_INT32), JS_PROP_ENUMERABLE) < 0
        || JS_DefinePropertyValueStr(ctx, obj, "INT64", JS_NewInt32(ctx, PARQUETK_INT64), JS_PROP_ENUMERABLE) < 0
        || JS_DefinePropertyValueStr(ctx, obj, "FLOAT", JS_NewInt32(ctx, PARQUETK_FLOAT), JS_PROP_ENUMERABLE) < 0
        || JS_DefinePropertyValueStr(ctx, obj, "DOUBLE", JS_NewInt32(ctx, PARQUETK_DOUBLE), JS_PROP_ENUMERABLE) < 0
        || JS_DefinePropertyValueStr(ctx, obj, "BYTE_ARRAY", JS_NewInt32(ctx, PARQUETK_BYTE_ARRAY), JS_PROP_ENUMERABLE) < 0
        || JS_DefinePropertyValueStr(ctx, obj, "FIXED_LEN_BYTE_ARRAY", JS_NewInt32(ctx, PARQUETK_FIXED_LEN_BYTE_ARRAY), JS_PROP_ENUMERABLE) < 0
        || JS_PreventExtensions(ctx, obj) < 0) {
        JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    return obj;
}

static int parquet_register_class(JSContext* ctx, JSModuleDef* m, JSClassID* pid,
    const JSClassDef* def, const JSCFunctionListEntry* proto_funcs, int nfuncs,
    JSCFunction* ctor_fn, const char* name, int ctor_len)
{
    JSValue proto, ctor;

    if (dyn_class_ensure(ctx, pid, def) < 0)
        return -1;
    proto = JS_NewObject(ctx);
    if (JS_IsException(proto))
        return -1;
    if (nfuncs > 0 && JS_SetPropertyFunctionList(ctx, proto, proto_funcs, nfuncs) < 0) {
        JS_FreeValue(ctx, proto);
        return -1;
    }
    ctor = JS_NewCFunction2(ctx, ctor_fn, name, ctor_len, JS_CFUNC_constructor, 0);
    if (JS_IsException(ctor)) {
        JS_FreeValue(ctx, proto);
        return -1;
    }
    if (JS_SetConstructor(ctx, ctor, proto) < 0) {
        JS_FreeValue(ctx, proto);
        JS_FreeValue(ctx, ctor);
        return -1;
    }
    JS_SetClassProto(ctx, *pid, proto);
    return JS_SetModuleExport(ctx, m, name, ctor);
}

static int parquet_module_init(JSContext* ctx, JSModuleDef* m)
{
    JSValue codec_obj, type_obj, fn;

    codec_obj = parquet_build_codec_enum(ctx);
    if (JS_IsException(codec_obj) || JS_SetModuleExport(ctx, m, "ParquetCodec", codec_obj) < 0)
        return -1;

    type_obj = parquet_build_type_enum(ctx);
    if (JS_IsException(type_obj) || JS_SetModuleExport(ctx, m, "ParquetType", type_obj) < 0)
        return -1;

    if (parquet_register_class(ctx, m, &parquet_reader_class_id, &parquet_reader_class,
            parquet_reader_proto, (int)(sizeof(parquet_reader_proto) / sizeof(parquet_reader_proto[0])),
            parquet_reader_ctor, "ParquetReader", 1)
        < 0)
        return -1;

    if (parquet_register_class(ctx, m, &parquet_table_class_id, &parquet_table_class,
            parquet_table_proto, (int)(sizeof(parquet_table_proto) / sizeof(parquet_table_proto[0])),
            parquet_table_ctor_disabled, "ParquetTable", 0)
        < 0)
        return -1;

    fn = JS_NewCFunction(ctx, parquet_fn_read_metadata, "readParquetMetadata", 2);
    if (JS_IsException(fn) || JS_SetModuleExport(ctx, m, "readParquetMetadata", fn) < 0)
        return -1;

    fn = JS_NewCFunction(ctx, parquet_fn_read, "readParquet", 2);
    if (JS_IsException(fn) || JS_SetModuleExport(ctx, m, "readParquet", fn) < 0)
        return -1;

    fn = JS_NewCFunction(ctx, parquet_fn_write, "writeParquet", 2);
    if (JS_IsException(fn) || JS_SetModuleExport(ctx, m, "writeParquet", fn) < 0)
        return -1;

    return 0;
}

int js_nat_init_parquet(JSContext* ctx)
{
    JSModuleDef* m = JS_NewCModule(ctx, "dyna:parquet", parquet_module_init);
    if (!m)
        return -1;
    if (JS_AddModuleExport(ctx, m, "ParquetCodec") < 0
        || JS_AddModuleExport(ctx, m, "ParquetType") < 0
        || JS_AddModuleExport(ctx, m, "ParquetReader") < 0
        || JS_AddModuleExport(ctx, m, "ParquetTable") < 0
        || JS_AddModuleExport(ctx, m, "readParquetMetadata") < 0
        || JS_AddModuleExport(ctx, m, "readParquet") < 0
        || JS_AddModuleExport(ctx, m, "writeParquet") < 0)
        return -1;
    return 0;
}

#endif
