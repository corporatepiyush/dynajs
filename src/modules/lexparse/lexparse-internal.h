#ifndef LEXPARSE_INTERNAL_H
#define LEXPARSE_INTERNAL_H

#include "dyna-nat.h"
#include "cutils.h"
#include "core/dyn-sat.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_LEXPARSE)

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifndef countof
#define countof(x) (sizeof(x) / sizeof((x)[0]))
#endif

#define DYN_FINALIZER(pfx)                                  \
    static void pfx##_finalizer(JSRuntime* rt, JSValue val) \
    {                                                       \
        (void)rt;                                           \
        pfx##_free(JS_GetOpaque(val, pfx##_class_id));      \
    }

JSValue dlp_typed_copy(JSContext* ctx, const void* data, size_t count, size_t esz, JSTypedArrayEnum type);

int dlp_lexer_register(JSContext* ctx, JSModuleDef* m);

int dlp_parser_register(JSContext* ctx, JSModuleDef* m);

// Adds an error property: 0, or -1 with the failure pending (the caller frees err and propagates it).
int dlp_annotate(JSContext* ctx, JSValueConst err, const char* key, JSValue val);

typedef struct dlp_lexer dlp_lexer;

typedef struct {
    uint16_t* kind;
    uint32_t *start, *end;
    size_t n, cap, errors;
} dlp_tokens;

dlp_lexer* dlp_lexer_get(JSContext* ctx, JSValueConst v);

uint32_t dlp_lexer_rules(const dlp_lexer* L);

const char* dlp_lexer_name(const dlp_lexer* L, uint32_t i, size_t* len);

int dlp_lexer_run(const dlp_lexer* L, const uint8_t* in, size_t n, dlp_tokens* out);

// The UTF-8 copy of a string input is *cstr: the caller frees it with JS_FreeCString.
int dlp_input_bytes(JSContext* ctx, JSValueConst v, const char* fn, const uint8_t** p, size_t* n, const char** cstr);

// Moves the token columns into the result and clears them in o: the caller frees only what is left.
JSValue dlp_tokens_to_js(JSContext* ctx, dlp_tokens* o);

#endif

#endif
