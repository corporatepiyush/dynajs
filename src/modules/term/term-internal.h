#ifndef TERM_INTERNAL_H
#define TERM_INTERNAL_H

#include "dyna-nat.h"
#include "core/dyn-harden.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_TERM)

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "core/dyn-ansi.h"
#include "core/dyn-vtparse.h"
#include "core/dyn-lineedit.h"
#include "core/dyn-cellgrid.h"
#include "core/dyn-layout.h"
#include "core/dyn-termkeys.h"
#include "core/dyn-tty.h"

#define countof(x) (sizeof(x) / sizeof((x)[0]))
#define TM_TEXT_MAX ((size_t)16 << 20)
#define TM_FEED_MAX ((size_t)256 << 10)

DYN_MUST_USE int tm_int(JSContext* ctx, JSValueConst v, const char* fn, const char* what, int lo, int hi, int* out);
DYN_MUST_USE int tm_bool(JSContext* ctx, JSValueConst v, const char* fn, const char* what, int* out);
DYN_MUST_USE int tm_text(JSContext* ctx, JSValueConst v, const char* fn, const char* what, const char** p, size_t* n);
DYN_MUST_USE int tm_prop(JSContext* ctx, JSValueConst obj, const char* key, JSValue* out);
DYN_MUST_USE int tm_bytes(JSContext* ctx, JSValueConst v, const char* fn, size_t max, uint8_t** out, size_t* n);
typedef struct {
    const uint8_t* p;
    size_t n;
    const char* str;
    JSValue hold;
    uint8_t* copy;
} tm_view_t;
DYN_MUST_USE int tm_view(JSContext* ctx, JSValueConst v, const char* fn, size_t max, tm_view_t* w);
void tm_view_end(JSContext* ctx, tm_view_t* w);
JSValue tm_throw_code(JSContext* ctx, const char* fn, ptrdiff_t code);

extern const JSCFunctionListEntry tm_ansi_funcs[];
extern const int tm_ansi_nfuncs;
extern const JSCFunctionListEntry tm_vtp_funcs[];
extern const int tm_vtp_nfuncs;
DYN_MUST_USE int tm_vtp_register(JSContext* ctx, JSValueConst target);
DYN_MUST_USE int tm_style_arg(JSContext* ctx, JSValueConst o, const char* fn, ansi_style_t* st);
DYN_MUST_USE int tm_profile_arg(JSContext* ctx, JSValueConst o, const char* fn, ansi_profile_t* pr);
DYN_MUST_USE int tm_grid_register(JSContext* ctx, JSValueConst target);
DYN_MUST_USE int tm_layout_register(JSContext* ctx, JSValueConst target);
DYN_MUST_USE int tm_grid_exports(JSContext* ctx, JSModuleDef* m);
DYN_MUST_USE int tm_grid_init(JSContext* ctx, JSModuleDef* m);
DYN_MUST_USE int tm_grid_style_arg(JSContext* ctx, JSValueConst v, const char* fn, ansi_style_t* out);
DYN_MUST_USE int tm_paint_arg(JSContext* ctx, JSValueConst v, const char* fn, ansi_style_t* out);
DYN_MUST_USE int tm_style_is(JSValueConst v);
DYN_MUST_USE int tm_layout_size_arg(JSContext* ctx, JSValueConst v, const char* fn, const char* what, ly_size_t* z);
DYN_MUST_USE int tm_layout_declare(JSContext* ctx, JSModuleDef* m);
DYN_MUST_USE int tm_layout_export(JSContext* ctx, JSModuleDef* m);
DYN_MUST_USE int tm_tui_declare(JSContext* ctx, JSModuleDef* m);
DYN_MUST_USE int tm_tui_export(JSContext* ctx, JSModuleDef* m);
cg_grid_t* tm_surface_grid(JSContext* ctx, JSValueConst v, int* has_cursor, int* cx, int* cy);
int tm_surface_is(JSValueConst v);
JSValue tm_tty_write_bytes(JSContext* ctx, JSValueConst tty_val, const uint8_t* data, size_t len);
int tm_tty_is(JSValueConst v);
le_t* tm_le_unwrap(JSContext* ctx, JSValueConst v);
extern const char tm_app_driver_src[];
JSValue tm_eval_module(JSContext* ctx, const char* src, const char* name);
DYN_MUST_USE int tm_image_exports(JSContext* ctx, JSModuleDef* m);
DYN_MUST_USE int tm_image_init(JSContext* ctx, JSModuleDef* m);
DYN_MUST_USE int tm_keys_declare(JSContext* ctx, JSModuleDef* m);
DYN_MUST_USE int tm_keys_export(JSContext* ctx, JSModuleDef* m);
DYN_MUST_USE int tm_tty_declare(JSContext* ctx, JSModuleDef* m);
DYN_MUST_USE int tm_tty_export(JSContext* ctx, JSModuleDef* m);
extern const JSCFunctionListEntry tm_le_funcs[];
extern const int tm_le_nfuncs;
DYN_MUST_USE int tm_le_register(JSContext* ctx, JSValueConst target);
extern const char tp_driver_src[];
DYN_MUST_USE int tm_prompt_declare(JSContext* ctx, JSModuleDef* m);
DYN_MUST_USE int tm_prompt_export(JSContext* ctx, JSModuleDef* m);

int tm_a11y_now(int* source);
DYN_MUST_USE int tm_format_export(JSContext* ctx, JSModuleDef* m);

typedef struct tm_evc tm_evc_t;
tm_evc_t* tm_evc_new(JSContext* ctx);
void tm_evc_free(tm_evc_t* e);
void tm_evc_mark(JSRuntime* rt, const tm_evc_t* e, JS_MarkFunc* mark_func);
JSValue tm_evc_object(tm_evc_t* e, const tk_event_t* ev);

#endif
#endif
