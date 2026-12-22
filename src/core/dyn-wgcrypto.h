#ifndef DYN_WGCRYPTO_H
#define DYN_WGCRYPTO_H

#include <stddef.h>
#include <stdint.h>

#define WG_KEY 32
#define WG_TAG 16
#define WG_MACLEN 16

typedef struct {
    uint32_t h[8];
    uint32_t t[2];
    uint8_t buf[64];
    size_t buflen;
    size_t outlen;
} wg_b2s_t;

void wg_b2s_init(wg_b2s_t* s, size_t outlen, const uint8_t* key, size_t keylen);
void wg_b2s_update(wg_b2s_t* s, const uint8_t* p, size_t n);
void wg_b2s_final(wg_b2s_t* s, uint8_t* out);
void wg_blake2s(uint8_t* out, size_t outlen, const uint8_t* key, size_t keylen, const uint8_t* in, size_t n);
void wg_hash2(uint8_t out[WG_KEY], const uint8_t* a, size_t an, const uint8_t* b, size_t bn);
void wg_hmac(uint8_t out[WG_KEY], const uint8_t* key, size_t kn, const uint8_t* in, size_t n);
void wg_kdf(uint8_t* t1, uint8_t* t2, uint8_t* t3, const uint8_t ck[WG_KEY], const uint8_t* in, size_t n);
void wg_mac(uint8_t out[WG_MACLEN], const uint8_t* key, size_t kn, const uint8_t* in, size_t n);
void wg_hchacha20(uint8_t out[WG_KEY], const uint8_t key[WG_KEY], const uint8_t nonce[16]);
int wg_aead_seal(const uint8_t key[WG_KEY], uint64_t ctr, const uint8_t* pt, size_t n, const uint8_t* ad, size_t adn, uint8_t* out);
int wg_aead_open(const uint8_t key[WG_KEY], uint64_t ctr, const uint8_t* ct, size_t n, const uint8_t* ad, size_t adn, uint8_t* out);
int wg_xaead_seal(const uint8_t key[WG_KEY], const uint8_t nonce[24], const uint8_t* pt, size_t n, const uint8_t* ad, size_t adn, uint8_t* out);
int wg_xaead_open(const uint8_t key[WG_KEY], const uint8_t nonce[24], const uint8_t* ct, size_t n, const uint8_t* ad, size_t adn, uint8_t* out);
int wg_x25519(uint8_t out[WG_KEY], const uint8_t priv[WG_KEY], const uint8_t pub[WG_KEY]);
int wg_x25519_pub(uint8_t pub[WG_KEY], const uint8_t priv[WG_KEY]);
int wg_keygen(uint8_t priv[WG_KEY], uint8_t pub[WG_KEY]);
int wg_random(uint8_t* p, size_t n);
void wg_tai64n(uint8_t out[12], uint64_t unix_ns);
void wg_wipe(void* p, size_t n);
uint32_t wg_le32(const uint8_t* p);
void wg_put_le32(uint8_t* p, uint32_t v);
uint64_t wg_le64(const uint8_t* p);
void wg_put_le64(uint8_t* p, uint64_t v);
// the returned EVP_PKEY is owned by the caller; free it with wg_pkey_free
void* wg_pkey_new(const uint8_t priv[WG_KEY]);
void wg_pkey_free(void* pk);
// adds a reference that the caller drops with wg_pkey_free
void* wg_pkey_up(void* pk);
// the returned EVP_PKEY is owned by the caller; free it with wg_pkey_free
void* wg_keygen_pk(uint8_t priv[WG_KEY], uint8_t pub[WG_KEY]);
int wg_x25519_pk(uint8_t out[WG_KEY], const void* pk, const uint8_t pub[WG_KEY]);

#endif
