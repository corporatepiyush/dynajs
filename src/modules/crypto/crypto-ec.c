#include "crypto-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_CRYPTO)

#ifdef CONFIG_OPENSSL
static int dyn_ec_coord(EVP_PKEY* k)
{
    int bits;
    if (!EVP_PKEY_is_a(k, "EC"))
        return 0;
    bits = EVP_PKEY_get_bits(k);
    if (bits == 256)
        return 32;
    if (bits == 384)
        return 48;
    if (bits == 521)
        return 66;
    return -1;
}

JSValue dyn_ecdsa_generate(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    const char* curve_str = "P-256";
    const char* c_ow = NULL;
    int coord = 0, nid, rc;
    dyn_pem_pair_t pair;
    (void)this_val;

    if (argc > 0 && !JS_IsUndefined(argv[0])) {
        c_ow = dyn_arg_cstr_nonul(ctx, argv[0], "generate", "curve");
        if (!c_ow)
            return JS_EXCEPTION;
        curve_str = c_ow;
    }
    nid = dyn_curve_nid(curve_str, &coord);
    if (nid < 0) {
        if (c_ow)
            JS_FreeCString(ctx, c_ow);
        return JS_ThrowRangeError(ctx, "ECDSA.generate: curve must be P-256, P-384 or P-521");
    }
    if (c_ow)
        JS_FreeCString(ctx, c_ow);

    if (RAND_status() != 1)
        return JS_ThrowInternalError(ctx, "ECDSA.generate: OS entropy unavailable");

    rc = DYN_OFFLOAD_CPU(dyn_pk_generate_run(EVP_PKEY_EC, nid, &pair));
    if (rc == -1)
        return JS_ThrowInternalError(ctx, "ECDSA.generate: key generation failed");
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
    int is_der;
} dyn_ecdsa_job_t;

static int ecdsa_sign_run(dyn_ecdsa_job_t* j)
{
    EVP_PKEY* k = jwt_pem_key((const char*)j->pem, j->pemlen, 1);
    EVP_MD_CTX* mctx = NULL;
    uint8_t* sig = NULL;
    size_t siglen = 0;
    int coord, rc = -1;

    if (!k)
        goto done;
    rc = -2;
    coord = dyn_ec_coord(k);
    if (coord <= 0)
        goto done;
    rc = -3;
    mctx = EVP_MD_CTX_new();
    if (!mctx || EVP_DigestSignInit(mctx, NULL, j->md, NULL, k) <= 0 || EVP_DigestSign(mctx, NULL, &siglen, j->msg, j->msglen) <= 0)
        goto done;
    rc = -4;
    sig = (uint8_t*)malloc(siglen ? siglen : 1);
    if (!sig)
        goto done;
    rc = -5;
    if (EVP_DigestSign(mctx, sig, &siglen, j->msg, j->msglen) <= 0)
        goto done;
    if (j->is_der) {
        j->out = sig;
        j->outlen = siglen;
        sig = NULL;
        rc = 0;
    } else {
        rc = -6;
        if (coord > 66)
            goto done;
        j->out = (uint8_t*)malloc((size_t)(2 * coord));
        rc = -4;
        if (!j->out)
            goto done;
        rc = -7;
        if (jwt_der_to_raw(sig, siglen, coord, j->out) < 0) {
            free(j->out);
            j->out = NULL;
            goto done;
        }
        j->outlen = (size_t)(2 * coord);
        rc = 0;
    }
done:
    ERR_clear_error();
    free(sig);
    if (mctx)
        EVP_MD_CTX_free(mctx);
    if (k)
        EVP_PKEY_free(k);
    return rc;
}

static int ecdsa_verify_run(dyn_ecdsa_job_t* j)
{
    EVP_PKEY* k = jwt_pem_key((const char*)j->pem, j->pemlen, 0);
    EVP_MD_CTX* mctx = NULL;
    uint8_t* der = NULL;
    const uint8_t* vsig = j->sig;
    size_t vlen = j->siglen;
    int coord, der_len = 0, rc = -1;

    if (!k)
        goto done;
    rc = -2;
    coord = dyn_ec_coord(k);
    if (coord <= 0)
        goto done;
    rc = 0;
    if (!j->is_der) {
        if (j->siglen != (size_t)(2 * coord))
            goto done;
        if (jwt_raw_to_der(j->sig, coord, &der, &der_len) < 0)
            goto done;
        vsig = der;
        vlen = (size_t)der_len;
    }
    mctx = EVP_MD_CTX_new();
    if (mctx && EVP_DigestVerifyInit(mctx, NULL, j->md, NULL, k) > 0 && EVP_DigestVerify(mctx, vsig, vlen, j->msg, j->msglen) == 1)
        rc = 1;
done:
    ERR_clear_error();
    if (der)
        OPENSSL_free(der);
    if (mctx)
        EVP_MD_CTX_free(mctx);
    if (k)
        EVP_PKEY_free(k);
    return rc;
}

static int ecdsa_format_der(JSContext* ctx, JSValueConst opts)
{
    int is_der = 0;
    if (JS_IsObject(opts)) {
        JSValue fv = JS_GetPropertyStr(ctx, opts, "format");
        if (JS_IsException(fv))
            return -1;
        if (!JS_IsUndefined(fv)) {
            const char* fs = dyn_nat_cstring_nonul(ctx, fv, "ECDSA format");
            if (!fs) {
                JS_FreeValue(ctx, fv);
                return -1;
            }
            is_der = !strcmp(fs, "der");
            JS_FreeCString(ctx, fs);
        }
        JS_FreeValue(ctx, fv);
    }
    return is_der;
}

JSValue dyn_ecdsa_sign(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    const char* md_str = NULL;
    dyn_ecdsa_job_t j;
    const char* msg_ow = NULL;
    uint8_t* pem_bytes = NULL;
    DynCryptoLock hold = DYN_CRYPTO_LOCK_INIT;
    int live = 0, rc;
    JSValue ret = JS_EXCEPTION;
    (void)this_val;

    memset(&j, 0, sizeof j);
    if (argc < 3)
        return JS_ThrowTypeError(ctx, "ECDSA.sign(md, privateKey, msg[, opts])");
    md_str = dyn_arg_cstr_nonul(ctx, argv[0], "ECDSA.sign", "md");
    if (!md_str)
        return JS_EXCEPTION;
    j.md = dyn_standalone_md(md_str);
    JS_FreeCString(ctx, md_str);
    if (!j.md)
        return JS_ThrowTypeError(ctx, "ECDSA.sign: unsupported hash algorithm");
    if (argc > 3)
        j.is_der = ecdsa_format_der(ctx, argv[3]);
    if (j.is_der < 0)
        return JS_EXCEPTION;

    if (dyn_crypto_copy(ctx, argv[1], DYN_ARG_STR, "ECDSA.sign", "privateKey", &pem_bytes, &j.pemlen))
        return JS_EXCEPTION;
    j.pem = pem_bytes;
    if (dyn_arg_bytes(ctx, argv[2], DYN_ARG_BYTESINPUT, "ECDSA.sign", "msg", &j.msg, &j.msglen, &msg_ow))
        goto done;
    if (dyn_crypto_lock_in(ctx, argv[2], &live, j.msglen, msg_ow, &hold) < 0)
        goto done;
    rc = DYN_OFFLOAD_CPU_IF(live, ecdsa_sign_run(&j));
    switch (rc) {
    case 0:
        ret = dyn_nat_u8_copy(ctx, j.out, j.outlen);
        break;
    case -1:
        JS_ThrowTypeError(ctx, "ECDSA.sign: invalid private key PEM");
        break;
    case -2:
        JS_ThrowTypeError(ctx, "ECDSA.sign: key must be EC P-256, P-384 or P-521");
        break;
    case -3:
        JS_ThrowInternalError(ctx, "ECDSA.sign: initialization failed");
        break;
    case -4:
        JS_ThrowOutOfMemory(ctx);
        break;
    case -5:
        JS_ThrowInternalError(ctx, "ECDSA.sign: signing failed");
        break;
    case -6:
        JS_ThrowInternalError(ctx, "ECDSA.sign: unsupported curve size");
        break;
    default:
        JS_ThrowInternalError(ctx, "ECDSA.sign: DER->raw conversion failed");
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

JSValue dyn_ecdsa_verify(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    const char* md_str = NULL;
    dyn_ecdsa_job_t j;
    const char* msg_ow = NULL;
    uint8_t *pem_bytes = NULL, *sig_bytes = NULL;
    DynCryptoLock hold = DYN_CRYPTO_LOCK_INIT;
    int live = 0, rc;
    JSValue ret = JS_EXCEPTION;
    (void)this_val;

    memset(&j, 0, sizeof j);
    if (argc < 4)
        return JS_ThrowTypeError(ctx, "ECDSA.verify(md, publicKey, msg, sig[, opts])");
    md_str = dyn_arg_cstr_nonul(ctx, argv[0], "ECDSA.verify", "md");
    if (!md_str)
        return JS_EXCEPTION;
    j.md = dyn_standalone_md(md_str);
    JS_FreeCString(ctx, md_str);
    if (!j.md)
        return JS_ThrowTypeError(ctx, "ECDSA.verify: unsupported hash algorithm");
    if (argc > 4)
        j.is_der = ecdsa_format_der(ctx, argv[4]);
    if (j.is_der < 0)
        return JS_EXCEPTION;

    if (dyn_crypto_copy(ctx, argv[1], DYN_ARG_STR, "ECDSA.verify", "publicKey", &pem_bytes, &j.pemlen))
        return JS_EXCEPTION;
    j.pem = pem_bytes;
    if (dyn_crypto_copy(ctx, argv[3], DYN_ARG_BYTEVIEW, "ECDSA.verify", "sig", &sig_bytes, &j.siglen))
        goto done;
    j.sig = sig_bytes;
    if (dyn_arg_bytes(ctx, argv[2], DYN_ARG_BYTESINPUT, "ECDSA.verify", "msg", &j.msg, &j.msglen, &msg_ow))
        goto done;
    if (dyn_crypto_lock_in(ctx, argv[2], &live, j.msglen, msg_ow, &hold) < 0)
        goto done;
    rc = DYN_OFFLOAD_CPU_IF(live, ecdsa_verify_run(&j));
    if (rc == -1)
        JS_ThrowTypeError(ctx, "ECDSA.verify: invalid public key PEM");
    else if (rc == -2)
        JS_ThrowTypeError(ctx, "ECDSA.verify: key must be EC P-256, P-384 or P-521");
    else
        ret = JS_NewBool(ctx, rc);
done:
    dyn_crypto_unlock(ctx, &hold);
    free(sig_bytes);
    free(pem_bytes);
    if (msg_ow)
        JS_FreeCString(ctx, msg_ow);
    return ret;
}

JSValue dyn_ecdh_generate(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    return dyn_ecdsa_generate(ctx, this_val, argc, argv);
}

static int ecdh_derive_run(const uint8_t* priv_pem, size_t priv_len, const uint8_t* peer_pem, size_t peer_len,
    uint8_t* secret, size_t* secret_len)
{
    EVP_PKEY *priv = jwt_pem_key((const char*)priv_pem, priv_len, 1), *peer = NULL;
    EVP_PKEY_CTX* pctx = NULL;
    size_t need = 0;
    int rc;

    if (!priv || !EVP_PKEY_is_a(priv, "EC")) {
        rc = -1;
        goto done;
    }
    peer = jwt_pem_key((const char*)peer_pem, peer_len, 0);
    if (!peer || !EVP_PKEY_is_a(peer, "EC")) {
        rc = -2;
        goto done;
    }
    pctx = EVP_PKEY_CTX_new(priv, NULL);
    rc = -3;
    if (!pctx || EVP_PKEY_derive_init(pctx) <= 0 || EVP_PKEY_derive_set_peer(pctx, peer) <= 0 || EVP_PKEY_derive(pctx, NULL, &need) <= 0 || need > *secret_len)
        goto done;
    rc = -4;
    if (EVP_PKEY_derive(pctx, secret, &need) <= 0)
        goto done;
    *secret_len = need;
    rc = 0;
done:
    ERR_clear_error();
    if (pctx)
        EVP_PKEY_CTX_free(pctx);
    if (peer)
        EVP_PKEY_free(peer);
    if (priv)
        EVP_PKEY_free(priv);
    return rc;
}

JSValue dyn_ecdh_derive(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    uint8_t* priv_pem = NULL;
    size_t priv_len = 0;
    uint8_t* peer_pem = NULL;
    size_t peer_len = 0;
    uint8_t secret[128];
    size_t secret_len = sizeof secret;
    JSValue ret = JS_EXCEPTION;
    int rc;
    (void)this_val;

    if (argc < 2)
        return JS_ThrowTypeError(ctx, "ECDH.derive(privateKey, peerPublicKey)");

    if (dyn_crypto_copy(ctx, argv[0], DYN_ARG_STR, "ECDH.derive", "privateKey", &priv_pem, &priv_len))
        return JS_EXCEPTION;
    if (dyn_crypto_copy(ctx, argv[1], DYN_ARG_STR, "ECDH.derive", "peerPublicKey", &peer_pem, &peer_len)) {
        dyn_wipe(priv_pem, priv_len);
        free(priv_pem);
        return JS_EXCEPTION;
    }
    rc = DYN_OFFLOAD_CPU(ecdh_derive_run(priv_pem, priv_len, peer_pem, peer_len, secret, &secret_len));
    dyn_wipe(priv_pem, priv_len);
    free(priv_pem);
    free(peer_pem);
    if (rc == -1)
        JS_ThrowTypeError(ctx, "ECDH.derive: invalid private EC key");
    else if (rc == -2)
        JS_ThrowTypeError(ctx, "ECDH.derive: invalid peer public EC key");
    else if (rc == -3)
        JS_ThrowTypeError(ctx, "ECDH.derive: derivation initialization failed");
    else if (rc != 0)
        JS_ThrowTypeError(ctx, "ECDH.derive: derivation failed (small-order point refused)");
    else
        ret = dyn_nat_u8_copy(ctx, secret, secret_len);
    dyn_wipe(secret, sizeof secret);
    return ret;
}
#endif

#endif
