#include "libc-internal.h"

void js_print_value_write(void* opaque, const char* buf, size_t len)
{
    FILE* fo = opaque;
    (void)fwrite(buf, 1, len, fo);
}

JSValue js_print_internal(JSContext* ctx, int argc, JSValueConst* argv,
    FILE* fp)
{
    int i;
    JSValueConst v;

    dyn_stdio_sync();
    for (i = 0; i < argc; i++) {
        if (i != 0)
            fputc(' ', fp);
        v = argv[i];
        if (JS_IsString(v)) {
            const char* str;
            size_t len;
            str = JS_ToCStringLen(ctx, &len, v);
            if (!str)
                return JS_EXCEPTION;
            (void)fwrite(str, 1, len, fp);
            JS_FreeCString(ctx, str);
        } else {
            JS_PrintValue(ctx, js_print_value_write, fp, v, NULL);
        }
    }
    fputc('\n', fp);
    return JS_UNDEFINED;
}

JSValue js_print(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    return js_print_internal(ctx, argc, argv, stdout);
}
