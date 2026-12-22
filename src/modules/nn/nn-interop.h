#ifndef DYN_NN_INTEROP_H
#define DYN_NN_INTEROP_H

#include "dyna-nat.h"
#include "core/dyn-tensork.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_NN)

/* Read-only Tensor snapshot; out->strides is zeroed for block dtypes (q8_0/q4_0) or empty tensors (size == 0). */
int dyn_nn_tensor_inspect(JSContext* ctx, JSValueConst v, const char* fn, tk_tensor_t* out, int* is_writing);
/* Widens/dequantizes t->size elements of t into dst (must hold t->size floats). */
void dyn_nn_tensor_widen(const tk_tensor_t* t, float* dst);

#endif
#endif
