#ifndef DYNA_ARG_H
#define DYNA_ARG_H

#include "dynajs.h"

#ifdef CONFIG_NATIVE_MODULES

#include <stddef.h>
#include <stdint.h>

#define DYN_ARG_SAFE_MAX 9007199254740991LL
#define DYN_ARG_SAFE_MIN (-9007199254740991LL)
#define DYN_ARG_STR 1u
#define DYN_ARG_VIEW8 2u
#define DYN_ARG_BUF 4u
#define DYN_ARG_VIEWANY 8u
#define DYN_ARG_SAB 16u
#define DYN_ARG_BYTESINPUT (DYN_ARG_STR | DYN_ARG_VIEW8 | DYN_ARG_BUF)
#define DYN_ARG_BYTEVIEW (DYN_ARG_VIEW8 | DYN_ARG_BUF)
#define DYN_ARG_RAWBYTES (DYN_ARG_VIEWANY | DYN_ARG_BUF | DYN_ARG_SAB)

enum {
    DYN_TA_U8 = 1u << 0,
    DYN_TA_I8 = 1u << 1,
    DYN_TA_U16 = 1u << 2,
    DYN_TA_I16 = 1u << 3,
    DYN_TA_U32 = 1u << 4,
    DYN_TA_I32 = 1u << 5,
    DYN_TA_F32 = 1u << 6,
    DYN_TA_F64 = 1u << 7,
    DYN_TA_ALLOW_U8C = 1u << 15,
    DYN_TA_WRITE = 1u << 16,
    DYN_TA_NO_SAB = 1u << 17,
};

typedef struct {
    uint8_t* base;
    void* ptr;
    size_t n;
    size_t bytes;
    unsigned kind;
    uint8_t shared;
} DynTaView;

// Pointer stays valid only while no JS runs between this call and the caller's reads/writes.
int dyn_ta_view(JSContext* ctx, JSValueConst v, unsigned spec, const char* fn, const char* what, DynTaView* out);

static inline int dyn_ta_overlap(const DynTaView* a, const DynTaView* b)
{
    return a->bytes && b->bytes && a->base < b->base + b->bytes && b->base < a->base + a->bytes;
}

JSValueConst JS_GetActiveFunction(JSContext* ctx);
int dyn_arg_bytes(JSContext* ctx, JSValueConst v, unsigned accept, const char* fn, const char* param,
    const uint8_t** pdata, size_t* plen, const char** powned);
// Raw bytes of a buffer or view: NULL, no exception if v is no buffer; NULL, exception if refused; *plen may be 0.
const uint8_t* dyn_arg_raw(JSContext* ctx, JSValueConst v, const char* fn, const char* param, size_t* plen);
// A write target: any non-shared, non-immutable ArrayBufferView (WritableBufferSource); a bare buffer is refused.
int dyn_arg_bytes_w(JSContext* ctx, JSValueConst v, const char* fn, const char* param, uint8_t** pdata, size_t* plen);
// Same checks as dyn_arg_bytes_w but only the byte length, and no borrow: safe to call before a fiber offload.
int dyn_arg_bytes_w_len(JSContext* ctx, JSValueConst v, const char* fn, const char* param, size_t* plen);
int dyn_arg_str(JSContext* ctx, JSValueConst v, const char* fn, const char* param, const char** ps, size_t* plen);
const char* dyn_arg_cstr(JSContext* ctx, JSValueConst v, const char* fn, const char* param);
const char* dyn_arg_cstr_nonul(JSContext* ctx, JSValueConst v, const char* fn, const char* param);
int dyn_arg_u8(JSContext* ctx, JSValueConst v, const char* fn, const char* param);
const char* dyn_arg_cstrlen(JSContext* ctx, JSValueConst v, const char* fn, const char* param, size_t* plen);
int dyn_arg_i32(JSContext* ctx, JSValueConst v, const char* fn, const char* param, int32_t* out);
int dyn_arg_int(JSContext* ctx, JSValueConst v, const char* fn, const char* param, int64_t lo, int64_t hi, int64_t* out);
int dyn_arg_int_opt(JSContext* ctx, JSValueConst v, const char* fn, const char* param, int64_t lo, int64_t hi, int64_t* out);
int dyn_arg_num(JSContext* ctx, JSValueConst v, const char* fn, const char* param, double* out);

#endif
#endif
