#ifndef WEBAUTHN_INTERNAL_H
#define WEBAUTHN_INTERNAL_H

#include "dyna-nat.h"
#include "dyna-arg.h"
#include "core/dyn-harden.h"
#include "core/dyn-common.h"
#include "cutils.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_WEBAUTHN)

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "core/dyn-webauthnk.h"

#ifndef countof
#define countof(x) (sizeof(x) / sizeof((x)[0]))
#endif

#define WA_HELD_MAX 1024
#define WA_ORIGINS_MAX 64
#define WA_ROOTS_MAX 256
#define WA_ROOT_SETS_MAX 64

typedef struct {
    void* held[WA_HELD_MAX];
    size_t nheld;
    wak_policy_t pol;
    wak_roots_t sets[WA_ROOT_SETS_MAX + 1];
    size_t nsets;
    size_t total_roots;
    wak_assert_in_t in;
    wak_reg_t reg;
    wak_assert_t as;
} wa_job_t;

extern const wak_ops_t wa_ossl_ops;

void wa_job_free(wa_job_t* j);
void* wa_hold(JSContext* ctx, wa_job_t* j, size_t n);
DYN_MUST_USE int wa_bytes(JSContext* ctx, wa_job_t* j, JSValueConst v, const char* fn, const char* name, size_t minlen, size_t maxlen, uint8_t** out, size_t* n);
DYN_MUST_USE int wa_string(JSContext* ctx, wa_job_t* j, JSValueConst v, const char* fn, const char* name, size_t maxlen, char** out);
DYN_MUST_USE int wa_opts_object(JSContext* ctx, JSValueConst o, const char* fn, const char* name, const char* const* keys, size_t nkeys);
DYN_MUST_USE int wa_prop(JSContext* ctx, JSValueConst o, const char* key, JSValue* out);
DYN_MUST_USE int wa_bool(JSContext* ctx, JSValueConst v, const char* fn, const char* name, int* out);
DYN_MUST_USE int wa_common(JSContext* ctx, wa_job_t* j, JSValueConst opts, const char* fn, int registration);
JSValue wa_throw(JSContext* ctx, int code);
DYN_MUST_USE int wa_put(JSContext* ctx, JSValueConst o, const char* key, JSValue v);

JSValue wa_generate_challenge(JSContext* ctx, JSValueConst t, int argc, JSValueConst* argv);
JSValue wa_verify_registration(JSContext* ctx, JSValueConst t, int argc, JSValueConst* argv);
JSValue wa_verify_authentication(JSContext* ctx, JSValueConst t, int argc, JSValueConst* argv);
JSValue wa_parse_authdata(JSContext* ctx, JSValueConst t, int argc, JSValueConst* argv);
JSValue wa_parse_clientdata(JSContext* ctx, JSValueConst t, int argc, JSValueConst* argv);
JSValue wa_parse_cose(JSContext* ctx, JSValueConst t, int argc, JSValueConst* argv);

#endif
#endif
