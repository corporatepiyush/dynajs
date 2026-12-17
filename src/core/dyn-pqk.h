#ifndef DYN_PQK_H
#define DYN_PQK_H

#include <stddef.h>
#include <stdint.h>

enum {
    DYN_KEM_SEED = 64,
    DYN_KEM_PUB = 1184,
    DYN_KEM_CT = 1088,
    DYN_KEM_SS = 32,
    DYN_DSA_SEED = 32,
    DYN_DSA_PUB = 1952,
    DYN_DSA_SIG = 3309
};

/* ML-KEM-768 (FIPS 203) and ML-DSA-65 (FIPS 204) through OpenSSL 3.5; a library without them makes every call fail */
int dyn_kem_keypair(uint8_t seed[DYN_KEM_SEED], uint8_t pub[DYN_KEM_PUB]);
int dyn_kem_encap(const uint8_t pub[DYN_KEM_PUB], uint8_t ct[DYN_KEM_CT], uint8_t ss[DYN_KEM_SS]);
int dyn_kem_decap(const uint8_t seed[DYN_KEM_SEED], const uint8_t ct[DYN_KEM_CT], uint8_t ss[DYN_KEM_SS]);
int dyn_dsa_keypair(uint8_t seed[DYN_DSA_SEED], uint8_t pub[DYN_DSA_PUB]);
int dyn_dsa_sign(const uint8_t seed[DYN_DSA_SEED], const char* context, const uint8_t* msg, size_t n, uint8_t sig[DYN_DSA_SIG]);
int dyn_dsa_verify(const uint8_t pub[DYN_DSA_PUB], const char* context, const uint8_t* msg, size_t n, const uint8_t sig[DYN_DSA_SIG]);

#endif
