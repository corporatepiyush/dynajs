#ifndef DYN_VEC_INTERNAL_H
#define DYN_VEC_INTERNAL_H

#include "dyna-nat.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_VEC)

int vec_stop_cb(void* arg);
JSValue vec_new_ta_buf(JSContext* ctx, JSTypedArrayEnum kind, size_t n, size_t bpe, void** ptr_out);

int vec_rerank_init(JSContext* ctx, JSModuleDef* m);
int vec_rerank_exports(JSContext* ctx, JSModuleDef* m);
int vec_muvera_init(JSContext* ctx, JSModuleDef* m);
int vec_muvera_exports(JSContext* ctx, JSModuleDef* m);

#endif
#endif
