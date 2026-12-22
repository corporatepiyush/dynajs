#ifndef VM_INTERNAL_H
#define VM_INTERNAL_H

#include "dyna-nat.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_VM)

// Throws a VMError with the given code on ctx and returns JS_EXCEPTION.
JSValue vm_throw(JSContext* ctx, const char* code, const char* msg);
JSValue vm_sandbox_restrict(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
JSValue vm_sandbox_supported(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);

#endif
#endif
