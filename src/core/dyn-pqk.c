#include "dyn-pqk.h"

#include <string.h>
#include <openssl/core_names.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/rand.h>

#if OPENSSL_VERSION_NUMBER >= 0x30500000L && !defined(DYN_PQK_ABSENT)

// the returned key is owned by the caller; NULL when the library lacks the algorithm
static EVP_PKEY* from_seed(const char* alg, const uint8_t* seed, size_t n)
{
    OSSL_PARAM p[2];
    EVP_PKEY* k = NULL;
    EVP_PKEY_CTX* c = EVP_PKEY_CTX_new_from_name(NULL, alg, NULL);
    p[0] = OSSL_PARAM_construct_octet_string("seed", (void*)(uintptr_t)seed, n);
    p[1] = OSSL_PARAM_construct_end();
    if (!c || EVP_PKEY_keygen_init(c) != 1 || EVP_PKEY_CTX_set_params(c, p) != 1 || EVP_PKEY_generate(c, &k) != 1) {
        EVP_PKEY_free(k);
        k = NULL;
    }
    EVP_PKEY_CTX_free(c);
    return k;
}

static int keypair(const char* alg, uint8_t* seed, size_t sn, uint8_t* pub, size_t pn)
{
    size_t got = 0;
    EVP_PKEY* k = NULL;
    int ok = RAND_bytes(seed, (int)sn) == 1 && (k = from_seed(alg, seed, sn)) != NULL
        && EVP_PKEY_get_octet_string_param(k, OSSL_PKEY_PARAM_PUB_KEY, pub, pn, &got) == 1 && got == pn;
    EVP_PKEY_free(k);
    if (!ok) {
        OPENSSL_cleanse(seed, sn);
        memset(pub, 0, pn);
    }
    return ok ? 0 : -1;
}

int dyn_kem_keypair(uint8_t seed[DYN_KEM_SEED], uint8_t pub[DYN_KEM_PUB])
{
    return keypair("ML-KEM-768", seed, DYN_KEM_SEED, pub, DYN_KEM_PUB);
}

int dyn_kem_encap(const uint8_t pub[DYN_KEM_PUB], uint8_t ct[DYN_KEM_CT], uint8_t ss[DYN_KEM_SS])
{
    size_t cn = DYN_KEM_CT, sn = DYN_KEM_SS;
    EVP_PKEY* k = EVP_PKEY_new_raw_public_key_ex(NULL, "ML-KEM-768", NULL, pub, DYN_KEM_PUB);
    EVP_PKEY_CTX* c = k ? EVP_PKEY_CTX_new_from_pkey(NULL, k, NULL) : NULL;
    int ok = c && EVP_PKEY_encapsulate_init(c, NULL) == 1 && EVP_PKEY_encapsulate(c, ct, &cn, ss, &sn) == 1 && cn == DYN_KEM_CT && sn == DYN_KEM_SS;
    EVP_PKEY_CTX_free(c);
    EVP_PKEY_free(k);
    if (!ok)
        OPENSSL_cleanse(ss, DYN_KEM_SS);
    return ok ? 0 : -1;
}

int dyn_kem_decap(const uint8_t seed[DYN_KEM_SEED], const uint8_t ct[DYN_KEM_CT], uint8_t ss[DYN_KEM_SS])
{
    size_t sn = DYN_KEM_SS;
    EVP_PKEY* k = from_seed("ML-KEM-768", seed, DYN_KEM_SEED);
    EVP_PKEY_CTX* c = k ? EVP_PKEY_CTX_new_from_pkey(NULL, k, NULL) : NULL;
    int ok = c && EVP_PKEY_decapsulate_init(c, NULL) == 1 && EVP_PKEY_decapsulate(c, ss, &sn, ct, DYN_KEM_CT) == 1 && sn == DYN_KEM_SS;
    EVP_PKEY_CTX_free(c);
    EVP_PKEY_free(k);
    if (!ok)
        OPENSSL_cleanse(ss, DYN_KEM_SS);
    return ok ? 0 : -1;
}

int dyn_dsa_keypair(uint8_t seed[DYN_DSA_SEED], uint8_t pub[DYN_DSA_PUB])
{
    return keypair("ML-DSA-65", seed, DYN_DSA_SEED, pub, DYN_DSA_PUB);
}

// one-shot pure ML-DSA with a context string, for both directions
static int dsa_op(EVP_PKEY* k, int sign, const char* context, const uint8_t* msg, size_t n, uint8_t* sig, const uint8_t* check)
{
    OSSL_PARAM p[2];
    size_t sn = DYN_DSA_SIG;
    EVP_SIGNATURE* a = EVP_SIGNATURE_fetch(NULL, "ML-DSA-65", NULL);
    EVP_PKEY_CTX* c = k && a ? EVP_PKEY_CTX_new_from_pkey(NULL, k, NULL) : NULL;
    int ok;
    p[0] = OSSL_PARAM_construct_octet_string("context-string", (void*)(uintptr_t)context, strlen(context));
    p[1] = OSSL_PARAM_construct_end();
    if (sign)
        ok = c && EVP_PKEY_sign_message_init(c, a, p) == 1 && EVP_PKEY_sign(c, sig, &sn, msg, n) == 1 && sn == DYN_DSA_SIG;
    else
        ok = c && EVP_PKEY_verify_message_init(c, a, p) == 1 && EVP_PKEY_verify(c, check, DYN_DSA_SIG, msg, n) == 1;
    EVP_PKEY_CTX_free(c);
    EVP_SIGNATURE_free(a);
    return ok ? 0 : -1;
}

int dyn_dsa_sign(const uint8_t seed[DYN_DSA_SEED], const char* context, const uint8_t* msg, size_t n, uint8_t sig[DYN_DSA_SIG])
{
    EVP_PKEY* k = from_seed("ML-DSA-65", seed, DYN_DSA_SEED);
    int rc = dsa_op(k, 1, context, msg, n, sig, NULL);
    // OpenSSL 3.5 reports success for a signature built after a failed internal allocation, so check it
    if (!rc)
        rc = dsa_op(k, 0, context, msg, n, NULL, sig);
    EVP_PKEY_free(k);
    if (rc)
        memset(sig, 0, DYN_DSA_SIG);
    return rc;
}

int dyn_dsa_verify(const uint8_t pub[DYN_DSA_PUB], const char* context, const uint8_t* msg, size_t n, const uint8_t sig[DYN_DSA_SIG])
{
    EVP_PKEY* k = EVP_PKEY_new_raw_public_key_ex(NULL, "ML-DSA-65", NULL, pub, DYN_DSA_PUB);
    int rc = dsa_op(k, 0, context, msg, n, NULL, sig);
    EVP_PKEY_free(k);
    return rc;
}

#else

// built without ML-KEM and ML-DSA: fail closed, there is no classical fallback
int dyn_kem_keypair(uint8_t seed[DYN_KEM_SEED], uint8_t pub[DYN_KEM_PUB])
{
    memset(seed, 0, DYN_KEM_SEED);
    memset(pub, 0, DYN_KEM_PUB);
    return -1;
}

int dyn_kem_encap(const uint8_t pub[DYN_KEM_PUB], uint8_t ct[DYN_KEM_CT], uint8_t ss[DYN_KEM_SS])
{
    (void)pub;
    memset(ct, 0, DYN_KEM_CT);
    memset(ss, 0, DYN_KEM_SS);
    return -1;
}

int dyn_kem_decap(const uint8_t seed[DYN_KEM_SEED], const uint8_t ct[DYN_KEM_CT], uint8_t ss[DYN_KEM_SS])
{
    (void)seed;
    (void)ct;
    memset(ss, 0, DYN_KEM_SS);
    return -1;
}

int dyn_dsa_keypair(uint8_t seed[DYN_DSA_SEED], uint8_t pub[DYN_DSA_PUB])
{
    memset(seed, 0, DYN_DSA_SEED);
    memset(pub, 0, DYN_DSA_PUB);
    return -1;
}

int dyn_dsa_sign(const uint8_t seed[DYN_DSA_SEED], const char* context, const uint8_t* msg, size_t n, uint8_t sig[DYN_DSA_SIG])
{
    (void)seed;
    (void)context;
    (void)msg;
    (void)n;
    memset(sig, 0, DYN_DSA_SIG);
    return -1;
}

int dyn_dsa_verify(const uint8_t pub[DYN_DSA_PUB], const char* context, const uint8_t* msg, size_t n, const uint8_t sig[DYN_DSA_SIG])
{
    (void)pub;
    (void)context;
    (void)msg;
    (void)n;
    (void)sig;
    return -1;
}

#endif
