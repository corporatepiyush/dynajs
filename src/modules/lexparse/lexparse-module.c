#include "lexparse-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_LEXPARSE)

JSValue dlp_typed_copy(JSContext* ctx, const void* data, size_t count, size_t esz, JSTypedArrayEnum type)
{
    JSValue buf = JS_NewArrayBufferCopy(ctx, (const uint8_t*)data, count * esz);
    if (JS_IsException(buf))
        return buf;
    JSValue args[3];
    args[0] = buf;
    args[1] = JS_NewInt32(ctx, 0);
    args[2] = JS_NewInt64(ctx, (int64_t)count);
    JSValue out = JS_NewTypedArray(ctx, 3, args, type);
    JS_FreeValue(ctx, buf);
    return out;
}

static int lexparse_init_module(JSContext* ctx, JSModuleDef* m)
{
    if (dlp_lexer_register(ctx, m) < 0 || dlp_parser_register(ctx, m) < 0)
        return -1;
    return 0;
}

int js_nat_init_lexparse(JSContext* ctx)
{
    JSModuleDef* m = JS_NewCModule(ctx, "dyna:lexparse", lexparse_init_module);

    if (!m)
        return -1;
    if (JS_AddModuleExport(ctx, m, "Lexer") < 0 || JS_AddModuleExport(ctx, m, "Parser") < 0)
        return -1;
    return 0;
}

#endif
