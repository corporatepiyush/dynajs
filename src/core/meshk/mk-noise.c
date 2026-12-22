#include "mk-noise.h"

#include "../dyn-wgcrypto.h"

#include <stdlib.h>

static const char proto_name[] = "Noise_IKhfs+pqIK_25519+MLKEM768_ChaChaPoly_BLAKE2s";
static const char prologue[] = "dyna-mesh-control";
static const uint8_t z0[1];
static const char box_label[] = "dyna-mesh-box-v2";
static const char id_label[] = "dyna-mesh-id-v1";

static void hkdf2(uint8_t ck[32], uint8_t k[32], const uint8_t* ikm, size_t n)
{
    uint8_t tmp[32], buf[33];
    wg_hmac(tmp, ck, 32, ikm, n);
    buf[0] = 1;
    wg_hmac(ck, tmp, 32, buf, 1);
    memcpy(buf, ck, 32);
    buf[32] = 2;
    wg_hmac(k, tmp, 32, buf, 33);
    mk_wipe(tmp, sizeof tmp);
    mk_wipe(buf, sizeof buf);
}

static void mix_hash(uint8_t h[32], const uint8_t* d, size_t n)
{
    wg_hash2(h, h, 32, d, n);
}

static void mix_key(mk_hs_t* hs, const uint8_t ss[32])
{
    hkdf2(hs->ck, hs->k, ss, 32);
    hs->has_k = 1;
    hs->n = 0;
}

static int mix_dh(mk_hs_t* hs, const uint8_t priv[32], const uint8_t pub[32])
{
    uint8_t dh[32];
    int rc = wg_x25519(dh, priv, pub);
    if (!rc)
        mix_key(hs, dh);
    mk_wipe(dh, sizeof dh);
    return rc;
}

static int enc_hash(mk_hs_t* hs, const uint8_t* pt, size_t n, uint8_t* out)
{
    if (!hs->has_k || wg_aead_seal(hs->k, hs->n++, pt, n, hs->h, 32, out) < 0)
        return -1;
    mix_hash(hs->h, out, n + 16);
    return 0;
}

static int dec_hash(mk_hs_t* hs, const uint8_t* ct, size_t n, uint8_t* out)
{
    if (!hs->has_k || n < 16 || wg_aead_open(hs->k, hs->n++, ct, n, hs->h, 32, out) < 0)
        return -1;
    mix_hash(hs->h, ct, n);
    return 0;
}

static int hs_start(mk_hs_t* hs, const mk_keys_t* responder, const uint8_t* bind, size_t bind_n)
{
    uint8_t pl[sizeof prologue + 1 + MK_BIND_MAX];
    if (bind_n > MK_BIND_MAX)
        return -1;
    wg_hash2(hs->h, (const uint8_t*)proto_name, sizeof proto_name - 1, z0, 0);
    memcpy(hs->ck, hs->h, 32);
    memcpy(pl, prologue, sizeof prologue);
    pl[sizeof prologue] = MK_PROTO_VER;
    if (bind_n)
        memcpy(pl + sizeof prologue + 1, bind, bind_n);
    mix_hash(hs->h, pl, sizeof prologue + 1 + bind_n);
    mix_hash(hs->h, responder->x_pub, 32);
    mix_hash(hs->h, responder->kem_pub, DYN_KEM_PUB);
    return 0;
}

static void split(mk_hs_t* hs, mk_session_t* s)
{
    uint8_t a[32], b[32];
    hkdf2(hs->ck, b, (const uint8_t*)"", 0);
    memcpy(a, hs->ck, 32);
    memset(s, 0, sizeof *s);
    memcpy(s->send, hs->initiator ? a : b, 32);
    memcpy(s->recv, hs->initiator ? b : a, 32);
    memcpy(s->peer, hs->rs, 32);
    wg_hash2(s->peer_kem, hs->rs_kem, DYN_KEM_PUB, z0, 0);
    memcpy(s->hh, hs->h, 32);
    s->live = 1;
    s->confirmed = hs->initiator;
    mk_wipe(a, 32);
    mk_wipe(b, 32);
    mk_hs_wipe(hs);
}

void mk_hs_wipe(mk_hs_t* hs)
{
    mk_wipe(hs, sizeof *hs);
}

void mk_session_wipe(mk_session_t* s)
{
    mk_wipe(s, sizeof *s);
}

static int x_keypair(uint8_t priv[32], uint8_t pub[32])
{
    if (wg_random(priv, 32) < 0)
        return -1;
    priv[0] &= 248;
    priv[31] = (uint8_t)((priv[31] & 127) | 64);
    return wg_x25519_pub(pub, priv);
}

int mk_identity_new(mk_identity_t* id)
{
    memset(id, 0, sizeof *id);
    if (x_keypair(id->x_priv, id->pub.x_pub) < 0 || dyn_kem_keypair(id->kem_seed, id->pub.kem_pub) < 0 || dyn_dsa_keypair(id->dsa_seed, id->pub.dsa_pub) < 0) {
        mk_identity_wipe(id);
        return -1;
    }
    return 0;
}

void mk_identity_wipe(mk_identity_t* id)
{
    mk_wipe(id, sizeof *id);
}

static void fp_of(const uint8_t x_pub[32], const uint8_t kem_hash[32], const uint8_t dsa_pub[DYN_DSA_PUB], uint8_t fp[32])
{
    wg_b2s_t s;
    uint8_t dh[32];
    wg_hash2(dh, dsa_pub, DYN_DSA_PUB, z0, 0);
    wg_b2s_init(&s, 32, NULL, 0);
    wg_b2s_update(&s, (const uint8_t*)id_label, sizeof id_label - 1);
    wg_b2s_update(&s, x_pub, 32);
    wg_b2s_update(&s, kem_hash, 32);
    wg_b2s_update(&s, dh, 32);
    wg_b2s_final(&s, fp);
}

void mk_keys_fp(const mk_keys_t* k, uint8_t fp[32])
{
    uint8_t kh[32];
    wg_hash2(kh, k->kem_pub, DYN_KEM_PUB, z0, 0);
    fp_of(k->x_pub, kh, k->dsa_pub, fp);
}

int mk_noise_init_write1(mk_hs_t* hs, const mk_identity_t* me, const mk_keys_t* server, const uint8_t* bind, size_t bind_n, uint8_t out[MK_HS1_LEN])
{
    uint8_t* p = out;
    uint8_t ss[DYN_KEM_SS], e_kem_pub[DYN_KEM_PUB], st[MK_KEY + DYN_KEM_PUB];
    int rc = -1;
    memset(hs, 0, sizeof *hs);
    hs->initiator = 1;
    memcpy(hs->s_priv, me->x_priv, 32);
    memcpy(hs->s_pub, me->pub.x_pub, 32);
    memcpy(hs->s_kem, me->kem_seed, DYN_KEM_SEED);
    memcpy(hs->rs, server->x_pub, 32);
    memcpy(hs->rs_kem, server->kem_pub, DYN_KEM_PUB);
    if (x_keypair(hs->e_priv, hs->e_pub) < 0 || dyn_kem_keypair(hs->e_kem, e_kem_pub) < 0 || hs_start(hs, server, bind, bind_n) < 0)
        goto out;
    p[0] = 0;
    p[1] = MK_PROTO_VER;
    p += 2;
    if (dyn_kem_encap(server->kem_pub, p, ss) < 0)
        goto out;
    mix_hash(hs->h, p, DYN_KEM_CT);
    mix_key(hs, ss);
    p += DYN_KEM_CT;
    memcpy(p, hs->e_pub, 32);
    mix_hash(hs->h, hs->e_pub, 32);
    p += 32;
    if (mix_dh(hs, hs->e_priv, hs->rs) < 0 || enc_hash(hs, e_kem_pub, DYN_KEM_PUB, p) < 0)
        goto out;
    p += DYN_KEM_PUB + 16;
    memcpy(st, me->pub.x_pub, 32);
    memcpy(st + 32, me->pub.kem_pub, DYN_KEM_PUB);
    if (enc_hash(hs, st, sizeof st, p) < 0)
        goto out;
    p += sizeof st + 16;
    if (mix_dh(hs, hs->s_priv, hs->rs) < 0 || enc_hash(hs, z0, 0, p) < 0)
        goto out;
    hs->stage = 1;
    rc = 0;
out:
    mk_wipe(ss, sizeof ss);
    if (rc) {
        mk_hs_wipe(hs);
        memset(out, 0, MK_HS1_LEN);
    }
    return rc;
}

int mk_noise_resp_read1(mk_hs_t* hs, const mk_identity_t* me, const uint8_t* bind, size_t bind_n, const uint8_t* in, size_t n)
{
    const uint8_t* p = in;
    uint8_t ss[DYN_KEM_SS], st[MK_KEY + DYN_KEM_PUB], dummy[1];
    int rc = -1;
    memset(hs, 0, sizeof *hs);
    if (n != MK_HS1_LEN || in[0] != 0 || in[1] != MK_PROTO_VER)
        return -1;
    p += 2;
    memcpy(hs->s_priv, me->x_priv, 32);
    memcpy(hs->s_pub, me->pub.x_pub, 32);
    memcpy(hs->s_kem, me->kem_seed, DYN_KEM_SEED);
    if (hs_start(hs, &me->pub, bind, bind_n) < 0 || dyn_kem_decap(hs->s_kem, p, ss) < 0)
        goto out;
    mix_hash(hs->h, p, DYN_KEM_CT);
    mix_key(hs, ss);
    p += DYN_KEM_CT;
    memcpy(hs->re, p, 32);
    mix_hash(hs->h, hs->re, 32);
    p += 32;
    if (mix_dh(hs, hs->s_priv, hs->re) < 0 || dec_hash(hs, p, DYN_KEM_PUB + 16, hs->re_kem) < 0)
        goto out;
    p += DYN_KEM_PUB + 16;
    if (dec_hash(hs, p, sizeof st + 16, st) < 0)
        goto out;
    memcpy(hs->rs, st, 32);
    memcpy(hs->rs_kem, st + 32, DYN_KEM_PUB);
    p += sizeof st + 16;
    if (mix_dh(hs, hs->s_priv, hs->rs) < 0 || dec_hash(hs, p, 16, dummy) < 0)
        goto out;
    hs->stage = 2;
    rc = 0;
out:
    mk_wipe(ss, sizeof ss);
    if (rc)
        mk_hs_wipe(hs);
    return rc;
}

int mk_noise_resp_write2(mk_hs_t* hs, uint8_t out[MK_HS2_LEN], mk_session_t* sess)
{
    uint8_t* p = out;
    uint8_t ss[DYN_KEM_SS], ct[DYN_KEM_CT];
    int rc = -1;
    if (hs->stage != 2)
        return -1;
    if (x_keypair(hs->e_priv, hs->e_pub) < 0)
        goto out;
    memcpy(p, hs->e_pub, 32);
    mix_hash(hs->h, hs->e_pub, 32);
    p += 32;
    if (mix_dh(hs, hs->e_priv, hs->re) < 0 || dyn_kem_encap(hs->re_kem, ct, ss) < 0 || enc_hash(hs, ct, sizeof ct, p) < 0)
        goto out;
    mix_key(hs, ss);
    p += sizeof ct + 16;
    if (dyn_kem_encap(hs->rs_kem, ct, ss) < 0 || enc_hash(hs, ct, sizeof ct, p) < 0)
        goto out;
    mix_key(hs, ss);
    p += sizeof ct + 16;
    if (mix_dh(hs, hs->e_priv, hs->rs) < 0 || enc_hash(hs, z0, 0, p) < 0)
        goto out;
    split(hs, sess);
    rc = 0;
out:
    mk_wipe(ss, sizeof ss);
    if (rc) {
        mk_hs_wipe(hs);
        memset(out, 0, MK_HS2_LEN);
    }
    return rc;
}

int mk_noise_init_read2(mk_hs_t* hs, const uint8_t* in, size_t n, mk_session_t* sess)
{
    const uint8_t* p = in;
    uint8_t ss[DYN_KEM_SS], ct[DYN_KEM_CT], dummy[1];
    int rc = -1;
    if (hs->stage != 1 || n != MK_HS2_LEN)
        return -1;
    memcpy(hs->re, p, 32);
    mix_hash(hs->h, hs->re, 32);
    p += 32;
    if (mix_dh(hs, hs->e_priv, hs->re) < 0 || dec_hash(hs, p, sizeof ct + 16, ct) < 0 || dyn_kem_decap(hs->e_kem, ct, ss) < 0)
        goto out;
    mix_key(hs, ss);
    p += sizeof ct + 16;
    if (dec_hash(hs, p, sizeof ct + 16, ct) < 0 || dyn_kem_decap(hs->s_kem, ct, ss) < 0)
        goto out;
    mix_key(hs, ss);
    p += sizeof ct + 16;
    if (mix_dh(hs, hs->s_priv, hs->re) < 0 || dec_hash(hs, p, 16, dummy) < 0)
        goto out;
    split(hs, sess);
    rc = 0;
out:
    mk_wipe(ss, sizeof ss);
    if (rc)
        mk_hs_wipe(hs);
    return rc;
}

int mk_session_seal(mk_session_t* s, const uint8_t* pt, size_t n, uint8_t* out)
{
    if (!s->live || !s->confirmed || s->send_n >= MK_SESSION_MAX_MSGS)
        return -1;
    if (wg_aead_seal(s->send, s->send_n, pt, n, NULL, 0, out) < 0)
        return -1;
    s->send_n++;
    return 0;
}

int mk_session_open(mk_session_t* s, const uint8_t* ct, size_t n, uint8_t* out)
{
    if (!s->live || n < 16 || s->recv_n >= MK_SESSION_MAX_MSGS)
        return -1;
    if (wg_aead_open(s->recv, s->recv_n, ct, n, NULL, 0, out) < 0)
        return -1;
    s->recv_n++;
    s->confirmed = 1;
    return 0;
}

void mk_rotate_bind(const mk_session_t* outer, const uint8_t old_fp[32], uint8_t bind[MK_ROTATE_BIND])
{
    memcpy(bind, old_fp, 32);
    memcpy(bind + 32, outer->hh, 32);
}

int mk_auth_prove(const mk_session_t* s, const char* context, const mk_identity_t* me, uint8_t sig[DYN_DSA_SIG])
{
    if (!s->live)
        return -1;
    return dyn_dsa_sign(me->dsa_seed, context, s->hh, 32, sig);
}

int mk_auth_check(const mk_session_t* s, const char* context, const uint8_t dsa_pub[DYN_DSA_PUB], const uint8_t sig[DYN_DSA_SIG], mk_auth_t* out)
{
    memset(out, 0, sizeof *out);
    if (!s->live || !s->confirmed || dyn_dsa_verify(dsa_pub, context, s->hh, 32, sig) < 0)
        return -1;
    memcpy(out->x_pub, s->peer, 32);
    fp_of(s->peer, s->peer_kem, dsa_pub, out->fp);
    out->ok = 1;
    return 0;
}

/* t binds both parties' keys, the ephemeral and the KEM ciphertext; k needs DH(e,R), DH(S,R) and the KEM secret */
static void box_key(uint8_t k[32], uint8_t t[32], const uint8_t dh_e[32], const uint8_t dh_s[32], const uint8_t ss[32],
    const mk_keys_t* from, const mk_keys_t* to, const uint8_t* head)
{
    wg_b2s_t h;
    uint8_t fa[32], fb[32], ikm[96], ck[32], k2[32];
    mk_keys_fp(from, fa);
    mk_keys_fp(to, fb);
    wg_b2s_init(&h, 32, NULL, 0);
    wg_b2s_update(&h, (const uint8_t*)box_label, sizeof box_label - 1);
    wg_b2s_update(&h, fa, 32);
    wg_b2s_update(&h, fb, 32);
    wg_b2s_update(&h, head, MK_KEY + DYN_KEM_CT);
    wg_b2s_final(&h, t);
    memcpy(ikm, dh_e, 32);
    memcpy(ikm + 32, dh_s, 32);
    memcpy(ikm + 64, ss, 32);
    memcpy(ck, t, 32);
    hkdf2(ck, k2, ikm, sizeof ikm);
    memcpy(k, ck, 32);
    mk_wipe(ikm, sizeof ikm);
    mk_wipe(ck, sizeof ck);
    mk_wipe(k2, sizeof k2);
}

int mk_box_seal(const mk_identity_t* me, const mk_keys_t* to, const uint8_t* pt, size_t n, uint8_t* out)
{
    uint8_t e_priv[32], k[32], m[64], dh_e[32], dh_s[32], ss[DYN_KEM_SS];
    uint8_t* body = out + MK_KEY + DYN_KEM_CT;
    int rc = -1;
    if (n > 0xFFFFFF)
        return -1;
    if (x_keypair(e_priv, out) < 0 || dyn_kem_encap(to->kem_pub, out + MK_KEY, ss) < 0
        || wg_x25519(dh_e, e_priv, to->x_pub) < 0 || wg_x25519(dh_s, me->x_priv, to->x_pub) < 0)
        goto out;
    box_key(k, m, dh_e, dh_s, ss, &me->pub, to, out);
    if (wg_aead_seal(k, 0, pt, n, m, 32, body) < 0)
        goto out;
    wg_hash2(m + 32, body, n + 16, z0, 0);
    rc = dyn_dsa_sign(me->dsa_seed, MK_CTX_BOX, m, sizeof m, body + n + 16);
out:
    mk_wipe(e_priv, sizeof e_priv);
    mk_wipe(k, sizeof k);
    mk_wipe(dh_e, sizeof dh_e);
    mk_wipe(dh_s, sizeof dh_s);
    mk_wipe(ss, sizeof ss);
    if (rc)
        memset(out, 0, n + MK_BOX_OVERHEAD);
    return rc;
}

int mk_box_open(const mk_identity_t* me, const mk_keys_t* from, const uint8_t* in, size_t n, uint8_t* out)
{
    uint8_t k[32], m[64], dh_e[32], dh_s[32], ss[DYN_KEM_SS];
    const uint8_t* body = in + MK_KEY + DYN_KEM_CT;
    size_t bn;
    int rc = -1;
    if (n < MK_BOX_OVERHEAD || n - MK_BOX_OVERHEAD > 0xFFFFFF)
        return -1;
    bn = n - MK_KEY - DYN_KEM_CT - DYN_DSA_SIG;
    if (dyn_kem_decap(me->kem_seed, in + MK_KEY, ss) < 0 || wg_x25519(dh_e, me->x_priv, in) < 0 || wg_x25519(dh_s, me->x_priv, from->x_pub) < 0)
        goto out;
    box_key(k, m, dh_e, dh_s, ss, from, &me->pub, in);
    wg_hash2(m + 32, body, bn, z0, 0);
    if (dyn_dsa_verify(from->dsa_pub, MK_CTX_BOX, m, sizeof m, body + bn) < 0)
        goto out;
    rc = wg_aead_open(k, 0, body, bn, m, 32, out) < 0 ? -1 : 0;
out:
    mk_wipe(k, sizeof k);
    mk_wipe(dh_e, sizeof dh_e);
    mk_wipe(dh_s, sizeof dh_s);
    mk_wipe(ss, sizeof ss);
    return rc;
}

static const uint8_t dgram_label[] = "dyna-mesh-dgram-v1";

static int dgram_build_ad(uint64_t epoch, const uint8_t* aad, size_t aad_n, uint8_t stack[128], uint8_t** out_ad)
{
    uint8_t* ad;
    if (aad_n > 0xFFFFFFu)
        return -1;
    if (aad_n <= 120u) {
        ad = stack;
    } else {
        ad = (uint8_t*)malloc(8u + aad_n);
        if (!ad)
            return -1;
    }
    rtc_wr64(ad, epoch);
    if (aad_n)
        memcpy(ad + 8, aad, aad_n);
    *out_ad = ad;
    return 0;
}

int mk_dgram_derive(uint64_t epoch, const uint8_t seed[32], const uint8_t from_fp[32], const uint8_t to_fp[32], uint8_t key[32])
{
    wg_b2s_t h;
    uint8_t ep[8];
    if (!seed || !from_fp || !to_fp || !key || mk_key_zero(seed))
        return -1;
    rtc_wr64(ep, epoch);
    wg_b2s_init(&h, 32, seed, 32);
    wg_b2s_update(&h, dgram_label, sizeof dgram_label - 1);
    wg_b2s_update(&h, ep, sizeof ep);
    wg_b2s_update(&h, from_fp, 32);
    wg_b2s_update(&h, to_fp, 32);
    wg_b2s_final(&h, key);
    mk_wipe(&h, sizeof h);
    return mk_key_zero(key) ? -1 : 0;
}

int mk_dgram_seal(uint64_t epoch, uint64_t* seq, const uint8_t key[32], const uint8_t* aad, size_t aad_n, const uint8_t* pt, size_t n, uint8_t* out)
{
    uint8_t stack_ad[128];
    uint8_t* ad = NULL;
    uint64_t s;
    int rc;
    if (!seq || !key || !out || (n > 0 && !pt) || (aad_n > 0 && !aad)
        || n > 0xFFFFFFu || *seq >= MK_SESSION_MAX_MSGS || mk_key_zero(key))
        return -1;
    if (dgram_build_ad(epoch, aad, aad_n, stack_ad, &ad) != 0)
        return -1;
    s = *seq + 1u;
    rtc_wr64(out, epoch);
    rtc_wr64(out + 8, s);
    rc = wg_aead_seal(key, s, pt, n, ad, 8u + aad_n, out + 16);
    if (ad != stack_ad)
        free(ad);
    if (rc < 0)
        return -1;
    *seq = s;
    return 0;
}

int mk_dgram_open(uint64_t expected_epoch, uint64_t* top, uint64_t* win, const uint8_t key[32], const uint8_t* aad, size_t aad_n, const uint8_t* ct, size_t n, uint8_t* out)
{
    uint8_t stack_ad[128];
    uint8_t* ad = NULL;
    uint64_t ep, s;
    int rc;
    if (!top || !win || !key || !ct || (!out && n > MK_DGRAM_OVERHEAD) || (aad_n > 0 && !aad)
        || n < MK_DGRAM_OVERHEAD || n - MK_DGRAM_OVERHEAD > 0xFFFFFFu || mk_key_zero(key))
        return -1;
    ep = rtc_rd64(ct);
    s = rtc_rd64(ct + 8);
    if (ep != expected_epoch || s == 0 || s > MK_SESSION_MAX_MSGS)
        return -1;
    if (s <= *top) {
        uint64_t diff = *top - s;
        if (diff >= 64u || (((*win) >> diff) & 1ULL) != 0)
            return -1;
    }
    if (dgram_build_ad(ep, aad, aad_n, stack_ad, &ad) != 0)
        return -1;
    rc = wg_aead_open(key, s, ct + 16, n - 16, ad, 8u + aad_n, out);
    if (ad != stack_ad)
        free(ad);
    if (rc < 0)
        return -1;
    if (s > *top) {
        uint64_t shift = s - *top;
        *win = shift >= 64u ? 1ULL : (((*win) << shift) | 1ULL);
        *top = s;
    } else {
        *win |= (1ULL << (*top - s));
    }
    return 0;
}
