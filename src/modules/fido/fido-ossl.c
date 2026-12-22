#include "fido-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_FIDO)

#include <openssl/core_names.h>
#include <openssl/crypto.h>
#include <openssl/ec.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <openssl/params.h>
#include <openssl/rand.h>
#include <openssl/sha.h>

static int ossl_sha256(void* u, const uint8_t* p, size_t n, uint8_t out[32])
{
    (void)u;
    return SHA256(p, n, out) ? 0 : -1;
}

static int ossl_hmac256(void* u, const uint8_t* key, size_t kn, const uint8_t* msg, size_t mn, uint8_t out[32])
{
    unsigned len = 0;
    (void)u;
    if (!HMAC(EVP_sha256(), key, (int)kn, msg, mn, out, &len) || len != 32) {
        ERR_clear_error();
        return -1;
    }
    return 0;
}

/* Returns an owned key, or NULL when the point is not a valid P-256 public key. */
static EVP_PKEY* ossl_peer(const uint8_t xy[64])
{
    uint8_t pt[65];
    char group[] = "P-256";
    OSSL_PARAM params[3];
    EVP_PKEY_CTX* c = EVP_PKEY_CTX_new_from_name(NULL, "EC", NULL);
    EVP_PKEY_CTX* check = NULL;
    EVP_PKEY* key = NULL;
    pt[0] = 4;
    memcpy(pt + 1, xy, 64);
    params[0] = OSSL_PARAM_construct_utf8_string(OSSL_PKEY_PARAM_GROUP_NAME, group, 0);
    params[1] = OSSL_PARAM_construct_octet_string(OSSL_PKEY_PARAM_PUB_KEY, pt, sizeof pt);
    params[2] = OSSL_PARAM_construct_end();
    if (!c || EVP_PKEY_fromdata_init(c) <= 0 || EVP_PKEY_fromdata(c, &key, EVP_PKEY_PUBLIC_KEY, params) <= 0)
        goto fail;
    check = EVP_PKEY_CTX_new_from_pkey(NULL, key, NULL);
    if (!check || EVP_PKEY_public_check(check) != 1)
        goto fail;
    EVP_PKEY_CTX_free(check);
    EVP_PKEY_CTX_free(c);
    return key;
fail:
    EVP_PKEY_CTX_free(check);
    EVP_PKEY_CTX_free(c);
    EVP_PKEY_free(key);
    return NULL;
}

static int ossl_ecdh(void* u, const uint8_t peer_xy[64], uint8_t own_xy[64], uint8_t z[32])
{
    EVP_PKEY* peer = ossl_peer(peer_xy);
    EVP_PKEY* own = peer ? EVP_EC_gen("P-256") : NULL;
    EVP_PKEY_CTX* c = own ? EVP_PKEY_CTX_new_from_pkey(NULL, own, NULL) : NULL;
    unsigned char* enc = NULL;
    size_t n = 32;
    int rc = -1;
    (void)u;
    if (c && EVP_PKEY_derive_init(c) > 0 && EVP_PKEY_derive_set_peer(c, peer) > 0 && EVP_PKEY_derive(c, z, &n) > 0 && n == 32
        && EVP_PKEY_get1_encoded_public_key(own, &enc) == 65 && enc[0] == 4) {
        memcpy(own_xy, enc + 1, 64);
        rc = 0;
    }
    OPENSSL_free(enc);
    EVP_PKEY_CTX_free(c);
    EVP_PKEY_free(own);
    EVP_PKEY_free(peer);
    ERR_clear_error();
    return rc;
}

static int ossl_aes(void* u, int enc, const uint8_t key[32], const uint8_t iv[16], const uint8_t* in, size_t n, uint8_t* out)
{
    EVP_CIPHER_CTX* c;
    int len = 0, tail = 0, rc = -1;
    (void)u;
    if (n % 16 || n > 1024)
        return -1;
    c = EVP_CIPHER_CTX_new();
    if (c && EVP_CipherInit_ex(c, EVP_aes_256_cbc(), NULL, key, iv, enc) > 0 && EVP_CIPHER_CTX_set_padding(c, 0) > 0
        && EVP_CipherUpdate(c, out, &len, in, (int)n) > 0 && EVP_CipherFinal_ex(c, out + len, &tail) > 0 && (size_t)(len + tail) == n)
        rc = 0;
    EVP_CIPHER_CTX_free(c);
    ERR_clear_error();
    return rc;
}

static int ossl_random(void* u, uint8_t* out, size_t n)
{
    (void)u;
    return RAND_bytes(out, (int)n) == 1 ? 0 : -1;
}

const ctap_crypto_t fido_ossl = { NULL, ossl_sha256, ossl_hmac256, ossl_ecdh, ossl_aes, ossl_random };

#endif
