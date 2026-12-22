#include <string.h>

#include "../dyn-webauthnk.h"

static const wak_algspec_t ALGS[] = {
    { WAK_ALG_ES256, WAK_SIG_ECDSA, WAK_HASH_SHA256, WAK_KTY_EC2 },
    { WAK_ALG_ES384, WAK_SIG_ECDSA, WAK_HASH_SHA384, WAK_KTY_EC2 },
    { WAK_ALG_ES512, WAK_SIG_ECDSA, WAK_HASH_SHA512, WAK_KTY_EC2 },
    { WAK_ALG_EDDSA, WAK_SIG_EDDSA, WAK_HASH_NONE, WAK_KTY_OKP },
    { WAK_ALG_RS256, WAK_SIG_PKCS1, WAK_HASH_SHA256, WAK_KTY_RSA },
    { WAK_ALG_RS384, WAK_SIG_PKCS1, WAK_HASH_SHA384, WAK_KTY_RSA },
    { WAK_ALG_RS512, WAK_SIG_PKCS1, WAK_HASH_SHA512, WAK_KTY_RSA },
    { WAK_ALG_PS256, WAK_SIG_PSS, WAK_HASH_SHA256, WAK_KTY_RSA },
    { WAK_ALG_PS384, WAK_SIG_PSS, WAK_HASH_SHA384, WAK_KTY_RSA },
    { WAK_ALG_PS512, WAK_SIG_PSS, WAK_HASH_SHA512, WAK_KTY_RSA },
    { WAK_ALG_RS1, WAK_SIG_PKCS1, WAK_HASH_SHA1, WAK_KTY_RSA },
    { WAK_ALG_MLDSA44, WAK_SIG_MLDSA44, WAK_HASH_NONE, WAK_KTY_AKP },
    { WAK_ALG_MLDSA65, WAK_SIG_MLDSA65, WAK_HASH_NONE, WAK_KTY_AKP },
    { WAK_ALG_MLDSA87, WAK_SIG_MLDSA87, WAK_HASH_NONE, WAK_KTY_AKP }
};

const wak_algspec_t* wak_alg_lookup(int64_t alg)
{
    size_t i;
    for (i = 0; i < sizeof ALGS / sizeof ALGS[0]; i++) {
        if ((int64_t)ALGS[i].alg == alg)
            return &ALGS[i];
    }
    return NULL;
}

static int fetch(const uint8_t* m, size_t n, int64_t label, const uint8_t** v, size_t* vn)
{
    return wak_cbor_map_find_int(m, n, label, v, vn);
}

static int fetch_int(const uint8_t* m, size_t n, int64_t label, int64_t* out)
{
    const uint8_t* v;
    size_t vn;
    int r = fetch(m, n, label, &v, &vn);
    if (r != 1)
        return r;
    return wak_cbor_get_int(v, vn, out) ? -1 : 1;
}

static int fetch_bytes(const uint8_t* m, size_t n, int64_t label, const uint8_t** b, size_t* bn)
{
    const uint8_t* v;
    size_t vn;
    int r = fetch(m, n, label, &v, &vn);
    if (r != 1)
        return r;
    return wak_cbor_get_bytes(v, vn, b, bn) ? -1 : 1;
}

static int absent(const uint8_t* m, size_t n, int64_t lo, int64_t hi)
{
    int64_t l;
    const uint8_t* v;
    size_t vn;
    for (l = lo; l >= hi; l--) {
        if (fetch(m, n, l, &v, &vn) != 0)
            return 0;
    }
    return 1;
}

int wak_cose_parse(const uint8_t* p, size_t n, wak_key_t* k)
{
    size_t len;
    int64_t kty, alg, crv;
    const wak_algspec_t* sp;
    size_t coord = 0;
    int rc;
    memset(k, 0, sizeof *k);
    if (n == 0 || n > WAK_KEY_MAX)
        return WAK_E_LIMIT;
    rc = wak_cbor_item_len(p, n, 0, &len);
    if (rc == WAK_E_LIMIT)
        return rc;
    if (rc || len != n || !wak_cbor_is_map(p, n))
        return WAK_E_COSE;
    if (fetch_int(p, n, 1, &kty) != 1 || fetch_int(p, n, 3, &alg) != 1)
        return WAK_E_COSE;
    sp = wak_alg_lookup(alg);
    if (!sp)
        return WAK_E_ALG;
    if ((int64_t)sp->kty != kty)
        return WAK_E_COSE;
    k->kty = sp->kty;
    k->alg = sp->alg;
    switch (sp->kty) {
    case WAK_KTY_EC2: {
        int want = sp->alg == WAK_ALG_ES256 ? 1 : (sp->alg == WAK_ALG_ES384 ? 2 : 3);
        coord = sp->alg == WAK_ALG_ES256 ? 32 : (sp->alg == WAK_ALG_ES384 ? 48 : 66);
        if (fetch_int(p, n, -1, &crv) != 1 || crv != want)
            return WAK_E_COSE;
        if (fetch_bytes(p, n, -2, &k->x, &k->xl) != 1 || fetch_bytes(p, n, -3, &k->y, &k->yl) != 1)
            return WAK_E_COSE;
        if (k->xl != coord || k->yl != coord || !absent(p, n, -4, -4))
            return WAK_E_COSE;
        k->crv = want;
        return WAK_OK;
    }
    case WAK_KTY_OKP:
        if (fetch_int(p, n, -1, &crv) != 1 || crv != 6)
            return WAK_E_COSE;
        if (fetch_bytes(p, n, -2, &k->x, &k->xl) != 1 || k->xl != 32 || !absent(p, n, -4, -4))
            return WAK_E_COSE;
        k->crv = 6;
        return WAK_OK;
    case WAK_KTY_RSA:
        if (fetch_bytes(p, n, -1, &k->n, &k->nl) != 1 || fetch_bytes(p, n, -2, &k->e, &k->el) != 1)
            return WAK_E_COSE;
        if (k->nl < 256 || k->nl > 1024 || k->n[0] == 0 || k->el < 1 || k->el > 4 || k->e[0] == 0 || (k->e[k->el - 1] & 1u) == 0)
            return WAK_E_COSE;
        if (k->nl == 256 && k->n[0] < 0x80)
            return WAK_E_COSE;
        if (k->el == 1 && k->e[0] < 3)
            return WAK_E_COSE;
        if (!absent(p, n, -3, -8))
            return WAK_E_COSE;
        return WAK_OK;
    case WAK_KTY_AKP: {
        size_t want = sp->alg == WAK_ALG_MLDSA44 ? 1312 : (sp->alg == WAK_ALG_MLDSA65 ? 1952 : 2592);
        if (fetch_bytes(p, n, -1, &k->pub, &k->publ) != 1 || k->publ != want || !absent(p, n, -2, -2))
            return WAK_E_COSE;
        return WAK_OK;
    }
    default:
        return WAK_E_COSE;
    }
}

static const uint8_t ALGID_P256[] = { 0x30, 0x13, 0x06, 0x07, 0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x02, 0x01, 0x06, 0x08, 0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x03, 0x01, 0x07 };
static const uint8_t ALGID_P384[] = { 0x30, 0x10, 0x06, 0x07, 0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x02, 0x01, 0x06, 0x05, 0x2B, 0x81, 0x04, 0x00, 0x22 };
static const uint8_t ALGID_P521[] = { 0x30, 0x10, 0x06, 0x07, 0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x02, 0x01, 0x06, 0x05, 0x2B, 0x81, 0x04, 0x00, 0x23 };
static const uint8_t ALGID_ED25519[] = { 0x30, 0x05, 0x06, 0x03, 0x2B, 0x65, 0x70 };
static const uint8_t ALGID_RSA[] = { 0x30, 0x0D, 0x06, 0x09, 0x2A, 0x86, 0x48, 0x86, 0xF7, 0x0D, 0x01, 0x01, 0x01, 0x05, 0x00 };
static const uint8_t ALGID_MLDSA44[] = { 0x30, 0x0B, 0x06, 0x09, 0x60, 0x86, 0x48, 0x01, 0x65, 0x03, 0x04, 0x03, 0x11 };
static const uint8_t ALGID_MLDSA65[] = { 0x30, 0x0B, 0x06, 0x09, 0x60, 0x86, 0x48, 0x01, 0x65, 0x03, 0x04, 0x03, 0x12 };
static const uint8_t ALGID_MLDSA87[] = { 0x30, 0x0B, 0x06, 0x09, 0x60, 0x86, 0x48, 0x01, 0x65, 0x03, 0x04, 0x03, 0x13 };

static size_t put_hdr(uint8_t* o, uint8_t tag, size_t len)
{
    o[0] = tag;
    if (len < 128) {
        o[1] = (uint8_t)len;
        return 2;
    }
    if (len < 256) {
        o[1] = 0x81;
        o[2] = (uint8_t)len;
        return 3;
    }
    o[1] = 0x82;
    o[2] = (uint8_t)(len >> 8);
    o[3] = (uint8_t)(len & 0xFFu);
    return 4;
}

static size_t put_int(uint8_t* o, const uint8_t* v, size_t n)
{
    size_t pad = (v[0] & 0x80u) ? 1 : 0, h = put_hdr(o, 0x02, n + pad);
    if (pad)
        o[h] = 0;
    memcpy(o + h + pad, v, n);
    return h + pad + n;
}

static int wrap(uint8_t* out, size_t cap, const uint8_t* algid, size_t algn, const uint8_t* bits, size_t bn, size_t* len)
{
    uint8_t h1[4], h2[4];
    size_t b1 = put_hdr(h1, 0x03, bn + 1), inner = algn + b1 + 1 + bn, b2 = put_hdr(h2, 0x30, inner);
    if (b2 + inner > cap)
        return WAK_E_LIMIT;
    memcpy(out, h2, b2);
    memcpy(out + b2, algid, algn);
    memcpy(out + b2 + algn, h1, b1);
    out[b2 + algn + b1] = 0;
    memcpy(out + b2 + algn + b1 + 1, bits, bn);
    *len = b2 + inner;
    return WAK_OK;
}

int wak_cose_spki(const wak_key_t* k, uint8_t* out, size_t cap, size_t* len)
{
    uint8_t tmp[1200];
    size_t tn;
    switch (k->kty) {
    case WAK_KTY_EC2: {
        const uint8_t* alg = ALGID_P521;
        size_t an = sizeof ALGID_P521;
        if (k->crv == 1) {
            alg = ALGID_P256;
            an = sizeof ALGID_P256;
        } else if (k->crv == 2) {
            alg = ALGID_P384;
            an = sizeof ALGID_P384;
        }
        if (k->xl > WAK_COORD_MAX || k->yl != k->xl)
            return WAK_E_COSE;
        tmp[0] = 4;
        memcpy(tmp + 1, k->x, k->xl);
        memcpy(tmp + 1 + k->xl, k->y, k->yl);
        return wrap(out, cap, alg, an, tmp, 1 + k->xl + k->yl, len);
    }
    case WAK_KTY_OKP:
        return wrap(out, cap, ALGID_ED25519, sizeof ALGID_ED25519, k->x, k->xl, len);
    case WAK_KTY_RSA: {
        uint8_t hdr[4], body[1100];
        size_t bn = put_int(body, k->n, k->nl), hn;
        bn += put_int(body + bn, k->e, k->el);
        hn = put_hdr(hdr, 0x30, bn);
        memcpy(tmp, hdr, hn);
        memcpy(tmp + hn, body, bn);
        tn = hn + bn;
        return wrap(out, cap, ALGID_RSA, sizeof ALGID_RSA, tmp, tn, len);
    }
    case WAK_KTY_AKP: {
        const uint8_t* alg = k->alg == WAK_ALG_MLDSA44 ? ALGID_MLDSA44 : (k->alg == WAK_ALG_MLDSA65 ? ALGID_MLDSA65 : ALGID_MLDSA87);
        return wrap(out, cap, alg, 13, k->pub, k->publ, len);
    }
    default:
        return WAK_E_COSE;
    }
}
