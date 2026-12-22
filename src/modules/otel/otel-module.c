#include "dyna-nat.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_OTEL)

#include "dyna-class.h"
#include "core/otelk/otelk.h"

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifndef countof
#define countof(x) (sizeof(x) / sizeof((x)[0]))
#endif

#define OTEL_MAX_ATTRS 256u
#define OTEL_MAX_EVENTS 256u
#define OTEL_MAX_BOUNDS 256u
#define OTEL_MAX_CAP 1000000u
#define OTEL_DEF_MAX_SPANS 4096u
#define OTEL_DEF_MAX_METRICS 1024u
#define OTEL_DEF_MAX_LOGS 4096u

static const double OTEL_DEF_HIST_BOUNDS[] = {
    0.0, 5.0, 10.0, 25.0, 50.0, 75.0, 100.0, 250.0,
    500.0, 750.0, 1000.0, 2500.0, 5000.0, 7500.0, 10000.0
};

static const char OTEL_HEX_LOWER[] = "0123456789abcdef";

static JSClassID otel_span_class_id;
static JSClassID otel_tracer_class_id;
static JSClassID otel_meter_class_id;
static JSClassID otel_instrument_class_id;
static JSClassID otel_logger_class_id;

typedef struct {
    char* key;
    size_t key_len;
    otelk_attr_kind_t kind;
    char* str_val;
    size_t str_len;
    int b;
    int64_t i64;
    double f64;
} OtelOwnedAttr;

typedef struct {
    OtelOwnedAttr* items;
    size_t count;
    size_t cap;
} OtelAttrList;

typedef struct {
    char* name;
    size_t name_len;
    uint64_t time_unix_nano;
    OtelAttrList attrs;
} OtelOwnedEvent;

// Refcounted span shared between JS Span handles and parent Tracer buffer; freed when refcount hits 0.
typedef struct {
    uint32_t refcount;
    uint8_t trace_id[16];
    uint8_t span_id[8];
    uint8_t parent_span_id[8];
    uint8_t has_parent;
    uint8_t kind;
    uint8_t trace_flags;
    uint8_t status_code;
    uint8_t ended;
    char* name;
    size_t name_len;
    uint64_t start_time_unix_nano;
    uint64_t end_time_unix_nano;
    char* status_msg;
    size_t status_msg_len;
    OtelAttrList attrs;
    OtelOwnedEvent* events;
    size_t nevents;
    size_t cap_events;
} OtelSpanObj;

typedef struct {
    OtelAttrList resource;
    char* scope_name;
    char* scope_version;
    double sample_ratio;
    size_t max_spans;
    OtelSpanObj** spans;
    size_t count;
    size_t cap;
} OtelTracerObj;

// Refcounted metric entry shared between JS instrument handles and parent Meter; freed when refcount hits 0.
typedef struct {
    uint32_t refcount;
    uint64_t generation;
    char* name;
    size_t name_len;
    char* description;
    size_t description_len;
    char* unit;
    size_t unit_len;
    otelk_metric_kind_t kind;
    uint8_t is_monotonic;
    uint64_t start_time_unix_nano;
    uint64_t time_unix_nano;
    double value;
    double* bounds;
    size_t nbounds;
    uint64_t* counts;
    size_t ncounts;
    uint64_t count;
    double sum;
    OtelAttrList attrs;
} OtelMetricEntry;

// Refcounted meter state shared between Meter JS object and its instrument handles; freed when refcount hits 0.
typedef struct {
    uint32_t refcount;
    uint64_t generation;
    OtelAttrList resource;
    char* scope_name;
    char* scope_version;
    size_t max_metrics;
    OtelMetricEntry** entries;
    size_t count;
    size_t cap;
} OtelMeterState;

typedef struct {
    OtelMeterState* meter;
    OtelMetricEntry* entry;
} OtelInstrumentObj;

typedef struct {
    uint64_t time_unix_nano;
    uint8_t severity_number;
    uint8_t has_trace;
    uint8_t trace_flags;
    char* severity_text;
    size_t severity_text_len;
    char* body;
    size_t body_len;
    uint8_t trace_id[16];
    uint8_t span_id[8];
    OtelAttrList attrs;
} OtelOwnedLog;

typedef struct {
    OtelAttrList resource;
    char* scope_name;
    char* scope_version;
    size_t max_logs;
    OtelOwnedLog* logs;
    size_t count;
    size_t cap;
} OtelLoggerObj;

static uint64_t otel_now_unix_nano(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_REALTIME, &ts) != 0)
        return 0;
    if (ts.tv_sec < 0)
        return 0;
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static char* otel_strdup_len(const char* s, size_t len)
{
    char* p = (char*)dyn_nat_malloc(len + 1u);
    if (!p)
        return NULL;
    if (len > 0)
        memcpy(p, s, len);
    p[len] = '\0';
    return p;
}

static void otel_hex_encode(const uint8_t* in, size_t nbytes, char* out)
{
    for (size_t i = 0; i < nbytes; i++) {
        out[i * 2u] = OTEL_HEX_LOWER[(in[i] >> 4) & 0x0fu];
        out[i * 2u + 1u] = OTEL_HEX_LOWER[in[i] & 0x0fu];
    }
    out[nbytes * 2u] = '\0';
}

static int otel_hex_val(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    return -1;
}

static int otel_parse_hex_id(const char* s, size_t len, uint8_t* out, size_t nbytes)
{
    uint8_t acc = 0;
    if (len != nbytes * 2u)
        return 0;
    for (size_t i = 0; i < nbytes; i++) {
        int hi = otel_hex_val(s[i * 2u]);
        int lo = otel_hex_val(s[i * 2u + 1u]);
        if (hi < 0 || lo < 0)
            return 0;
        out[i] = (uint8_t)((hi << 4) | lo);
        acc |= out[i];
    }
    return acc != 0;
}

static void otel_attr_free_item(OtelOwnedAttr* a)
{
    dyn_nat_free(a->key);
    dyn_nat_free(a->str_val);
    a->key = NULL;
    a->str_val = NULL;
}

static void otel_attr_list_free(OtelAttrList* list)
{
    for (size_t i = 0; i < list->count; i++)
        otel_attr_free_item(&list->items[i]);
    dyn_nat_free(list->items);
    list->items = NULL;
    list->count = 0;
    list->cap = 0;
}

static int otel_attr_list_put(JSContext* ctx, OtelAttrList* list,
    const char* key, size_t key_len, OtelOwnedAttr* tmp)
{
    for (size_t i = 0; i < list->count; i++) {
        if (list->items[i].key_len == key_len && memcmp(list->items[i].key, key, key_len) == 0) {
            dyn_nat_free(list->items[i].str_val);
            list->items[i].kind = tmp->kind;
            list->items[i].str_val = tmp->str_val;
            list->items[i].str_len = tmp->str_len;
            list->items[i].b = tmp->b;
            list->items[i].i64 = tmp->i64;
            list->items[i].f64 = tmp->f64;
            tmp->str_val = NULL;
            return 0;
        }
    }

    if (list->count >= OTEL_MAX_ATTRS) {
        dyn_nat_free(tmp->str_val);
        tmp->str_val = NULL;
        return 0;
    }

    if (list->count == list->cap) {
        size_t ncap = list->cap ? list->cap * 2u : 8u;
        if (ncap > OTEL_MAX_ATTRS)
            ncap = OTEL_MAX_ATTRS;
        OtelOwnedAttr* np = (OtelOwnedAttr*)dyn_nat_realloc(list->items, ncap * sizeof(*np));
        if (!np) {
            dyn_nat_free(tmp->str_val);
            tmp->str_val = NULL;
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        list->items = np;
        list->cap = ncap;
    }

    tmp->key = otel_strdup_len(key, key_len);
    if (!tmp->key) {
        dyn_nat_free(tmp->str_val);
        tmp->str_val = NULL;
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    tmp->key_len = key_len;
    list->items[list->count++] = *tmp;
    tmp->key = NULL;
    tmp->str_val = NULL;
    return 0;
}

static int otel_attr_list_set(JSContext* ctx, OtelAttrList* list,
    const char* key, size_t key_len, JSValueConst val)
{
    OtelOwnedAttr tmp;
    memset(&tmp, 0, sizeof(tmp));

    if (JS_IsString(val)) {
        size_t slen = 0;
        const char* s = JS_ToCStringLen(ctx, &slen, val);
        if (!s)
            return -1;
        tmp.str_val = otel_strdup_len(s, slen);
        JS_FreeCString(ctx, s);
        if (!tmp.str_val) {
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        tmp.kind = OTELK_ATTR_STR;
        tmp.str_len = slen;
    } else if (JS_IsBool(val)) {
        tmp.kind = OTELK_ATTR_BOOL;
        tmp.b = JS_VALUE_GET_BOOL(val) ? 1 : 0;
    } else if (JS_VALUE_GET_TAG(val) == JS_TAG_INT) {
        tmp.kind = OTELK_ATTR_INT;
        tmp.i64 = (int64_t)JS_VALUE_GET_INT(val);
    } else if (JS_IsNumber(val)) {
        double d = 0.0;
        if (JS_ToFloat64(ctx, &d, val) < 0)
            return -1;
        tmp.kind = OTELK_ATTR_DOUBLE;
        tmp.f64 = d;
    } else if (JS_IsBigInt(ctx, val)) {
        int64_t bi = 0;
        if (JS_ToBigInt64(ctx, &bi, val) < 0)
            return -1;
        JSValue back = JS_NewBigInt64(ctx, bi);
        if (JS_IsException(back))
            return -1;
        int same = JS_StrictEq(ctx, back, val);
        JS_FreeValue(ctx, back);
        if (!same) {
            JS_ThrowRangeError(ctx, "dyna:otel: bigint attribute out of signed 64-bit range");
            return -1;
        }
        tmp.kind = OTELK_ATTR_INT;
        tmp.i64 = bi;
    } else {
        JS_ThrowTypeError(ctx, "dyna:otel: attribute value must be string, boolean, number, or bigint");
        return -1;
    }

    return otel_attr_list_put(ctx, list, key, key_len, &tmp);
}

static int otel_attr_list_set_str_c(JSContext* ctx, OtelAttrList* list,
    const char* key, const char* val, size_t val_len)
{
    OtelOwnedAttr tmp;
    memset(&tmp, 0, sizeof(tmp));
    tmp.str_val = otel_strdup_len(val, val_len);
    if (!tmp.str_val) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    tmp.kind = OTELK_ATTR_STR;
    tmp.str_len = val_len;
    return otel_attr_list_put(ctx, list, key, strlen(key), &tmp);
}

static int otel_attr_list_merge(JSContext* ctx, OtelAttrList* dst, OtelAttrList* src)
{
    for (size_t i = 0; i < src->count; i++) {
        OtelOwnedAttr item = src->items[i];
        const char* key = item.key;
        size_t key_len = item.key_len;
        item.key = NULL;
        item.key_len = 0;
        // Transfer str_val ownership to otel_attr_list_put; src->items[i].key stays owned by src.
        src->items[i].str_val = NULL;
        if (otel_attr_list_put(ctx, dst, key, key_len, &item) < 0)
            return -1;
    }
    return 0;
}

static int otel_attr_list_from_obj(JSContext* ctx, OtelAttrList* list, JSValueConst obj, const char* what)
{
    JSPropertyEnum* tab = NULL;
    uint32_t n = 0;

    if (!JS_IsObject(obj) || JS_IsFunction(ctx, obj)) {
        JS_ThrowTypeError(ctx, "dyna:otel: %s must be an object", what);
        return -1;
    }
    int is_arr = JS_IsArray(ctx, obj);
    if (is_arr < 0)
        return -1;
    if (is_arr) {
        JS_ThrowTypeError(ctx, "dyna:otel: %s must be a plain object", what);
        return -1;
    }
    if (JS_GetOwnPropertyNames(ctx, &tab, &n, obj, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) < 0)
        return -1;

    int rc = 0;
    for (uint32_t i = 0; i < n; i++) {
        size_t klen = 0;
        const char* kstr = JS_AtomToCStringLen(ctx, &klen, tab[i].atom);
        if (!kstr) {
            rc = -1;
            break;
        }
        if (strlen(kstr) != klen) {
            JS_FreeCString(ctx, kstr);
            JS_ThrowTypeError(ctx, "dyna:otel: attribute key must not contain a NUL byte");
            rc = -1;
            break;
        }
        JSValue v = JS_GetProperty(ctx, obj, tab[i].atom);
        if (JS_IsException(v)) {
            JS_FreeCString(ctx, kstr);
            rc = -1;
            break;
        }
        rc = otel_attr_list_set(ctx, list, kstr, klen, v);
        JS_FreeValue(ctx, v);
        JS_FreeCString(ctx, kstr);
        if (rc < 0)
            break;
    }

    JS_FreePropertyEnum(ctx, tab, n);
    return rc;
}

static JSValue otel_attr_list_to_js(JSContext* ctx, const OtelAttrList* list)
{
    JSValue obj = JS_NewObjectProto(ctx, JS_NULL);
    if (JS_IsException(obj))
        return JS_EXCEPTION;
    for (size_t i = 0; i < list->count; i++) {
        const OtelOwnedAttr* a = &list->items[i];
        JSValue v = JS_UNDEFINED;
        switch (a->kind) {
        case OTELK_ATTR_STR:
            v = JS_NewStringLen(ctx, a->str_val ? a->str_val : "", a->str_len);
            break;
        case OTELK_ATTR_BOOL:
            v = JS_NewBool(ctx, a->b);
            break;
        case OTELK_ATTR_INT:
            if (a->i64 >= -9007199254740991LL && a->i64 <= 9007199254740991LL)
                v = JS_NewInt64(ctx, a->i64);
            else
                v = JS_NewBigInt64(ctx, a->i64);
            break;
        case OTELK_ATTR_DOUBLE:
            v = JS_NewFloat64(ctx, a->f64);
            break;
        }
        if (JS_IsException(v)) {
            JS_FreeValue(ctx, obj);
            return JS_EXCEPTION;
        }
        if (JS_DefinePropertyValueStr(ctx, obj, a->key, v, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, obj);
            return JS_EXCEPTION;
        }
    }
    return obj;
}

static otelk_attr_t* otel_attr_list_view(const OtelAttrList* list, size_t* out_n)
{
    *out_n = list->count;
    if (list->count == 0)
        return NULL;
    otelk_attr_t* arr = (otelk_attr_t*)dyn_nat_malloc(list->count * sizeof(*arr));
    if (!arr)
        return NULL;
    for (size_t i = 0; i < list->count; i++) {
        const OtelOwnedAttr* src = &list->items[i];
        arr[i].key = src->key;
        arr[i].key_len = src->key_len;
        arr[i].kind = src->kind;
        switch (src->kind) {
        case OTELK_ATTR_STR:
            arr[i].v.str.p = src->str_val;
            arr[i].v.str.len = src->str_len;
            break;
        case OTELK_ATTR_BOOL:
            arr[i].v.b = src->b;
            break;
        case OTELK_ATTR_INT:
            arr[i].v.i64 = src->i64;
            break;
        case OTELK_ATTR_DOUBLE:
            arr[i].v.f64 = src->f64;
            break;
        }
    }
    return arr;
}

static int otel_parse_strict_i32(JSContext* ctx, JSValueConst v,
    int32_t min, int32_t max, const char* label, int32_t* out)
{
    double d = 0.0;
    if (!JS_IsNumber(v)) {
        JS_ThrowTypeError(ctx, "%s must be a number", label);
        return -1;
    }
    if (JS_ToFloat64(ctx, &d, v) < 0)
        return -1;
    if (!isfinite(d) || floor(d) != d || d < (double)min || d > (double)max) {
        JS_ThrowRangeError(ctx, "%s must be an integer in %d..%d", label, (int)min, (int)max);
        return -1;
    }
    *out = (int32_t)d;
    return 0;
}

static int otel_parse_u64_time(JSContext* ctx, JSValueConst v, const char* what, uint64_t* out)
{
    if (JS_IsBigInt(ctx, v)) {
        int64_t bi = 0;
        if (JS_ToBigInt64(ctx, &bi, v) < 0)
            return -1;
        uint64_t u = (uint64_t)bi;
        JSValue back = JS_NewBigUint64(ctx, u);
        if (JS_IsException(back))
            return -1;
        int same = JS_StrictEq(ctx, back, v);
        JS_FreeValue(ctx, back);
        if (!same) {
            JS_ThrowRangeError(ctx, "dyna:otel: %s must be in 0..2^64-1", what);
            return -1;
        }
        *out = u;
        return 0;
    }
    if (JS_IsNumber(v)) {
        double d = 0.0;
        if (JS_ToFloat64(ctx, &d, v) < 0)
            return -1;
        if (!isfinite(d) || d < 0.0 || d > 18446744073709549568.0 || floor(d) != d) {
            JS_ThrowRangeError(ctx, "dyna:otel: %s must be a finite non-negative integer", what);
            return -1;
        }
        *out = (uint64_t)d;
        return 0;
    }
    JS_ThrowTypeError(ctx, "dyna:otel: %s must be a number or bigint", what);
    return -1;
}

static int otel_parse_cap_opt(JSContext* ctx, JSValueConst opts, const char* name, size_t def_val, size_t* out)
{
    JSValue v = JS_GetPropertyStr(ctx, opts, name);
    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v)) {
        *out = def_val;
        return 0;
    }
    double d = 0.0;
    if (!JS_IsNumber(v) || JS_ToFloat64(ctx, &d, v) < 0) {
        JS_FreeValue(ctx, v);
        if (!JS_HasException(ctx))
            JS_ThrowTypeError(ctx, "dyna:otel: %s must be a number", name);
        return -1;
    }
    JS_FreeValue(ctx, v);
    if (!isfinite(d) || d < 1.0 || d > (double)OTEL_MAX_CAP || d != floor(d)) {
        JS_ThrowRangeError(ctx, "dyna:otel: %s must be an integer between 1 and %u", name, OTEL_MAX_CAP);
        return -1;
    }
    *out = (size_t)d;
    return 0;
}

static int otel_parse_common_opts(JSContext* ctx, JSValueConst opts,
    OtelAttrList* resource, char** scope_name, char** scope_version)
{
    JSValue v;

    v = JS_GetPropertyStr(ctx, opts, "serviceName");
    if (JS_IsException(v))
        return -1;
    if (!JS_IsUndefined(v)) {
        size_t len = 0;
        const char* s = dyn_nat_cstring_nonul_len(ctx, &len, v, "serviceName");
        JS_FreeValue(ctx, v);
        if (!s)
            return -1;
        int rc = otel_attr_list_set_str_c(ctx, resource, "service.name", s, len);
        JS_FreeCString(ctx, s);
        if (rc < 0)
            return -1;
    }

    v = JS_GetPropertyStr(ctx, opts, "serviceVersion");
    if (JS_IsException(v))
        return -1;
    if (!JS_IsUndefined(v)) {
        size_t len = 0;
        const char* s = dyn_nat_cstring_nonul_len(ctx, &len, v, "serviceVersion");
        JS_FreeValue(ctx, v);
        if (!s)
            return -1;
        int rc = otel_attr_list_set_str_c(ctx, resource, "service.version", s, len);
        JS_FreeCString(ctx, s);
        if (rc < 0)
            return -1;
    }

    v = JS_GetPropertyStr(ctx, opts, "scopeName");
    if (JS_IsException(v))
        return -1;
    if (!JS_IsUndefined(v)) {
        size_t len = 0;
        const char* s = dyn_nat_cstring_nonul_len(ctx, &len, v, "scopeName");
        JS_FreeValue(ctx, v);
        if (!s)
            return -1;
        *scope_name = otel_strdup_len(s, len);
        JS_FreeCString(ctx, s);
        if (!*scope_name) {
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
    }

    v = JS_GetPropertyStr(ctx, opts, "scopeVersion");
    if (JS_IsException(v))
        return -1;
    if (!JS_IsUndefined(v)) {
        size_t len = 0;
        const char* s = dyn_nat_cstring_nonul_len(ctx, &len, v, "scopeVersion");
        JS_FreeValue(ctx, v);
        if (!s)
            return -1;
        *scope_version = otel_strdup_len(s, len);
        JS_FreeCString(ctx, s);
        if (!*scope_version) {
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
    }

    v = JS_GetPropertyStr(ctx, opts, "resource");
    if (JS_IsException(v))
        return -1;
    if (!JS_IsUndefined(v)) {
        int rc = otel_attr_list_from_obj(ctx, resource, v, "resource");
        JS_FreeValue(ctx, v);
        if (rc < 0)
            return -1;
    }

    return 0;
}

static int otel_read_bounds(JSContext* ctx, JSValueConst val, double** out_bounds, size_t* out_n)
{
    *out_bounds = NULL;
    *out_n = 0;

    if (JS_IsSharedArrayBuffer(val)) {
        JS_ThrowTypeError(ctx, "dyna:otel: SharedArrayBuffer is not supported");
        return -1;
    }

    JSValue ab = JS_UNDEFINED;
    double doff = 0.0, dlen = 0.0;
    int vtype = 0;
    int vr = JS_GetViewInfo(ctx, val, &ab, &doff, &dlen, &vtype);
    if (vr < 0)
        return -1;
    if (vr > 0) {
        if (JS_IsSharedArrayBuffer(ab)) {
            JS_FreeValue(ctx, ab);
            JS_ThrowTypeError(ctx, "dyna:otel: SharedArrayBuffer is not supported");
            return -1;
        }
        if (vtype != JS_TYPED_ARRAY_FLOAT64) {
            JS_FreeValue(ctx, ab);
            JS_ThrowTypeError(ctx, "dyna:otel: bounds must be a number[] or Float64Array");
            return -1;
        }
        size_t ab_size = 0;
        uint8_t* ptr = JS_GetArrayBuffer(ctx, &ab_size, ab);
        size_t byte_off = (size_t)doff;
        size_t byte_len = (size_t)dlen;
        if ((!ptr && (byte_len > 0 || JS_HasException(ctx))) || byte_off > ab_size || byte_len > ab_size - byte_off) {
            JS_FreeValue(ctx, ab);
            if (!JS_HasException(ctx))
                JS_ThrowTypeError(ctx, "dyna:otel: detached or invalid Float64Array");
            return -1;
        }
        size_t n = byte_len / sizeof(double);
        if (n > OTEL_MAX_BOUNDS) {
            JS_FreeValue(ctx, ab);
            JS_ThrowRangeError(ctx, "dyna:otel: bounds length exceeds maximum %u", OTEL_MAX_BOUNDS);
            return -1;
        }
        double* copy = NULL;
        if (n > 0) {
            copy = (double*)dyn_nat_malloc(n * sizeof(double));
            if (!copy) {
                JS_FreeValue(ctx, ab);
                JS_ThrowOutOfMemory(ctx);
                return -1;
            }
            memcpy(copy, ptr + byte_off, n * sizeof(double));
        }
        JS_FreeValue(ctx, ab);
        for (size_t i = 0; i < n; i++) {
            if (!isfinite(copy[i])) {
                dyn_nat_free(copy);
                JS_ThrowRangeError(ctx, "dyna:otel: histogram bounds must be finite numbers");
                return -1;
            }
            if (i > 0 && copy[i] <= copy[i - 1u]) {
                dyn_nat_free(copy);
                JS_ThrowRangeError(ctx, "dyna:otel: histogram bounds must be strictly increasing");
                return -1;
            }
        }
        *out_bounds = copy;
        *out_n = n;
        return 0;
    }

    int is_arr = JS_IsArray(ctx, val);
    if (is_arr < 0)
        return -1;
    if (!is_arr) {
        JS_ThrowTypeError(ctx, "dyna:otel: bounds must be a number[] or Float64Array");
        return -1;
    }

    int64_t len64 = 0;
    if (dyn_js_len(ctx, val, &len64) < 0)
        return -1;
    if (len64 < 0 || (uint64_t)len64 > OTEL_MAX_BOUNDS) {
        JS_ThrowRangeError(ctx, "dyna:otel: bounds length exceeds maximum %u", OTEL_MAX_BOUNDS);
        return -1;
    }
    size_t n = (size_t)len64;
    if (n == 0)
        return 0;

    double* copy = (double*)dyn_nat_malloc(n * sizeof(double));
    if (!copy) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    for (size_t i = 0; i < n; i++) {
        JSValue el = JS_GetPropertyUint32(ctx, val, (uint32_t)i);
        if (JS_IsException(el)) {
            dyn_nat_free(copy);
            return -1;
        }
        double d = 0.0;
        int rc = JS_ToFloat64(ctx, &d, el);
        JS_FreeValue(ctx, el);
        if (rc < 0) {
            dyn_nat_free(copy);
            return -1;
        }
        if (!isfinite(d)) {
            dyn_nat_free(copy);
            JS_ThrowRangeError(ctx, "dyna:otel: histogram bounds must be finite numbers");
            return -1;
        }
        if (i > 0 && d <= copy[i - 1u]) {
            dyn_nat_free(copy);
            JS_ThrowRangeError(ctx, "dyna:otel: histogram bounds must be strictly increasing");
            return -1;
        }
        copy[i] = d;
    }
    *out_bounds = copy;
    *out_n = n;
    return 0;
}

static int otel_parse_trace_ctx_obj(JSContext* ctx, JSValueConst obj, otelk_traceparent_t* out)
{
    static const char* const KEYS[] = { "version", "traceId", "spanId", "traceFlags", "sampled" };
    if (!JS_IsObject(obj) || JS_IsFunction(ctx, obj)) {
        JS_ThrowTypeError(ctx, "dyna:otel: trace context must be an object");
        return -1;
    }
    if (dyn_opts_strict(ctx, obj, KEYS, (int)countof(KEYS)) < 0)
        return -1;

    memset(out, 0, sizeof(*out));
    out->version = 0;
    out->flags = 0;

    JSValue v = JS_GetPropertyStr(ctx, obj, "version");
    if (JS_IsException(v))
        return -1;
    if (!JS_IsUndefined(v)) {
        int32_t ver = 0;
        int rc = otel_parse_strict_i32(ctx, v, 0, 254, "dyna:otel: version", &ver);
        JS_FreeValue(ctx, v);
        if (rc < 0)
            return -1;
        out->version = (uint8_t)ver;
    }

    v = JS_GetPropertyStr(ctx, obj, "traceId");
    if (JS_IsException(v))
        return -1;
    size_t tlen = 0;
    const char* tstr = dyn_nat_cstring_nonul_len(ctx, &tlen, v, "traceId");
    JS_FreeValue(ctx, v);
    if (!tstr)
        return -1;
    int tok = otel_parse_hex_id(tstr, tlen, out->trace_id, 16u);
    JS_FreeCString(ctx, tstr);
    if (!tok) {
        JS_ThrowTypeError(ctx, "dyna:otel: traceId must be 32 lowercase hex chars and non-zero");
        return -1;
    }

    v = JS_GetPropertyStr(ctx, obj, "spanId");
    if (JS_IsException(v))
        return -1;
    size_t slen = 0;
    const char* sstr = dyn_nat_cstring_nonul_len(ctx, &slen, v, "spanId");
    JS_FreeValue(ctx, v);
    if (!sstr)
        return -1;
    int sok = otel_parse_hex_id(sstr, slen, out->span_id, 8u);
    JS_FreeCString(ctx, sstr);
    if (!sok) {
        JS_ThrowTypeError(ctx, "dyna:otel: spanId must be 16 lowercase hex chars and non-zero");
        return -1;
    }

    v = JS_GetPropertyStr(ctx, obj, "traceFlags");
    if (JS_IsException(v))
        return -1;
    if (!JS_IsUndefined(v)) {
        int32_t fl = 0;
        int rc = otel_parse_strict_i32(ctx, v, 0, 255, "dyna:otel: traceFlags", &fl);
        JS_FreeValue(ctx, v);
        if (rc < 0)
            return -1;
        out->flags = (uint8_t)fl;
    }

    v = JS_GetPropertyStr(ctx, obj, "sampled");
    if (JS_IsException(v))
        return -1;
    if (!JS_IsUndefined(v)) {
        if (!JS_IsBool(v)) {
            JS_FreeValue(ctx, v);
            JS_ThrowTypeError(ctx, "dyna:otel: sampled must be a boolean");
            return -1;
        }
        if (JS_VALUE_GET_BOOL(v))
            out->flags |= OTELK_FLAG_SAMPLED;
        else
            out->flags &= (uint8_t)~OTELK_FLAG_SAMPLED;
    }

    return 0;
}

static JSValue otel_fn_parse_traceparent(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "parseTraceparent: header argument is required");
    size_t len = 0;
    const char* s = dyn_nat_cstring_nonul_len(ctx, &len, argv[0], "header");
    if (!s)
        return JS_EXCEPTION;
    otelk_traceparent_t tp;
    otelk_err_t rc = otelk_parse_traceparent(s, len, &tp);
    JS_FreeCString(ctx, s);
    if (rc != OTELK_OK)
        return JS_NULL;

    char tid[33];
    char sid[17];
    otel_hex_encode(tp.trace_id, 16u, tid);
    otel_hex_encode(tp.span_id, 8u, sid);

    JSValue obj = JS_NewObject(ctx);
    if (JS_IsException(obj))
        return JS_EXCEPTION;
    if (JS_DefinePropertyValueStr(ctx, obj, "version", JS_NewInt32(ctx, tp.version), JS_PROP_C_W_E) < 0)
        goto fail;
    JSValue v_tid = JS_NewStringLen(ctx, tid, 32u);
    if (JS_IsException(v_tid) || JS_DefinePropertyValueStr(ctx, obj, "traceId", v_tid, JS_PROP_C_W_E) < 0)
        goto fail;
    JSValue v_sid = JS_NewStringLen(ctx, sid, 16u);
    if (JS_IsException(v_sid) || JS_DefinePropertyValueStr(ctx, obj, "spanId", v_sid, JS_PROP_C_W_E) < 0)
        goto fail;
    if (JS_DefinePropertyValueStr(ctx, obj, "traceFlags", JS_NewInt32(ctx, tp.flags), JS_PROP_C_W_E) < 0)
        goto fail;
    if (JS_DefinePropertyValueStr(ctx, obj, "sampled", JS_NewBool(ctx, (tp.flags & OTELK_FLAG_SAMPLED) != 0), JS_PROP_C_W_E) < 0)
        goto fail;
    return obj;

fail:
    JS_FreeValue(ctx, obj);
    return JS_EXCEPTION;
}

static JSValue otel_fn_format_traceparent(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "formatTraceparent: ctx argument is required");
    otelk_traceparent_t tp;
    if (otel_parse_trace_ctx_obj(ctx, argv[0], &tp) < 0)
        return JS_EXCEPTION;
    char out[56];
    if (otelk_format_traceparent(&tp, out) != OTELK_OK)
        return JS_ThrowTypeError(ctx, "formatTraceparent: invalid trace context");
    return JS_NewStringLen(ctx, out, OTELK_TRACEPARENT_LEN);
}

static JSValue otel_fn_parse_tracestate(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "parseTracestate: header argument is required");
    size_t len = 0;
    const char* s = dyn_nat_cstring_nonul_len(ctx, &len, argv[0], "header");
    if (!s)
        return JS_EXCEPTION;
    otelk_tracestate_entry_t entries[OTELK_TRACESTATE_MAX_ENTRIES];
    size_t count = 0;
    otelk_err_t rc = otelk_parse_tracestate(s, len, entries, OTELK_TRACESTATE_MAX_ENTRIES, &count);
    if (rc != OTELK_OK) {
        JS_FreeCString(ctx, s);
        if (rc == OTELK_ERR_LIMIT)
            return JS_ThrowRangeError(ctx, "parseTracestate: too many entries (max %u)", OTELK_TRACESTATE_MAX_ENTRIES);
        return JS_ThrowTypeError(ctx, "parseTracestate: invalid tracestate header");
    }

    JSValue arr = JS_NewArray(ctx);
    if (JS_IsException(arr)) {
        JS_FreeCString(ctx, s);
        return JS_EXCEPTION;
    }
    for (size_t i = 0; i < count; i++) {
        JSValue pair = JS_NewArray(ctx);
        if (JS_IsException(pair)) {
            JS_FreeValue(ctx, arr);
            JS_FreeCString(ctx, s);
            return JS_EXCEPTION;
        }
        JSValue k = JS_NewStringLen(ctx, entries[i].key, entries[i].key_len);
        JSValue v = JS_NewStringLen(ctx, entries[i].val, entries[i].val_len);
        if (JS_IsException(k) || JS_IsException(v)) {
            JS_FreeValue(ctx, k);
            JS_FreeValue(ctx, v);
            JS_FreeValue(ctx, pair);
            JS_FreeValue(ctx, arr);
            JS_FreeCString(ctx, s);
            return JS_EXCEPTION;
        }
        if (JS_DefinePropertyValueUint32(ctx, pair, 0, k, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, v);
            JS_FreeValue(ctx, pair);
            JS_FreeValue(ctx, arr);
            JS_FreeCString(ctx, s);
            return JS_EXCEPTION;
        }
        if (JS_DefinePropertyValueUint32(ctx, pair, 1, v, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, pair);
            JS_FreeValue(ctx, arr);
            JS_FreeCString(ctx, s);
            return JS_EXCEPTION;
        }
        if (JS_DefinePropertyValueUint32(ctx, arr, (uint32_t)i, pair, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, arr);
            JS_FreeCString(ctx, s);
            return JS_EXCEPTION;
        }
    }
    JS_FreeCString(ctx, s);
    return arr;
}

static JSValue otel_fn_format_tracestate(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "formatTracestate: entries argument is required");
    int is_arr = JS_IsArray(ctx, argv[0]);
    if (is_arr < 0)
        return JS_EXCEPTION;
    if (!is_arr)
        return JS_ThrowTypeError(ctx, "formatTracestate: entries must be an array");

    int64_t len64 = 0;
    if (dyn_js_len(ctx, argv[0], &len64) < 0)
        return JS_EXCEPTION;
    if (len64 < 0 || (uint64_t)len64 > OTELK_TRACESTATE_MAX_ENTRIES)
        return JS_ThrowRangeError(ctx, "formatTracestate: too many entries (max %u)", OTELK_TRACESTATE_MAX_ENTRIES);
    size_t n = (size_t)len64;
    if (n == 0)
        return JS_NewStringLen(ctx, "", 0);

    otelk_tracestate_entry_t entries[OTELK_TRACESTATE_MAX_ENTRIES];
    const char* key_strs[OTELK_TRACESTATE_MAX_ENTRIES];
    const char* val_strs[OTELK_TRACESTATE_MAX_ENTRIES];
    size_t filled = 0;

    for (size_t i = 0; i < n; i++) {
        JSValue* fast_outer = NULL;
        uint32_t fast_outer_len = 0;
        JSValue pair = (JS_GetFastArray(ctx, argv[0], &fast_outer, &fast_outer_len) && i < (size_t)fast_outer_len)
            ? JS_DupValue(ctx, fast_outer[i])
            : JS_GetPropertyUint32(ctx, argv[0], (uint32_t)i);
        if (JS_IsException(pair))
            goto fail;
        int pair_arr = JS_IsArray(ctx, pair);
        if (pair_arr <= 0) {
            JS_FreeValue(ctx, pair);
            if (pair_arr == 0)
                JS_ThrowTypeError(ctx, "formatTracestate: each entry must be a [key, value] tuple");
            goto fail;
        }
        JSValue kv = JS_GetPropertyUint32(ctx, pair, 0);
        if (JS_IsException(kv)) {
            JS_FreeValue(ctx, pair);
            goto fail;
        }
        JSValue vv = JS_GetPropertyUint32(ctx, pair, 1);
        JS_FreeValue(ctx, pair);
        if (JS_IsException(vv)) {
            JS_FreeValue(ctx, kv);
            goto fail;
        }
        size_t klen = 0, vlen = 0;
        const char* ks = dyn_nat_cstring_nonul_len(ctx, &klen, kv, "tracestate key");
        JS_FreeValue(ctx, kv);
        if (!ks) {
            JS_FreeValue(ctx, vv);
            goto fail;
        }
        const char* vs = dyn_nat_cstring_nonul_len(ctx, &vlen, vv, "tracestate value");
        JS_FreeValue(ctx, vv);
        if (!vs) {
            JS_FreeCString(ctx, ks);
            goto fail;
        }
        key_strs[filled] = ks;
        val_strs[filled] = vs;
        entries[filled].key = ks;
        entries[filled].key_len = klen;
        entries[filled].val = vs;
        entries[filled].val_len = vlen;
        filled++;
    }

    otelk_buf_t buf;
    otelk_buf_init(&buf);
    otelk_err_t rc = otelk_format_tracestate(entries, filled, &buf);
    for (size_t i = 0; i < filled; i++) {
        JS_FreeCString(ctx, key_strs[i]);
        JS_FreeCString(ctx, val_strs[i]);
    }
    if (rc != OTELK_OK) {
        otelk_buf_free(&buf);
        if (rc == OTELK_ERR_NOMEM)
            return JS_ThrowOutOfMemory(ctx);
        return JS_ThrowTypeError(ctx, "formatTracestate: invalid tracestate entry");
    }
    JSValue ret = JS_NewStringLen(ctx, (const char*)buf.p, buf.len);
    otelk_buf_free(&buf);
    return ret;

fail:
    for (size_t i = 0; i < filled; i++) {
        JS_FreeCString(ctx, key_strs[i]);
        JS_FreeCString(ctx, val_strs[i]);
    }
    return JS_EXCEPTION;
}

static JSValue otel_fn_gen_trace_id(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    (void)argc;
    (void)argv;
    uint8_t id[16];
    char hex[33];
    if (otelk_gen_trace_id(id) != OTELK_OK)
        return JS_ThrowInternalError(ctx, "generateTraceId: OS entropy failure");
    otel_hex_encode(id, 16u, hex);
    return JS_NewStringLen(ctx, hex, 32u);
}

static JSValue otel_fn_gen_span_id(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    (void)argc;
    (void)argv;
    uint8_t id[8];
    char hex[17];
    if (otelk_gen_span_id(id) != OTELK_OK)
        return JS_ThrowInternalError(ctx, "generateSpanId: OS entropy failure");
    otel_hex_encode(id, 8u, hex);
    return JS_NewStringLen(ctx, hex, 16u);
}

static JSValue otel_fn_should_sample(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "shouldSample: traceId and ratio arguments are required");
    size_t tlen = 0;
    const char* tstr = dyn_nat_cstring_nonul_len(ctx, &tlen, argv[0], "traceId");
    if (!tstr)
        return JS_EXCEPTION;
    uint8_t tid[16];
    int ok = otel_parse_hex_id(tstr, tlen, tid, 16u);
    JS_FreeCString(ctx, tstr);
    if (!ok)
        return JS_ThrowTypeError(ctx, "shouldSample: traceId must be 32 lowercase hex chars and non-zero");

    double ratio = 0.0;
    if (JS_ToFloat64(ctx, &ratio, argv[1]) < 0)
        return JS_EXCEPTION;
    return JS_NewBool(ctx, otelk_sample_ratio_decision(tid, ratio));
}

static JSValue otel_fn_histogram_bucket(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "histogramBucket: value and bounds arguments are required");
    double val = 0.0;
    if (JS_ToFloat64(ctx, &val, argv[0]) < 0)
        return JS_EXCEPTION;
    double* bounds = NULL;
    size_t nbounds = 0;
    if (otel_read_bounds(ctx, argv[1], &bounds, &nbounds) < 0)
        return JS_EXCEPTION;
    size_t idx = otelk_histogram_bucket(val, bounds, nbounds);
    dyn_nat_free(bounds);
    return JS_NewUint32(ctx, (uint32_t)idx);
}

static void otel_span_unref(OtelSpanObj* s)
{
    if (!s)
        return;
    if (--s->refcount > 0)
        return;
    dyn_nat_free(s->name);
    dyn_nat_free(s->status_msg);
    otel_attr_list_free(&s->attrs);
    for (size_t i = 0; i < s->nevents; i++) {
        dyn_nat_free(s->events[i].name);
        otel_attr_list_free(&s->events[i].attrs);
    }
    dyn_nat_free(s->events);
    dyn_nat_free(s);
}

static void otel_span_finalizer(JSRuntime* rt, JSValue val)
{
    (void)rt;
    OtelSpanObj* s = (OtelSpanObj*)JS_GetOpaque(val, otel_span_class_id);
    otel_span_unref(s);
}

static const JSClassDef otel_span_class = {
    "Span",
    .finalizer = otel_span_finalizer,
};

static JSValue otel_span_wrap(JSContext* ctx, OtelSpanObj* s)
{
    JSValue proto = JS_GetClassProto(ctx, otel_span_class_id);
    if (JS_IsException(proto))
        return JS_EXCEPTION;
    JSValue obj = JS_NewObjectProtoClass(ctx, proto, otel_span_class_id);
    JS_FreeValue(ctx, proto);
    if (JS_IsException(obj))
        return JS_EXCEPTION;
    s->refcount++;
    JS_SetOpaque(obj, s);
    return obj;
}

static JSValue otel_span_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    (void)new_target;
    (void)argc;
    (void)argv;
    return JS_ThrowTypeError(ctx, "Span cannot be constructed directly; use Tracer.startSpan()");
}

static JSValue otel_span_get_trace_id(JSContext* ctx, JSValueConst this_val)
{
    OtelSpanObj* s = (OtelSpanObj*)JS_GetOpaque2(ctx, this_val, otel_span_class_id);
    if (!s)
        return JS_EXCEPTION;
    char hex[33];
    otel_hex_encode(s->trace_id, 16u, hex);
    return JS_NewStringLen(ctx, hex, 32u);
}

static JSValue otel_span_get_span_id(JSContext* ctx, JSValueConst this_val)
{
    OtelSpanObj* s = (OtelSpanObj*)JS_GetOpaque2(ctx, this_val, otel_span_class_id);
    if (!s)
        return JS_EXCEPTION;
    char hex[17];
    otel_hex_encode(s->span_id, 8u, hex);
    return JS_NewStringLen(ctx, hex, 16u);
}

static JSValue otel_span_get_parent_span_id(JSContext* ctx, JSValueConst this_val)
{
    OtelSpanObj* s = (OtelSpanObj*)JS_GetOpaque2(ctx, this_val, otel_span_class_id);
    if (!s)
        return JS_EXCEPTION;
    if (!s->has_parent)
        return JS_NULL;
    char hex[17];
    otel_hex_encode(s->parent_span_id, 8u, hex);
    return JS_NewStringLen(ctx, hex, 16u);
}

static JSValue otel_span_get_name(JSContext* ctx, JSValueConst this_val)
{
    OtelSpanObj* s = (OtelSpanObj*)JS_GetOpaque2(ctx, this_val, otel_span_class_id);
    if (!s)
        return JS_EXCEPTION;
    return JS_NewStringLen(ctx, s->name ? s->name : "", s->name_len);
}

static JSValue otel_span_get_kind(JSContext* ctx, JSValueConst this_val)
{
    OtelSpanObj* s = (OtelSpanObj*)JS_GetOpaque2(ctx, this_val, otel_span_class_id);
    if (!s)
        return JS_EXCEPTION;
    return JS_NewInt32(ctx, s->kind);
}

static JSValue otel_span_get_trace_flags(JSContext* ctx, JSValueConst this_val)
{
    OtelSpanObj* s = (OtelSpanObj*)JS_GetOpaque2(ctx, this_val, otel_span_class_id);
    if (!s)
        return JS_EXCEPTION;
    return JS_NewInt32(ctx, s->trace_flags);
}

static JSValue otel_span_get_sampled(JSContext* ctx, JSValueConst this_val)
{
    OtelSpanObj* s = (OtelSpanObj*)JS_GetOpaque2(ctx, this_val, otel_span_class_id);
    if (!s)
        return JS_EXCEPTION;
    return JS_NewBool(ctx, (s->trace_flags & OTELK_FLAG_SAMPLED) != 0);
}

static JSValue otel_span_get_ended(JSContext* ctx, JSValueConst this_val)
{
    OtelSpanObj* s = (OtelSpanObj*)JS_GetOpaque2(ctx, this_val, otel_span_class_id);
    if (!s)
        return JS_EXCEPTION;
    return JS_NewBool(ctx, s->ended != 0);
}

static JSValue otel_span_get_status_code(JSContext* ctx, JSValueConst this_val)
{
    OtelSpanObj* s = (OtelSpanObj*)JS_GetOpaque2(ctx, this_val, otel_span_class_id);
    if (!s)
        return JS_EXCEPTION;
    return JS_NewInt32(ctx, s->status_code);
}

static JSValue otel_span_get_status_message(JSContext* ctx, JSValueConst this_val)
{
    OtelSpanObj* s = (OtelSpanObj*)JS_GetOpaque2(ctx, this_val, otel_span_class_id);
    if (!s)
        return JS_EXCEPTION;
    return JS_NewStringLen(ctx, s->status_msg ? s->status_msg : "", s->status_msg_len);
}

static JSValue otel_span_set_attribute(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    OtelSpanObj* s = (OtelSpanObj*)JS_GetOpaque2(ctx, this_val, otel_span_class_id);
    if (!s)
        return JS_EXCEPTION;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "Span.setAttribute: key and value are required");
    size_t klen = 0;
    const char* key = dyn_nat_cstring_nonul_len(ctx, &klen, argv[0], "key");
    if (!key)
        return JS_EXCEPTION;
    int rc = 0;
    if (!s->ended)
        rc = otel_attr_list_set(ctx, &s->attrs, key, klen, argv[1]);
    JS_FreeCString(ctx, key);
    if (rc < 0)
        return JS_EXCEPTION;
    return JS_DupValue(ctx, this_val);
}

static JSValue otel_span_set_attributes(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    OtelSpanObj* s = (OtelSpanObj*)JS_GetOpaque2(ctx, this_val, otel_span_class_id);
    if (!s)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "Span.setAttributes: map argument is required");
    if (s->ended)
        return JS_DupValue(ctx, this_val);

    OtelAttrList tmp;
    memset(&tmp, 0, sizeof(tmp));
    if (otel_attr_list_from_obj(ctx, &tmp, argv[0], "attributes") < 0) {
        otel_attr_list_free(&tmp);
        return JS_EXCEPTION;
    }
    int rc = 0;
    if (!s->ended)
        rc = otel_attr_list_merge(ctx, &s->attrs, &tmp);
    otel_attr_list_free(&tmp);
    if (rc < 0)
        return JS_EXCEPTION;
    return JS_DupValue(ctx, this_val);
}

static int otel_span_append_event(JSContext* ctx, OtelSpanObj* s, OtelOwnedEvent* ev)
{
    if (s->ended || s->nevents >= OTEL_MAX_EVENTS) {
        dyn_nat_free(ev->name);
        otel_attr_list_free(&ev->attrs);
        ev->name = NULL;
        return 0;
    }
    if (s->nevents == s->cap_events) {
        size_t ncap = s->cap_events ? s->cap_events * 2u : 4u;
        if (ncap > OTEL_MAX_EVENTS)
            ncap = OTEL_MAX_EVENTS;
        OtelOwnedEvent* np = (OtelOwnedEvent*)dyn_nat_realloc(s->events, ncap * sizeof(*np));
        if (!np) {
            dyn_nat_free(ev->name);
            otel_attr_list_free(&ev->attrs);
            ev->name = NULL;
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        s->events = np;
        s->cap_events = ncap;
    }
    s->events[s->nevents++] = *ev;
    ev->name = NULL;
    return 0;
}

static int otel_span_push_event(JSContext* ctx, OtelSpanObj* s, const char* name, size_t name_len,
    uint64_t ts, JSValueConst attrs_val)
{
    OtelOwnedEvent ev;
    memset(&ev, 0, sizeof(ev));
    if (!JS_IsUndefined(attrs_val) && !JS_IsNull(attrs_val)) {
        if (otel_attr_list_from_obj(ctx, &ev.attrs, attrs_val, "event attributes") < 0) {
            otel_attr_list_free(&ev.attrs);
            return -1;
        }
    }
    if (s->ended || s->nevents >= OTEL_MAX_EVENTS) {
        otel_attr_list_free(&ev.attrs);
        return 0;
    }
    ev.name = otel_strdup_len(name, name_len);
    if (!ev.name) {
        otel_attr_list_free(&ev.attrs);
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    ev.name_len = name_len;
    ev.time_unix_nano = ts;
    return otel_span_append_event(ctx, s, &ev);
}

static JSValue otel_span_add_event(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    OtelSpanObj* s = (OtelSpanObj*)JS_GetOpaque2(ctx, this_val, otel_span_class_id);
    if (!s)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "Span.addEvent: name argument is required");
    size_t nlen = 0;
    const char* name = dyn_nat_cstring_nonul_len(ctx, &nlen, argv[0], "name");
    if (!name)
        return JS_EXCEPTION;

    uint64_t ts = otel_now_unix_nano();
    if (argc >= 3 && !JS_IsUndefined(argv[2])) {
        if (otel_parse_u64_time(ctx, argv[2], "timeUnixNano", &ts) < 0) {
            JS_FreeCString(ctx, name);
            return JS_EXCEPTION;
        }
    }

    int rc = 0;
    if (!s->ended) {
        JSValueConst attrs = argc >= 2 ? argv[1] : JS_UNDEFINED;
        rc = otel_span_push_event(ctx, s, name, nlen, ts, attrs);
    }
    JS_FreeCString(ctx, name);
    if (rc < 0)
        return JS_EXCEPTION;
    return JS_DupValue(ctx, this_val);
}

static JSValue otel_span_set_status(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    OtelSpanObj* s = (OtelSpanObj*)JS_GetOpaque2(ctx, this_val, otel_span_class_id);
    if (!s)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "Span.setStatus: code argument is required");
    int32_t code = 0;
    if (otel_parse_strict_i32(ctx, argv[0], 0, (int32_t)OTELK_STATUS_ERROR, "Span.setStatus: code", &code) < 0)
        return JS_EXCEPTION;

    char* msg_copy = NULL;
    size_t mlen = 0;
    if (argc >= 2 && !JS_IsUndefined(argv[1])) {
        const char* ms = dyn_nat_cstring_nonul_len(ctx, &mlen, argv[1], "message");
        if (!ms)
            return JS_EXCEPTION;
        msg_copy = otel_strdup_len(ms, mlen);
        JS_FreeCString(ctx, ms);
        if (!msg_copy)
            return JS_ThrowOutOfMemory(ctx);
    }

    if (!s->ended) {
        s->status_code = (uint8_t)code;
        dyn_nat_free(s->status_msg);
        s->status_msg = msg_copy;
        s->status_msg_len = mlen;
    } else {
        dyn_nat_free(msg_copy);
    }
    return JS_DupValue(ctx, this_val);
}

static JSValue otel_span_record_exception(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    OtelSpanObj* s = (OtelSpanObj*)JS_GetOpaque2(ctx, this_val, otel_span_class_id);
    if (!s)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "Span.recordException: error argument is required");
    if (s->ended)
        return JS_DupValue(ctx, this_val);

    OtelOwnedEvent ev;
    memset(&ev, 0, sizeof(ev));
    uint64_t ts = otel_now_unix_nano();

    if (JS_IsObject(argv[0])) {
        JSValue v_name = JS_GetPropertyStr(ctx, argv[0], "name");
        if (JS_IsException(v_name))
            goto fail;
        if (!JS_IsUndefined(v_name)) {
            size_t len = 0;
            const char* str = JS_ToCStringLen(ctx, &len, v_name);
            JS_FreeValue(ctx, v_name);
            if (!str)
                goto fail;
            int rc = otel_attr_list_set_str_c(ctx, &ev.attrs, "exception.type", str, len);
            JS_FreeCString(ctx, str);
            if (rc < 0)
                goto fail;
        }
        JSValue v_msg = JS_GetPropertyStr(ctx, argv[0], "message");
        if (JS_IsException(v_msg))
            goto fail;
        if (!JS_IsUndefined(v_msg)) {
            size_t len = 0;
            const char* str = JS_ToCStringLen(ctx, &len, v_msg);
            JS_FreeValue(ctx, v_msg);
            if (!str)
                goto fail;
            int rc = otel_attr_list_set_str_c(ctx, &ev.attrs, "exception.message", str, len);
            JS_FreeCString(ctx, str);
            if (rc < 0)
                goto fail;
        }
        JSValue v_stack = JS_GetPropertyStr(ctx, argv[0], "stack");
        if (JS_IsException(v_stack))
            goto fail;
        if (JS_IsString(v_stack)) {
            size_t len = 0;
            const char* str = JS_ToCStringLen(ctx, &len, v_stack);
            JS_FreeValue(ctx, v_stack);
            if (!str)
                goto fail;
            int rc = otel_attr_list_set_str_c(ctx, &ev.attrs, "exception.stacktrace", str, len);
            JS_FreeCString(ctx, str);
            if (rc < 0)
                goto fail;
        } else {
            JS_FreeValue(ctx, v_stack);
        }
    } else {
        size_t len = 0;
        const char* str = JS_ToCStringLen(ctx, &len, argv[0]);
        if (!str)
            goto fail;
        int rc = otel_attr_list_set_str_c(ctx, &ev.attrs, "exception.message", str, len);
        JS_FreeCString(ctx, str);
        if (rc < 0)
            goto fail;
    }

    if (s->ended || s->nevents >= OTEL_MAX_EVENTS) {
        otel_attr_list_free(&ev.attrs);
        return JS_DupValue(ctx, this_val);
    }
    ev.name = otel_strdup_len("exception", 9u);
    if (!ev.name) {
        otel_attr_list_free(&ev.attrs);
        return JS_ThrowOutOfMemory(ctx);
    }
    ev.name_len = 9u;
    ev.time_unix_nano = ts;
    if (otel_span_append_event(ctx, s, &ev) < 0)
        return JS_EXCEPTION;
    return JS_DupValue(ctx, this_val);

fail:
    otel_attr_list_free(&ev.attrs);
    return JS_EXCEPTION;
}

static JSValue otel_span_end(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    OtelSpanObj* s = (OtelSpanObj*)JS_GetOpaque2(ctx, this_val, otel_span_class_id);
    if (!s)
        return JS_EXCEPTION;
    uint64_t end_ts = 0;
    int has_explicit = 0;
    if (argc >= 1 && !JS_IsUndefined(argv[0])) {
        if (otel_parse_u64_time(ctx, argv[0], "endTimeUnixNano", &end_ts) < 0)
            return JS_EXCEPTION;
        has_explicit = 1;
    }
    if (!s->ended) {
        if (!has_explicit) {
            end_ts = otel_now_unix_nano();
            if (end_ts < s->start_time_unix_nano)
                end_ts = s->start_time_unix_nano;
        }
        s->end_time_unix_nano = end_ts;
        s->ended = 1;
    }
    return JS_UNDEFINED;
}

static JSValue otel_span_traceparent(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    OtelSpanObj* s = (OtelSpanObj*)JS_GetOpaque2(ctx, this_val, otel_span_class_id);
    if (!s)
        return JS_EXCEPTION;
    otelk_traceparent_t tp;
    tp.version = 0;
    memcpy(tp.trace_id, s->trace_id, 16u);
    memcpy(tp.span_id, s->span_id, 8u);
    tp.flags = s->trace_flags;
    char out[56];
    if (otelk_format_traceparent(&tp, out) != OTELK_OK)
        return JS_ThrowInternalError(ctx, "Span.traceparent: format failed");
    return JS_NewStringLen(ctx, out, OTELK_TRACEPARENT_LEN);
}

static JSValue otel_span_to_json(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    OtelSpanObj* s = (OtelSpanObj*)JS_GetOpaque2(ctx, this_val, otel_span_class_id);
    if (!s)
        return JS_EXCEPTION;

    JSValue obj = JS_NewObject(ctx);
    if (JS_IsException(obj))
        return JS_EXCEPTION;

    char tid[33];
    char sid[17];
    char psid[17];
    otel_hex_encode(s->trace_id, 16u, tid);
    otel_hex_encode(s->span_id, 8u, sid);
    if (s->has_parent)
        otel_hex_encode(s->parent_span_id, 8u, psid);

    JSValue v = JS_NewStringLen(ctx, tid, 32u);
    if (JS_IsException(v) || JS_DefinePropertyValueStr(ctx, obj, "traceId", v, JS_PROP_C_W_E) < 0)
        goto fail;
    v = JS_NewStringLen(ctx, sid, 16u);
    if (JS_IsException(v) || JS_DefinePropertyValueStr(ctx, obj, "spanId", v, JS_PROP_C_W_E) < 0)
        goto fail;
    v = s->has_parent ? JS_NewStringLen(ctx, psid, 16u) : JS_NULL;
    if (JS_IsException(v) || JS_DefinePropertyValueStr(ctx, obj, "parentSpanId", v, JS_PROP_C_W_E) < 0)
        goto fail;
    v = JS_NewStringLen(ctx, s->name ? s->name : "", s->name_len);
    if (JS_IsException(v) || JS_DefinePropertyValueStr(ctx, obj, "name", v, JS_PROP_C_W_E) < 0)
        goto fail;
    v = JS_NewStringLen(ctx, s->status_msg ? s->status_msg : "", s->status_msg_len);
    if (JS_IsException(v) || JS_DefinePropertyValueStr(ctx, obj, "statusMessage", v, JS_PROP_C_W_E) < 0)
        goto fail;
    v = otel_attr_list_to_js(ctx, &s->attrs);
    if (JS_IsException(v) || JS_DefinePropertyValueStr(ctx, obj, "attributes", v, JS_PROP_C_W_E) < 0)
        goto fail;

    JSValue v_evs = JS_NewArray(ctx);
    if (JS_IsException(v_evs))
        goto fail;
    for (size_t i = 0; i < s->nevents; i++) {
        JSValue ev = JS_NewObject(ctx);
        if (JS_IsException(ev)) {
            JS_FreeValue(ctx, v_evs);
            goto fail;
        }
        JSValue en = JS_NewStringLen(ctx, s->events[i].name ? s->events[i].name : "", s->events[i].name_len);
        if (JS_IsException(en) || JS_DefinePropertyValueStr(ctx, ev, "name", en, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, ev);
            JS_FreeValue(ctx, v_evs);
            goto fail;
        }
        JSValue ets = JS_NewBigUint64(ctx, s->events[i].time_unix_nano);
        if (JS_IsException(ets) || JS_DefinePropertyValueStr(ctx, ev, "timeUnixNano", ets, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, ev);
            JS_FreeValue(ctx, v_evs);
            goto fail;
        }
        JSValue ea = otel_attr_list_to_js(ctx, &s->events[i].attrs);
        if (JS_IsException(ea) || JS_DefinePropertyValueStr(ctx, ev, "attributes", ea, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, ev);
            JS_FreeValue(ctx, v_evs);
            goto fail;
        }
        if (JS_DefinePropertyValueUint32(ctx, v_evs, (uint32_t)i, ev, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, v_evs);
            goto fail;
        }
    }
    if (JS_DefinePropertyValueStr(ctx, obj, "events", v_evs, JS_PROP_C_W_E) < 0)
        goto fail;
    if (JS_DefinePropertyValueStr(ctx, obj, "kind", JS_NewInt32(ctx, s->kind), JS_PROP_C_W_E) < 0)
        goto fail;
    if (JS_DefinePropertyValueStr(ctx, obj, "traceFlags", JS_NewInt32(ctx, s->trace_flags), JS_PROP_C_W_E) < 0)
        goto fail;
    if (JS_DefinePropertyValueStr(ctx, obj, "sampled", JS_NewBool(ctx, (s->trace_flags & OTELK_FLAG_SAMPLED) != 0), JS_PROP_C_W_E) < 0)
        goto fail;
    if (JS_DefinePropertyValueStr(ctx, obj, "ended", JS_NewBool(ctx, s->ended != 0), JS_PROP_C_W_E) < 0)
        goto fail;
    if (JS_DefinePropertyValueStr(ctx, obj, "statusCode", JS_NewInt32(ctx, s->status_code), JS_PROP_C_W_E) < 0)
        goto fail;
    v = JS_NewBigUint64(ctx, s->start_time_unix_nano);
    if (JS_IsException(v) || JS_DefinePropertyValueStr(ctx, obj, "startTimeUnixNano", v, JS_PROP_C_W_E) < 0)
        goto fail;
    v = JS_NewBigUint64(ctx, s->end_time_unix_nano);
    if (JS_IsException(v) || JS_DefinePropertyValueStr(ctx, obj, "endTimeUnixNano", v, JS_PROP_C_W_E) < 0)
        goto fail;
    return obj;

fail:
    JS_FreeValue(ctx, obj);
    return JS_EXCEPTION;
}

static const JSCFunctionListEntry otel_span_proto[] = {
    JS_CGETSET_DEF("traceId", otel_span_get_trace_id, NULL),
    JS_CGETSET_DEF("spanId", otel_span_get_span_id, NULL),
    JS_CGETSET_DEF("parentSpanId", otel_span_get_parent_span_id, NULL),
    JS_CGETSET_DEF("name", otel_span_get_name, NULL),
    JS_CGETSET_DEF("kind", otel_span_get_kind, NULL),
    JS_CGETSET_DEF("traceFlags", otel_span_get_trace_flags, NULL),
    JS_CGETSET_DEF("sampled", otel_span_get_sampled, NULL),
    JS_CGETSET_DEF("ended", otel_span_get_ended, NULL),
    JS_CGETSET_DEF("statusCode", otel_span_get_status_code, NULL),
    JS_CGETSET_DEF("statusMessage", otel_span_get_status_message, NULL),
    JS_CFUNC_DEF("setAttribute", 2, otel_span_set_attribute),
    JS_CFUNC_DEF("setAttributes", 1, otel_span_set_attributes),
    JS_CFUNC_DEF("addEvent", 3, otel_span_add_event),
    JS_CFUNC_DEF("setStatus", 2, otel_span_set_status),
    JS_CFUNC_DEF("recordException", 1, otel_span_record_exception),
    JS_CFUNC_DEF("end", 1, otel_span_end),
    JS_CFUNC_DEF("traceparent", 0, otel_span_traceparent),
    JS_CFUNC_DEF("toJSON", 0, otel_span_to_json),
};

static void otel_tracer_dispose(void* p)
{
    OtelTracerObj* t = (OtelTracerObj*)p;
    if (!t)
        return;
    for (size_t i = 0; i < t->count; i++)
        otel_span_unref(t->spans[i]);
    dyn_nat_free(t->spans);
    otel_attr_list_free(&t->resource);
    dyn_nat_free(t->scope_name);
    dyn_nat_free(t->scope_version);
    dyn_nat_free(t);
}

static void otel_tracer_finalizer(JSRuntime* rt, JSValue val)
{
    (void)rt;
    otel_tracer_dispose(JS_GetOpaque(val, otel_tracer_class_id));
}

static const JSClassDef otel_tracer_class = {
    "Tracer",
    .finalizer = otel_tracer_finalizer,
};

static JSValue otel_tracer_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    static const char* const KEYS[] = {
        "serviceName", "serviceVersion", "scopeName", "scopeVersion",
        "resource", "sampleRatio", "maxSpans"
    };
    if (dyn_opts_bag(ctx, argc, argv, 0, KEYS, (int)countof(KEYS), "Tracer") < 0)
        return JS_EXCEPTION;

    OtelTracerObj* t = (OtelTracerObj*)dyn_nat_calloc(1, sizeof(*t));
    if (!t)
        return JS_ThrowOutOfMemory(ctx);
    t->sample_ratio = 1.0;
    t->max_spans = OTEL_DEF_MAX_SPANS;

    if (argc >= 1 && !JS_IsUndefined(argv[0])) {
        if (otel_parse_common_opts(ctx, argv[0], &t->resource, &t->scope_name, &t->scope_version) < 0)
            goto fail;
        if (otel_parse_cap_opt(ctx, argv[0], "maxSpans", OTEL_DEF_MAX_SPANS, &t->max_spans) < 0)
            goto fail;
        JSValue v = JS_GetPropertyStr(ctx, argv[0], "sampleRatio");
        if (JS_IsException(v))
            goto fail;
        if (!JS_IsUndefined(v)) {
            double r = 1.0;
            if (!JS_IsNumber(v) || JS_ToFloat64(ctx, &r, v) < 0) {
                JS_FreeValue(ctx, v);
                if (!JS_HasException(ctx))
                    JS_ThrowTypeError(ctx, "Tracer: sampleRatio must be a number");
                goto fail;
            }
            JS_FreeValue(ctx, v);
            if (!isfinite(r) || r < 0.0 || r > 1.0) {
                JS_ThrowRangeError(ctx, "Tracer: sampleRatio must be between 0 and 1");
                goto fail;
            }
            t->sample_ratio = r;
        }
    }

    return dyn_plain_wrap(ctx, new_target, otel_tracer_class_id, t, otel_tracer_dispose);

fail:
    otel_tracer_dispose(t);
    return JS_EXCEPTION;
}

static JSValue otel_tracer_start_span(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const KEYS[] = { "parent", "kind", "attributes", "startTimeUnixNano" };
    OtelTracerObj* t = (OtelTracerObj*)JS_GetOpaque2(ctx, this_val, otel_tracer_class_id);
    if (!t)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "Tracer.startSpan: name argument is required");
    size_t nlen = 0;
    const char* name = dyn_nat_cstring_nonul_len(ctx, &nlen, argv[0], "name");
    if (!name)
        return JS_EXCEPTION;

    if (dyn_opts_bag(ctx, argc, argv, 1, KEYS, (int)countof(KEYS), "Tracer.startSpan") < 0) {
        JS_FreeCString(ctx, name);
        return JS_EXCEPTION;
    }

    OtelSpanObj* s = (OtelSpanObj*)dyn_nat_calloc(1, sizeof(*s));
    if (!s) {
        JS_FreeCString(ctx, name);
        return JS_ThrowOutOfMemory(ctx);
    }
    s->refcount = 1;
    s->kind = OTELK_SPAN_KIND_INTERNAL;
    s->start_time_unix_nano = otel_now_unix_nano();
    s->name = otel_strdup_len(name, nlen);
    JS_FreeCString(ctx, name);
    if (!s->name) {
        otel_span_unref(s);
        return JS_ThrowOutOfMemory(ctx);
    }
    s->name_len = nlen;

    if (otelk_gen_span_id(s->span_id) != OTELK_OK) {
        otel_span_unref(s);
        return JS_ThrowInternalError(ctx, "Tracer.startSpan: OS entropy failure");
    }

    int has_parent = 0;
    if (argc >= 2 && !JS_IsUndefined(argv[1])) {
        JSValue v = JS_GetPropertyStr(ctx, argv[1], "parent");
        if (JS_IsException(v))
            goto fail;
        if (!JS_IsUndefined(v) && !JS_IsNull(v)) {
            OtelSpanObj* pspan = (OtelSpanObj*)JS_GetOpaque(v, otel_span_class_id);
            if (pspan) {
                memcpy(s->trace_id, pspan->trace_id, 16u);
                memcpy(s->parent_span_id, pspan->span_id, 8u);
                s->trace_flags = pspan->trace_flags;
                s->has_parent = 1;
                has_parent = 1;
            } else if (JS_IsString(v)) {
                size_t plen = 0;
                const char* pstr = dyn_nat_cstring_nonul_len(ctx, &plen, v, "parent");
                if (!pstr) {
                    JS_FreeValue(ctx, v);
                    goto fail;
                }
                otelk_traceparent_t tp;
                otelk_err_t rc = otelk_parse_traceparent(pstr, plen, &tp);
                JS_FreeCString(ctx, pstr);
                if (rc != OTELK_OK) {
                    JS_FreeValue(ctx, v);
                    JS_ThrowTypeError(ctx, "Tracer.startSpan: invalid parent traceparent");
                    goto fail;
                }
                memcpy(s->trace_id, tp.trace_id, 16u);
                memcpy(s->parent_span_id, tp.span_id, 8u);
                s->trace_flags = tp.flags;
                s->has_parent = 1;
                has_parent = 1;
            } else if (JS_IsObject(v)) {
                otelk_traceparent_t tp;
                if (otel_parse_trace_ctx_obj(ctx, v, &tp) < 0) {
                    JS_FreeValue(ctx, v);
                    goto fail;
                }
                memcpy(s->trace_id, tp.trace_id, 16u);
                memcpy(s->parent_span_id, tp.span_id, 8u);
                s->trace_flags = tp.flags;
                s->has_parent = 1;
                has_parent = 1;
            } else {
                JS_FreeValue(ctx, v);
                JS_ThrowTypeError(ctx, "Tracer.startSpan: parent must be a Span, TraceContext, or traceparent string");
                goto fail;
            }
        }
        JS_FreeValue(ctx, v);

        v = JS_GetPropertyStr(ctx, argv[1], "kind");
        if (JS_IsException(v))
            goto fail;
        if (!JS_IsUndefined(v)) {
            int32_t kind = 0;
            int rc = otel_parse_strict_i32(ctx, v, 0, (int32_t)OTELK_SPAN_KIND_CONSUMER, "Tracer.startSpan: kind", &kind);
            JS_FreeValue(ctx, v);
            if (rc < 0)
                goto fail;
            s->kind = (uint8_t)kind;
        }

        v = JS_GetPropertyStr(ctx, argv[1], "startTimeUnixNano");
        if (JS_IsException(v))
            goto fail;
        if (!JS_IsUndefined(v)) {
            int rc = otel_parse_u64_time(ctx, v, "startTimeUnixNano", &s->start_time_unix_nano);
            JS_FreeValue(ctx, v);
            if (rc < 0)
                goto fail;
        }

        v = JS_GetPropertyStr(ctx, argv[1], "attributes");
        if (JS_IsException(v))
            goto fail;
        if (!JS_IsUndefined(v)) {
            int rc = otel_attr_list_from_obj(ctx, &s->attrs, v, "attributes");
            JS_FreeValue(ctx, v);
            if (rc < 0)
                goto fail;
        }
    }

    if (!has_parent) {
        if (otelk_gen_trace_id(s->trace_id) != OTELK_OK) {
            JS_ThrowInternalError(ctx, "Tracer.startSpan: OS entropy failure");
            goto fail;
        }
        if (otelk_sample_ratio_decision(s->trace_id, t->sample_ratio))
            s->trace_flags = OTELK_FLAG_SAMPLED;
    }

    JSValue js_span = otel_span_wrap(ctx, s);
    if (JS_IsException(js_span))
        goto fail;

    if (t->count < t->max_spans) {
        if (t->count == t->cap) {
            size_t ncap = t->cap ? t->cap * 2u : 16u;
            if (ncap > t->max_spans)
                ncap = t->max_spans;
            OtelSpanObj** np = (OtelSpanObj**)dyn_nat_realloc(t->spans, ncap * sizeof(*np));
            if (!np) {
                JS_FreeValue(ctx, js_span);
                otel_span_unref(s);
                return JS_ThrowOutOfMemory(ctx);
            }
            t->spans = np;
            t->cap = ncap;
        }
        // Transfer initial refcount=1 into t->spans; js_span already incremented refcount.
        t->spans[t->count++] = s;
    } else {
        otel_span_unref(s);
    }

    return js_span;

fail:
    otel_span_unref(s);
    return JS_EXCEPTION;
}

static JSValue otel_tracer_spans(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    OtelTracerObj* t = (OtelTracerObj*)JS_GetOpaque2(ctx, this_val, otel_tracer_class_id);
    if (!t)
        return JS_EXCEPTION;
    JSValue arr = JS_NewArray(ctx);
    if (JS_IsException(arr))
        return JS_EXCEPTION;
    for (size_t i = 0; i < t->count; i++) {
        JSValue sp = otel_span_wrap(ctx, t->spans[i]);
        if (JS_IsException(sp) || JS_DefinePropertyValueUint32(ctx, arr, (uint32_t)i, sp, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
    }
    return arr;
}

static JSValue otel_tracer_get_span_count(JSContext* ctx, JSValueConst this_val)
{
    OtelTracerObj* t = (OtelTracerObj*)JS_GetOpaque2(ctx, this_val, otel_tracer_class_id);
    if (!t)
        return JS_EXCEPTION;
    return JS_NewUint32(ctx, (uint32_t)t->count);
}

static JSValue otel_tracer_clear(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    OtelTracerObj* t = (OtelTracerObj*)JS_GetOpaque2(ctx, this_val, otel_tracer_class_id);
    if (!t)
        return JS_EXCEPTION;
    for (size_t i = 0; i < t->count; i++)
        otel_span_unref(t->spans[i]);
    t->count = 0;
    return JS_UNDEFINED;
}

static JSValue otel_tracer_encode_otlp(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    OtelTracerObj* t = (OtelTracerObj*)JS_GetOpaque2(ctx, this_val, otel_tracer_class_id);
    if (!t)
        return JS_EXCEPTION;

    size_t nres = 0;
    otelk_attr_t* res_attrs = otel_attr_list_view(&t->resource, &nres);
    if (nres > 0 && !res_attrs)
        return JS_ThrowOutOfMemory(ctx);

    otelk_span_t* views = NULL;
    otelk_attr_t** span_attrs = NULL;
    otelk_event_t** span_events = NULL;
    otelk_attr_t*** ev_attrs = NULL;
    size_t built = 0;

    if (t->count > 0) {
        views = (otelk_span_t*)dyn_nat_calloc(t->count, sizeof(*views));
        span_attrs = (otelk_attr_t**)dyn_nat_calloc(t->count, sizeof(*span_attrs));
        span_events = (otelk_event_t**)dyn_nat_calloc(t->count, sizeof(*span_events));
        ev_attrs = (otelk_attr_t***)dyn_nat_calloc(t->count, sizeof(*ev_attrs));
        if (!views || !span_attrs || !span_events || !ev_attrs) {
            JS_ThrowOutOfMemory(ctx);
            goto cleanup;
        }
        for (size_t i = 0; i < t->count; i++) {
            const OtelSpanObj* s = t->spans[i];
            built = i + 1u;
            memcpy(views[i].trace_id, s->trace_id, 16u);
            memcpy(views[i].span_id, s->span_id, 8u);
            memcpy(views[i].parent_span_id, s->parent_span_id, 8u);
            views[i].has_parent = s->has_parent;
            views[i].kind = s->kind;
            views[i].status_code = s->status_code;
            views[i].name = s->name;
            views[i].name_len = s->name_len;
            views[i].start_time_unix_nano = s->start_time_unix_nano;
            views[i].end_time_unix_nano = s->end_time_unix_nano;
            views[i].status_msg = s->status_msg;
            views[i].status_msg_len = s->status_msg_len;
            span_attrs[i] = otel_attr_list_view(&s->attrs, &views[i].nattrs);
            if (views[i].nattrs > 0 && !span_attrs[i]) {
                JS_ThrowOutOfMemory(ctx);
                goto cleanup;
            }
            views[i].attrs = span_attrs[i];
            if (s->nevents > 0) {
                span_events[i] = (otelk_event_t*)dyn_nat_calloc(s->nevents, sizeof(otelk_event_t));
                ev_attrs[i] = (otelk_attr_t**)dyn_nat_calloc(s->nevents, sizeof(otelk_attr_t*));
                if (!span_events[i] || !ev_attrs[i]) {
                    JS_ThrowOutOfMemory(ctx);
                    goto cleanup;
                }
                for (size_t j = 0; j < s->nevents; j++) {
                    span_events[i][j].name = s->events[j].name;
                    span_events[i][j].name_len = s->events[j].name_len;
                    span_events[i][j].time_unix_nano = s->events[j].time_unix_nano;
                    ev_attrs[i][j] = otel_attr_list_view(&s->events[j].attrs, &span_events[i][j].nattrs);
                    if (span_events[i][j].nattrs > 0 && !ev_attrs[i][j]) {
                        JS_ThrowOutOfMemory(ctx);
                        goto cleanup;
                    }
                    span_events[i][j].attrs = ev_attrs[i][j];
                }
                views[i].events = span_events[i];
                views[i].nevents = s->nevents;
            }
        }
    }

    otelk_buf_t out;
    otelk_buf_init(&out);
    otelk_err_t rc = otelk_encode_otlp_traces(res_attrs, nres, t->scope_name, t->scope_version,
        views, t->count, &out);
    JSValue ret = JS_EXCEPTION;
    if (rc == OTELK_OK)
        ret = dyn_nat_u8_copy(ctx, out.p, out.len);
    else if (rc == OTELK_ERR_NOMEM)
        ret = JS_ThrowOutOfMemory(ctx);
    else
        ret = JS_ThrowInternalError(ctx, "Tracer.encodeOTLP: encode failed (%d)", (int)rc);
    otelk_buf_free(&out);

    for (size_t i = 0; i < built; i++) {
        dyn_nat_free(span_attrs[i]);
        if (ev_attrs[i]) {
            for (size_t j = 0; j < t->spans[i]->nevents; j++)
                dyn_nat_free(ev_attrs[i][j]);
            dyn_nat_free(ev_attrs[i]);
        }
        dyn_nat_free(span_events[i]);
    }
    dyn_nat_free(ev_attrs);
    dyn_nat_free(span_events);
    dyn_nat_free(span_attrs);
    dyn_nat_free(views);
    dyn_nat_free(res_attrs);
    return ret;

cleanup:
    for (size_t i = 0; i < built; i++) {
        if (span_attrs)
            dyn_nat_free(span_attrs[i]);
        if (ev_attrs && ev_attrs[i]) {
            for (size_t j = 0; j < t->spans[i]->nevents; j++)
                dyn_nat_free(ev_attrs[i][j]);
            dyn_nat_free(ev_attrs[i]);
        }
        if (span_events)
            dyn_nat_free(span_events[i]);
    }
    dyn_nat_free(ev_attrs);
    dyn_nat_free(span_events);
    dyn_nat_free(span_attrs);
    dyn_nat_free(views);
    dyn_nat_free(res_attrs);
    return JS_EXCEPTION;
}

static const JSCFunctionListEntry otel_tracer_proto[] = {
    JS_CFUNC_DEF("startSpan", 2, otel_tracer_start_span),
    JS_CFUNC_DEF("spans", 0, otel_tracer_spans),
    JS_CGETSET_DEF("spanCount", otel_tracer_get_span_count, NULL),
    JS_CFUNC_DEF("encodeOTLP", 0, otel_tracer_encode_otlp),
    JS_CFUNC_DEF("clear", 0, otel_tracer_clear),
};

static void otel_metric_entry_unref(OtelMetricEntry* e)
{
    if (!e)
        return;
    if (--e->refcount > 0)
        return;
    dyn_nat_free(e->name);
    dyn_nat_free(e->description);
    dyn_nat_free(e->unit);
    dyn_nat_free(e->bounds);
    dyn_nat_free(e->counts);
    otel_attr_list_free(&e->attrs);
    dyn_nat_free(e);
}

static void otel_meter_state_unref(OtelMeterState* m)
{
    if (!m)
        return;
    if (--m->refcount > 0)
        return;
    for (size_t i = 0; i < m->count; i++)
        otel_metric_entry_unref(m->entries[i]);
    dyn_nat_free(m->entries);
    otel_attr_list_free(&m->resource);
    dyn_nat_free(m->scope_name);
    dyn_nat_free(m->scope_version);
    dyn_nat_free(m);
}

static void otel_meter_dispose(void* p)
{
    otel_meter_state_unref((OtelMeterState*)p);
}

static void otel_meter_finalizer(JSRuntime* rt, JSValue val)
{
    (void)rt;
    otel_meter_dispose(JS_GetOpaque(val, otel_meter_class_id));
}

static const JSClassDef otel_meter_class = {
    "Meter",
    .finalizer = otel_meter_finalizer,
};

static void otel_instrument_finalizer(JSRuntime* rt, JSValue val)
{
    (void)rt;
    OtelInstrumentObj* inst = (OtelInstrumentObj*)JS_GetOpaque(val, otel_instrument_class_id);
    if (!inst)
        return;
    otel_metric_entry_unref(inst->entry);
    otel_meter_state_unref(inst->meter);
    dyn_nat_free(inst);
}

static const JSClassDef otel_instrument_class = {
    "OTelInstrument",
    .finalizer = otel_instrument_finalizer,
};

static int otel_meter_attach_entry(JSContext* ctx, OtelMeterState* m, OtelMetricEntry* e)
{
    if (e->generation == m->generation)
        return 0;
    if (m->count >= m->max_metrics)
        return 0;
    if (m->count == m->cap) {
        size_t ncap = m->cap ? m->cap * 2u : 16u;
        if (ncap > m->max_metrics)
            ncap = m->max_metrics;
        OtelMetricEntry** np = (OtelMetricEntry**)dyn_nat_realloc(m->entries, ncap * sizeof(*np));
        if (!np) {
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        m->entries = np;
        m->cap = ncap;
    }
    e->value = 0.0;
    e->count = 0;
    e->sum = 0.0;
    if (e->counts && e->ncounts > 0)
        memset(e->counts, 0, e->ncounts * sizeof(uint64_t));
    e->start_time_unix_nano = otel_now_unix_nano();
    e->generation = m->generation;
    e->refcount++;
    m->entries[m->count++] = e;
    return 0;
}

static JSValue otel_instrument_add(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    OtelInstrumentObj* inst = (OtelInstrumentObj*)JS_GetOpaque2(ctx, this_val, otel_instrument_class_id);
    if (!inst)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "Counter.add: value argument is required");
    double val = 0.0;
    if (JS_ToFloat64(ctx, &val, argv[0]) < 0)
        return JS_EXCEPTION;
    if (!isfinite(val) || val < 0.0)
        return JS_ThrowRangeError(ctx, "Counter.add: value must be a finite non-negative number");

    OtelAttrList tmp;
    memset(&tmp, 0, sizeof(tmp));
    if (argc >= 2 && !JS_IsUndefined(argv[1])) {
        if (otel_attr_list_from_obj(ctx, &tmp, argv[1], "attributes") < 0) {
            otel_attr_list_free(&tmp);
            return JS_EXCEPTION;
        }
    }
    if (otel_meter_attach_entry(ctx, inst->meter, inst->entry) < 0) {
        otel_attr_list_free(&tmp);
        return JS_EXCEPTION;
    }
    if (tmp.count > 0 && otel_attr_list_merge(ctx, &inst->entry->attrs, &tmp) < 0) {
        otel_attr_list_free(&tmp);
        return JS_EXCEPTION;
    }
    otel_attr_list_free(&tmp);
    inst->entry->value += val;
    inst->entry->time_unix_nano = otel_now_unix_nano();
    return JS_UNDEFINED;
}

static JSValue otel_instrument_record(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    OtelInstrumentObj* inst = (OtelInstrumentObj*)JS_GetOpaque2(ctx, this_val, otel_instrument_class_id);
    if (!inst)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "Instrument.record: value argument is required");
    double val = 0.0;
    if (JS_ToFloat64(ctx, &val, argv[0]) < 0)
        return JS_EXCEPTION;
    if (!isfinite(val))
        return JS_ThrowRangeError(ctx, "Instrument.record: value must be a finite number");

    OtelAttrList tmp;
    memset(&tmp, 0, sizeof(tmp));
    if (argc >= 2 && !JS_IsUndefined(argv[1])) {
        if (otel_attr_list_from_obj(ctx, &tmp, argv[1], "attributes") < 0) {
            otel_attr_list_free(&tmp);
            return JS_EXCEPTION;
        }
    }
    if (otel_meter_attach_entry(ctx, inst->meter, inst->entry) < 0) {
        otel_attr_list_free(&tmp);
        return JS_EXCEPTION;
    }
    if (tmp.count > 0 && otel_attr_list_merge(ctx, &inst->entry->attrs, &tmp) < 0) {
        otel_attr_list_free(&tmp);
        return JS_EXCEPTION;
    }
    otel_attr_list_free(&tmp);
    OtelMetricEntry* e = inst->entry;
    if (e->kind == OTELK_METRIC_GAUGE) {
        e->value = val;
    } else if (e->kind == OTELK_METRIC_HISTOGRAM) {
        size_t b = otelk_histogram_bucket(val, e->bounds, e->nbounds);
        if (b < e->ncounts)
            e->counts[b]++;
        e->count++;
        e->sum += val;
    }
    e->time_unix_nano = otel_now_unix_nano();
    return JS_UNDEFINED;
}

static JSValue otel_meter_make_instrument(JSContext* ctx, OtelMeterState* m,
    otelk_metric_kind_t kind, int argc, JSValueConst* argv)
{
    static const char* const KEYS_BASIC[] = { "description", "unit" };
    static const char* const KEYS_HIST[] = { "bounds", "description", "unit" };
    const char* fn = kind == OTELK_METRIC_SUM ? "Meter.counter"
        : kind == OTELK_METRIC_GAUGE ? "Meter.gauge" : "Meter.histogram";

    if (argc < 1)
        return JS_ThrowTypeError(ctx, "%s: name argument is required", fn);
    size_t nlen = 0;
    const char* name = dyn_nat_cstring_nonul_len(ctx, &nlen, argv[0], "name");
    if (!name)
        return JS_EXCEPTION;
    if (nlen == 0) {
        JS_FreeCString(ctx, name);
        return JS_ThrowTypeError(ctx, "%s: name must be non-empty", fn);
    }

    int opt_rc = kind == OTELK_METRIC_HISTOGRAM
        ? dyn_opts_bag(ctx, argc, argv, 1, KEYS_HIST, (int)countof(KEYS_HIST), fn)
        : dyn_opts_bag(ctx, argc, argv, 1, KEYS_BASIC, (int)countof(KEYS_BASIC), fn);
    if (opt_rc < 0) {
        JS_FreeCString(ctx, name);
        return JS_EXCEPTION;
    }

    char* name_copy = otel_strdup_len(name, nlen);
    JS_FreeCString(ctx, name);
    if (!name_copy)
        return JS_ThrowOutOfMemory(ctx);

    char* desc = NULL;
    size_t desc_len = 0;
    char* unit = NULL;
    size_t unit_len = 0;
    double* bounds = NULL;
    size_t nbounds = 0;
    int has_custom_bounds = 0;

    if (argc >= 2 && !JS_IsUndefined(argv[1])) {
        JSValue v = JS_GetPropertyStr(ctx, argv[1], "description");
        if (JS_IsException(v))
            goto fail_locals;
        if (!JS_IsUndefined(v)) {
            size_t len = 0;
            const char* s = dyn_nat_cstring_nonul_len(ctx, &len, v, "description");
            JS_FreeValue(ctx, v);
            if (!s)
                goto fail_locals;
            desc = otel_strdup_len(s, len);
            JS_FreeCString(ctx, s);
            if (!desc) {
                JS_ThrowOutOfMemory(ctx);
                goto fail_locals;
            }
            desc_len = len;
        }

        v = JS_GetPropertyStr(ctx, argv[1], "unit");
        if (JS_IsException(v))
            goto fail_locals;
        if (!JS_IsUndefined(v)) {
            size_t len = 0;
            const char* s = dyn_nat_cstring_nonul_len(ctx, &len, v, "unit");
            JS_FreeValue(ctx, v);
            if (!s)
                goto fail_locals;
            unit = otel_strdup_len(s, len);
            JS_FreeCString(ctx, s);
            if (!unit) {
                JS_ThrowOutOfMemory(ctx);
                goto fail_locals;
            }
            unit_len = len;
        }

        if (kind == OTELK_METRIC_HISTOGRAM) {
            v = JS_GetPropertyStr(ctx, argv[1], "bounds");
            if (JS_IsException(v))
                goto fail_locals;
            if (!JS_IsUndefined(v)) {
                int rc = otel_read_bounds(ctx, v, &bounds, &nbounds);
                JS_FreeValue(ctx, v);
                if (rc < 0)
                    goto fail_locals;
                has_custom_bounds = 1;
            }
        }
    }

    if (m->count >= m->max_metrics) {
        JS_ThrowRangeError(ctx, "%s: metric limit (%zu) reached", fn, m->max_metrics);
        goto fail_locals;
    }

    OtelMetricEntry* e = (OtelMetricEntry*)dyn_nat_calloc(1, sizeof(*e));
    if (!e) {
        JS_ThrowOutOfMemory(ctx);
        goto fail_locals;
    }
    e->refcount = 1;
    e->generation = m->generation;
    e->kind = kind;
    e->is_monotonic = (kind == OTELK_METRIC_SUM) ? 1u : 0u;
    e->start_time_unix_nano = otel_now_unix_nano();
    e->time_unix_nano = e->start_time_unix_nano;
    e->name = name_copy;
    e->name_len = nlen;
    e->description = desc;
    e->description_len = desc_len;
    e->unit = unit;
    e->unit_len = unit_len;
    e->bounds = bounds;
    e->nbounds = nbounds;
    name_copy = NULL;
    desc = NULL;
    unit = NULL;
    bounds = NULL;

    if (kind == OTELK_METRIC_HISTOGRAM) {
        if (!has_custom_bounds) {
            e->nbounds = countof(OTEL_DEF_HIST_BOUNDS);
            e->bounds = (double*)dyn_nat_malloc(e->nbounds * sizeof(double));
            if (!e->bounds) {
                JS_ThrowOutOfMemory(ctx);
                goto fail;
            }
            memcpy(e->bounds, OTEL_DEF_HIST_BOUNDS, e->nbounds * sizeof(double));
        }
        e->ncounts = e->nbounds + 1u;
        e->counts = (uint64_t*)dyn_nat_calloc(e->ncounts, sizeof(uint64_t));
        if (!e->counts) {
            JS_ThrowOutOfMemory(ctx);
            goto fail;
        }
    }

    if (m->count == m->cap) {
        size_t ncap = m->cap ? m->cap * 2u : 16u;
        if (ncap > m->max_metrics)
            ncap = m->max_metrics;
        OtelMetricEntry** np = (OtelMetricEntry**)dyn_nat_realloc(m->entries, ncap * sizeof(*np));
        if (!np) {
            JS_ThrowOutOfMemory(ctx);
            goto fail;
        }
        m->entries = np;
        m->cap = ncap;
    }

    OtelInstrumentObj* inst = (OtelInstrumentObj*)dyn_nat_malloc(sizeof(*inst));
    if (!inst) {
        JS_ThrowOutOfMemory(ctx);
        goto fail;
    }

    JSValue obj = JS_NewObjectClass(ctx, (int)otel_instrument_class_id);
    if (JS_IsException(obj)) {
        dyn_nat_free(inst);
        goto fail;
    }

    JSValue method = kind == OTELK_METRIC_SUM
        ? JS_NewCFunction(ctx, otel_instrument_add, "add", 2)
        : JS_NewCFunction(ctx, otel_instrument_record, "record", 2);
    const char* mname = kind == OTELK_METRIC_SUM ? "add" : "record";
    if (JS_IsException(method) || JS_DefinePropertyValueStr(ctx, obj, mname, method, JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, obj);
        dyn_nat_free(inst);
        goto fail;
    }

    m->refcount++;
    e->refcount++;
    inst->meter = m;
    inst->entry = e;
    JS_SetOpaque(obj, inst);

    // Transfer initial refcount=1 of e into m->entries.
    m->entries[m->count++] = e;
    return obj;

fail_locals:
    dyn_nat_free(name_copy);
    dyn_nat_free(desc);
    dyn_nat_free(unit);
    dyn_nat_free(bounds);
    return JS_EXCEPTION;

fail:
    otel_metric_entry_unref(e);
    return JS_EXCEPTION;
}

static JSValue otel_meter_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    static const char* const KEYS[] = {
        "serviceName", "serviceVersion", "scopeName", "scopeVersion",
        "resource", "maxMetrics"
    };
    if (dyn_opts_bag(ctx, argc, argv, 0, KEYS, (int)countof(KEYS), "Meter") < 0)
        return JS_EXCEPTION;

    OtelMeterState* m = (OtelMeterState*)dyn_nat_calloc(1, sizeof(*m));
    if (!m)
        return JS_ThrowOutOfMemory(ctx);
    m->refcount = 1;
    m->generation = 1;
    m->max_metrics = OTEL_DEF_MAX_METRICS;

    if (argc >= 1 && !JS_IsUndefined(argv[0])) {
        if (otel_parse_common_opts(ctx, argv[0], &m->resource, &m->scope_name, &m->scope_version) < 0)
            goto fail;
        if (otel_parse_cap_opt(ctx, argv[0], "maxMetrics", OTEL_DEF_MAX_METRICS, &m->max_metrics) < 0)
            goto fail;
    }

    return dyn_plain_wrap(ctx, new_target, otel_meter_class_id, m, otel_meter_dispose);

fail:
    otel_meter_state_unref(m);
    return JS_EXCEPTION;
}

static JSValue otel_meter_counter(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    OtelMeterState* m = (OtelMeterState*)JS_GetOpaque2(ctx, this_val, otel_meter_class_id);
    if (!m)
        return JS_EXCEPTION;
    return otel_meter_make_instrument(ctx, m, OTELK_METRIC_SUM, argc, argv);
}

static JSValue otel_meter_gauge(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    OtelMeterState* m = (OtelMeterState*)JS_GetOpaque2(ctx, this_val, otel_meter_class_id);
    if (!m)
        return JS_EXCEPTION;
    return otel_meter_make_instrument(ctx, m, OTELK_METRIC_GAUGE, argc, argv);
}

static JSValue otel_meter_histogram(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    OtelMeterState* m = (OtelMeterState*)JS_GetOpaque2(ctx, this_val, otel_meter_class_id);
    if (!m)
        return JS_EXCEPTION;
    return otel_meter_make_instrument(ctx, m, OTELK_METRIC_HISTOGRAM, argc, argv);
}

static JSValue otel_meter_get_metric_count(JSContext* ctx, JSValueConst this_val)
{
    OtelMeterState* m = (OtelMeterState*)JS_GetOpaque2(ctx, this_val, otel_meter_class_id);
    if (!m)
        return JS_EXCEPTION;
    return JS_NewUint32(ctx, (uint32_t)m->count);
}

static JSValue otel_meter_reset(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    OtelMeterState* m = (OtelMeterState*)JS_GetOpaque2(ctx, this_val, otel_meter_class_id);
    if (!m)
        return JS_EXCEPTION;
    for (size_t i = 0; i < m->count; i++)
        otel_metric_entry_unref(m->entries[i]);
    m->count = 0;
    m->generation++;
    return JS_UNDEFINED;
}

static JSValue otel_meter_encode_otlp(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    OtelMeterState* m = (OtelMeterState*)JS_GetOpaque2(ctx, this_val, otel_meter_class_id);
    if (!m)
        return JS_EXCEPTION;

    size_t nres = 0;
    otelk_attr_t* res_attrs = otel_attr_list_view(&m->resource, &nres);
    if (nres > 0 && !res_attrs)
        return JS_ThrowOutOfMemory(ctx);

    otelk_metric_t* views = NULL;
    otelk_attr_t** met_attrs = NULL;
    size_t built = 0;

    if (m->count > 0) {
        views = (otelk_metric_t*)dyn_nat_calloc(m->count, sizeof(*views));
        met_attrs = (otelk_attr_t**)dyn_nat_calloc(m->count, sizeof(*met_attrs));
        if (!views || !met_attrs) {
            JS_ThrowOutOfMemory(ctx);
            goto cleanup;
        }
        for (size_t i = 0; i < m->count; i++) {
            const OtelMetricEntry* e = m->entries[i];
            built = i + 1u;
            views[i].name = e->name;
            views[i].name_len = e->name_len;
            views[i].description = e->description;
            views[i].description_len = e->description_len;
            views[i].unit = e->unit;
            views[i].unit_len = e->unit_len;
            views[i].kind = e->kind;
            views[i].start_time_unix_nano = e->start_time_unix_nano;
            views[i].time_unix_nano = e->time_unix_nano;
            views[i].is_monotonic = e->is_monotonic;
            views[i].value = e->value;
            views[i].bounds = e->bounds;
            views[i].nbounds = e->nbounds;
            views[i].counts = e->counts;
            views[i].ncounts = e->ncounts;
            views[i].count = e->count;
            views[i].sum = e->sum;
            met_attrs[i] = otel_attr_list_view(&e->attrs, &views[i].nattrs);
            if (views[i].nattrs > 0 && !met_attrs[i]) {
                JS_ThrowOutOfMemory(ctx);
                goto cleanup;
            }
            views[i].attrs = met_attrs[i];
        }
    }

    otelk_buf_t out;
    otelk_buf_init(&out);
    otelk_err_t rc = otelk_encode_otlp_metrics(res_attrs, nres, m->scope_name, m->scope_version,
        views, m->count, &out);
    JSValue ret = JS_EXCEPTION;
    if (rc == OTELK_OK)
        ret = dyn_nat_u8_copy(ctx, out.p, out.len);
    else if (rc == OTELK_ERR_NOMEM)
        ret = JS_ThrowOutOfMemory(ctx);
    else
        ret = JS_ThrowInternalError(ctx, "Meter.encodeOTLP: encode failed (%d)", (int)rc);
    otelk_buf_free(&out);

    for (size_t i = 0; i < built; i++)
        dyn_nat_free(met_attrs[i]);
    dyn_nat_free(met_attrs);
    dyn_nat_free(views);
    dyn_nat_free(res_attrs);
    return ret;

cleanup:
    for (size_t i = 0; i < built; i++)
        if (met_attrs)
            dyn_nat_free(met_attrs[i]);
    dyn_nat_free(met_attrs);
    dyn_nat_free(views);
    dyn_nat_free(res_attrs);
    return JS_EXCEPTION;
}

static const JSCFunctionListEntry otel_meter_proto[] = {
    JS_CFUNC_DEF("counter", 2, otel_meter_counter),
    JS_CFUNC_DEF("gauge", 2, otel_meter_gauge),
    JS_CFUNC_DEF("histogram", 2, otel_meter_histogram),
    JS_CGETSET_DEF("metricCount", otel_meter_get_metric_count, NULL),
    JS_CFUNC_DEF("encodeOTLP", 0, otel_meter_encode_otlp),
    JS_CFUNC_DEF("reset", 0, otel_meter_reset),
};

static void otel_log_free_item(OtelOwnedLog* l)
{
    dyn_nat_free(l->severity_text);
    dyn_nat_free(l->body);
    otel_attr_list_free(&l->attrs);
    l->severity_text = NULL;
    l->body = NULL;
}

static void otel_logger_dispose(void* p)
{
    OtelLoggerObj* lg = (OtelLoggerObj*)p;
    if (!lg)
        return;
    for (size_t i = 0; i < lg->count; i++)
        otel_log_free_item(&lg->logs[i]);
    dyn_nat_free(lg->logs);
    otel_attr_list_free(&lg->resource);
    dyn_nat_free(lg->scope_name);
    dyn_nat_free(lg->scope_version);
    dyn_nat_free(lg);
}

static void otel_logger_finalizer(JSRuntime* rt, JSValue val)
{
    (void)rt;
    otel_logger_dispose(JS_GetOpaque(val, otel_logger_class_id));
}

static const JSClassDef otel_logger_class = {
    "OTelLogger",
    .finalizer = otel_logger_finalizer,
};

static const char* otel_default_severity_text(uint8_t sev)
{
    if (sev >= 1u && sev <= 4u)
        return "TRACE";
    if (sev >= 5u && sev <= 8u)
        return "DEBUG";
    if (sev >= 9u && sev <= 12u)
        return "INFO";
    if (sev >= 13u && sev <= 16u)
        return "WARN";
    if (sev >= 17u && sev <= 20u)
        return "ERROR";
    if (sev >= 21u && sev <= 24u)
        return "FATAL";
    return "";
}

static JSValue otel_logger_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    static const char* const KEYS[] = {
        "serviceName", "serviceVersion", "scopeName", "scopeVersion",
        "resource", "maxLogs"
    };
    if (dyn_opts_bag(ctx, argc, argv, 0, KEYS, (int)countof(KEYS), "OTelLogger") < 0)
        return JS_EXCEPTION;

    OtelLoggerObj* lg = (OtelLoggerObj*)dyn_nat_calloc(1, sizeof(*lg));
    if (!lg)
        return JS_ThrowOutOfMemory(ctx);
    lg->max_logs = OTEL_DEF_MAX_LOGS;

    if (argc >= 1 && !JS_IsUndefined(argv[0])) {
        if (otel_parse_common_opts(ctx, argv[0], &lg->resource, &lg->scope_name, &lg->scope_version) < 0)
            goto fail;
        if (otel_parse_cap_opt(ctx, argv[0], "maxLogs", OTEL_DEF_MAX_LOGS, &lg->max_logs) < 0)
            goto fail;
    }

    return dyn_plain_wrap(ctx, new_target, otel_logger_class_id, lg, otel_logger_dispose);

fail:
    otel_logger_dispose(lg);
    return JS_EXCEPTION;
}

static JSValue otel_logger_emit(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const KEYS[] = {
        "severityText", "span", "traceId", "spanId", "traceFlags", "attributes", "timeUnixNano"
    };
    OtelLoggerObj* lg = (OtelLoggerObj*)JS_GetOpaque2(ctx, this_val, otel_logger_class_id);
    if (!lg)
        return JS_EXCEPTION;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "OTelLogger.emit: severity and body arguments are required");

    int32_t sev = 0;
    if (otel_parse_strict_i32(ctx, argv[0], 0, 24, "OTelLogger.emit: severity", &sev) < 0)
        return JS_EXCEPTION;

    if (!JS_IsString(argv[1]))
        return JS_ThrowTypeError(ctx, "OTelLogger.emit: body must be a string");
    size_t blen = 0;
    const char* bstr = JS_ToCStringLen(ctx, &blen, argv[1]);
    if (!bstr)
        return JS_EXCEPTION;

    if (dyn_opts_bag(ctx, argc, argv, 2, KEYS, (int)countof(KEYS), "OTelLogger.emit") < 0) {
        JS_FreeCString(ctx, bstr);
        return JS_EXCEPTION;
    }

    OtelOwnedLog rec;
    memset(&rec, 0, sizeof(rec));
    rec.time_unix_nano = otel_now_unix_nano();
    rec.severity_number = (uint8_t)sev;
    rec.body = otel_strdup_len(bstr, blen);
    JS_FreeCString(ctx, bstr);
    if (!rec.body)
        return JS_ThrowOutOfMemory(ctx);
    rec.body_len = blen;

    int has_sev_text = 0;
    if (argc >= 3 && !JS_IsUndefined(argv[2])) {
        JSValue v = JS_GetPropertyStr(ctx, argv[2], "severityText");
        if (JS_IsException(v))
            goto fail;
        if (!JS_IsUndefined(v)) {
            size_t len = 0;
            const char* s = dyn_nat_cstring_nonul_len(ctx, &len, v, "severityText");
            JS_FreeValue(ctx, v);
            if (!s)
                goto fail;
            rec.severity_text = otel_strdup_len(s, len);
            JS_FreeCString(ctx, s);
            if (!rec.severity_text) {
                JS_ThrowOutOfMemory(ctx);
                goto fail;
            }
            rec.severity_text_len = len;
            has_sev_text = 1;
        }

        v = JS_GetPropertyStr(ctx, argv[2], "span");
        if (JS_IsException(v))
            goto fail;
        if (!JS_IsUndefined(v) && !JS_IsNull(v)) {
            OtelSpanObj* sp = (OtelSpanObj*)JS_GetOpaque(v, otel_span_class_id);
            JS_FreeValue(ctx, v);
            if (!sp) {
                JS_ThrowTypeError(ctx, "OTelLogger.emit: span must be a Span instance");
                goto fail;
            }
            memcpy(rec.trace_id, sp->trace_id, 16u);
            memcpy(rec.span_id, sp->span_id, 8u);
            rec.trace_flags = sp->trace_flags;
            rec.has_trace = 1;
        } else {
            JS_FreeValue(ctx, v);
        }

        v = JS_GetPropertyStr(ctx, argv[2], "traceId");
        if (JS_IsException(v))
            goto fail;
        if (!JS_IsUndefined(v)) {
            size_t tlen = 0;
            const char* ts = dyn_nat_cstring_nonul_len(ctx, &tlen, v, "traceId");
            JS_FreeValue(ctx, v);
            if (!ts)
                goto fail;
            int ok = otel_parse_hex_id(ts, tlen, rec.trace_id, 16u);
            JS_FreeCString(ctx, ts);
            if (!ok) {
                JS_ThrowTypeError(ctx, "OTelLogger.emit: traceId must be 32 lowercase hex chars and non-zero");
                goto fail;
            }
            rec.has_trace = 1;
        }

        v = JS_GetPropertyStr(ctx, argv[2], "spanId");
        if (JS_IsException(v))
            goto fail;
        if (!JS_IsUndefined(v)) {
            size_t slen = 0;
            const char* ss = dyn_nat_cstring_nonul_len(ctx, &slen, v, "spanId");
            JS_FreeValue(ctx, v);
            if (!ss)
                goto fail;
            int ok = otel_parse_hex_id(ss, slen, rec.span_id, 8u);
            JS_FreeCString(ctx, ss);
            if (!ok) {
                JS_ThrowTypeError(ctx, "OTelLogger.emit: spanId must be 16 lowercase hex chars and non-zero");
                goto fail;
            }
            rec.has_trace = 1;
        }

        v = JS_GetPropertyStr(ctx, argv[2], "traceFlags");
        if (JS_IsException(v))
            goto fail;
        if (!JS_IsUndefined(v)) {
            int32_t fl = 0;
            int rc = otel_parse_strict_i32(ctx, v, 0, 255, "OTelLogger.emit: traceFlags", &fl);
            JS_FreeValue(ctx, v);
            if (rc < 0)
                goto fail;
            rec.trace_flags = (uint8_t)fl;
        }

        v = JS_GetPropertyStr(ctx, argv[2], "timeUnixNano");
        if (JS_IsException(v))
            goto fail;
        if (!JS_IsUndefined(v)) {
            int rc = otel_parse_u64_time(ctx, v, "timeUnixNano", &rec.time_unix_nano);
            JS_FreeValue(ctx, v);
            if (rc < 0)
                goto fail;
        }

        v = JS_GetPropertyStr(ctx, argv[2], "attributes");
        if (JS_IsException(v))
            goto fail;
        if (!JS_IsUndefined(v)) {
            int rc = otel_attr_list_from_obj(ctx, &rec.attrs, v, "attributes");
            JS_FreeValue(ctx, v);
            if (rc < 0)
                goto fail;
        }
    }

    if (!has_sev_text) {
        const char* def = otel_default_severity_text(rec.severity_number);
        size_t dlen = strlen(def);
        if (dlen > 0) {
            rec.severity_text = otel_strdup_len(def, dlen);
            if (!rec.severity_text) {
                JS_ThrowOutOfMemory(ctx);
                goto fail;
            }
            rec.severity_text_len = dlen;
        }
    }

    if (lg->count < lg->max_logs) {
        if (lg->count == lg->cap) {
            size_t ncap = lg->cap ? lg->cap * 2u : 16u;
            if (ncap > lg->max_logs)
                ncap = lg->max_logs;
            OtelOwnedLog* np = (OtelOwnedLog*)dyn_nat_realloc(lg->logs, ncap * sizeof(*np));
            if (!np) {
                JS_ThrowOutOfMemory(ctx);
                goto fail;
            }
            lg->logs = np;
            lg->cap = ncap;
        }
        lg->logs[lg->count++] = rec;
    } else {
        otel_log_free_item(&rec);
    }

    return JS_UNDEFINED;

fail:
    otel_log_free_item(&rec);
    return JS_EXCEPTION;
}

static JSValue otel_logger_get_log_count(JSContext* ctx, JSValueConst this_val)
{
    OtelLoggerObj* lg = (OtelLoggerObj*)JS_GetOpaque2(ctx, this_val, otel_logger_class_id);
    if (!lg)
        return JS_EXCEPTION;
    return JS_NewUint32(ctx, (uint32_t)lg->count);
}

static JSValue otel_logger_clear(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    OtelLoggerObj* lg = (OtelLoggerObj*)JS_GetOpaque2(ctx, this_val, otel_logger_class_id);
    if (!lg)
        return JS_EXCEPTION;
    for (size_t i = 0; i < lg->count; i++)
        otel_log_free_item(&lg->logs[i]);
    lg->count = 0;
    return JS_UNDEFINED;
}

static JSValue otel_logger_encode_otlp(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)argc;
    (void)argv;
    OtelLoggerObj* lg = (OtelLoggerObj*)JS_GetOpaque2(ctx, this_val, otel_logger_class_id);
    if (!lg)
        return JS_EXCEPTION;

    size_t nres = 0;
    otelk_attr_t* res_attrs = otel_attr_list_view(&lg->resource, &nres);
    if (nres > 0 && !res_attrs)
        return JS_ThrowOutOfMemory(ctx);

    otelk_log_t* views = NULL;
    otelk_attr_t** log_attrs = NULL;
    size_t built = 0;

    if (lg->count > 0) {
        views = (otelk_log_t*)dyn_nat_calloc(lg->count, sizeof(*views));
        log_attrs = (otelk_attr_t**)dyn_nat_calloc(lg->count, sizeof(*log_attrs));
        if (!views || !log_attrs) {
            JS_ThrowOutOfMemory(ctx);
            goto cleanup;
        }
        for (size_t i = 0; i < lg->count; i++) {
            const OtelOwnedLog* l = &lg->logs[i];
            built = i + 1u;
            views[i].time_unix_nano = l->time_unix_nano;
            views[i].severity_number = l->severity_number;
            views[i].has_trace = l->has_trace;
            views[i].trace_flags = l->trace_flags;
            views[i].severity_text = l->severity_text;
            views[i].severity_text_len = l->severity_text_len;
            views[i].body = l->body;
            views[i].body_len = l->body_len;
            memcpy(views[i].trace_id, l->trace_id, 16u);
            memcpy(views[i].span_id, l->span_id, 8u);
            log_attrs[i] = otel_attr_list_view(&l->attrs, &views[i].nattrs);
            if (views[i].nattrs > 0 && !log_attrs[i]) {
                JS_ThrowOutOfMemory(ctx);
                goto cleanup;
            }
            views[i].attrs = log_attrs[i];
        }
    }

    otelk_buf_t out;
    otelk_buf_init(&out);
    otelk_err_t rc = otelk_encode_otlp_logs(res_attrs, nres, lg->scope_name, lg->scope_version,
        views, lg->count, &out);
    JSValue ret = JS_EXCEPTION;
    if (rc == OTELK_OK)
        ret = dyn_nat_u8_copy(ctx, out.p, out.len);
    else if (rc == OTELK_ERR_NOMEM)
        ret = JS_ThrowOutOfMemory(ctx);
    else
        ret = JS_ThrowInternalError(ctx, "OTelLogger.encodeOTLP: encode failed (%d)", (int)rc);
    otelk_buf_free(&out);

    for (size_t i = 0; i < built; i++)
        dyn_nat_free(log_attrs[i]);
    dyn_nat_free(log_attrs);
    dyn_nat_free(views);
    dyn_nat_free(res_attrs);
    return ret;

cleanup:
    for (size_t i = 0; i < built; i++)
        if (log_attrs)
            dyn_nat_free(log_attrs[i]);
    dyn_nat_free(log_attrs);
    dyn_nat_free(views);
    dyn_nat_free(res_attrs);
    return JS_EXCEPTION;
}

static const JSCFunctionListEntry otel_logger_proto[] = {
    JS_CFUNC_DEF("emit", 3, otel_logger_emit),
    JS_CGETSET_DEF("logCount", otel_logger_get_log_count, NULL),
    JS_CFUNC_DEF("encodeOTLP", 0, otel_logger_encode_otlp),
    JS_CFUNC_DEF("clear", 0, otel_logger_clear),
};

typedef struct {
    const char* key;
    int32_t val;
} OtelEnumEntry;

static JSValue otel_build_enum(JSContext* ctx, const OtelEnumEntry* items, size_t n)
{
    JSValue obj = JS_NewObject(ctx);
    if (JS_IsException(obj))
        return JS_EXCEPTION;
    for (size_t i = 0; i < n; i++) {
        if (JS_DefinePropertyValueStr(ctx, obj, items[i].key, JS_NewInt32(ctx, items[i].val), JS_PROP_ENUMERABLE) < 0) {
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

static const OtelEnumEntry OTEL_SPAN_KIND_ENUM[] = {
    { "UNSPECIFIED", 0 },
    { "INTERNAL", 1 },
    { "SERVER", 2 },
    { "CLIENT", 3 },
    { "PRODUCER", 4 },
    { "CONSUMER", 5 },
};

static const OtelEnumEntry OTEL_SPAN_STATUS_ENUM[] = {
    { "UNSET", 0 },
    { "OK", 1 },
    { "ERROR", 2 },
};

static const OtelEnumEntry OTEL_SEVERITY_ENUM[] = {
    { "UNSPECIFIED", 0 },
    { "TRACE", 1 },
    { "DEBUG", 5 },
    { "INFO", 9 },
    { "WARN", 13 },
    { "ERROR", 17 },
    { "FATAL", 21 },
};

static int dyn_otel_register(JSContext* ctx, JSModuleDef* m)
{
    JSValue v;

    v = otel_build_enum(ctx, OTEL_SPAN_KIND_ENUM, countof(OTEL_SPAN_KIND_ENUM));
    if (JS_IsException(v) || JS_SetModuleExport(ctx, m, "SpanKind", v) < 0)
        return -1;
    v = otel_build_enum(ctx, OTEL_SPAN_STATUS_ENUM, countof(OTEL_SPAN_STATUS_ENUM));
    if (JS_IsException(v) || JS_SetModuleExport(ctx, m, "SpanStatus", v) < 0)
        return -1;
    v = otel_build_enum(ctx, OTEL_SEVERITY_ENUM, countof(OTEL_SEVERITY_ENUM));
    if (JS_IsException(v) || JS_SetModuleExport(ctx, m, "Severity", v) < 0)
        return -1;

    if (dyn_class_ensure(ctx, &otel_instrument_class_id, &otel_instrument_class) < 0)
        return -1;
    if (dyn_register_plain_class(ctx, m, &otel_span_class_id, &otel_span_class,
            otel_span_proto, (int)countof(otel_span_proto), otel_span_ctor, "Span") < 0)
        return -1;
    if (dyn_register_plain_class(ctx, m, &otel_tracer_class_id, &otel_tracer_class,
            otel_tracer_proto, (int)countof(otel_tracer_proto), otel_tracer_ctor, "Tracer") < 0)
        return -1;
    if (dyn_register_plain_class(ctx, m, &otel_meter_class_id, &otel_meter_class,
            otel_meter_proto, (int)countof(otel_meter_proto), otel_meter_ctor, "Meter") < 0)
        return -1;
    if (dyn_register_plain_class(ctx, m, &otel_logger_class_id, &otel_logger_class,
            otel_logger_proto, (int)countof(otel_logger_proto), otel_logger_ctor, "OTelLogger") < 0)
        return -1;

    static const struct {
        const char* name;
        JSCFunction* fn;
        int len;
    } FUNCS[] = {
        { "parseTraceparent", otel_fn_parse_traceparent, 1 },
        { "formatTraceparent", otel_fn_format_traceparent, 1 },
        { "parseTracestate", otel_fn_parse_tracestate, 1 },
        { "formatTracestate", otel_fn_format_tracestate, 1 },
        { "generateTraceId", otel_fn_gen_trace_id, 0 },
        { "generateSpanId", otel_fn_gen_span_id, 0 },
        { "shouldSample", otel_fn_should_sample, 2 },
        { "histogramBucket", otel_fn_histogram_bucket, 2 },
    };

    for (size_t i = 0; i < countof(FUNCS); i++) {
        v = JS_NewCFunction(ctx, FUNCS[i].fn, FUNCS[i].name, FUNCS[i].len);
        if (JS_IsException(v) || JS_SetModuleExport(ctx, m, FUNCS[i].name, v) < 0)
            return -1;
    }

    return 0;
}

int js_nat_init_otel(JSContext* ctx)
{
    JSModuleDef* m = JS_NewCModule(ctx, "dyna:otel", dyn_otel_register);
    if (!m)
        return -1;
    static const char* const EXPORTS[] = {
        "SpanKind", "SpanStatus", "Severity",
        "Span", "Tracer", "Meter", "OTelLogger",
        "parseTraceparent", "formatTraceparent",
        "parseTracestate", "formatTracestate",
        "generateTraceId", "generateSpanId",
        "shouldSample", "histogramBucket",
    };
    for (size_t i = 0; i < countof(EXPORTS); i++) {
        if (JS_AddModuleExport(ctx, m, EXPORTS[i]) < 0)
            return -1;
    }
    return 0;
}

#endif
