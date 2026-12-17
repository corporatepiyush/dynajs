#include "webauthn-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_WEBAUTHN)

#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/rsa.h>
#include <openssl/x509.h>
#include <openssl/x509_vfy.h>

static const EVP_MD* wa_md(int hash)
{
    switch (hash) {
    case WAK_HASH_SHA1:
        return EVP_sha1();
    case WAK_HASH_SHA256:
        return EVP_sha256();
    case WAK_HASH_SHA384:
        return EVP_sha384();
    case WAK_HASH_SHA512:
        return EVP_sha512();
    default:
        return NULL;
    }
}

static EVP_PKEY* wa_spki(const uint8_t* spki, size_t n)
{
    const unsigned char* p = spki;
    EVP_PKEY* k;
    if (n == 0 || n > WAK_SPKI_MAX)
        return NULL;
    k = d2i_PUBKEY(NULL, &p, (long)n);
    if (k && (size_t)(p - spki) != n) {
        EVP_PKEY_free(k);
        k = NULL;
    }
    return k;
}

static int wa_type_ok(EVP_PKEY* k, int sig)
{
    switch (sig) {
    case WAK_SIG_ECDSA:
        return EVP_PKEY_is_a(k, "EC");
    case WAK_SIG_EDDSA:
        return EVP_PKEY_is_a(k, "ED25519");
    case WAK_SIG_PKCS1:
    case WAK_SIG_PSS:
        return EVP_PKEY_is_a(k, "RSA") && EVP_PKEY_get_bits(k) >= 2048;
    case WAK_SIG_MLDSA44:
        return EVP_PKEY_is_a(k, "ML-DSA-44");
    case WAK_SIG_MLDSA65:
        return EVP_PKEY_is_a(k, "ML-DSA-65");
    case WAK_SIG_MLDSA87:
        return EVP_PKEY_is_a(k, "ML-DSA-87");
    default:
        return 0;
    }
}

static int wa_verify(void* u, const uint8_t* spki, size_t spkin, int sig, int hash, const uint8_t* msg, size_t msgn,
    const uint8_t* sigb, size_t sign)
{
    EVP_PKEY* k = wa_spki(spki, spkin);
    EVP_MD_CTX* md = NULL;
    EVP_PKEY_CTX* pc = NULL;
    const EVP_MD* mt = wa_md(hash);
    int rc = -1;
    (void)u;
    if (!k || !wa_type_ok(k, sig) || (hash != WAK_HASH_NONE && !mt))
        goto done;
    md = EVP_MD_CTX_new();
    if (!md || EVP_DigestVerifyInit(md, &pc, mt, NULL, k) <= 0)
        goto done;
    if (sig == WAK_SIG_PSS) {
        if (EVP_PKEY_CTX_set_rsa_padding(pc, RSA_PKCS1_PSS_PADDING) <= 0 || EVP_PKEY_CTX_set_rsa_pss_saltlen(pc, RSA_PSS_SALTLEN_DIGEST) <= 0
            || EVP_PKEY_CTX_set_rsa_mgf1_md(pc, mt) <= 0)
            goto done;
    } else if (sig == WAK_SIG_PKCS1) {
        if (EVP_PKEY_CTX_set_rsa_padding(pc, RSA_PKCS1_PADDING) <= 0)
            goto done;
    }
    rc = EVP_DigestVerify(md, sigb, sign, msg, msgn) == 1 ? 1 : 0;
done:
    ERR_clear_error();
    if (md)
        EVP_MD_CTX_free(md);
    if (k)
        EVP_PKEY_free(k);
    return rc;
}

static int wa_key_ok(void* u, const uint8_t* spki, size_t spkin)
{
    EVP_PKEY* k = wa_spki(spki, spkin);
    int rc = 0;
    (void)u;
    if (!k)
        goto done;
    if (EVP_PKEY_is_a(k, "EC")) {
        EVP_PKEY_CTX* c = EVP_PKEY_CTX_new(k, NULL);
        rc = c && EVP_PKEY_public_check(c) == 1;
        if (c)
            EVP_PKEY_CTX_free(c);
    } else if (EVP_PKEY_is_a(k, "RSA")) {
        rc = EVP_PKEY_get_bits(k) >= 2048;
    } else {
        rc = EVP_PKEY_is_a(k, "ED25519") || EVP_PKEY_is_a(k, "ML-DSA-44") || EVP_PKEY_is_a(k, "ML-DSA-65") || EVP_PKEY_is_a(k, "ML-DSA-87");
    }
done:
    ERR_clear_error();
    if (k)
        EVP_PKEY_free(k);
    return rc;
}

static int wa_chain(void* u, const uint8_t* const* certs, const size_t* lens, size_t ncerts, const uint8_t* const* roots,
    const size_t* rootlens, size_t nroots, int64_t at_sec)
{
    X509_STORE* st = X509_STORE_new();
    X509_STORE_CTX* cx = X509_STORE_CTX_new();
    STACK_OF(X509)* mid = sk_X509_new_null();
    X509* leaf = NULL;
    size_t i;
    int rc = 0;
    (void)u;
    if (!st || !cx || !mid || ncerts == 0)
        goto done;
    for (i = 0; i < nroots; i++) {
        const unsigned char* p = roots[i];
        X509* r = d2i_X509(NULL, &p, (long)rootlens[i]);
        if (!r || (size_t)(p - roots[i]) != rootlens[i]) {
            if (r)
                X509_free(r);
            goto done;
        }
        if (!X509_STORE_add_cert(st, r)) {
            X509_free(r);
            goto done;
        }
        X509_free(r);
    }
    for (i = 0; i < ncerts; i++) {
        const unsigned char* p = certs[i];
        X509* c = d2i_X509(NULL, &p, (long)lens[i]);
        if (!c || (size_t)(p - certs[i]) != lens[i]) {
            if (c)
                X509_free(c);
            goto done;
        }
        if (i == 0) {
            leaf = c;
        } else if (!sk_X509_push(mid, c)) {
            X509_free(c);
            goto done;
        }
    }
    X509_STORE_set_flags(st, X509_V_FLAG_PARTIAL_CHAIN);
    if (!X509_STORE_CTX_init(cx, st, leaf, mid))
        goto done;
    X509_VERIFY_PARAM_set_time(X509_STORE_CTX_get0_param(cx), (time_t)at_sec);
    rc = X509_verify_cert(cx) == 1;
done:
    ERR_clear_error();
    if (cx)
        X509_STORE_CTX_free(cx);
    if (mid)
        sk_X509_pop_free(mid, X509_free);
    if (leaf)
        X509_free(leaf);
    if (st)
        X509_STORE_free(st);
    return rc;
}

const wak_ops_t wa_ossl_ops = { NULL, wa_verify, wa_key_ok, wa_chain };

#endif
