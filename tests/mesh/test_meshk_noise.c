// covers: c:src/core/meshk/mk-noise.c c:src/core/dyn-pqk.c c:src/core/dyn-wgcrypto.c -- hybrid control handshake, box, proofs
/*
 * test_meshk_noise.c -- dyna:mesh control plane crypto: Noise IK (X25519) with the pqIK KEM tokens and a hybrid ephemeral
 * (ML-KEM-768), the ML-DSA-65 proofs, the signed hybrid box and the rotation handshake.
 *  1. Differential: the shared core (src/core/dyn-wgcrypto.c) against OpenSSL EVP and a spec HMAC.
 *  2. Independent model written from the patterns with its own EVP calls: it plays initiator against the core responder and
 *     responder against the core initiator, and opens and seals boxes. It reads no handshake state of the core.
 *  3. Each half alone: a peer holding only the X25519 secrets, or only the post-quantum ones, gets nowhere.
 *  4. Downgrade, truncation, every single-byte flip, replay, reorder, low-order points, FIPS 203 key check.
 * Built with -DDYN_PQK_ABSENT it asserts that every entry point fails: there is no classical-only path.
 */
#include <openssl/evp.h>
#include <openssl/crypto.h>
#include <openssl/core_names.h>
#include <stdio.h>
#include <stdlib.h>

#include "../../src/core/dyn-meshk.h"
#include "../../src/core/dyn-wgcrypto.h"
#include "../lib/dyn-fuzzkit.h"

static int checks;
#define CHECK(c, ...) do { checks++; FK_CHECK(c, __VA_ARGS__); } while (0)

static void o_hash(uint8_t out[32], const uint8_t* a, size_t an, const uint8_t* b, size_t bn)
{
    EVP_MD* md = EVP_MD_fetch(NULL, "BLAKE2S-256", NULL);
    EVP_MD_CTX* c = EVP_MD_CTX_new();
    unsigned l = 32;
    EVP_DigestInit_ex(c, md, NULL);
    EVP_DigestUpdate(c, a, an);
    EVP_DigestUpdate(c, b, bn);
    EVP_DigestFinal_ex(c, out, &l);
    EVP_MD_CTX_free(c);
    EVP_MD_free(md);
}

static void o_hmac(uint8_t out[32], const uint8_t* key, size_t kn, const uint8_t* in, size_t n)
{
    uint8_t k[64] = { 0 }, ip[64], op[64], inner[32];
    EVP_MD* md = EVP_MD_fetch(NULL, "BLAKE2S-256", NULL);
    EVP_MD_CTX* c = EVP_MD_CTX_new();
    unsigned l = 32;
    int i;
    if (kn > 64)
        o_hash(k, key, kn, NULL, 0);
    else
        memcpy(k, key, kn);
    for (i = 0; i < 64; i++) {
        ip[i] = k[i] ^ 0x36;
        op[i] = k[i] ^ 0x5c;
    }
    EVP_DigestInit_ex(c, md, NULL);
    EVP_DigestUpdate(c, ip, 64);
    EVP_DigestUpdate(c, in, n);
    EVP_DigestFinal_ex(c, inner, &l);
    EVP_DigestInit_ex(c, md, NULL);
    EVP_DigestUpdate(c, op, 64);
    EVP_DigestUpdate(c, inner, 32);
    EVP_DigestFinal_ex(c, out, &l);
    EVP_MD_CTX_free(c);
    EVP_MD_free(md);
}

static int o_x25519(uint8_t out[32], const uint8_t priv[32], const uint8_t pub[32])
{
    EVP_PKEY* a = EVP_PKEY_new_raw_private_key(EVP_PKEY_X25519, NULL, priv, 32);
    EVP_PKEY* b = EVP_PKEY_new_raw_public_key(EVP_PKEY_X25519, NULL, pub, 32);
    EVP_PKEY_CTX* c = a ? EVP_PKEY_CTX_new(a, NULL) : NULL;
    size_t l = 32;
    int ok = a && b && c && EVP_PKEY_derive_init(c) == 1 && EVP_PKEY_derive_set_peer(c, b) == 1 && EVP_PKEY_derive(c, out, &l) == 1 && l == 32;
    EVP_PKEY_CTX_free(c);
    EVP_PKEY_free(a);
    EVP_PKEY_free(b);
    return ok ? 0 : -1;
}

static int o_pub(uint8_t pub[32], const uint8_t priv[32])
{
    EVP_PKEY* a = EVP_PKEY_new_raw_private_key(EVP_PKEY_X25519, NULL, priv, 32);
    size_t l = 32;
    int ok = a && EVP_PKEY_get_raw_public_key(a, pub, &l) == 1;
    EVP_PKEY_free(a);
    return ok ? 0 : -1;
}

static int o_aead(int enc, const uint8_t key[32], uint64_t ctr, const uint8_t* in, size_t n, const uint8_t* ad, size_t adn, uint8_t* out)
{
    uint8_t iv[12] = { 0 };
    EVP_CIPHER_CTX* c = EVP_CIPHER_CTX_new();
    int l = 0, f = 0, ok;
    size_t i, pn = enc ? n : n - 16;
    for (i = 0; i < 8; i++)
        iv[4 + i] = (uint8_t)(ctr >> (8 * i));
    ok = EVP_CipherInit_ex(c, EVP_chacha20_poly1305(), NULL, NULL, NULL, enc) == 1 && EVP_CIPHER_CTX_ctrl(c, EVP_CTRL_AEAD_SET_IVLEN, 12, NULL) == 1
        && EVP_CipherInit_ex(c, NULL, NULL, key, iv, enc) == 1;
    if (ok && !enc)
        ok = EVP_CIPHER_CTX_ctrl(c, EVP_CTRL_AEAD_SET_TAG, 16, (void*)(uintptr_t)(in + pn)) == 1;
    if (ok && adn)
        ok = EVP_CipherUpdate(c, NULL, &l, ad, (int)adn) == 1;
    if (ok && pn)
        ok = EVP_CipherUpdate(c, out, &l, in, (int)pn) == 1;
    if (ok)
        ok = EVP_CipherFinal_ex(c, out + pn, &f) == 1;
    if (ok && enc)
        ok = EVP_CIPHER_CTX_ctrl(c, EVP_CTRL_AEAD_GET_TAG, 16, out + pn) == 1;
    EVP_CIPHER_CTX_free(c);
    return ok ? 0 : -1;
}

static int o_seal(const uint8_t key[32], uint64_t ctr, const uint8_t* pt, size_t n, const uint8_t* ad, size_t adn, uint8_t* out)
{
    return o_aead(1, key, ctr, pt, n, ad, adn, out);
}

static int o_open(const uint8_t key[32], uint64_t ctr, const uint8_t* ct, size_t n, const uint8_t* ad, size_t adn, uint8_t* out)
{
    return o_aead(0, key, ctr, ct, n, ad, adn, out);
}

typedef struct {
    uint8_t ck[32], h[32], k[32];
    int has_k;
    uint64_t n;
} ss_t;

static void ref_hkdf(const uint8_t ck[32], const uint8_t* ikm, size_t n, uint8_t o1[32], uint8_t o2[32])
{
    uint8_t t[32], b[33];
    o_hmac(t, ck, 32, ikm, n);
    b[0] = 1;
    o_hmac(o1, t, 32, b, 1);
    memcpy(b, o1, 32);
    b[32] = 2;
    o_hmac(o2, t, 32, b, 33);
}

static void ref_mixkey(ss_t* s, const uint8_t* ikm, size_t n)
{
    uint8_t o1[32], o2[32];
    ref_hkdf(s->ck, ikm, n, o1, o2);
    memcpy(s->ck, o1, 32);
    memcpy(s->k, o2, 32);
    s->has_k = 1;
    s->n = 0;
}

static void ref_mixhash(ss_t* s, const uint8_t* d, size_t n)
{
    o_hash(s->h, s->h, 32, d, n);
}

static size_t ref_enc(ss_t* s, const uint8_t* pt, size_t n, uint8_t* out)
{
    o_seal(s->k, s->n++, pt, n, s->h, 32, out);
    ref_mixhash(s, out, n + 16);
    return n + 16;
}

static int ref_dec(ss_t* s, const uint8_t* ct, size_t n, uint8_t* out)
{
    if (o_open(s->k, s->n++, ct, n, s->h, 32, out) < 0)
        return -1;
    ref_mixhash(s, ct, n);
    return 0;
}

static void keypair(fk_rng_t* r, uint8_t priv[32], uint8_t pub[32])
{
    fk_bytes(r, priv, 32);
    priv[0] &= 248;
    priv[31] = (uint8_t)((priv[31] & 127) | 64);
    o_pub(pub, priv);
}

/* the model's own post-quantum calls, written against the OpenSSL API and not through dyn-pqk */
static EVP_PKEY* m_seeded(const char* alg, const uint8_t* seed, size_t n)
{
    OSSL_PARAM p[2];
    EVP_PKEY* k = NULL;
    EVP_PKEY_CTX* c = EVP_PKEY_CTX_new_from_name(NULL, alg, NULL);
    p[0] = OSSL_PARAM_construct_octet_string("seed", (void*)(uintptr_t)seed, n);
    p[1] = OSSL_PARAM_construct_end();
    EVP_PKEY_keygen_init(c);
    EVP_PKEY_CTX_set_params(c, p);
    EVP_PKEY_generate(c, &k);
    EVP_PKEY_CTX_free(c);
    return k;
}

static void m_pub(const char* alg, const uint8_t* seed, size_t sn, uint8_t* pub, size_t pn)
{
    EVP_PKEY* k = m_seeded(alg, seed, sn);
    size_t got = 0;
    CHECK(k && EVP_PKEY_get_octet_string_param(k, OSSL_PKEY_PARAM_PUB_KEY, pub, pn, &got) == 1 && got == pn, "model %s public key", alg);
    EVP_PKEY_free(k);
}

static void m_encap(const uint8_t pub[DYN_KEM_PUB], uint8_t ct[DYN_KEM_CT], uint8_t ss[32])
{
    EVP_PKEY* k = EVP_PKEY_new_raw_public_key_ex(NULL, "ML-KEM-768", NULL, pub, DYN_KEM_PUB);
    EVP_PKEY_CTX* c = EVP_PKEY_CTX_new_from_pkey(NULL, k, NULL);
    size_t cn = DYN_KEM_CT, sn = 32;
    CHECK(c && EVP_PKEY_encapsulate_init(c, NULL) == 1 && EVP_PKEY_encapsulate(c, ct, &cn, ss, &sn) == 1, "model encapsulate");
    EVP_PKEY_CTX_free(c);
    EVP_PKEY_free(k);
}

static void m_decap(const uint8_t seed[DYN_KEM_SEED], const uint8_t ct[DYN_KEM_CT], uint8_t ss[32])
{
    EVP_PKEY* k = m_seeded("ML-KEM-768", seed, DYN_KEM_SEED);
    EVP_PKEY_CTX* c = EVP_PKEY_CTX_new_from_pkey(NULL, k, NULL);
    size_t sn = 32;
    CHECK(c && EVP_PKEY_decapsulate_init(c, NULL) == 1 && EVP_PKEY_decapsulate(c, ss, &sn, ct, DYN_KEM_CT) == 1, "model decapsulate");
    EVP_PKEY_CTX_free(c);
    EVP_PKEY_free(k);
}

static int m_dsa(int sign, const uint8_t* key, const char* context, const uint8_t* msg, size_t n, uint8_t* sig)
{
    OSSL_PARAM p[2];
    size_t sn = DYN_DSA_SIG;
    EVP_PKEY* k = sign ? m_seeded("ML-DSA-65", key, DYN_DSA_SEED) : EVP_PKEY_new_raw_public_key_ex(NULL, "ML-DSA-65", NULL, key, DYN_DSA_PUB);
    EVP_SIGNATURE* a = EVP_SIGNATURE_fetch(NULL, "ML-DSA-65", NULL);
    EVP_PKEY_CTX* c = EVP_PKEY_CTX_new_from_pkey(NULL, k, NULL);
    int ok;
    p[0] = OSSL_PARAM_construct_octet_string("context-string", (void*)(uintptr_t)context, strlen(context));
    p[1] = OSSL_PARAM_construct_end();
#if OPENSSL_VERSION_NUMBER >= 0x30500000L
    if (sign)
        ok = EVP_PKEY_sign_message_init(c, a, p) == 1 && EVP_PKEY_sign(c, sig, &sn, msg, n) == 1;
    else
        ok = EVP_PKEY_verify_message_init(c, a, p) == 1 && EVP_PKEY_verify(c, sig, DYN_DSA_SIG, msg, n) == 1;
#else
    (void)sn;
    (void)msg;
    (void)n;
    (void)sig;
    ok = 0;
#endif
    EVP_PKEY_CTX_free(c);
    EVP_SIGNATURE_free(a);
    EVP_PKEY_free(k);
    return ok ? 0 : -1;
}

static void m_hash(uint8_t out[32], const uint8_t* d, size_t n)
{
    o_hash(out, d, n, NULL, 0);
}

static void m_fp(const mk_keys_t* k, uint8_t fp[32])
{
    uint8_t b[15 + 96];
    memcpy(b, "dyna-mesh-id-v1", 15);
    memcpy(b + 15, k->x_pub, 32);
    m_hash(b + 47, k->kem_pub, DYN_KEM_PUB);
    m_hash(b + 79, k->dsa_pub, DYN_DSA_PUB);
    m_hash(fp, b, sizeof b);
}

/* an identity built by the model alone, so its keys do not depend on mk_identity_new */
static void m_identity(fk_rng_t* r, mk_identity_t* id)
{
    keypair(r, id->x_priv, id->pub.x_pub);
    fk_bytes(r, id->kem_seed, DYN_KEM_SEED);
    fk_bytes(r, id->dsa_seed, DYN_DSA_SEED);
    m_pub("ML-KEM-768", id->kem_seed, DYN_KEM_SEED, id->pub.kem_pub, DYN_KEM_PUB);
    m_pub("ML-DSA-65", id->dsa_seed, DYN_DSA_SEED, id->pub.dsa_pub, DYN_DSA_PUB);
}

static void m_dh(ss_t* s, const uint8_t priv[32], const uint8_t pub[32], int low)
{
    uint8_t dh[32] = { 0 };
    if (!low)
        o_x25519(dh, priv, pub);
    ref_mixkey(s, dh, 32);
}

static void m_start(ss_t* s, const mk_keys_t* resp, const uint8_t* bind, size_t bind_n)
{
    static const char nm[] = "Noise_IKhfs+pqIK_25519+MLKEM768_ChaChaPoly_BLAKE2s";
    uint8_t pro[19 + MK_BIND_MAX];
    memset(s, 0, sizeof *s);
    o_hash(s->h, (const uint8_t*)nm, strlen(nm), NULL, 0);
    memcpy(s->ck, s->h, 32);
    memcpy(pro, "dyna-mesh-control", 18);
    pro[18] = 2;
    if (bind_n)
        memcpy(pro + 19, bind, bind_n);
    ref_mixhash(s, pro, 19 + bind_n);
    ref_mixhash(s, resp->x_pub, 32);
    ref_mixhash(s, resp->kem_pub, DYN_KEM_PUB);
}

typedef struct {
    ss_t s;
    uint8_t e[32], e_pub[32], e_kem[DYN_KEM_SEED], k1[32], k2[32], hh[32];
} mi_t;

static void m_split(mi_t* m)
{
    ref_hkdf(m->s.ck, (const uint8_t*)"", 0, m->k1, m->k2);
    memcpy(m->hh, m->s.h, 32);
}

/* lowe / lows name a low-order point to send as e or s; the DH output it forces is all zeros */
static void m_write1(mi_t* m, fk_rng_t* r, const mk_identity_t* me, const mk_keys_t* resp, const uint8_t* bind, size_t bn, const uint8_t* lowe, const uint8_t* lows, uint8_t out[MK_HS1_LEN])
{
    uint8_t* p = out;
    uint8_t ss[32], ekem[DYN_KEM_PUB], st[32 + DYN_KEM_PUB];
    keypair(r, m->e, m->e_pub);
    if (lowe)
        memcpy(m->e_pub, lowe, 32);
    fk_bytes(r, m->e_kem, DYN_KEM_SEED);
    m_pub("ML-KEM-768", m->e_kem, DYN_KEM_SEED, ekem, DYN_KEM_PUB);
    m_start(&m->s, resp, bind, bn);
    p[0] = 0;
    p[1] = 2;
    p += 2;
    m_encap(resp->kem_pub, p, ss);
    ref_mixhash(&m->s, p, DYN_KEM_CT);
    ref_mixkey(&m->s, ss, 32);
    p += DYN_KEM_CT;
    memcpy(p, m->e_pub, 32);
    ref_mixhash(&m->s, m->e_pub, 32);
    p += 32;
    m_dh(&m->s, m->e, resp->x_pub, lowe != NULL);
    p += ref_enc(&m->s, ekem, DYN_KEM_PUB, p);
    memcpy(st, lows ? lows : me->pub.x_pub, 32);
    memcpy(st + 32, me->pub.kem_pub, DYN_KEM_PUB);
    p += ref_enc(&m->s, st, sizeof st, p);
    m_dh(&m->s, me->x_priv, resp->x_pub, lows != NULL);
    ref_enc(&m->s, (const uint8_t*)"", 0, p);
}

static int m_read2(mi_t* m, const mk_identity_t* me, const uint8_t in[MK_HS2_LEN])
{
    uint8_t ct[DYN_KEM_CT], ss[32], re[32], none[1];
    const uint8_t* p = in;
    memcpy(re, p, 32);
    ref_mixhash(&m->s, re, 32);
    p += 32;
    m_dh(&m->s, m->e, re, 0);
    if (ref_dec(&m->s, p, DYN_KEM_CT + 16, ct))
        return -1;
    m_decap(m->e_kem, ct, ss);
    ref_mixkey(&m->s, ss, 32);
    p += DYN_KEM_CT + 16;
    if (ref_dec(&m->s, p, DYN_KEM_CT + 16, ct))
        return -1;
    m_decap(me->kem_seed, ct, ss);
    ref_mixkey(&m->s, ss, 32);
    p += DYN_KEM_CT + 16;
    m_dh(&m->s, me->x_priv, re, 0);
    if (ref_dec(&m->s, p, 16, none))
        return -1;
    m_split(m);
    return 0;
}

/* the model as responder; peer receives the initiator keys it learned (dsa_pub is left alone) */
static int m_read1(mi_t* m, const mk_identity_t* me, const uint8_t* bind, size_t bn, const uint8_t in[MK_HS1_LEN], mk_keys_t* peer, uint8_t re[32], uint8_t re_kem[DYN_KEM_PUB])
{
    uint8_t ss[32], st[32 + DYN_KEM_PUB], none[1];
    const uint8_t* p = in + 2;
    if (in[0] != 0 || in[1] != 2)
        return -1;
    m_start(&m->s, &me->pub, bind, bn);
    m_decap(me->kem_seed, p, ss);
    ref_mixhash(&m->s, p, DYN_KEM_CT);
    ref_mixkey(&m->s, ss, 32);
    p += DYN_KEM_CT;
    memcpy(re, p, 32);
    ref_mixhash(&m->s, re, 32);
    p += 32;
    m_dh(&m->s, me->x_priv, re, 0);
    if (ref_dec(&m->s, p, DYN_KEM_PUB + 16, re_kem))
        return -1;
    p += DYN_KEM_PUB + 16;
    if (ref_dec(&m->s, p, sizeof st + 16, st))
        return -1;
    memcpy(peer->x_pub, st, 32);
    memcpy(peer->kem_pub, st + 32, DYN_KEM_PUB);
    p += sizeof st + 16;
    m_dh(&m->s, me->x_priv, peer->x_pub, 0);
    return ref_dec(&m->s, p, 16, none);
}

static void m_write2(mi_t* m, fk_rng_t* r, const mk_keys_t* peer, const uint8_t re[32], const uint8_t re_kem[DYN_KEM_PUB], const uint8_t* lowe, uint8_t out[MK_HS2_LEN])
{
    uint8_t ct[DYN_KEM_CT], ss[32];
    uint8_t* p = out;
    keypair(r, m->e, m->e_pub);
    if (lowe)
        memcpy(m->e_pub, lowe, 32);
    memcpy(p, m->e_pub, 32);
    ref_mixhash(&m->s, m->e_pub, 32);
    p += 32;
    m_dh(&m->s, m->e, re, lowe != NULL);
    m_encap(re_kem, ct, ss);
    p += ref_enc(&m->s, ct, sizeof ct, p);
    ref_mixkey(&m->s, ss, 32);
    m_encap(peer->kem_pub, ct, ss);
    p += ref_enc(&m->s, ct, sizeof ct, p);
    ref_mixkey(&m->s, ss, 32);
    m_dh(&m->s, m->e, peer->x_pub, lowe != NULL);
    ref_enc(&m->s, (const uint8_t*)"", 0, p);
    m_split(m);
}

static void m_box_key(const mk_keys_t* from, const mk_keys_t* to, const uint8_t* head, const uint8_t dh_e[32], const uint8_t dh_s[32], const uint8_t ss[32], uint8_t k[32], uint8_t t[32])
{
    uint8_t b[16 + 64 + 32 + DYN_KEM_CT], ikm[96], k2[32];
    memcpy(b, "dyna-mesh-box-v2", 16);
    m_fp(from, b + 16);
    m_fp(to, b + 48);
    memcpy(b + 80, head, 32 + DYN_KEM_CT);
    m_hash(t, b, sizeof b);
    memcpy(ikm, dh_e, 32);
    memcpy(ikm + 32, dh_s, 32);
    memcpy(ikm + 64, ss, 32);
    ref_hkdf(t, ikm, sizeof ikm, k, k2);
}

static int m_box_open(const mk_identity_t* me, const mk_keys_t* from, const uint8_t* in, size_t n, uint8_t* out)
{
    uint8_t ss[32], dh_e[32], dh_s[32], k[32], m[64], sig[DYN_DSA_SIG];
    const uint8_t* body = in + 32 + DYN_KEM_CT;
    size_t bn = n - 32 - DYN_KEM_CT - DYN_DSA_SIG;
    m_decap(me->kem_seed, in + 32, ss);
    o_x25519(dh_e, me->x_priv, in);
    o_x25519(dh_s, me->x_priv, from->x_pub);
    m_box_key(from, &me->pub, in, dh_e, dh_s, ss, k, m);
    m_hash(m + 32, body, bn);
    memcpy(sig, body + bn, DYN_DSA_SIG);
    if (m_dsa(0, from->dsa_pub, MK_CTX_BOX, m, sizeof m, sig))
        return -1;
    return o_open(k, 0, body, bn, m, 32, out);
}

/* lowe: a low-order ephemeral whose DH is all zeros, signed correctly, so only the zero check can refuse it */
static void m_box_seal(fk_rng_t* r, const mk_identity_t* me, const mk_keys_t* to, const uint8_t* pt, size_t n, const uint8_t* lowe, uint8_t* out)
{
    uint8_t e[32], ss[32], dh_e[32] = { 0 }, dh_s[32], k[32], m[64];
    uint8_t* body = out + 32 + DYN_KEM_CT;
    keypair(r, e, out);
    if (lowe)
        memcpy(out, lowe, 32);
    else
        o_x25519(dh_e, e, to->x_pub);
    m_encap(to->kem_pub, out + 32, ss);
    o_x25519(dh_s, me->x_priv, to->x_pub);
    m_box_key(&me->pub, to, out, dh_e, dh_s, ss, k, m);
    o_seal(k, 0, pt, n, m, 32, body);
    m_hash(m + 32, body, n + 16);
    m_dsa(1, me->dsa_seed, MK_CTX_BOX, m, sizeof m, body + n + 16);
}

static void t_primitives(void)
{
    fk_rng_t r = fk_stream("prims");
    unsigned long it, N = fk_iters(200);
    for (it = 0; it < N; it++) {
        uint8_t k[32], ad[96], in[200], o1[216], o2[216], a[32], ap[32], b[32], bp[32];
        size_t n = fk_size(&r, 200), an = fk_below(&r, 97);
        uint64_t ctr = fk_next(&r);
        fk_bytes(&r, k, 32);
        fk_bytes(&r, ad, an);
        fk_bytes(&r, in, n);
        wg_hash2(o1, in, n, ad, an);
        o_hash(o2, in, n, ad, an);
        CHECK(!memcmp(o1, o2, 32), "blake2s != openssl n=%zu an=%zu", n, an);
        wg_hmac(o1, k, 32, in, n);
        o_hmac(o2, k, 32, in, n);
        CHECK(!memcmp(o1, o2, 32), "hmac != openssl n=%zu", n);
        CHECK(wg_aead_seal(k, ctr, in, n, ad, an, o1) == 0 && o_seal(k, ctr, in, n, ad, an, o2) == 0 && !memcmp(o1, o2, n + 16), "aead != openssl n=%zu", n);
        keypair(&r, a, ap);
        keypair(&r, b, bp);
        CHECK(wg_x25519_pub(o1, a) == 0 && !memcmp(o1, ap, 32), "x25519 public key");
        CHECK(wg_x25519(o1, a, bp) == 0 && wg_x25519(o2, b, ap) == 0 && !memcmp(o1, o2, 32), "x25519 agreement");
    }
}

typedef struct {
    mk_identity_t c, s;
    mk_session_t ci, sr;
    uint8_t m1[MK_HS1_LEN], m2[MK_HS2_LEN];
} pair_t;

/* a full handshake plus the first message that confirms the responder session */
static int shake(pair_t* p, const uint8_t* bind, size_t bn)
{
    mk_hs_t hi, hr;
    uint8_t c[16], out[1];
    if (mk_noise_init_write1(&hi, &p->c, &p->s.pub, bind, bn, p->m1) || mk_noise_resp_read1(&hr, &p->s, bind, bn, p->m1, MK_HS1_LEN)
        || mk_noise_resp_write2(&hr, p->m2, &p->sr) || mk_noise_init_read2(&hi, p->m2, MK_HS2_LEN, &p->ci))
        return -1;
    return mk_session_seal(&p->ci, out, 0, c) || mk_session_open(&p->sr, c, 16, out) ? -1 : 0;
}

static void t_diff_model(void)
{
    fk_rng_t r = fk_stream("diff");
    unsigned long it, N = fk_iters(25);
    static pair_t p;
    for (it = 0; it < N; it++) {
        uint8_t bind[MK_BIND_MAX], re[32], re_kem[DYN_KEM_PUB], n1[MK_HS1_LEN], n2[MK_HS2_LEN], pt[100], c1[116], mc1[116];
        size_t bn = it % 4 == 0 ? 0 : it % 4 == 1 ? MK_BIND_MAX : fk_below(&r, MK_BIND_MAX + 1);
        mk_hs_t hi, hr;
        mk_session_t s1, s2;
        mk_keys_t peer;
        mi_t m;
        m_identity(&r, &p.c);
        m_identity(&r, &p.s);
        fk_bytes(&r, bind, sizeof bind);
        fk_bytes(&r, pt, sizeof pt);
        CHECK(mk_noise_init_write1(&hi, &p.c, &p.s.pub, bind, bn, p.m1) == 0, "write1");
        CHECK(m_read1(&m, &p.s, bind, bn, p.m1, &peer, re, re_kem) == 0, "the model responder rejects the core's msg1");
        CHECK(!memcmp(peer.x_pub, p.c.pub.x_pub, 32) && !memcmp(peer.kem_pub, p.c.pub.kem_pub, DYN_KEM_PUB), "msg1 carries the initiator keys");
        m_write2(&m, &r, &peer, re, re_kem, NULL, n2);
        CHECK(mk_noise_init_read2(&hi, n2, MK_HS2_LEN, &s1) == 0, "core initiator rejects the model's msg2");
        CHECK(!memcmp(s1.send, m.k1, 32) && !memcmp(s1.recv, m.k2, 32) && !memcmp(s1.hh, m.hh, 32) && s1.confirmed == 1, "initiator split != model");
        CHECK(mk_session_seal(&s1, pt, sizeof pt, c1) == 0, "seal");
        o_seal(m.k1, 0, pt, sizeof pt, NULL, 0, mc1);
        CHECK(!memcmp(c1, mc1, sizeof c1), "transport ciphertext != model");
        m_write1(&m, &r, &p.c, &p.s.pub, bind, bn, NULL, NULL, n1);
        CHECK(mk_noise_resp_read1(&hr, &p.s, bind, bn, n1, MK_HS1_LEN) == 0, "core responder rejects the model's msg1");
        CHECK(mk_noise_resp_write2(&hr, p.m2, &s2) == 0, "write2");
        CHECK(m_read2(&m, &p.c, p.m2) == 0, "the model initiator rejects the core's msg2");
        CHECK(!memcmp(s2.recv, m.k1, 32) && !memcmp(s2.send, m.k2, 32) && !memcmp(s2.hh, m.hh, 32) && s2.confirmed == 0, "responder split != model");
        CHECK(!memcmp(s2.peer, p.c.pub.x_pub, 32), "peer key");
    }
}

static void t_identity(void)
{
    static mk_identity_t a, b;
    uint8_t pub[32], kp[DYN_KEM_PUB], dp[DYN_DSA_PUB], f1[32], f2[32], ff[DYN_KEM_PUB], ct[DYN_KEM_CT], ss[32];
    CHECK(mk_identity_new(&a) == 0 && mk_identity_new(&b) == 0, "identity");
    CHECK(memcmp(a.x_priv, b.x_priv, 32) && memcmp(a.kem_seed, b.kem_seed, DYN_KEM_SEED) && memcmp(a.dsa_seed, b.dsa_seed, DYN_DSA_SEED), "identities are random");
    o_pub(pub, a.x_priv);
    m_pub("ML-KEM-768", a.kem_seed, DYN_KEM_SEED, kp, DYN_KEM_PUB);
    m_pub("ML-DSA-65", a.dsa_seed, DYN_DSA_SEED, dp, DYN_DSA_PUB);
    CHECK(!memcmp(pub, a.pub.x_pub, 32) && !memcmp(kp, a.pub.kem_pub, DYN_KEM_PUB) && !memcmp(dp, a.pub.dsa_pub, DYN_DSA_PUB), "public halves");
    mk_keys_fp(&a.pub, f1);
    m_fp(&a.pub, f2);
    CHECK(!memcmp(f1, f2, 32), "fingerprint != model");
    memset(ff, 0xff, sizeof ff);
    CHECK(dyn_kem_encap(ff, ct, ss) != 0, "an encapsulation key failing the FIPS 203 modulus check is refused");
    mk_identity_wipe(&a);
    CHECK(mk_key_zero(a.x_priv) && mk_key_zero(a.dsa_seed), "wipe");
}

/* a peer that broke one of the two assumptions holds the true public keys and only one kind of secret */
static void t_half(void)
{
    fk_rng_t r = fk_stream("half");
    static pair_t p;
    static mk_identity_t bad, other;
    mk_hs_t hi, hr;
    uint8_t c[64], out[64];
    m_identity(&r, &p.c);
    m_identity(&r, &p.s);
    m_identity(&r, &other);
    CHECK(shake(&p, NULL, 0) == 0, "honest");

    CHECK(mk_noise_init_write1(&hi, &p.c, &p.s.pub, NULL, 0, p.m1) == 0, "w1");
    bad = p.s;
    memcpy(bad.kem_seed, other.kem_seed, DYN_KEM_SEED);
    CHECK(mk_noise_resp_read1(&hr, &bad, NULL, 0, p.m1, MK_HS1_LEN) != 0, "server with only the X25519 key");
    bad = p.s;
    memcpy(bad.x_priv, other.x_priv, 32);
    CHECK(mk_noise_resp_read1(&hr, &bad, NULL, 0, p.m1, MK_HS1_LEN) != 0, "server with only the ML-KEM key");

    bad = p.c;
    memcpy(bad.x_priv, other.x_priv, 32);
    CHECK(mk_noise_init_write1(&hi, &bad, &p.s.pub, NULL, 0, p.m1) == 0 && mk_noise_resp_read1(&hr, &p.s, NULL, 0, p.m1, MK_HS1_LEN) != 0, "client with only the ML-KEM key");

    bad = p.c;
    memcpy(bad.kem_seed, other.kem_seed, DYN_KEM_SEED);
    CHECK(mk_noise_init_write1(&hi, &bad, &p.s.pub, NULL, 0, p.m1) == 0 && mk_noise_resp_read1(&hr, &p.s, NULL, 0, p.m1, MK_HS1_LEN) == 0, "msg1 cannot prove the client KEM key");
    CHECK(mk_noise_resp_write2(&hr, p.m2, &p.sr) == 0, "w2");
    CHECK(mk_noise_init_read2(&hi, p.m2, MK_HS2_LEN, &p.ci) != 0, "client with only the X25519 key derives the session");
    CHECK(!p.sr.confirmed && mk_session_seal(&p.sr, c, 0, out) != 0, "unconfirmed responder sealed");
}

static void t_auth(void)
{
    fk_rng_t r = fk_stream("auth");
    static pair_t p, q;
    static mk_identity_t other;
    static uint8_t sig[DYN_DSA_SIG];
    mk_hs_t hi, hr;
    mk_auth_t a;
    uint8_t c[16], out[1], fp[32], bind[MK_ROTATE_BIND], bind2[MK_ROTATE_BIND];
    m_identity(&r, &p.c);
    m_identity(&r, &p.s);
    m_identity(&r, &other);
    CHECK(mk_noise_init_write1(&hi, &p.c, &p.s.pub, NULL, 0, p.m1) == 0 && mk_noise_resp_read1(&hr, &p.s, NULL, 0, p.m1, MK_HS1_LEN) == 0
            && mk_noise_resp_write2(&hr, p.m2, &p.sr) == 0 && mk_noise_init_read2(&hi, p.m2, MK_HS2_LEN, &p.ci) == 0,
        "handshake");
    CHECK(mk_auth_prove(&p.ci, MK_CTX_REGISTER, &p.c, sig) == 0, "prove");
    CHECK(mk_auth_check(&p.sr, MK_CTX_REGISTER, p.c.pub.dsa_pub, sig, &a) != 0 && !a.ok, "a proof counted before the peer was confirmed");
    CHECK(mk_session_seal(&p.ci, out, 0, c) == 0 && mk_session_open(&p.sr, c, 16, out) == 0 && p.sr.confirmed, "confirm");
    CHECK(mk_auth_check(&p.sr, MK_CTX_REGISTER, p.c.pub.dsa_pub, sig, &a) == 0 && a.ok, "check");
    m_fp(&p.c.pub, fp);
    CHECK(!memcmp(a.x_pub, p.c.pub.x_pub, 32) && !memcmp(a.fp, fp, 32), "auth fingerprint covers all three keys");
    CHECK(mk_auth_check(&p.sr, MK_CTX_ROTATE, p.c.pub.dsa_pub, sig, &a) != 0, "context not bound");
    CHECK(mk_auth_check(&p.sr, MK_CTX_REGISTER, other.pub.dsa_pub, sig, &a) != 0, "another signing key");
    sig[100] ^= 1;
    CHECK(mk_auth_check(&p.sr, MK_CTX_REGISTER, p.c.pub.dsa_pub, sig, &a) != 0, "flipped signature");
    sig[100] ^= 1;
    q.c = p.c;
    q.s = p.s;
    CHECK(shake(&q, NULL, 0) == 0 && mk_auth_check(&q.sr, MK_CTX_REGISTER, p.c.pub.dsa_pub, sig, &a) != 0, "proof replayed into another session");

    m_fp(&p.c.pub, fp);
    mk_rotate_bind(&p.ci, fp, bind);
    mk_rotate_bind(&q.ci, fp, bind2);
    CHECK(!memcmp(bind, fp, 32) && !memcmp(bind + 32, p.sr.hh, 32) && memcmp(bind, bind2, 32 * 2), "rotate binding");
    CHECK(mk_noise_init_write1(&hi, &other, &p.s.pub, bind, sizeof bind, q.m1) == 0, "rotate msg1");
    CHECK(mk_noise_resp_read1(&hr, &p.s, bind2, sizeof bind2, q.m1, MK_HS1_LEN) != 0, "rotation replayed into another session");
    CHECK(mk_noise_resp_read1(&hr, &p.s, NULL, 0, q.m1, MK_HS1_LEN) != 0, "rotation accepted as a login");
    CHECK(mk_noise_init_write1(&hi, &other, &p.s.pub, bind, MK_BIND_MAX + 1, q.m1) != 0, "binding too long");
}

static void t_session(void)
{
    fk_rng_t r = fk_stream("session");
    static pair_t p;
    mk_session_t si, sr;
    unsigned long it, N = fk_iters(2000);
    m_identity(&r, &p.c);
    m_identity(&r, &p.s);
    CHECK(shake(&p, NULL, 0) == 0, "handshake");
    si = p.ci;
    sr = p.sr;
    CHECK(memcmp(si.send, si.recv, 32) != 0, "directions share a key");
    for (it = 0; it < N; it++) {
        uint8_t pt[1600], ct[1616], out[1600];
        size_t n = fk_size(&r, 1500);
        int dir = fk_chance(&r, 50);
        mk_session_t *a = dir ? &si : &sr, *b = dir ? &sr : &si;
        uint8_t ct2[1616];
        fk_bytes(&r, pt, n);
        CHECK(mk_session_seal(a, pt, n, ct) == 0, "seal %zu", n);
        if (n) {
            memcpy(ct2, ct, n + 16);
            ct2[fk_below(&r, (uint32_t)n + 16)] ^= (uint8_t)(1u << fk_below(&r, 8));
            CHECK(mk_session_open(b, ct2, n + 16, out) != 0, "tampered transport accepted");
        }
        CHECK(mk_session_open(b, ct, n + 16, out) == 0 && !memcmp(out, pt, n), "open %zu", n);
        CHECK(mk_session_open(b, ct, n + 16, out) != 0, "replay accepted");
    }
    {
        uint8_t c0[32], c1[32], out[16], z[1] = { 0 };
        mk_session_t s = si, t = sr;
        mk_session_seal(&s, z, 0, c0);
        mk_session_seal(&s, z, 0, c1);
        CHECK(mk_session_open(&t, c1, 16, out) != 0, "reorder accepted");
        CHECK(mk_session_open(&t, c0, 16, out) == 0 && mk_session_open(&t, c1, 16, out) == 0, "in-order after failed reorder");
        s.send_n = MK_SESSION_MAX_MSGS;
        CHECK(mk_session_seal(&s, z, 0, c0) != 0, "counter exhaustion seals");
        CHECK(mk_session_open(&t, c0, 15, out) != 0, "short ciphertext");
        mk_session_wipe(&s);
        CHECK(mk_session_seal(&s, z, 0, c0) != 0, "wiped session seals");
    }
}

/* every strictly shorter input and one byte more, each in a buffer of exactly that size */
static void cut_all(const uint8_t* msg, size_t n, int (*refuses)(const uint8_t*, size_t, void*), void* ud, const char* what)
{
    size_t i;
    for (i = 0; i <= n + 1; i++) {
        uint8_t* b;
        if (i == n)
            continue;
        b = malloc(i ? i : 1);
        if (!b) {
            CHECK(0, "out of memory");
            return;
        }
        if (i)
            memcpy(b, msg, i < n ? i : n);
        if (i > n)
            b[n] = 0;
        CHECK(refuses(b, i, ud), "%s of length %zu accepted", what, i);
        free(b);
    }
}

typedef struct {
    const mk_identity_t* me;
    const mk_keys_t* from;
    mk_hs_t hs;
} cut_t;

static int no_read1(const uint8_t* b, size_t n, void* ud)
{
    mk_hs_t h;
    return mk_noise_resp_read1(&h, ((cut_t*)ud)->me, NULL, 0, b, n) != 0;
}

static int no_read2(const uint8_t* b, size_t n, void* ud)
{
    mk_hs_t h = ((cut_t*)ud)->hs;
    mk_session_t s;
    return mk_noise_init_read2(&h, b, n, &s) != 0;
}

static int no_open(const uint8_t* b, size_t n, void* ud)
{
    uint8_t out[128];
    return mk_box_open(((cut_t*)ud)->me, ((cut_t*)ud)->from, b, n, out) != 0;
}

static void t_tamper(void)
{
    fk_rng_t r = fk_stream("tamper");
    static pair_t p;
    static uint8_t bad[MK_HS1_LEN + 1], n2[MK_HS2_LEN];
    static cut_t c;
    mk_hs_t hi, hr, h;
    mk_session_t s;
    size_t i;
    m_identity(&r, &p.c);
    m_identity(&r, &p.s);
    CHECK(mk_noise_init_write1(&hi, &p.c, &p.s.pub, NULL, 0, p.m1) == 0, "w1");
    for (i = 0; i < MK_HS1_LEN; i++) {
        memcpy(bad, p.m1, MK_HS1_LEN);
        bad[i] ^= (uint8_t)(1u << fk_below(&r, 8));
        CHECK(mk_noise_resp_read1(&h, &p.s, NULL, 0, bad, MK_HS1_LEN) != 0, "msg1 flip byte %zu accepted", i);
    }
    c.me = &p.s;
    cut_all(p.m1, MK_HS1_LEN, no_read1, &c, "msg1");
    CHECK(mk_noise_resp_read1(&hr, &p.s, NULL, 0, p.m1, MK_HS1_LEN) == 0 && mk_noise_resp_write2(&hr, p.m2, &s) == 0, "w2");
    for (i = 0; i < MK_HS2_LEN; i++) {
        h = hi;
        memcpy(n2, p.m2, MK_HS2_LEN);
        n2[i] ^= (uint8_t)(1u << fk_below(&r, 8));
        CHECK(mk_noise_init_read2(&h, n2, MK_HS2_LEN, &s) != 0, "msg2 flip byte %zu accepted", i);
    }
    c.hs = hi;
    cut_all(p.m2, MK_HS2_LEN, no_read2, &c, "msg2");
    h = hi;
    CHECK(mk_noise_init_read2(&h, p.m2, MK_HS2_LEN, &s) == 0, "the genuine msg2 after all that");

    /* downgrade: an older or newer version byte, and the classical 98 and 48 byte messages of version 1 */
    for (i = 0; i < 4; i++) {
        static const uint8_t ver[4][2] = { { 0, 1 }, { 0, 3 }, { 1, 2 }, { 0, 0 } };
        memcpy(bad, p.m1, MK_HS1_LEN);
        memcpy(bad, ver[i], 2);
        CHECK(mk_noise_resp_read1(&h, &p.s, NULL, 0, bad, MK_HS1_LEN) != 0, "version %u.%u accepted", ver[i][0], ver[i][1]);
    }
    memset(bad, 0, 98);
    bad[1] = 1;
    o_pub(bad + 2, p.c.x_priv);
    CHECK(mk_noise_resp_read1(&h, &p.s, NULL, 0, bad, 98) != 0, "version 1 msg1 accepted");
    h = hi;
    CHECK(mk_noise_init_read2(&h, bad, 48, &s) != 0, "version 1 msg2 accepted");
}

static void t_box(void)
{
    fk_rng_t r = fk_stream("box");
    static mk_identity_t a, b, third, bad;
    static uint8_t pt[MK_SIGNAL_PT_MAX], ct[MK_SIGNAL_MAX], ct2[MK_SIGNAL_MAX], out[MK_SIGNAL_PT_MAX];
    static cut_t c;
    unsigned long it, N = fk_iters(40);
    size_t i, n, len;
    CHECK((size_t)MK_SIGNAL_MAX == (size_t)MK_SIGNAL_PT_MAX + MK_BOX_OVERHEAD, "a full box fits one signal");
    m_identity(&r, &a);
    m_identity(&r, &b);
    m_identity(&r, &third);
    for (it = 0; it < N; it++) {
        n = it == 0 ? 0 : it == 1 ? MK_SIGNAL_PT_MAX : fk_size(&r, MK_SIGNAL_PT_MAX);
        len = n + MK_BOX_OVERHEAD;
        fk_bytes(&r, pt, n);
        CHECK(mk_box_seal(&a, &b.pub, pt, n, ct) == 0, "box seal");
        CHECK(m_box_open(&b, &a.pub, ct, len, out) == 0 && !memcmp(out, pt, n), "the model cannot open the core's box");
        CHECK(mk_box_open(&b, &a.pub, ct, len, out) == 0 && !memcmp(out, pt, n), "box open");
        CHECK(mk_box_seal(&a, &b.pub, pt, n, ct2) == 0 && memcmp(ct, ct2, len) != 0, "same box twice");
        m_box_seal(&r, &a, &b.pub, pt, n, NULL, ct2);
        CHECK(mk_box_open(&b, &a.pub, ct2, len, out) == 0 && !memcmp(out, pt, n), "the core cannot open the model's box");
    }
    n = 64;
    len = n + MK_BOX_OVERHEAD;
    fk_bytes(&r, pt, n);
    CHECK(mk_box_seal(&a, &b.pub, pt, n, ct) == 0, "box seal");
    CHECK(mk_box_open(&b, &third.pub, ct, len, out) != 0, "opened under another sender");
    CHECK(mk_box_open(&third, &a.pub, ct, len, out) != 0, "opened by a third party");
    CHECK(mk_box_open(&a, &b.pub, ct, len, out) != 0, "reflected box opened");
    bad = b;
    memcpy(bad.kem_seed, third.kem_seed, DYN_KEM_SEED);
    CHECK(mk_box_open(&bad, &a.pub, ct, len, out) != 0, "recipient with only the X25519 key");
    bad = b;
    memcpy(bad.x_priv, third.x_priv, 32);
    CHECK(mk_box_open(&bad, &a.pub, ct, len, out) != 0, "recipient with only the ML-KEM key");
    bad = a;
    memcpy(bad.dsa_seed, third.dsa_seed, DYN_DSA_SEED);
    CHECK(mk_box_seal(&bad, &b.pub, pt, n, ct2) == 0 && mk_box_open(&b, &a.pub, ct2, len, out) != 0, "forger with only the X25519 key");
    bad = a;
    memcpy(bad.x_priv, third.x_priv, 32);
    CHECK(mk_box_seal(&bad, &b.pub, pt, n, ct2) == 0 && mk_box_open(&b, &a.pub, ct2, len, out) != 0, "forger with only the ML-DSA key");
    for (i = 0; i < len; i++) {
        memcpy(ct2, ct, len);
        ct2[i] ^= (uint8_t)(1u << fk_below(&r, 8));
        CHECK(mk_box_open(&b, &a.pub, ct2, len, out) != 0, "box flip byte %zu accepted", i);
    }
    c.me = &b;
    c.from = &a.pub;
    cut_all(ct, len, no_open, &c, "box");
    memset(ct2, 0, 48);
    CHECK(mk_box_open(&b, &a.pub, ct2, 48, out) != 0, "a classical 48 byte box accepted");
}

/* RFC 7748 small-order u-coordinates (and their non-canonical forms) are refused wherever a public key enters */
static void t_loworder(void)
{
    static const char* hex[] = { "0000000000000000000000000000000000000000000000000000000000000000", "0100000000000000000000000000000000000000000000000000000000000000",
        "e0eb7a7c3b41b8ae1656e3faf19fc46ada098deb9c32b1fd866205165f49b800", "5f9c95bca3508c24b1d0b1559c83ef5b04445cc4581c8e86d8224eddd09f1157",
        "ecffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7f", "edffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7f",
        "eeffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff7f" };
    fk_rng_t r = fk_stream("loworder");
    static pair_t p;
    static mk_keys_t low_keys;
    static uint8_t box[MK_BOX_OVERHEAD + 8];
    uint8_t low[32], out[64], re[32], re_kem[DYN_KEM_PUB];
    size_t i, j;
    m_identity(&r, &p.c);
    m_identity(&r, &p.s);
    for (i = 0; i < sizeof hex / sizeof hex[0]; i++) {
        mk_hs_t h;
        mk_session_t s;
        mk_keys_t peer;
        mi_t m;
        for (j = 0; j < 32; j++) {
            unsigned v;
            sscanf(hex[i] + 2 * j, "%2x", &v);
            low[j] = (uint8_t)v;
        }
        low_keys = p.s.pub;
        memcpy(low_keys.x_pub, low, 32);
        CHECK(mk_noise_init_write1(&h, &p.c, &low_keys, NULL, 0, p.m1) != 0, "low order server key %zu", i);
        m_write1(&m, &r, &p.c, &p.s.pub, NULL, 0, low, NULL, p.m1);
        CHECK(mk_noise_resp_read1(&h, &p.s, NULL, 0, p.m1, MK_HS1_LEN) != 0, "low order ephemeral %zu", i);
        m_write1(&m, &r, &p.c, &p.s.pub, NULL, 0, NULL, low, p.m1);
        CHECK(mk_noise_resp_read1(&h, &p.s, NULL, 0, p.m1, MK_HS1_LEN) != 0, "low order initiator static %zu", i);
        CHECK(mk_noise_init_write1(&h, &p.c, &p.s.pub, NULL, 0, p.m1) == 0 && m_read1(&m, &p.s, NULL, 0, p.m1, &peer, re, re_kem) == 0, "model read1");
        m_write2(&m, &r, &peer, re, re_kem, low, p.m2);
        CHECK(mk_noise_init_read2(&h, p.m2, MK_HS2_LEN, &s) != 0, "low order responder ephemeral %zu", i);
        CHECK(mk_box_seal(&p.c, &low_keys, out, 8, box) != 0, "box to low order key %zu", i);
        m_box_seal(&r, &p.c, &p.s.pub, out, 8, low, box);
        CHECK(mk_box_open(&p.s, &p.c.pub, box, sizeof box, out) != 0, "box with low order ephemeral %zu", i);
    }
}

/* one node's control connection: the two ends of the hybrid session and what the server proved about the node */
typedef struct {
    mk_session_t c, s;
    mk_auth_t who;
} conn_t;

static uint8_t plain[MK_MSG_MAX], sealed[MK_MSG_MAX + MK_SEAL_OVERHEAD], opened[MK_MSG_MAX];

/* sends one encoded message from a to b over the session; NULL when either end refuses */
static const uint8_t* carry(mk_session_t* a, mk_session_t* b, int n)
{
    if (n <= 0 || mk_session_seal(a, plain, (size_t)n, sealed) || mk_session_open(b, sealed, (size_t)n + MK_SEAL_OVERHEAD, opened))
        return NULL;
    return opened;
}

static int login(mk_coord_t* c, const mk_identity_t* srv, const mk_identity_t* me, const uint8_t key[32], conn_t* cn, mk_registered_t* out)
{
    static uint8_t m1[MK_HS1_LEN], m2[MK_HS2_LEN];
    static mk_register_t reg, got;
    const uint8_t* m;
    mk_hs_t hi, hr;
    mk_w_t w;
    int n, code = 0;
    if (mk_noise_init_write1(&hi, me, &srv->pub, NULL, 0, m1) || mk_noise_resp_read1(&hr, srv, NULL, 0, m1, MK_HS1_LEN)
        || mk_noise_resp_write2(&hr, m2, &cn->s) || mk_noise_init_read2(&hi, m2, MK_HS2_LEN, &cn->c))
        return -1;
    memset(&reg, 0, sizeof reg);
    if (key)
        memcpy(reg.authkey, key, 32);
    memcpy(reg.dsa_pub, me->pub.dsa_pub, DYN_DSA_PUB);
    reg.name_n = 1;
    reg.name[0] = 'n';
    if (mk_auth_prove(&cn->c, MK_CTX_REGISTER, me, reg.sig))
        return -1;
    mk_w_init(&w, plain, sizeof plain);
    n = mk_enc_register(&w, &reg);
    m = carry(&cn->c, &cn->s, n);
    if (!m || mk_dec_register(m, (size_t)n, &got) || mk_auth_check(&cn->s, MK_CTX_REGISTER, got.dsa_pub, got.sig, &cn->who))
        return -1;
    return mk_coord_register(c, &cn->who, &got, 1, out, &code);
}

static void pump_view(mk_coord_t* c, uint32_t self, mk_cursor_t* cur, mk_view_t* v)
{
    static uint8_t buf[8192];
    int n;
    while ((n = mk_coord_netmap(c, self, cur, buf, sizeof buf)) > 0)
        CHECK(mk_view_apply(v, buf, (size_t)n) == 0, "netmap apply");
    CHECK(n == 0, "netmap %d", n);
}

/* the key exchange between two peers, through the codec, accepted only against the netmap fingerprint */
static int fetch_keys(const mk_view_t* v, uint32_t id, const mk_identity_t* from, mk_keys_t* out)
{
    mk_key_msg_t km;
    const mk_peer_t* p = mk_view_by_id(v, id);
    mk_w_t w;
    uint32_t want = 0;
    int n;
    mk_w_init(&w, plain, sizeof plain);
    n = mk_enc_keyreq(&w, id);
    if (!p || n <= 0 || mk_dec_keyreq(plain, (size_t)n, &want) || want != id)
        return -1;
    mk_w_init(&w, plain, sizeof plain);
    n = mk_enc_key(&w, id, from->pub.kem_pub, from->pub.dsa_pub);
    if (n <= 0 || mk_dec_key(plain, (size_t)n, &km))
        return -1;
    return mk_peer_keys(p, km.kem_pub, km.dsa_pub, out);
}

/* a new identity proves all its keys inside the old one's session: three ROTATE steps, then the coordinator moves the node */
static int rotate_flow(mk_coord_t* c, const mk_identity_t* srv, conn_t* cn, const mk_identity_t* old, const mk_identity_t* fresh, size_t* wire)
{
    static uint8_t m1[MK_HS1_LEN], m2[MK_HS2_LEN], proof[DYN_DSA_PUB + DYN_DSA_SIG], box[MK_ROT_PROOF_LEN];
    uint8_t bind[MK_ROTATE_BIND], fp[32];
    mk_session_t ic, is;
    mk_auth_t who;
    mk_rotate_t ro;
    const uint8_t* m;
    mk_hs_t hi, hr;
    mk_w_t w;
    int n;
    mk_keys_fp(&old->pub, fp);
    mk_rotate_bind(&cn->c, fp, bind);
    if (mk_noise_init_write1(&hi, fresh, &srv->pub, bind, sizeof bind, m1))
        return -1;
    mk_w_init(&w, plain, sizeof plain);
    n = mk_enc_rotate(&w, MK_ROT_HS1, m1, sizeof m1);
    *wire = (size_t)n;
    mk_rotate_bind(&cn->s, cn->who.fp, bind);
    m = carry(&cn->c, &cn->s, n);
    if (!m || mk_dec_rotate(m, (size_t)n, &ro) || ro.step != MK_ROT_HS1 || mk_noise_resp_read1(&hr, srv, bind, sizeof bind, ro.data, ro.n)
        || mk_noise_resp_write2(&hr, m2, &is))
        return -1;
    mk_w_init(&w, plain, sizeof plain);
    n = mk_enc_rotate(&w, MK_ROT_HS2, m2, sizeof m2);
    *wire += (size_t)n;
    m = carry(&cn->s, &cn->c, n);
    if (!m || mk_dec_rotate(m, (size_t)n, &ro) || ro.step != MK_ROT_HS2 || mk_noise_init_read2(&hi, ro.data, ro.n, &ic))
        return -1;
    memcpy(proof, fresh->pub.dsa_pub, DYN_DSA_PUB);
    if (mk_auth_prove(&ic, MK_CTX_ROTATE, fresh, proof + DYN_DSA_PUB) || mk_session_seal(&ic, proof, sizeof proof, box))
        return -1;
    mk_w_init(&w, plain, sizeof plain);
    n = mk_enc_rotate(&w, MK_ROT_PROOF, box, sizeof box);
    *wire += (size_t)n;
    m = carry(&cn->c, &cn->s, n);
    if (!m || mk_dec_rotate(m, (size_t)n, &ro) || ro.step != MK_ROT_PROOF || mk_session_open(&is, ro.data, ro.n, proof)
        || mk_auth_check(&is, MK_CTX_ROTATE, proof, proof + DYN_DSA_PUB, &who))
        return -1;
    return mk_coord_rotate(c, &cn->who, &who);
}

static void t_flow(void)
{
    static mk_identity_t srv, a, b, a2, imp;
    static mk_keys_t ak, bk, stale;
    static uint8_t signal[MK_SIGNAL_MAX], got[MK_SIGNAL_PT_MAX], key[32] = { 4 };
    static const uint8_t hello[] = "candidates";
    mk_coord_cfg_t cfg = { "mesh", 0, 0, 0, 1 };
    mk_coord_t* c = mk_coord_new(&cfg);
    static conn_t ca, cb, again;
    mk_registered_t ra, rb, rc;
    mk_cursor_t cur;
    mk_signal_t sg;
    mk_view_t* v = mk_view_new(NULL, NULL);
    const mk_peer_t* p;
    mk_w_t w;
    size_t wire = 0, len = sizeof hello + MK_BOX_OVERHEAD;
    int n;
    fk_stream("flow");
    CHECK(c && v && !mk_identity_new(&srv) && !mk_identity_new(&a) && !mk_identity_new(&b) && !mk_identity_new(&a2), "setup");
    CHECK(mk_coord_authkey_add(c, key, "alice", NULL, 0, 1, 0, 0) == 0, "auth key");
    CHECK(login(c, &srv, &a, key, &ca, &ra) == 0 && login(c, &srv, &b, key, &cb, &rb) == 0, "login");
    mk_cursor_init(&cur);
    pump_view(c, rb.id, &cur, v);
    CHECK(fetch_keys(v, ra.id, &a, &ak) == 0, "keys of a");
    CHECK(fetch_keys(v, ra.id, &b, &stale) != 0, "another node's keys accepted under this id");
    bk = b.pub;
    CHECK(mk_box_seal(&a, &bk, hello, sizeof hello, signal) == 0, "box");
    mk_w_init(&w, plain, sizeof plain);
    n = mk_enc_signal(&w, rb.id, signal, len);
    CHECK(n > 0 && mk_dec_signal(plain, (size_t)n, &sg) == 0 && mk_box_open(&b, &ak, sg.blob, sg.blob_n, got) == 0 && !memcmp(got, hello, sizeof hello), "signal");

    CHECK(rotate_flow(c, &srv, &ca, &a, &a2, &wire) == 0, "rotate");
    CHECK(wire == 2 * 3 + MK_HS1_LEN + MK_HS2_LEN + MK_ROT_PROOF_LEN, "rotate bytes %zu", wire);
    pump_view(c, rb.id, &cur, v);
    p = mk_view_by_id(v, ra.id);
    CHECK(p && !memcmp(p->pub, a2.pub.x_pub, 32), "peers see the new key");
    CHECK(fetch_keys(v, ra.id, &a, &stale) != 0 && fetch_keys(v, ra.id, &a2, &ak) == 0, "peers accept only the new keys");
    CHECK(login(c, &srv, &a2, NULL, &again, &rc) == 0 && rc.id == ra.id, "the new identity resumes the node");
    CHECK(login(c, &srv, &a, NULL, &again, &rc) != 0, "the old identity still logs in");
    imp = a2;
    memcpy(imp.kem_seed, b.kem_seed, DYN_KEM_SEED);
    memcpy(imp.pub.kem_pub, b.pub.kem_pub, DYN_KEM_PUB);
    CHECK(login(c, &srv, &imp, NULL, &again, &rc) != 0, "the X25519 key with another ML-KEM key resumes the node");
    imp = a2;
    memcpy(imp.dsa_seed, b.dsa_seed, DYN_DSA_SEED);
    memcpy(imp.pub.dsa_pub, b.pub.dsa_pub, DYN_DSA_PUB);
    CHECK(login(c, &srv, &imp, NULL, &again, &rc) != 0, "the X25519 key with another ML-DSA key resumes the node");
    mk_view_free(v);
    mk_coord_free(c);
}

/* no ML-KEM, no channel: with X25519 working, every control plane entry point still fails */
static void t_absent(void)
{
    fk_rng_t r = fk_stream("absent");
    static mk_identity_t me;
    static mk_keys_t peer;
    static uint8_t m1[MK_HS1_LEN], box[MK_BOX_OVERHEAD + 16], sig[DYN_DSA_SIG];
    uint8_t out[16], other_priv[32];
    mk_session_t s;
    mk_auth_t a;
    mk_hs_t h;
    CHECK(mk_identity_new(&me) != 0 && mk_key_zero(me.x_priv), "identity without ML-KEM");
    keypair(&r, me.x_priv, me.pub.x_pub);
    keypair(&r, other_priv, peer.x_pub);
    memset(out, 1, sizeof out);
    CHECK(mk_noise_init_write1(&h, &me, &peer, NULL, 0, m1) != 0, "handshake without ML-KEM");
    m1[1] = MK_PROTO_VER;
    CHECK(mk_noise_resp_read1(&h, &me, NULL, 0, m1, sizeof m1) != 0, "responder without ML-KEM");
    CHECK(mk_box_seal(&me, &peer, out, sizeof out, box) != 0, "box without ML-KEM");
    CHECK(mk_box_open(&me, &peer, box, sizeof box, out) != 0, "unbox without ML-KEM");
    memset(&s, 0, sizeof s);
    s.live = s.confirmed = 1;
    CHECK(mk_auth_prove(&s, MK_CTX_REGISTER, &me, sig) != 0, "proof without ML-DSA");
    CHECK(mk_auth_check(&s, MK_CTX_REGISTER, peer.dsa_pub, sig, &a) != 0 && !a.ok, "check without ML-DSA");
}

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

/* the libFuzzer oracle on seeded inputs: only the untouched genuine message is ever accepted */
static void t_fuzz_entry(void)
{
    fk_rng_t r = fk_stream("entry");
    unsigned long it, N = fk_iters(400);
    static uint8_t in[8192];
    /* the edges random edits would seldom reach: untouched, one byte short and long, and the two version bytes */
    for (it = 0; it < 18; it++) {
        static const uint8_t edge[6][6] = { { 0, 0, 0 }, { 0, 255, 7 }, { 0, 255, 9 }, { 0, 255, 16 }, { 0, 0, 0, 0, 0, 1 }, { 0, 0, 0, 0, 1, 1 } };
        memcpy(in, edge[it % 6], 6);
        in[0] = (uint8_t)(it / 6);
        LLVMFuzzerTestOneInput(in, it % 6 < 4 ? 3 : 6);
        checks++;
    }
    for (it = 0; it < N; it++) {
        size_t n = 3 + 3 * fk_below(&r, 4);
        unsigned kind = fk_below(&r, 6);
        fk_bytes(&r, in, n);
        in[0] = (uint8_t)kind;
        if (fk_chance(&r, 70))
            in[1] = in[2] = 0;
        if (kind >= 3 && fk_chance(&r, 50)) {
            n = 1 + (kind == 3 ? MK_HS1_LEN : kind == 4 ? MK_HS2_LEN : MK_BOX_OVERHEAD + 24);
            fk_bytes(&r, in + 1, n - 1);
        }
        LLVMFuzzerTestOneInput(in, n);
        checks++;
    }
}

/* asked of OpenSSL and not of the core, so a broken core cannot turn the suite into a skip */
static int no_mlkem(void)
{
#ifdef DYN_PQK_ABSENT
    return 1;
#else
    EVP_KEM* k = EVP_KEM_fetch(NULL, "ML-KEM-768", NULL);
    EVP_KEM_free(k);
    return !k;
#endif
}

int main(void)
{
    fk_init("test_meshk_noise");
    if (no_mlkem()) {
        t_absent();
#ifdef DYN_PQK_ABSENT
        printf("test_meshk_noise: built without ML-KEM, %d fail-closed checks\n", checks);
#else
        printf("SKIP: test_meshk_noise has no ML-KEM-768; %d fail-closed checks ran ALL-SKIP\n", checks);
#endif
        return fk_done("test_meshk_noise");
    }
    if (fk_only("prims"))
        t_primitives();
    if (fk_only("diff"))
        t_diff_model();
    if (fk_only("identity"))
        t_identity();
    if (fk_only("half"))
        t_half();
    if (fk_only("auth"))
        t_auth();
    if (fk_only("session"))
        t_session();
    if (fk_only("tamper"))
        t_tamper();
    if (fk_only("box"))
        t_box();
    if (fk_only("loworder"))
        t_loworder();
    if (fk_only("flow"))
        t_flow();
    if (fk_only("entry"))
        t_fuzz_entry();
    if (fk_only("dgram")) {
        uint8_t seed[32], fa[32], fb[32], k[32], aad[4] = { 1, 2, 3, 4 };
        uint8_t pt1[16] = "hello datagram!", pt2[16] = "out-of-order pkt";
        uint8_t c0[16 + MK_DGRAM_OVERHEAD], c1[16 + MK_DGRAM_OVERHEAD], c2[16 + MK_DGRAM_OVERHEAD], out[16];
        uint64_t seq = 0, top = 0, win = 0, ep = 0x1122334455667788ULL;
        fk_rng_t dr = fk_stream("dgram");
        fk_bytes(&dr, seed, 32);
        fk_bytes(&dr, fa, 32);
        fk_bytes(&dr, fb, 32);
        CHECK(mk_dgram_derive(ep, seed, fa, fb, k) == 0, "dgram derive");
        CHECK(mk_dgram_seal(ep, &seq, k, aad, sizeof aad, pt1, sizeof pt1, c0) == 0 && seq == 1, "seal 1");
        CHECK(mk_dgram_seal(ep, &seq, k, aad, sizeof aad, pt2, sizeof pt2, c1) == 0 && seq == 2, "seal 2");
        CHECK(mk_dgram_seal(ep, &seq, k, aad, sizeof aad, pt1, sizeof pt1, c2) == 0 && seq == 3, "seal 3");
        /* Spoofed huge seq must fail AEAD without advancing window */
        c2[16] ^= 1;
        CHECK(mk_dgram_open(ep, &top, &win, k, aad, sizeof aad, c2, sizeof c2, out) != 0 && top == 0 && win == 0, "tamper cannot poison replay window");
        c2[16] ^= 1;
        /* Out-of-order: accept seq 3 first, then seq 1, then reject replay of seq 1 */
        CHECK(mk_dgram_open(ep, &top, &win, k, aad, sizeof aad, c2, sizeof c2, out) == 0 && top == 3 && !memcmp(out, pt1, sizeof pt1), "open seq 3");
        CHECK(mk_dgram_open(ep, &top, &win, k, aad, sizeof aad, c0, sizeof c0, out) == 0 && top == 3 && !memcmp(out, pt1, sizeof pt1), "open ooo seq 1");
        CHECK(mk_dgram_open(ep, &top, &win, k, aad, sizeof aad, c0, sizeof c0, out) != 0, "reject replay seq 1");
        CHECK(mk_dgram_open(ep ^ 1, &top, &win, k, aad, sizeof aad, c1, sizeof c1, out) != 0, "reject wrong epoch");
        CHECK(mk_dgram_open(ep, &top, &win, k, aad, sizeof aad, c1, sizeof c1, out) == 0 && !memcmp(out, pt2, sizeof pt2), "open ooo seq 2");
        /* Advance seq past 64-packet window and verify old packet rejected */
        seq = 70;
        CHECK(mk_dgram_seal(ep, &seq, k, aad, sizeof aad, pt2, sizeof pt2, c2) == 0 && seq == 71, "seal 71");
        CHECK(mk_dgram_open(ep, &top, &win, k, aad, sizeof aad, c2, sizeof c2, out) == 0 && top == 71, "open seq 71");
        seq = 2; /* reset to stale */
        CHECK(mk_dgram_seal(ep, &seq, k, aad, sizeof aad, pt2, sizeof pt2, c0) == 0, "seal stale 3");
        CHECK(mk_dgram_open(ep, &top, &win, k, aad, sizeof aad, c0, sizeof c0, out) != 0, "reject outside 64-pkt window");
    }
    printf("test_meshk_noise: %d checks\n", checks);
    return fk_done("test_meshk_noise");
}
