#ifndef DYNA_CLASS_H
#define DYNA_CLASS_H

#include "dynajs.h"

static inline int dyn_class_ensure(JSContext* ctx, JSClassID* pid, const JSClassDef* def)
{
    JSRuntime* rt = JS_GetRuntime(ctx);

    JS_NewClassID(pid);
    if (JS_IsRegisteredClass(rt, *pid) || JS_NewClass(rt, *pid, def) >= 0)
        return 0;
    JS_ThrowOutOfMemory(ctx);
    return -1;
}

#endif
