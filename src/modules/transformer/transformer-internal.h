#ifndef DYN_TRANSFORMER_INTERNAL_H
#define DYN_TRANSFORMER_INTERNAL_H

#ifdef CONFIG_NATIVE_MODULE_TRANSFORMER

#include "dyna-nat.h"
#include "core/dyn-trfk.h"

extern JSClassID g_trf_cid;
extern JSClassID g_kv_cid;

int trf_read_tokens(JSContext* ctx, JSValueConst val, const char* fn, uint32_t** out_toks, size_t* out_len);
JSValue trf_throw_rc(JSContext* ctx, const char* fn, int rc);
int trf_parse_gen_opts(JSContext* ctx, int argc, JSValueConst* argv, int opt_idx, const char* fn,
                       int allow_signal, trfk_gen_opts_t* gopt, JSValue* kvv, DynResource** rkv, JSValue* sigv);
int trf_stream_init_class(JSContext* ctx, JSModuleDef* m);
JSValue trf_generate_stream_js(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);

#endif
#endif
