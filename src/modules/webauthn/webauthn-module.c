#include "webauthn-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_WEBAUTHN)

#include <openssl/err.h>
#include <openssl/rand.h>
#include "core/cryptok/cryptok.h"

static const char* const RESP_REG_KEYS[] = { "clientDataJSON", "attestationObject" };
static const char* const RESP_AUTH_KEYS[] = { "clientDataJSON", "authenticatorData", "signature", "userHandle" };
static const char* const CRED_KEYS[] = { "publicKey", "signCount", "backupEligible" };

static const char* fmt_name(int f)
{
    switch (f) {
    case WAK_FMT_NONE:
        return "none";
    case WAK_FMT_PACKED:
        return "packed";
    case WAK_FMT_TPM:
        return "tpm";
    case WAK_FMT_ANDROID_KEY:
        return "android-key";
    case WAK_FMT_APPLE:
        return "apple";
    default:
        return "fido-u2f";
    }
}

static int cose_job(const uint8_t* p, size_t n, wak_key_t* k, uint8_t* spki, size_t* sn)
{
    int rc = wak_cose_parse(p, n, k);
    return rc ? rc : wak_cose_spki(k, spki, WAK_SPKI_MAX, sn);
}

static JSValue u8(JSContext* ctx, const uint8_t* p, size_t n)
{
    return dyn_nat_u8_copy(ctx, p, n);
}

static JSValue uuid_str(JSContext* ctx, const uint8_t* a)
{
    static const char H[] = "0123456789abcdef";
    char s[37];
    size_t i, o = 0;
    for (i = 0; i < 16; i++) {
        if (i == 4 || i == 6 || i == 8 || i == 10)
            s[o++] = '-';
        s[o++] = H[a[i] >> 4];
        s[o++] = H[a[i] & 15u];
    }
    s[o] = 0;
    return JS_NewString(ctx, s);
}

static int put_flags(JSContext* ctx, JSValueConst o, const wak_authdata_t* ad)
{
    return wa_put(ctx, o, "flags", JS_NewInt32(ctx, (int32_t)ad->flags)) || wa_put(ctx, o, "userPresent", JS_NewBool(ctx, (ad->flags & WAK_FLAG_UP) != 0))
        || wa_put(ctx, o, "userVerified", JS_NewBool(ctx, (ad->flags & WAK_FLAG_UV) != 0))
        || wa_put(ctx, o, "backupEligible", JS_NewBool(ctx, (ad->flags & WAK_FLAG_BE) != 0))
        || wa_put(ctx, o, "backupState", JS_NewBool(ctx, (ad->flags & WAK_FLAG_BS) != 0))
        || wa_put(ctx, o, "signCount", JS_NewInt64(ctx, (int64_t)ad->sign_count))
        || (ad->ext && wa_put(ctx, o, "extensions", u8(ctx, ad->ext, ad->ext_n)));
}

static int resp_bytes(JSContext* ctx, wa_job_t* j, JSValueConst resp, const char* fn, const char* key, size_t minlen, size_t maxlen, uint8_t** p, size_t* n)
{
    JSValue v;
    int rc;
    if (wa_prop(ctx, resp, key, &v))
        return -1;
    if (JS_IsUndefined(v)) {
        JS_FreeValue(ctx, v);
        JS_ThrowTypeError(ctx, "%s: response.%s is required", fn, key);
        return -1;
    }
    rc = wa_bytes(ctx, j, v, fn, key, minlen, maxlen, p, n);
    JS_FreeValue(ctx, v);
    return rc;
}

JSValue wa_generate_challenge(JSContext* ctx, JSValueConst t, int argc, JSValueConst* argv)
{
    int64_t n = 32;
    uint8_t buf[1024];
    JSValue r;
    (void)t;
    if (argc > 0 && !JS_IsUndefined(argv[0]) && dyn_arg_int(ctx, argv[0], "generateChallenge", "length", 16, 1024, &n))
        return JS_EXCEPTION;
    if (RAND_bytes(buf, (int)n) != 1) {
        ERR_clear_error();
        return JS_ThrowInternalError(ctx, "generateChallenge: OS entropy unavailable");
    }
    r = u8(ctx, buf, (size_t)n);
    dyn_wipe(buf, sizeof buf);
    return r;
}

JSValue wa_verify_registration(JSContext* ctx, JSValueConst t, int argc, JSValueConst* argv)
{
    static const char FN[] = "verifyRegistration";
    wa_job_t* j;
    JSValue ret = JS_EXCEPTION, o = JS_UNDEFINED, att = JS_UNDEFINED, arr = JS_UNDEFINED;
    uint8_t *cd, *ao;
    size_t cdn, aon, i;
    int rc;
    (void)t;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "verifyRegistration(response, options)");
    j = (wa_job_t*)calloc(1, sizeof *j);
    if (!j)
        return JS_ThrowOutOfMemory(ctx);
    if (wa_opts_object(ctx, argv[0], FN, "response", RESP_REG_KEYS, countof(RESP_REG_KEYS)) || resp_bytes(ctx, j, argv[0], FN, "clientDataJSON", 1, WAK_CLIENT_MAX, &cd, &cdn)
        || resp_bytes(ctx, j, argv[0], FN, "attestationObject", 1, 262144, &ao, &aon) || wa_common(ctx, j, argv[1], FN, 1))
        goto done;
    j->pol.client_json = cd;
    j->pol.client_json_n = cdn;
    rc = DYN_OFFLOAD_CPU(wak_verify_registration(&j->pol, ao, aon, &j->reg));
    if (rc) {
        wa_throw(ctx, rc);
        goto done;
    }
    o = JS_NewObject(ctx);
    att = JS_NewObject(ctx);
    arr = JS_NewArray(ctx);
    if (JS_IsException(o) || JS_IsException(att) || JS_IsException(arr))
        goto fail;
    for (i = 0; i < j->reg.nx5c; i++) {
        if (JS_DefinePropertyValueUint32(ctx, arr, (uint32_t)i, u8(ctx, j->reg.x5c[i], j->reg.x5c_n[i]), JS_PROP_C_W_E) < 0)
            goto fail;
    }
    if (wa_put(ctx, att, "type", JS_NewString(ctx, j->reg.att_type == WAK_ATT_NONE ? "none" : (j->reg.att_type == WAK_ATT_SELF ? "self" : "basic")))
        || wa_put(ctx, att, "trusted", JS_NewBool(ctx, j->reg.trusted)))
        goto fail;
    rc = wa_put(ctx, att, "x5c", arr);
    arr = JS_UNDEFINED;
    if (rc)
        goto fail;
    if (wa_put(ctx, o, "fmt", JS_NewString(ctx, fmt_name(j->reg.fmt))) || wa_put(ctx, o, "credentialId", u8(ctx, j->reg.ad.cred_id, j->reg.ad.cred_id_n))
        || wa_put(ctx, o, "publicKey", u8(ctx, j->reg.ad.cose, j->reg.ad.cose_n)) || wa_put(ctx, o, "algorithm", JS_NewInt32(ctx, j->reg.key.alg))
        || wa_put(ctx, o, "aaguid", uuid_str(ctx, j->reg.ad.aaguid)) || put_flags(ctx, o, &j->reg.ad)
        || wa_put(ctx, o, "authenticatorData", u8(ctx, j->reg.auth_data, j->reg.auth_data_n)))
        goto fail;
    rc = wa_put(ctx, o, "attestation", att);
    att = JS_UNDEFINED;
    if (rc)
        goto fail;
    ret = o;
    o = JS_UNDEFINED;
    goto done;
fail:
    ret = JS_EXCEPTION;
done:
    JS_FreeValue(ctx, o);
    JS_FreeValue(ctx, att);
    JS_FreeValue(ctx, arr);
    wa_job_free(j);
    free(j);
    return ret;
}

JSValue wa_verify_authentication(JSContext* ctx, JSValueConst t, int argc, JSValueConst* argv)
{
    static const char FN[] = "verifyAuthentication";
    wa_job_t* j;
    JSValue ret = JS_EXCEPTION, o = JS_UNDEFINED, cred = JS_UNDEFINED, v = JS_UNDEFINED;
    uint8_t *cd, *ad, *sig, *uh = NULL, *pk;
    size_t cdn, adn, sgn, uhn, pkn;
    int64_t sc = 0;
    int rc, be = 0, has_be = 0;
    (void)t;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "verifyAuthentication(response, options)");
    j = (wa_job_t*)calloc(1, sizeof *j);
    if (!j)
        return JS_ThrowOutOfMemory(ctx);
    if (wa_opts_object(ctx, argv[0], FN, "response", RESP_AUTH_KEYS, countof(RESP_AUTH_KEYS)) || resp_bytes(ctx, j, argv[0], FN, "clientDataJSON", 1, WAK_CLIENT_MAX, &cd, &cdn)
        || resp_bytes(ctx, j, argv[0], FN, "authenticatorData", 37, 65536, &ad, &adn) || resp_bytes(ctx, j, argv[0], FN, "signature", 1, 8192, &sig, &sgn))
        goto done;
    if (wa_prop(ctx, argv[0], "userHandle", &v))
        goto done;
    if (!JS_IsUndefined(v) && !JS_IsNull(v) && wa_bytes(ctx, j, v, FN, "userHandle", 0, 64, &uh, &uhn))
        goto done;
    JS_FreeValue(ctx, v);
    v = JS_UNDEFINED;
    if (wa_common(ctx, j, argv[1], FN, 0) || wa_prop(ctx, argv[1], "credential", &cred))
        goto done;
    if (JS_IsUndefined(cred)) {
        JS_ThrowTypeError(ctx, "%s: options.credential is required", FN);
        goto done;
    }
    if (wa_opts_object(ctx, cred, FN, "credential", CRED_KEYS, countof(CRED_KEYS)) || resp_bytes(ctx, j, cred, FN, "publicKey", 1, WAK_KEY_MAX, &pk, &pkn))
        goto done;
    if (wa_prop(ctx, cred, "signCount", &v))
        goto done;
    if (!JS_IsUndefined(v) && dyn_arg_int(ctx, v, FN, "signCount", 0, 4294967295LL, &sc))
        goto done;
    JS_FreeValue(ctx, v);
    v = JS_UNDEFINED;
    if (wa_prop(ctx, cred, "backupEligible", &v))
        goto done;
    if (!JS_IsUndefined(v)) {
        if (wa_bool(ctx, v, FN, "backupEligible", &be))
            goto done;
        has_be = 1;
    }
    j->pol.client_json = cd;
    j->pol.client_json_n = cdn;
    j->in.auth_data = ad;
    j->in.auth_data_n = adn;
    j->in.signature = sig;
    j->in.signature_n = sgn;
    j->in.cose = pk;
    j->in.cose_n = pkn;
    j->in.stored_count = (uint32_t)sc;
    j->in.stored_be = be;
    j->in.check_be = has_be;
    (void)uh;
    (void)uhn;
    rc = DYN_OFFLOAD_CPU(wak_verify_assertion(&j->pol, &j->in, &j->as));
    if (rc) {
        wa_throw(ctx, rc);
        goto done;
    }
    o = JS_NewObject(ctx);
    if (JS_IsException(o) || put_flags(ctx, o, &j->as.ad) || wa_put(ctx, o, "algorithm", JS_NewInt32(ctx, j->as.key.alg))
        || wa_put(ctx, o, "signCountRegression", JS_NewBool(ctx, j->as.regression))) {
        ret = JS_EXCEPTION;
        goto done;
    }
    ret = o;
    o = JS_UNDEFINED;
done:
    JS_FreeValue(ctx, o);
    JS_FreeValue(ctx, cred);
    JS_FreeValue(ctx, v);
    wa_job_free(j);
    free(j);
    return ret;
}

JSValue wa_parse_authdata(JSContext* ctx, JSValueConst t, int argc, JSValueConst* argv)
{
    static const char FN[] = "parseAuthenticatorData";
    wa_job_t* j;
    JSValue ret = JS_EXCEPTION, o = JS_UNDEFINED;
    uint8_t* p;
    size_t n;
    wak_authdata_t ad;
    int rc;
    (void)t;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "parseAuthenticatorData(bytes)");
    j = (wa_job_t*)calloc(1, sizeof *j);
    if (!j)
        return JS_ThrowOutOfMemory(ctx);
    if (wa_bytes(ctx, j, argv[0], FN, "bytes", 0, 65536, &p, &n))
        goto done;
    rc = DYN_OFFLOAD_CPU(wak_authdata_parse(p, n, n > 32 && (p[32] & WAK_FLAG_AT), &ad));
    if (rc) {
        wa_throw(ctx, rc);
        goto done;
    }
    o = JS_NewObject(ctx);
    if (JS_IsException(o) || wa_put(ctx, o, "rpIdHash", u8(ctx, ad.rp_id_hash, 32)) || put_flags(ctx, o, &ad)
        || (ad.cred_id
            && (wa_put(ctx, o, "aaguid", uuid_str(ctx, ad.aaguid)) || wa_put(ctx, o, "credentialId", u8(ctx, ad.cred_id, ad.cred_id_n))
                || wa_put(ctx, o, "publicKey", u8(ctx, ad.cose, ad.cose_n))))) {
        ret = JS_EXCEPTION;
        goto done;
    }
    ret = o;
    o = JS_UNDEFINED;
done:
    JS_FreeValue(ctx, o);
    wa_job_free(j);
    free(j);
    return ret;
}

JSValue wa_parse_clientdata(JSContext* ctx, JSValueConst t, int argc, JSValueConst* argv)
{
    static const char FN[] = "parseClientData";
    wa_job_t* j;
    JSValue ret = JS_EXCEPTION, o = JS_UNDEFINED;
    uint8_t* p;
    size_t n;
    wak_client_t c;
    int rc;
    (void)t;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "parseClientData(bytes)");
    j = (wa_job_t*)calloc(1, sizeof *j);
    if (!j)
        return JS_ThrowOutOfMemory(ctx);
    if (wa_bytes(ctx, j, argv[0], FN, "bytes", 0, WAK_CLIENT_MAX, &p, &n))
        goto done;
    rc = DYN_OFFLOAD_CPU(wak_client_parse(p, n, &c));
    if (rc) {
        wa_throw(ctx, rc);
        goto done;
    }
    o = JS_NewObject(ctx);
    if (JS_IsException(o) || wa_put(ctx, o, "type", JS_NewString(ctx, c.type)) || wa_put(ctx, o, "challenge", JS_NewString(ctx, c.challenge))
        || wa_put(ctx, o, "origin", JS_NewString(ctx, c.origin)) || (c.has_cross && wa_put(ctx, o, "crossOrigin", JS_NewBool(ctx, c.cross)))
        || (c.top_origin && wa_put(ctx, o, "topOrigin", JS_NewString(ctx, c.top_origin)))) {
        wak_client_free(&c);
        ret = JS_EXCEPTION;
        goto done;
    }
    wak_client_free(&c);
    ret = o;
    o = JS_UNDEFINED;
done:
    JS_FreeValue(ctx, o);
    wa_job_free(j);
    free(j);
    return ret;
}

JSValue wa_parse_cose(JSContext* ctx, JSValueConst t, int argc, JSValueConst* argv)
{
    static const char FN[] = "parseCOSEKey";
    wa_job_t* j;
    JSValue ret = JS_EXCEPTION, o = JS_UNDEFINED;
    uint8_t* p;
    size_t n, sn = 0;
    wak_key_t k;
    uint8_t spki[WAK_SPKI_MAX];
    int rc;
    (void)t;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "parseCOSEKey(bytes)");
    j = (wa_job_t*)calloc(1, sizeof *j);
    if (!j)
        return JS_ThrowOutOfMemory(ctx);
    if (wa_bytes(ctx, j, argv[0], FN, "bytes", 0, WAK_KEY_MAX, &p, &n))
        goto done;
    rc = DYN_OFFLOAD_CPU(cose_job(p, n, &k, spki, &sn));
    if (rc) {
        wa_throw(ctx, rc);
        goto done;
    }
    o = JS_NewObject(ctx);
    if (JS_IsException(o) || wa_put(ctx, o, "kty", JS_NewInt32(ctx, k.kty)) || wa_put(ctx, o, "alg", JS_NewInt32(ctx, k.alg))
        || (k.crv && wa_put(ctx, o, "crv", JS_NewInt32(ctx, k.crv))) || (k.x && wa_put(ctx, o, "x", u8(ctx, k.x, k.xl)))
        || (k.y && wa_put(ctx, o, "y", u8(ctx, k.y, k.yl))) || (k.n && wa_put(ctx, o, "n", u8(ctx, k.n, k.nl)))
        || (k.e && wa_put(ctx, o, "e", u8(ctx, k.e, k.el))) || (k.pub && wa_put(ctx, o, "pub", u8(ctx, k.pub, k.publ)))
        || wa_put(ctx, o, "spki", u8(ctx, spki, sn))) {
        ret = JS_EXCEPTION;
        goto done;
    }
    ret = o;
    o = JS_UNDEFINED;
done:
    JS_FreeValue(ctx, o);
    wa_job_free(j);
    free(j);
    return ret;
}

static const JSCFunctionListEntry wa_funcs[] = {
    JS_CFUNC_DEF("generateChallenge", 0, wa_generate_challenge),
    JS_CFUNC_DEF("verifyRegistration", 2, wa_verify_registration),
    JS_CFUNC_DEF("verifyAuthentication", 2, wa_verify_authentication),
    JS_CFUNC_DEF("parseAuthenticatorData", 1, wa_parse_authdata),
    JS_CFUNC_DEF("parseClientData", 1, wa_parse_clientdata),
    JS_CFUNC_DEF("parseCOSEKey", 1, wa_parse_cose),
};

DYN_MUST_USE static int wa_init_module(JSContext* ctx, JSModuleDef* m)
{
    return JS_SetModuleExportList(ctx, m, wa_funcs, countof(wa_funcs));
}

int js_nat_init_webauthn(JSContext* ctx)
{
    JSModuleDef* m = JS_NewCModule(ctx, "dyna:webauthn", wa_init_module);
    if (!m)
        return -1;
    return JS_AddModuleExportList(ctx, m, wa_funcs, countof(wa_funcs));
}

#endif
