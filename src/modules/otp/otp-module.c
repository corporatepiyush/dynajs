#include "otp-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_OTP)

static const JSCFunctionListEntry dyn_otp_funcs[] = {
    JS_CFUNC_DEF("hotpGenerate", 2, dyn_otp_hotp),
    JS_CFUNC_DEF("totpGenerate", 1, dyn_otp_totp),
    JS_CFUNC_DEF("hotpVerify", 3, dyn_otp_hotp_verify),
    JS_CFUNC_DEF("totpVerify", 2, dyn_otp_totp_verify),
    JS_CFUNC_DEF("hotpMatch", 3, dyn_otp_hotp_match),
    JS_CFUNC_DEF("totpMatch", 2, dyn_otp_totp_match),
    JS_CFUNC_DEF("keyURIParse", 1, dyn_otp_uri_parse),
    JS_CFUNC_DEF("keyURIBuild", 1, dyn_otp_uri_build),
    JS_CFUNC_DEF("enroll", 1, dyn_otp_enroll),
    JS_CFUNC_DEF("throttle", 2, dyn_otp_throttle),
};

DYN_MUST_USE static int dyn_otp_init_module(JSContext* ctx, JSModuleDef* m)
{
    return JS_SetModuleExportList(ctx, m, dyn_otp_funcs, countof(dyn_otp_funcs));
}

int js_nat_init_otp(JSContext* ctx)
{
    JSModuleDef* m = JS_NewCModule(ctx, "dyna:otp", dyn_otp_init_module);
    if (!m)
        return -1;
    return JS_AddModuleExportList(ctx, m, dyn_otp_funcs, countof(dyn_otp_funcs));
}

#endif
