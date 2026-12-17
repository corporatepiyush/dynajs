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

JSValueConst JS_GetActiveFunction(JSContext* ctx);
int dyn_arg_bytes(JSContext* ctx, JSValueConst v, unsigned accept, const char* fn, const char* param,
    const uint8_t** pdata, size_t* plen, const char** powned);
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
