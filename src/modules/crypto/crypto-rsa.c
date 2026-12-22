#include "crypto-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_CRYPTO)

#ifdef CONFIG_OPENSSL
#define DYN_RSA_MIN_BITS 2048

int dyn_rsa_too_small(const EVP_PKEY* k)
{
    return (EVP_PKEY_is_a(k, "RSA") || EVP_PKEY_is_a(k, "RSA-PSS"))
        && EVP_PKEY_get_bits(k) < DYN_RSA_MIN_BITS;
}

JSValue dyn_rsa_generate(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    int64_t bits = 2048;
    dyn_pem_pair_t pair;
    int rc;
    (void)this_val;

    if (argc > 0 && !JS_IsUndefined(argv[0])) {
        if (dyn_arg_int(ctx, argv[0], "RSA.generate", "bits", DYN_ARG_SAFE_MIN, DYN_ARG_SAFE_MAX, &bits))
            return JS_EXCEPTION;
        if (bits != 2048 && bits != 3072 && bits != 4096)
            return JS_ThrowRangeError(ctx, "RSA.generate: bits must be 2048, 3072, or 4096");
    }
    if (RAND_status() != 1)
        return JS_ThrowInternalError(ctx, "RSA.generate: OS entropy unavailable");

    rc = DYN_OFFLOAD_CPU(dyn_pk_generate_run(EVP_PKEY_RSA, (int)bits, &pair));
    if (rc == -1)
        return JS_ThrowInternalError(ctx, "RSA.generate: key generation failed");
    if (rc == -3)
        return JS_ThrowOutOfMemory(ctx);
    if (rc != 0)
        return JS_ThrowInternalError(ctx, "failed to serialize PEM key");
    return dyn_pem_pair_js(ctx, &pair);
}

typedef struct {
    const EVP_MD* md;
    const uint8_t* pem;
    const uint8_t *msg, *sig;
    uint8_t* out;
    size_t pemlen, msglen, siglen, outlen;
    int bits;
} dyn_rsa_job_t;

static int rsa_key_run(dyn_rsa_job_t* j, int want_private, EVP_PKEY** pk)
{
    EVP_PKEY* k = jwt_pem_key((const char*)j->pem, j->pemlen, want_private);
    if (!k)
        return -1;
    if (!EVP_PKEY_is_a(k, "RSA")) {
        EVP_PKEY_free(k);
        return -2;
    }
    if (dyn_rsa_too_small(k)) {
        j->bits = EVP_PKEY_get_bits(k);
        EVP_PKEY_free(k);
        return -3;
    }
    *pk = k;
    return 0;
}

static int rsa_sign_run(dyn_rsa_job_t* j)
{
    EVP_PKEY* k = NULL;
    EVP_MD_CTX* mctx = NULL;
    size_t n = 0;
    int rc = rsa_key_run(j, 1, &k);
    if (rc != 0)
        goto done;
    rc = -4;
    mctx = EVP_MD_CTX_new();
    if (!mctx || EVP_DigestSignInit(mctx, NULL, j->md, NULL, k) <= 0 || EVP_DigestSign(mctx, NULL, &n, j->msg, j->msglen) <= 0)
        goto done;
    j->out = (uint8_t*)malloc(n ? n : 1);
    if (!j->out) {
        rc = -5;
        goto done;
    }
    rc = -6;
    if (EVP_DigestSign(mctx, j->out, &n, j->msg, j->msglen) <= 0) {
        free(j->out);
        j->out = NULL;
        goto done;
    }
    j->outlen = n;
    rc = 0;
done:
    ERR_clear_error();
    if (mctx)
        EVP_MD_CTX_free(mctx);
    if (k)
        EVP_PKEY_free(k);
    return rc;
}

static int rsa_verify_run(dyn_rsa_job_t* j)
{
    EVP_PKEY* k = NULL;
    EVP_MD_CTX* mctx = NULL;
    int rc = rsa_key_run(j, 0, &k);
    if (rc != 0)
        goto done;
    mctx = EVP_MD_CTX_new();
    rc = (mctx && EVP_DigestVerifyInit(mctx, NULL, j->md, NULL, k) > 0 && EVP_DigestVerify(mctx, j->sig, j->siglen, j->msg, j->msglen) == 1) ? 1 : 0;
done:
    ERR_clear_error();
    if (mctx)
        EVP_MD_CTX_free(mctx);
    if (k)
        EVP_PKEY_free(k);
    return rc;
}

JSValue dyn_rsa_sign(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    const char* md_str = NULL;
    dyn_rsa_job_t j;
    const char* msg_ow = NULL;
    uint8_t* pem_bytes = NULL;
    DynCryptoLock hold = DYN_CRYPTO_LOCK_INIT;
    int live = 0, rc;
    JSValue ret = JS_EXCEPTION;
    (void)this_val;

    memset(&j, 0, sizeof j);
    if (argc < 3)
        return JS_ThrowTypeError(ctx, "RSA.sign(md, privateKey, msg)");
    md_str = dyn_arg_cstr_nonul(ctx, argv[0], "RSA.sign", "md");
    if (!md_str)
        return JS_EXCEPTION;
    j.md = dyn_standalone_md(md_str);
    JS_FreeCString(ctx, md_str);
    if (!j.md)
        return JS_ThrowTypeError(ctx, "RSA.sign: unsupported hash algorithm");

    if (dyn_crypto_copy(ctx, argv[1], DYN_ARG_STR, "RSA.sign", "privateKey", &pem_bytes, &j.pemlen))
        return JS_EXCEPTION;
    j.pem = pem_bytes;
    if (dyn_arg_bytes(ctx, argv[2], DYN_ARG_BYTESINPUT, "RSA.sign", "msg", &j.msg, &j.msglen, &msg_ow))
        goto done;
    if (dyn_crypto_lock_in(ctx, argv[2], &live, j.msglen, msg_ow, &hold) < 0)
        goto done;
    rc = DYN_OFFLOAD_CPU_IF(live, rsa_sign_run(&j));
    switch (rc) {
    case 0:
        ret = dyn_nat_u8_copy(ctx, j.out, j.outlen);
        break;
    case -1:
        JS_ThrowTypeError(ctx, "RSA.sign: invalid private key PEM");
        break;
    case -2:
        JS_ThrowTypeError(ctx, "RSA.sign: key is not an RSA key");
        break;
    case -3:
        JS_ThrowRangeError(ctx, "RSA.sign: key is %d bits; the minimum accepted is %d", j.bits, DYN_RSA_MIN_BITS);
        break;
    case -4:
        JS_ThrowInternalError(ctx, "RSA.sign: signing initialization failed");
        break;
    case -5:
        JS_ThrowOutOfMemory(ctx);
        break;
    default:
        JS_ThrowInternalError(ctx, "RSA.sign: signing failed");
        break;
    }
done:
    free(j.out);
    dyn_crypto_unlock(ctx, &hold);
    if (pem_bytes) {
        dyn_wipe(pem_bytes, j.pemlen);
        free(pem_bytes);
    }
    if (msg_ow)
        JS_FreeCString(ctx, msg_ow);
    return ret;
}

JSValue dyn_rsa_verify(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    const char* md_str = NULL;
    dyn_rsa_job_t j;
    const char* msg_ow = NULL;
    uint8_t *pem_bytes = NULL, *sig_bytes = NULL;
    DynCryptoLock hold = DYN_CRYPTO_LOCK_INIT;
    int live = 0, rc;
    JSValue ret = JS_EXCEPTION;
    (void)this_val;

    memset(&j, 0, sizeof j);
    if (argc < 4)
        return JS_ThrowTypeError(ctx, "RSA.verify(md, publicKey, msg, sig)");
    md_str = dyn_arg_cstr_nonul(ctx, argv[0], "RSA.verify", "md");
    if (!md_str)
        return JS_EXCEPTION;
    j.md = dyn_standalone_md(md_str);
    JS_FreeCString(ctx, md_str);
    if (!j.md)
        return JS_ThrowTypeError(ctx, "RSA.verify: unsupported hash algorithm");

    if (dyn_crypto_copy(ctx, argv[1], DYN_ARG_STR, "RSA.verify", "publicKey", &pem_bytes, &j.pemlen))
        return JS_EXCEPTION;
    j.pem = pem_bytes;
    if (dyn_crypto_copy(ctx, argv[3], DYN_ARG_BYTEVIEW, "RSA.verify", "sig", &sig_bytes, &j.siglen))
        goto done;
    j.sig = sig_bytes;
    if (dyn_arg_bytes(ctx, argv[2], DYN_ARG_BYTESINPUT, "RSA.verify", "msg", &j.msg, &j.msglen, &msg_ow))
        goto done;
    if (dyn_crypto_lock_in(ctx, argv[2], &live, j.msglen, msg_ow, &hold) < 0)
        goto done;
    rc = DYN_OFFLOAD_CPU_IF(live, rsa_verify_run(&j));
    switch (rc) {
    case 0:
    case 1:
        ret = JS_NewBool(ctx, rc);
        break;
    case -1:
        JS_ThrowTypeError(ctx, "RSA.verify: invalid public key PEM");
        break;
    case -2:
        JS_ThrowTypeError(ctx, "RSA.verify: key is not an RSA key");
        break;
    default:
        JS_ThrowRangeError(ctx, "RSA.verify: key is %d bits; the minimum accepted is %d", j.bits, DYN_RSA_MIN_BITS);
        break;
    }
done:
    dyn_crypto_unlock(ctx, &hold);
    free(sig_bytes);
    free(pem_bytes);
    if (msg_ow)
        JS_FreeCString(ctx, msg_ow);
    return ret;
}

static int rsa_pss_apply_opts(EVP_PKEY_CTX* pctx, const EVP_MD* md,
    const EVP_MD* mgf_md, int saltlen)
{
    if (EVP_PKEY_CTX_set_rsa_padding(pctx, RSA_PKCS1_PSS_PADDING) <= 0)
        return -1;
    if (EVP_PKEY_CTX_set_rsa_pss_saltlen(pctx, saltlen) <= 0)
        return -1;
    if (mgf_md && EVP_PKEY_CTX_set_rsa_mgf1_md(pctx, mgf_md) <= 0)
        return -1;
    return 0;
}

static int rsa_pss_read_opts(JSContext* ctx, JSValueConst opts, int signing,
    const EVP_MD* md, const EVP_MD** pmgf, int* psaltlen)
{
    JSValue v;
    *pmgf = NULL;
    *psaltlen = RSA_PSS_SALTLEN_AUTO;

    v = JS_GetPropertyStr(ctx, opts, "saltLen");
    if (JS_IsException(v))
        return -1;
    if (!JS_IsUndefined(v) && !JS_IsNull(v)) {
        if (JS_IsString(v)) {
            const char* sv = dyn_nat_cstring_nonul(ctx, v, "saltLen");
            if (!sv) {
                JS_FreeValue(ctx, v);
                return -1;
            }
            if (!strcmp(sv, "auto"))
                *psaltlen = RSA_PSS_SALTLEN_AUTO;
            else if (!strcmp(sv, "max"))
                *psaltlen = signing ? RSA_PSS_SALTLEN_MAX : RSA_PSS_SALTLEN_AUTO;
            else {
                JS_ThrowTypeError(ctx,
                    "RSA.signPSS: saltLen string must be \"auto\" or \"max\" (got \"%s\")", sv);
                JS_FreeCString(ctx, sv);
                JS_FreeValue(ctx, v);
                return -1;
            }
            JS_FreeCString(ctx, sv);
        } else {
            int64_t n = 0;
            if (dyn_arg_int(ctx, v, "RSA.PSS", "saltLen", DYN_ARG_SAFE_MIN, DYN_ARG_SAFE_MAX, &n)) {
                JS_FreeValue(ctx, v);
                return -1;
            }
            if (n < 0 || n > 4096) {
                JS_ThrowRangeError(ctx, "RSA.signPSS: saltLen must be 0..4096");
                JS_FreeValue(ctx, v);
                return -1;
            }
            *psaltlen = (int)n;
        }
    }
    JS_FreeValue(ctx, v);
    v = JS_GetPropertyStr(ctx, opts, "mgf1Hash");
    if (JS_IsException(v))
        return -1;
    if (!JS_IsUndefined(v) && !JS_IsNull(v)) {
        const char* mv = dyn_arg_cstr_nonul(ctx, v, "RSA.PSS", "mgf1Hash");
        JS_FreeValue(ctx, v);
        if (!mv)
            return -1;
        *pmgf = dyn_standalone_md(mv);
        if (!*pmgf) {
            JS_ThrowTypeError(ctx,
                "RSA.signPSS: unsupported mgf1Hash algorithm (sha1|sha256|sha384|sha512)");
            JS_FreeCString(ctx, mv);
            return -1;
        }
        JS_FreeCString(ctx, mv);
    }
    return 0;
}

JSValue dyn_rsa_sign_pss(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    const char* md_str = NULL;
    const EVP_MD *md, *mgf = NULL;
    uint8_t* pem_bytes = NULL;
    size_t pem_len = 0;
    const uint8_t* msg;
    size_t msglen;
    const char* msg_ow = NULL;
    EVP_PKEY* k = NULL;
    EVP_MD_CTX* mctx = NULL;
    EVP_PKEY_CTX* pctx = NULL;
    int saltlen = RSA_PSS_SALTLEN_AUTO;
    size_t siglen = 0;
    uint8_t* sig = NULL;
    DynCryptoLock hold = DYN_CRYPTO_LOCK_INIT;
    int live = 0;
    JSValue ret = JS_EXCEPTION;
    (void)this_val;

    if (argc < 3)
        return JS_ThrowTypeError(ctx, "RSA.signPSS(md, privateKey, msg[, opts])");
    md_str = dyn_arg_cstr_nonul(ctx, argv[0], "RSA.signPSS", "md");
    if (!md_str)
        return JS_EXCEPTION;
    md = dyn_standalone_md(md_str);
    JS_FreeCString(ctx, md_str);
    if (!md)
        return JS_ThrowTypeError(ctx, "RSA.signPSS: unsupported hash algorithm");

    if (argc > 3 && !JS_IsUndefined(argv[3]) && !JS_IsNull(argv[3])) {
        if (!JS_IsObject(argv[3]))
            return JS_ThrowTypeError(ctx, "RSA.signPSS: opts must be an object");
        if (rsa_pss_read_opts(ctx, argv[3], 1, md, &mgf, &saltlen))
            return JS_EXCEPTION;
    }

    if (dyn_crypto_copy(ctx, argv[1], DYN_ARG_STR, "RSA.signPSS", "privateKey", &pem_bytes, &pem_len))
        return JS_EXCEPTION;
    k = jwt_pem_key((const char*)pem_bytes, pem_len, 1);
    if (pem_bytes) {
        dyn_wipe(pem_bytes, pem_len);
        free(pem_bytes);
        pem_bytes = NULL;
    }
    if (!k)
        return JS_ThrowTypeError(ctx, "RSA.signPSS: invalid private key PEM");
    if (!EVP_PKEY_is_a(k, "RSA") && !EVP_PKEY_is_a(k, "RSA-PSS")) {
        EVP_PKEY_free(k);
        return JS_ThrowTypeError(ctx, "RSA.signPSS: key is not an RSA key");
    }
    if (dyn_rsa_too_small(k)) {
        int bits = EVP_PKEY_get_bits(k);
        EVP_PKEY_free(k);
        return JS_ThrowRangeError(ctx,
            "RSA.signPSS: key is %d bits; the minimum accepted is %d",
            bits, DYN_RSA_MIN_BITS);
    }
    if (dyn_arg_bytes(ctx, argv[2], DYN_ARG_BYTESINPUT, "RSA.signPSS", "msg", &msg, &msglen, &msg_ow)) {
        EVP_PKEY_free(k);
        return JS_EXCEPTION;
    }
    if (dyn_crypto_lock_in(ctx, argv[2], &live, msglen, msg_ow, &hold) < 0) {
        if (msg_ow)
            JS_FreeCString(ctx, msg_ow);
        EVP_PKEY_free(k);
        return JS_EXCEPTION;
    }

    mctx = EVP_MD_CTX_new();
    if (!mctx || EVP_DigestSignInit(mctx, &pctx, md, NULL, k) <= 0 || rsa_pss_apply_opts(pctx, md, mgf ? mgf : md, saltlen) != 0 || EVP_DigestSign(mctx, NULL, &siglen, msg, msglen) <= 0) {
        ERR_clear_error();
        JS_ThrowInternalError(ctx, "RSA.signPSS: signing initialization failed");
        goto done;
    }
    sig = (uint8_t*)malloc(siglen ? siglen : 1);
    if (!sig) {
        JS_ThrowOutOfMemory(ctx);
        goto done;
    }
    if (DYN_OFFLOAD_CPU_IF(live, dyn_ossl_rc(EVP_DigestSign(mctx, sig, &siglen, msg, msglen))) <= 0) {
        ERR_clear_error();
        JS_ThrowInternalError(ctx, "RSA.signPSS: signing failed");
        goto done;
    }
    ret = dyn_nat_u8_copy(ctx, sig, siglen);

done:
    dyn_crypto_unlock(ctx, &hold);
    free(sig);
    if (mctx)
        EVP_MD_CTX_free(mctx);
    if (k)
        EVP_PKEY_free(k);
    if (msg_ow)
        JS_FreeCString(ctx, msg_ow);
    return ret;
}

JSValue dyn_rsa_verify_pss(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    const char* md_str = NULL;
    const EVP_MD *md, *mgf = NULL;
    uint8_t* pem_bytes = NULL;
    size_t pem_len = 0;
    uint8_t* sig_bytes = NULL;
    size_t sig_len = 0;
    const uint8_t* msg;
    size_t msglen;
    const char* msg_ow = NULL;
    EVP_PKEY* k = NULL;
    EVP_MD_CTX* mctx = NULL;
    EVP_PKEY_CTX* pctx = NULL;
    int saltlen = RSA_PSS_SALTLEN_AUTO;
    DynCryptoLock hold = DYN_CRYPTO_LOCK_INIT;
    int ok = 0, live = 0;
    (void)this_val;

    if (argc < 4)
        return JS_ThrowTypeError(ctx, "RSA.verifyPSS(md, publicKey, msg, sig[, opts])");
    md_str = dyn_arg_cstr_nonul(ctx, argv[0], "RSA.verifyPSS", "md");
    if (!md_str)
        return JS_EXCEPTION;
    md = dyn_standalone_md(md_str);
    JS_FreeCString(ctx, md_str);
    if (!md)
        return JS_ThrowTypeError(ctx, "RSA.verifyPSS: unsupported hash algorithm");

    if (argc > 4 && !JS_IsUndefined(argv[4]) && !JS_IsNull(argv[4])) {
        if (!JS_IsObject(argv[4]))
            return JS_ThrowTypeError(ctx, "RSA.verifyPSS: opts must be an object");
        if (rsa_pss_read_opts(ctx, argv[4], 0, md, &mgf, &saltlen))
            return JS_EXCEPTION;
    }

    if (dyn_crypto_copy(ctx, argv[1], DYN_ARG_STR, "RSA.verifyPSS", "publicKey", &pem_bytes, &pem_len))
        return JS_EXCEPTION;
    k = jwt_pem_key((const char*)pem_bytes, pem_len, 0);
    free(pem_bytes);
    if (!k)
        return JS_ThrowTypeError(ctx, "RSA.verifyPSS: invalid public key PEM");
    if (!EVP_PKEY_is_a(k, "RSA") && !EVP_PKEY_is_a(k, "RSA-PSS")) {
        EVP_PKEY_free(k);
        return JS_ThrowTypeError(ctx, "RSA.verifyPSS: key is not an RSA key");
    }
    if (dyn_rsa_too_small(k)) {
        int bits = EVP_PKEY_get_bits(k);
        EVP_PKEY_free(k);
        return JS_ThrowRangeError(ctx,
            "RSA.verifyPSS: key is %d bits; the minimum accepted is %d",
            bits, DYN_RSA_MIN_BITS);
    }
    if (dyn_crypto_copy(ctx, argv[3], DYN_ARG_BYTEVIEW, "RSA.verifyPSS", "sig", &sig_bytes, &sig_len)) {
        EVP_PKEY_free(k);
        return JS_EXCEPTION;
    }
    if (dyn_arg_bytes(ctx, argv[2], DYN_ARG_BYTESINPUT, "RSA.verifyPSS", "msg", &msg, &msglen, &msg_ow)) {
        free(sig_bytes);
        EVP_PKEY_free(k);
        return JS_EXCEPTION;
    }
    if (dyn_crypto_lock_in(ctx, argv[2], &live, msglen, msg_ow, &hold) < 0) {
        if (msg_ow)
            JS_FreeCString(ctx, msg_ow);
        free(sig_bytes);
        EVP_PKEY_free(k);
        return JS_EXCEPTION;
    }

    mctx = EVP_MD_CTX_new();
    if (mctx && EVP_DigestVerifyInit(mctx, &pctx, md, NULL, k) > 0 && EVP_PKEY_CTX_set_rsa_padding(pctx, RSA_PKCS1_PSS_PADDING) > 0 && EVP_PKEY_CTX_set_rsa_pss_saltlen(pctx, saltlen) > 0 && EVP_PKEY_CTX_set_rsa_mgf1_md(pctx, mgf ? mgf : md) > 0) {
        if (DYN_OFFLOAD_CPU_IF(live, dyn_ossl_rc(EVP_DigestVerify(mctx, sig_bytes, sig_len, msg, msglen))) == 1)
            ok = 1;
    }
    ERR_clear_error();

    dyn_crypto_unlock(ctx, &hold);
    free(sig_bytes);
    if (mctx)
        EVP_MD_CTX_free(mctx);
    if (k)
        EVP_PKEY_free(k);
    if (msg_ow)
        JS_FreeCString(ctx, msg_ow);
    return JS_NewBool(ctx, ok);
}

static JSValue dyn_rsa_oaep(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv, int magic)
{
    const char* md_str = NULL;
    const EVP_MD *md = NULL, *mgf = NULL;
    uint8_t* pem_bytes = NULL;
    size_t pem_len = 0;
    const uint8_t* in;
    size_t inlen;
    const char* in_ow = NULL;
    const uint8_t* label = NULL;
    size_t labellen = 0;
    const char* label_ow = NULL;
    EVP_PKEY* k = NULL;
    EVP_PKEY_CTX* pctx = NULL;
    uint8_t* out = NULL;
    size_t outlen = 0;
    char* label_copy = NULL;
    DynCryptoLock hold = DYN_CRYPTO_LOCK_INIT;
    int live = 0;
    JSValue ret = JS_EXCEPTION;

    if (argc < 2)
        return JS_ThrowTypeError(ctx, magic ? "RSA-OAEP open(privateKey, sealed[, opts])" : "RSA-OAEP seal(publicKey, plaintext[, opts])");
    if (argc > 2 && !JS_IsUndefined(argv[2]) && !JS_IsNull(argv[2])) {
        JSValue v;
        if (!JS_IsObject(argv[2]))
            return JS_ThrowTypeError(ctx, "RSA.OAEP: opts must be an object");
        v = JS_GetPropertyStr(ctx, argv[2], "md");
        if (JS_IsException(v))
            return JS_EXCEPTION;
        if (!JS_IsUndefined(v) && !JS_IsNull(v)) {
            md_str = dyn_arg_cstr_nonul(ctx, v, magic ? "RSA.OAEP.open" : "RSA.OAEP.seal", "md");
            JS_FreeValue(ctx, v);
            if (!md_str)
                return JS_EXCEPTION;
            md = dyn_standalone_md(md_str);
            JS_FreeCString(ctx, md_str);
            md_str = NULL;
            if (!md) {
                JS_ThrowTypeError(ctx,
                    "RSA.OAEP: unsupported md algorithm (sha1|sha256|sha384|sha512)");
                return JS_EXCEPTION;
            }
        }
        v = JS_GetPropertyStr(ctx, argv[2], "mgf1Hash");
        if (JS_IsException(v))
            return JS_EXCEPTION;
        if (!JS_IsUndefined(v) && !JS_IsNull(v)) {
            const char* mv = dyn_arg_cstr_nonul(ctx, v, magic ? "RSA.OAEP.open" : "RSA.OAEP.seal", "mgf1Hash");
            JS_FreeValue(ctx, v);
            if (!mv)
                return JS_EXCEPTION;
            mgf = dyn_standalone_md(mv);
            JS_FreeCString(ctx, mv);
            if (!mgf) {
                JS_ThrowTypeError(ctx,
                    "RSA.OAEP: unsupported mgf1Hash algorithm (sha1|sha256|sha384|sha512)");
                return JS_EXCEPTION;
            }
        }
        v = JS_GetPropertyStr(ctx, argv[2], "label");
        if (JS_IsException(v))
            return JS_EXCEPTION;
        if (!JS_IsUndefined(v) && !JS_IsNull(v)) {
            if (dyn_arg_bytes(ctx, v, DYN_ARG_BYTESINPUT, magic ? "RSA.OAEP.open" : "RSA.OAEP.seal", "label", &label, &labellen, &label_ow)) {
                JS_FreeValue(ctx, v);
                return JS_EXCEPTION;
            }
            label_copy = (char*)malloc(labellen ? labellen : 1);
            if (!label_copy) {
                if (label_ow)
                    JS_FreeCString(ctx, label_ow);
                JS_FreeValue(ctx, v);
                return JS_ThrowOutOfMemory(ctx);
            }
            if (labellen)
                memcpy(label_copy, label, labellen);
            if (label_ow)
                JS_FreeCString(ctx, label_ow);
            label = NULL;
        }
        JS_FreeValue(ctx, v);
    }
    if (!md)
        md = EVP_sha256();

    if (dyn_crypto_copy(ctx, argv[0], DYN_ARG_STR, magic ? "RSA.OAEP.open" : "RSA.OAEP.seal", magic ? "privateKey" : "publicKey", &pem_bytes, &pem_len)) {
        free(label_copy);
        return JS_EXCEPTION;
    }
    k = jwt_pem_key((const char*)pem_bytes, pem_len, magic);
    if (pem_bytes) {
        dyn_wipe(pem_bytes, pem_len);
        free(pem_bytes);
        pem_bytes = NULL;
    }
    if (!k) {
        free(label_copy);
        return JS_ThrowTypeError(ctx, magic ? "RSA.OAEP.open: invalid private key PEM" : "RSA.OAEP.seal: invalid public key PEM");
    }
    if (!EVP_PKEY_is_a(k, "RSA")) {
        EVP_PKEY_free(k);
        free(label_copy);
        return JS_ThrowTypeError(ctx, "RSA.OAEP: key is not an RSA key");
    }
    if (dyn_rsa_too_small(k)) {
        int bits = EVP_PKEY_get_bits(k);
        EVP_PKEY_free(k);
        free(label_copy);
        return JS_ThrowRangeError(ctx,
            "RSA.OAEP: key is %d bits; the minimum accepted is %d",
            bits, DYN_RSA_MIN_BITS);
    }
    if (dyn_arg_bytes(ctx, argv[1], magic ? DYN_ARG_BYTEVIEW : DYN_ARG_BYTESINPUT, magic ? "RSA.OAEP.open" : "RSA.OAEP.seal", magic ? "sealed" : "plaintext", &in, &inlen, &in_ow)) {
        EVP_PKEY_free(k);
        free(label_copy);
        return JS_EXCEPTION;
    }
    if (inlen > (size_t)INT32_MAX) {
        EVP_PKEY_free(k);
        free(label_copy);
        return JS_ThrowRangeError(ctx, "RSA.OAEP: input exceeds %d bytes", INT32_MAX);
    }
    if (dyn_crypto_lock_in(ctx, argv[1], &live, inlen, in_ow, &hold) < 0) {
        if (in_ow)
            JS_FreeCString(ctx, in_ow);
        EVP_PKEY_free(k);
        free(label_copy);
        return JS_EXCEPTION;
    }

    pctx = EVP_PKEY_CTX_new(k, NULL);
    if (!pctx) {
        JS_ThrowOutOfMemory(ctx);
        goto done;
    }
    if (magic) {
        outlen = (size_t)EVP_PKEY_get_bits(k) / 8;
        out = (uint8_t*)malloc(outlen ? outlen : 1);
        if (!out) {
            JS_ThrowOutOfMemory(ctx);
            goto done;
        }
        if (EVP_PKEY_decrypt_init(pctx) <= 0 || EVP_PKEY_CTX_set_rsa_padding(pctx, RSA_PKCS1_OAEP_PADDING) <= 0 || EVP_PKEY_CTX_set_rsa_oaep_md(pctx, md) <= 0 || EVP_PKEY_CTX_set_rsa_mgf1_md(pctx, mgf ? mgf : md) <= 0)
            goto oaepfail;
        if (label_copy && EVP_PKEY_CTX_set0_rsa_oaep_label(pctx, label_copy, (int)labellen) <= 0)
            goto oaepfail;
        label_copy = NULL;
        if (DYN_OFFLOAD_CPU_IF(live, dyn_ossl_rc(EVP_PKEY_decrypt(pctx, out, &outlen, in, inlen))) <= 0) {
            ERR_clear_error();
            JS_ThrowTypeError(ctx, "RSA.OAEP.open: decryption failed (wrong key, truncated input, or tampered blob)");
            goto done;
        }
        ret = dyn_nat_u8_copy(ctx, out, outlen);
        goto done;
    } else {
        if (EVP_PKEY_encrypt_init(pctx) <= 0 || EVP_PKEY_CTX_set_rsa_padding(pctx, RSA_PKCS1_OAEP_PADDING) <= 0 || EVP_PKEY_CTX_set_rsa_oaep_md(pctx, md) <= 0 || EVP_PKEY_CTX_set_rsa_mgf1_md(pctx, mgf ? mgf : md) <= 0)
            goto oaepfail;
        if (label_copy && EVP_PKEY_CTX_set0_rsa_oaep_label(pctx, label_copy, (int)labellen) <= 0)
            goto oaepfail;
        label_copy = NULL;
        if (EVP_PKEY_encrypt(pctx, NULL, &outlen, in, inlen) <= 0)
            goto oaepfail;
        out = (uint8_t*)malloc(outlen ? outlen : 1);
        if (!out) {
            JS_ThrowOutOfMemory(ctx);
            goto done;
        }
        if (DYN_OFFLOAD_CPU_IF(live, dyn_ossl_rc(EVP_PKEY_encrypt(pctx, out, &outlen, in, inlen))) <= 0) {
            ERR_clear_error();
            JS_ThrowInternalError(ctx, "RSA.OAEP.seal: encryption failed");
            goto done;
        }
        ret = dyn_nat_u8_copy(ctx, out, outlen);
        goto done;
    }
oaepfail:
    ERR_clear_error();
    JS_ThrowInternalError(ctx, "RSA.OAEP: initialization failed");
done:
    dyn_crypto_unlock(ctx, &hold);
    free(label_copy);
    free(out);
    if (pctx)
        EVP_PKEY_CTX_free(pctx);
    if (k)
        EVP_PKEY_free(k);
    if (in_ow)
        JS_FreeCString(ctx, in_ow);
    return ret;
}

JSValue dyn_rsa_oaep_seal(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    return dyn_rsa_oaep(ctx, this_val, argc, argv, 0);
}

JSValue dyn_rsa_oaep_open(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    return dyn_rsa_oaep(ctx, this_val, argc, argv, 1);
}
#endif

#endif
