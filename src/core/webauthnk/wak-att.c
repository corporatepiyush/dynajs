#include <stdlib.h>
#include <string.h>

#include "../dyn-hash.h"
#include "../dyn-webauthnk.h"

#define WAK_SIG_MAX 8192

static const uint8_t OID_C[] = { 0x55, 0x04, 0x06 };
static const uint8_t OID_O[] = { 0x55, 0x04, 0x0A };
static const uint8_t OID_OU[] = { 0x55, 0x04, 0x0B };
static const uint8_t OID_CN[] = { 0x55, 0x04, 0x03 };
static const uint8_t ALGID_P256[] = { 0x30, 0x13, 0x06, 0x07, 0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x02, 0x01, 0x06, 0x08, 0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x03, 0x01, 0x07 };

int wak_name_attr(const uint8_t* name, size_t n, const uint8_t* oid, size_t oidn, const uint8_t** val, size_t* vn)
{
    wak_tlv_t rdn, atv, o, v;
    size_t used;
    while (n > 0) {
        const uint8_t* rp;
        size_t rn;
        used = wak_der_next(name, n, &rdn);
        if (!used || rdn.tag != 0x11 || !rdn.cons)
            return 0;
        rp = rdn.v;
        rn = rdn.vn;
        while (rn > 0) {
            size_t au = wak_der_next(rp, rn, &atv), q;
            if (!au || atv.tag != 0x10 || !atv.cons)
                return 0;
            q = wak_der_next(atv.v, atv.vn, &o);
            if (q && wak_der_oid_is(&o, oid, oidn)) {
                if (wak_der_next(atv.v + q, atv.vn - q, &v) && (v.tag == 12 || v.tag == 19 || v.tag == 22)) {
                    *val = v.v;
                    *vn = v.vn;
                    return 1;
                }
                return 0;
            }
            rp += au;
            rn -= au;
        }
        name += used;
        n -= used;
    }
    return 0;
}

int wak_att_check(const wak_policy_t* pol, const uint8_t* spki, size_t spki_n, int alg,
    const uint8_t* msg, size_t msg_n, const uint8_t* sig, size_t sig_n)
{
    const wak_algspec_t* sp = wak_alg_lookup(alg);
    int rc;
    if (!sp)
        return WAK_E_ALG;
    if (sig_n == 0 || sig_n > WAK_SIG_MAX)
        return WAK_E_ATT_SIG;
    rc = pol->ops->verify(pol->ops->u, spki, spki_n, sp->sig, sp->hash, msg, msg_n, sig, sig_n);
    return rc == 1 ? WAK_OK : WAK_E_ATT_SIG;
}

int wak_att_signed(const wak_policy_t* pol, int alg, const uint8_t* spki, size_t spki_n,
    const uint8_t* auth_data, size_t auth_data_n, const uint8_t* cdh, const uint8_t* sig, size_t sig_n)
{
    uint8_t* msg = (uint8_t*)malloc(auth_data_n + 32);
    int rc;
    if (!msg)
        return WAK_E_NOMEM;
    memcpy(msg, auth_data, auth_data_n);
    memcpy(msg + auth_data_n, cdh, 32);
    rc = wak_att_check(pol, spki, spki_n, alg, msg, auth_data_n + 32, sig, sig_n);
    free(msg);
    return rc;
}

int wak_att_x5c(const uint8_t* stmt, size_t n, wak_reg_t* out)
{
    const uint8_t* a;
    size_t an, cnt, i;
    int r = wak_cbor_map_find_text(stmt, n, "x5c", &a, &an);
    if (r < 0)
        return WAK_E_ATT_STMT;
    if (r == 0)
        return -1;
    if (wak_cbor_array_count(a, an, &cnt) || cnt == 0 || cnt > WAK_X5C_MAX)
        return WAK_E_ATT_STMT;
    for (i = 0; i < cnt; i++) {
        const uint8_t *e, *b;
        size_t en, bn;
        if (wak_cbor_array_at(a, an, i, &e, &en) || wak_cbor_get_bytes(e, en, &b, &bn) || bn == 0 || bn > WAK_CERT_MAX)
            return WAK_E_ATT_STMT;
        out->x5c[i] = b;
        out->x5c_n[i] = bn;
    }
    out->nx5c = cnt;
    return WAK_OK;
}

int wak_att_trust(const wak_policy_t* pol, const wak_authdata_t* ad, wak_reg_t* out)
{
    const wak_roots_t* r = NULL;
    size_t i;
    for (i = 0; i < pol->nroots && !r; i++) {
        if (pol->roots[i].has_aaguid && memcmp(pol->roots[i].aaguid, ad->aaguid, 16) == 0)
            r = &pol->roots[i];
    }
    for (i = 0; i < pol->nroots && !r; i++) {
        if (!pol->roots[i].has_aaguid && pol->roots[i].n > 0)
            r = &pol->roots[i];
    }
    if (r) {
        if (!pol->ops->chain || pol->ops->chain(pol->ops->u, out->x5c, out->x5c_n, out->nx5c, r->der, r->len, r->n, pol->now_sec) != 1)
            return WAK_E_ATT_TRUST;
        out->trusted = 1;
    }
    if (!out->trusted && (pol->policy & WAK_POL_REQUIRE_TRUSTED))
        return WAK_E_ATT_TRUST;
    return WAK_OK;
}

static int eq_str(const uint8_t* v, size_t n, const char* s)
{
    return n == strlen(s) && memcmp(v, s, n) == 0;
}

static int aaguid_ok(const wak_cert_t* c, const wak_authdata_t* ad)
{
    if (!c->has_aaguid)
        return 1;
    return !c->aaguid_critical && memcmp(c->aaguid, ad->aaguid, 16) == 0;
}

static int distrusted(const wak_policy_t* pol, const wak_authdata_t* ad)
{
    size_t i;
    for (i = 0; i < pol->nroots; i++) {
        if (pol->roots[i].has_aaguid && pol->roots[i].n == 0 && memcmp(pol->roots[i].aaguid, ad->aaguid, 16) == 0)
            return 1;
    }
    return 0;
}

static int packed(const wak_policy_t* pol, const wak_authdata_t* ad, const wak_key_t* key, const uint8_t* auth_data,
    size_t auth_data_n, const uint8_t* cdh, const uint8_t* stmt, size_t stmt_n, wak_reg_t* out)
{
    const uint8_t *v, *sig;
    size_t vn, sign;
    int64_t alg;
    int rc;
    wak_cert_t c;
    if (wak_cbor_map_find_text(stmt, stmt_n, "alg", &v, &vn) != 1 || wak_cbor_get_int(v, vn, &alg))
        return WAK_E_ATT_STMT;
    if (wak_cbor_map_find_text(stmt, stmt_n, "sig", &v, &vn) != 1 || wak_cbor_get_bytes(v, vn, &sig, &sign))
        return WAK_E_ATT_STMT;
    if (wak_cbor_map_find_text(stmt, stmt_n, "ecdaaKeyId", &v, &vn) != 0)
        return WAK_E_ATT_STMT;
    if (!wak_alg_lookup(alg) || alg == WAK_ALG_RS1)
        return WAK_E_ALG;
    rc = wak_att_x5c(stmt, stmt_n, out);
    if (rc > 0)
        return rc;
    if (rc == -1) {
        if (alg != key->alg)
            return WAK_E_ALG;
        rc = wak_att_signed(pol, (int)alg, out->spki, out->spki_n, auth_data, auth_data_n, cdh, sig, sign);
        if (rc)
            return rc;
        out->att_type = WAK_ATT_SELF;
        return (pol->policy & WAK_POL_REQUIRE_TRUSTED) || distrusted(pol, ad) ? WAK_E_ATT_TRUST : WAK_OK;
    }
    rc = wak_cert_parse(out->x5c[0], out->x5c_n[0], &c);
    if (rc)
        return rc;
    if (c.version != 3 || !c.has_bc || c.bc_ca || !aaguid_ok(&c, ad))
        return WAK_E_ATT_CERT;
    if (!wak_name_attr(c.subject, c.subject_n, OID_C, sizeof OID_C, &v, &vn) || !wak_name_attr(c.subject, c.subject_n, OID_O, sizeof OID_O, &v, &vn)
        || !wak_name_attr(c.subject, c.subject_n, OID_CN, sizeof OID_CN, &v, &vn))
        return WAK_E_ATT_CERT;
    if (!wak_name_attr(c.subject, c.subject_n, OID_OU, sizeof OID_OU, &v, &vn) || !eq_str(v, vn, "Authenticator Attestation"))
        return WAK_E_ATT_CERT;
    rc = wak_att_signed(pol, (int)alg, c.spki, c.spki_n, auth_data, auth_data_n, cdh, sig, sign);
    if (rc)
        return rc;
    out->att_type = WAK_ATT_BASIC;
    return wak_att_trust(pol, ad, out);
}

static int spki_is_p256(const uint8_t* spki, size_t n)
{
    wak_tlv_t outer, alg;
    if (!wak_der_next(spki, n, &outer) || !wak_der_next(outer.v, outer.vn, &alg))
        return 0;
    return alg.total == sizeof ALGID_P256 && memcmp(outer.v, ALGID_P256, sizeof ALGID_P256) == 0;
}

static int u2f(const wak_policy_t* pol, const wak_authdata_t* ad, const wak_key_t* key, const uint8_t* cdh,
    const uint8_t* stmt, size_t stmt_n, wak_reg_t* out)
{
    const uint8_t *v, *sig;
    size_t vn, sign, mn;
    uint8_t* msg;
    wak_cert_t c;
    int rc;
    if (wak_cbor_map_find_text(stmt, stmt_n, "sig", &v, &vn) != 1 || wak_cbor_get_bytes(v, vn, &sig, &sign))
        return WAK_E_ATT_STMT;
    rc = wak_att_x5c(stmt, stmt_n, out);
    if (rc == -1 || out->nx5c != 1)
        return WAK_E_ATT_STMT;
    if (rc > 0)
        return rc;
    rc = wak_cert_parse(out->x5c[0], out->x5c_n[0], &c);
    if (rc)
        return rc;
    if (!spki_is_p256(c.spki, c.spki_n) || key->alg != WAK_ALG_ES256 || key->crv != 1)
        return WAK_E_ATT_CERT;
    mn = 1 + 32 + 32 + ad->cred_id_n + 65;
    msg = (uint8_t*)malloc(mn);
    if (!msg)
        return WAK_E_NOMEM;
    msg[0] = 0;
    memcpy(msg + 1, ad->rp_id_hash, 32);
    memcpy(msg + 33, cdh, 32);
    memcpy(msg + 65, ad->cred_id, ad->cred_id_n);
    msg[65 + ad->cred_id_n] = 4;
    memcpy(msg + 66 + ad->cred_id_n, key->x, 32);
    memcpy(msg + 98 + ad->cred_id_n, key->y, 32);
    rc = wak_att_check(pol, c.spki, c.spki_n, WAK_ALG_ES256, msg, mn, sig, sign);
    free(msg);
    if (rc)
        return rc;
    for (vn = 0; vn < 16; vn++) {
        if (ad->aaguid[vn])
            return WAK_E_ATT_STMT;
    }
    out->att_type = WAK_ATT_BASIC;
    return wak_att_trust(pol, ad, out);
}

static int apple(const wak_policy_t* pol, const wak_authdata_t* ad, const uint8_t* auth_data, size_t auth_data_n,
    const uint8_t* cdh, const uint8_t* stmt, size_t stmt_n, wak_reg_t* out)
{
    wak_cert_t c;
    wak_tlv_t seq, ctx, oct;
    dyn_hash_ctx_t h;
    uint8_t nonce[32];
    int rc = wak_att_x5c(stmt, stmt_n, out);
    if (rc == -1)
        return WAK_E_ATT_STMT;
    if (rc > 0)
        return rc;
    rc = wak_cert_parse(out->x5c[0], out->x5c_n[0], &c);
    if (rc)
        return rc;
    if (!c.ext_apple || !wak_der_next(c.ext_apple, c.ext_apple_n, &seq) || seq.total != c.ext_apple_n || seq.tag != 0x10 || !seq.cons)
        return WAK_E_ATT_CERT;
    if (!wak_der_next(seq.v, seq.vn, &ctx) || ctx.total != seq.vn || ctx.cls != 2 || ctx.tag != 1 || !ctx.cons)
        return WAK_E_ATT_CERT;
    if (!wak_der_next(ctx.v, ctx.vn, &oct) || oct.total != ctx.vn || oct.cls != 0 || oct.tag != 4 || oct.vn != 32)
        return WAK_E_ATT_CERT;
    dyn_hash_init(&h, dyn_hash_algo_by_id(DYN_HASH_SHA256));
    dyn_hash_update(&h, auth_data, auth_data_n);
    dyn_hash_update(&h, cdh, 32);
    dyn_hash_final(&h, nonce);
    if (!dyn_ct_equal(nonce, oct.v, 32))
        return WAK_E_ATT_CERT;
    if (c.spki_n != out->spki_n || memcmp(c.spki, out->spki, c.spki_n) != 0)
        return WAK_E_ATT_CERT;
    out->att_type = WAK_ATT_BASIC;
    return wak_att_trust(pol, ad, out);
}

int wak_att_verify(const wak_policy_t* pol, const wak_authdata_t* ad, const wak_key_t* key,
    const uint8_t* auth_data, size_t auth_data_n, const uint8_t* cdh, int fmt,
    const uint8_t* stmt, size_t stmt_n, wak_reg_t* out)
{
    size_t cnt;
    out->fmt = fmt;
    switch (fmt) {
    case WAK_FMT_NONE:
        if (wak_cbor_map_count(stmt, stmt_n, &cnt) || cnt != 0)
            return WAK_E_ATT_STMT;
        out->att_type = WAK_ATT_NONE;
        return (pol->policy & WAK_POL_REQUIRE_TRUSTED) || distrusted(pol, ad) ? WAK_E_ATT_TRUST : WAK_OK;
    case WAK_FMT_PACKED:
        return packed(pol, ad, key, auth_data, auth_data_n, cdh, stmt, stmt_n, out);
    case WAK_FMT_FIDO_U2F:
        return u2f(pol, ad, key, cdh, stmt, stmt_n, out);
    case WAK_FMT_APPLE:
        return apple(pol, ad, auth_data, auth_data_n, cdh, stmt, stmt_n, out);
    case WAK_FMT_TPM:
        return wak_tpm_verify(pol, ad, key, auth_data, auth_data_n, cdh, stmt, stmt_n, out);
    case WAK_FMT_ANDROID_KEY:
        return wak_android_verify(pol, ad, key, auth_data, auth_data_n, cdh, stmt, stmt_n, out);
    default:
        return WAK_E_FORMAT;
    }
}
