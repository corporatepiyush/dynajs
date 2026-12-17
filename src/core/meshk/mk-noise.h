#ifndef DYN_MESHK_NOISE_H
#define DYN_MESHK_NOISE_H

#include "mk-base.h"
#include "../dyn-pqk.h"

/* hybrid control channel: Noise IK (X25519) with the pqIK KEM tokens and HFS ephemeral (ML-KEM-768), one key chain */
enum {
    MK_PROTO_VER = 2,
    MK_HS1_LEN = 2 + DYN_KEM_CT + MK_KEY + (DYN_KEM_PUB + MK_TAG) + (MK_KEY + DYN_KEM_PUB + MK_TAG) + MK_TAG,
    MK_HS2_LEN = MK_KEY + (DYN_KEM_CT + MK_TAG) + (DYN_KEM_CT + MK_TAG) + MK_TAG,
    MK_SEAL_OVERHEAD = 16,
    MK_BOX_OVERHEAD = MK_KEY + DYN_KEM_CT + MK_TAG + DYN_DSA_SIG,
    MK_BIND_MAX = 128,
    MK_ROTATE_BIND = 64,
    MK_SESSION_MAX_MSGS = 1u << 30,
    MK_DGRAM_OVERHEAD = 8 + 8 + MK_TAG
};

typedef struct {
    uint8_t x_pub[MK_KEY];
    uint8_t kem_pub[DYN_KEM_PUB];
    uint8_t dsa_pub[DYN_DSA_PUB];
} mk_keys_t;

typedef struct {
    uint8_t x_priv[MK_KEY];
    uint8_t kem_seed[DYN_KEM_SEED];
    uint8_t dsa_seed[DYN_DSA_SEED];
    mk_keys_t pub;
} mk_identity_t;

/* holds private keys until the handshake completes or fails; the caller wipes an abandoned one with mk_hs_wipe */
typedef struct {
    uint8_t ck[32], h[32], k[32];
    uint8_t e_priv[32], e_pub[32], s_priv[32], s_pub[32], rs[32], re[32];
    uint8_t e_kem[DYN_KEM_SEED], s_kem[DYN_KEM_SEED];
    uint8_t re_kem[DYN_KEM_PUB], rs_kem[DYN_KEM_PUB];
    uint64_t n;
    uint8_t has_k, initiator, stage;
} mk_hs_t;

typedef struct {
    uint8_t send[32], recv[32];
    uint64_t send_n, recv_n;
    // peer is only what the other side claimed: identity comes from mk_auth_check once the coordinator accepts it
    uint8_t peer[32], peer_kem[32], hh[32];
    uint8_t live, confirmed;
} mk_session_t;

/* what a verified proof established about a peer; fp binds all three of its public keys */
typedef struct {
    uint8_t x_pub[32], fp[32];
    uint8_t ok;
} mk_auth_t;

int mk_identity_new(mk_identity_t* id);
void mk_identity_wipe(mk_identity_t* id);
void mk_keys_fp(const mk_keys_t* k, uint8_t fp[32]);

int mk_noise_init_write1(mk_hs_t* hs, const mk_identity_t* me, const mk_keys_t* server, const uint8_t* bind, size_t bind_n, uint8_t out[MK_HS1_LEN]);
/* msg1 can be replayed and proves nothing yet: the responder's session is unconfirmed until it opens a message */
int mk_noise_resp_read1(mk_hs_t* hs, const mk_identity_t* me, const uint8_t* bind, size_t bind_n, const uint8_t* in, size_t n);
int mk_noise_resp_write2(mk_hs_t* hs, uint8_t out[MK_HS2_LEN], mk_session_t* sess);
int mk_noise_init_read2(mk_hs_t* hs, const uint8_t* in, size_t n, mk_session_t* sess);
int mk_session_seal(mk_session_t* s, const uint8_t* pt, size_t n, uint8_t* out);
int mk_session_open(mk_session_t* s, const uint8_t* ct, size_t n, uint8_t* out);
void mk_session_wipe(mk_session_t* s);
void mk_hs_wipe(mk_hs_t* hs);

/* prologue binding for the handshake a new identity runs inside the session of the old one */
void mk_rotate_bind(const mk_session_t* outer, const uint8_t old_fp[32], uint8_t bind[MK_ROTATE_BIND]);

/* ML-DSA proof over the handshake hash; context separates its uses, and check refuses an unconfirmed session */
int mk_auth_prove(const mk_session_t* s, const char* context, const mk_identity_t* me, uint8_t sig[DYN_DSA_SIG]);
int mk_auth_check(const mk_session_t* s, const char* context, const uint8_t dsa_pub[DYN_DSA_PUB], const uint8_t sig[DYN_DSA_SIG], mk_auth_t* out);

int mk_box_seal(const mk_identity_t* me, const mk_keys_t* to, const uint8_t* pt, size_t n, uint8_t* out);
int mk_box_open(const mk_identity_t* me, const mk_keys_t* from, const uint8_t* in, size_t n, uint8_t* out);

/* symmetric fast-path datagrams keyed by PQ-hybrid session establishment (mk_box_seal / noise) */
int mk_dgram_derive(uint64_t epoch, const uint8_t seed[32], const uint8_t from_fp[32], const uint8_t to_fp[32], uint8_t key[32]);
int mk_dgram_seal(uint64_t epoch, uint64_t* seq, const uint8_t key[32], const uint8_t* aad, size_t aad_n, const uint8_t* pt, size_t n, uint8_t* out);
int mk_dgram_open(uint64_t expected_epoch, uint64_t* top, uint64_t* win, const uint8_t key[32], const uint8_t* aad, size_t aad_n, const uint8_t* ct, size_t n, uint8_t* out);

#define MK_CTX_REGISTER "dyna-mesh-register-v1"
#define MK_CTX_ROTATE "dyna-mesh-rotate-v2"
#define MK_CTX_BOX "dyna-mesh-box-v2"

#endif
