#ifndef ARGS_INTERNAL_H
#define ARGS_INTERNAL_H

#include "dyna-nat.h"
#include "core/dyn-harden.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_ARGS)

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "core/dyn-args.h"

#ifndef countof
#define countof(x) (sizeof(x) / sizeof((x)[0]))
#endif

typedef struct {
    args_spec* spec;
    char* name;
} ajs_cmd;

typedef struct {
    JSContext* ctx;
    const char** cs;
    uint32_t ncs, capcs;
    void** mem;
    uint32_t nmem, capmem;
    uint32_t ticks;
} ajs_hold;

extern JSClassID ajs_cmd_class_id;
extern JSClassID ajs_err_class_id;

void ajs_hold_init(ajs_hold* h, JSContext* ctx);
void ajs_hold_free(ajs_hold* h);
DYN_MUST_USE int ajs_hold_cstr(ajs_hold* h, JSValueConst v, const char* path, size_t max, const char** out, size_t* len);
DYN_MUST_USE void* ajs_hold_alloc(ajs_hold* h, size_t n);

DYN_MUST_USE int ajs_build_spec(JSContext* ctx, JSValueConst spec, ajs_cmd* out);
DYN_MUST_USE int ajs_throw_status(JSContext* ctx, const args_status* st);

DYN_MUST_USE JSValue ajs_result_object(JSContext* ctx, const args_result* r);
DYN_MUST_USE JSValue ajs_usage_error(JSContext* ctx, const args_result* r);
DYN_MUST_USE JSValue ajs_path_array(JSContext* ctx, const args_cmd* leaf);

#endif

#endif
