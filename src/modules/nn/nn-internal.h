#ifndef DYN_NN_INTERNAL_H
#define DYN_NN_INTERNAL_H

#include "dyna-nat.h"
#include "core/dyn-harden.h"
#include "core/dyn-tensork.h"
#include <stdatomic.h>

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_NN)

#define NN_MAX_THREADS 256u

typedef struct {
    JSContext* ctx;
    _Atomic int hit;
} nn_stop_t;

int nn_stop(void* p);
JSValue nn_stopped(JSContext* ctx, const char* fn);
JSValue nn_rejected(JSContext* ctx);
int nn_runner(tk_runner_t* out, unsigned want, unsigned* nthreads);
int nn_int_value(JSContext* ctx, JSValueConst v, const char* fn, const char* what, double lo, double hi, double* out);
JSValue nn_new_typed(JSContext* ctx, JSTypedArrayEnum type, size_t n, uint8_t** out);
DYN_MUST_USE int nn_view(JSContext* ctx, JSValueConst v, const char* fn, const char* what, int* type, const uint8_t** p, size_t* bytes);
float nn_view_elem(int vt, const uint8_t* p, size_t i);
JSValue nn_alias(JSContext* ctx, int dtype, int ndim, const size_t* shape, const void* data, size_t bytes, tk_st_file_t* owner);

int nn_st_init(JSContext* ctx, JSModuleDef* m);
int nn_st_exports(JSContext* ctx, JSModuleDef* m);
int nn_bert_init(JSContext* ctx, JSModuleDef* m);
int nn_bert_exports(JSContext* ctx, JSModuleDef* m);
int nn_ops_init(JSContext* ctx, JSModuleDef* m);
int nn_ops_exports(JSContext* ctx, JSModuleDef* m);
int nn_conv_init(JSContext* ctx, JSModuleDef* m);
int nn_conv_exports(JSContext* ctx, JSModuleDef* m);
int nn_seq_init(JSContext* ctx, JSModuleDef* m);
int nn_seq_exports(JSContext* ctx, JSModuleDef* m);
int nn_vision_init(JSContext* ctx, JSModuleDef* m);
int nn_vision_exports(JSContext* ctx, JSModuleDef* m);
int nn_ctc_init(JSContext* ctx, JSModuleDef* m);
int nn_ctc_exports(JSContext* ctx, JSModuleDef* m);
int nn_rope_init(JSContext* ctx, JSModuleDef* m);
int nn_rope_exports(JSContext* ctx, JSModuleDef* m);
tk_st_file_t* nn_st_file_of(JSContext* ctx, JSValueConst v, DynResource** res);

#endif
#endif
