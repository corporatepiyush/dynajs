#ifndef UNICODE_INTERNAL_H
#define UNICODE_INTERNAL_H

#include "dyna-nat.h"
#include "core/dyn-harden.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_UNICODE)

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "core/dyn-unicode-width.h"

#ifndef countof
#define countof(x) (sizeof(x) / sizeof((x)[0]))
#endif

#define UWJ_MAX_COLUMNS 16777216.0
#define UWJ_MAX_ITEMS 16777216u
#define UWJ_MAX_TAB 256.0

enum {
    UWJ_A_AMBIGUOUS = 1,
    UWJ_A_TAB = 2,
    UWJ_A_MULTILINE = 4,
    UWJ_A_POSITION = 8,
    UWJ_A_ELLIPSIS = 16,
    UWJ_A_ALIGN = 32,
    UWJ_A_FILL = 64,
    UWJ_A_HARD = 128,
    UWJ_A_TRIM = 256
};

typedef struct {
    uw_opts o;
    int position;
    int align;
    int hard;
    int trim;
    JSValue ellipsis;
    JSValue fill;
} uwj_args;

typedef struct {
    const uint8_t* p;
    size_t n;
    const char* cs;
    JSValue hold;
    uint8_t* copy;
} uwj_text;

void uwj_args_init(JSContext* ctx, uwj_args* a);

void uwj_args_free(JSContext* ctx, uwj_args* a);

DYN_MUST_USE int uwj_parse_opts(JSContext* ctx, JSValueConst v, unsigned allow, uwj_args* a);

DYN_MUST_USE int uwj_columns(JSContext* ctx, JSValueConst v, const char* what, double max, int allow_inf, uint64_t* out);

DYN_MUST_USE int uwj_text_get(JSContext* ctx, JSValueConst v, int allow_bytes, uwj_text* t);

void uwj_text_free(JSContext* ctx, uwj_text* t);

DYN_MUST_USE int uwj_poll(void* ud);

JSValue uwj_str(JSContext* ctx, const uint8_t* p, size_t n);

#endif

#endif
