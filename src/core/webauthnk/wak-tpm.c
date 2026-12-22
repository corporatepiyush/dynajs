#include <string.h>

#include "../dyn-hash.h"
#include "../dyn-webauthnk.h"

#define TPM_ALG_RSA 0x0001u
#define TPM_ALG_ECC 0x0023u
#define TPM_ALG_NULL 0x0010u
#define TPM_GENERATED 0xFF544347u
#define TPM_ST_ATTEST_CERTIFY 0x8017u

static const uint8_t OID_AIK_EKU[] = { 0x67, 0x81, 0x05, 0x08, 0x03 };
static const uint8_t OID_TPM_MFG[] = { 0x67, 0x81, 0x05, 0x02, 0x01 };
static const uint8_t OID_TPM_PART[] = { 0x67, 0x81, 0x05, 0x02, 0x02 };
static const uint8_t OID_TPM_FW[] = { 0x67, 0x81, 0x05, 0x02, 0x03 };

typedef struct {
    const uint8_t* p;
    size_t n;
    size_t i;
    int bad;
} rd_t;

static uint32_t rd_u(rd_t* r, size_t k)
{
    uint32_t v = 0;
    size_t j;
    if (r->bad || r->n - r->i < k) {
        r->bad = 1;
        return 0;
    }
    for (j = 0; j < k; j++)
        v = (v << 8) | r->p[r->i + j];
    r->i += k;
    return v;
}

static const uint8_t* rd_b(rd_t* r, size_t k)
{
    const uint8_t* p;
    if (r->bad || r->n - r->i < k) {
        r->bad = 1;
        return NULL;
    }
    p = r->p + r->i;
    r->i += k;
    return p;
}

static const uint8_t* rd_2b(rd_t* r, size_t* len)
{
    *len = rd_u(r, 2);
    return rd_b(r, *len);
}

static int name_hash(uint32_t alg, int* h)
{
    switch (alg) {
    case 0x0004:
        *h = DYN_HASH_SHA1;
        return 1;
    case 0x000B:
        *h = DYN_HASH_SHA256;
        return 1;
    case 0x000C:
        *h = DYN_HASH_SHA384;
        return 1;
    case 0x000D:
        *h = DYN_HASH_SHA512;
        return 1;
    default:
        return 0;
    }
}

static int sig_hash(int hash, int* h)
{
    switch (hash) {
    case WAK_HASH_SHA1:
        *h = DYN_HASH_SHA1;
        return 1;
    case WAK_HASH_SHA256:
        *h = DYN_HASH_SHA256;
        return 1;
    case WAK_HASH_SHA384:
        *h = DYN_HASH_SHA384;
        return 1;
    case WAK_HASH_SHA512:
        *h = DYN_HASH_SHA512;
        return 1;
    default:
        return 0;
    }
}

static int pub_matches(const uint8_t* pa, size_t pn, const wak_key_t* key, uint32_t* name_alg)
{
    rd_t r = { pa, pn, 0, 0 };
    uint32_t type = rd_u(&r, 2), sym, scheme, kdf, curve, bits, exp;
    size_t apl, ul, vl;
    const uint8_t *u, *v;
    *name_alg = rd_u(&r, 2);
    (void)rd_u(&r, 4);
    apl = rd_u(&r, 2);
    (void)rd_b(&r, apl);
    sym = rd_u(&r, 2);
    if (sym != TPM_ALG_NULL) {
        (void)rd_u(&r, 2);
        (void)rd_u(&r, 2);
    }
    scheme = rd_u(&r, 2);
    if (scheme != TPM_ALG_NULL)
        (void)rd_u(&r, 2);
    if (r.bad)
        return 0;
    if (type == TPM_ALG_RSA) {
        bits = rd_u(&r, 2);
        exp = rd_u(&r, 4);
        u = rd_2b(&r, &ul);
        if (r.bad || r.i != r.n || key->kty != WAK_KTY_RSA || bits != key->nl * 8 || ul != key->nl || memcmp(u, key->n, ul) != 0)
            return 0;
        if (exp == 0)
            exp = 65537u;
        {
            uint32_t ke = 0;
            size_t j;
            for (j = 0; j < key->el; j++)
                ke = (ke << 8) | key->e[j];
            return ke == exp;
        }
    }
    if (type == TPM_ALG_ECC) {
        curve = rd_u(&r, 2);
        kdf = rd_u(&r, 2);
        if (kdf != TPM_ALG_NULL)
            (void)rd_u(&r, 2);
        u = rd_2b(&r, &ul);
        v = rd_2b(&r, &vl);
        if (r.bad || r.i != r.n || key->kty != WAK_KTY_EC2)
            return 0;
        if (!((curve == 3 && key->crv == 1) || (curve == 4 && key->crv == 2) || (curve == 5 && key->crv == 3)))
            return 0;
        return ul == key->xl && vl == key->yl && memcmp(u, key->x, ul) == 0 && memcmp(v, key->y, vl) == 0;
    }
    return 0;
}

static int cert_info_ok(const uint8_t* ci, size_t cn, const uint8_t* pa, size_t pn, uint32_t name_alg, const uint8_t* want_extra,
    size_t want_n)
{
    rd_t r = { ci, cn, 0, 0 };
    size_t l, nl;
    const uint8_t *extra, *name;
    int nh;
    dyn_hash_ctx_t h;
    uint8_t dg[DYN_HASH_MAX_DIGEST];
    if (rd_u(&r, 4) != TPM_GENERATED || rd_u(&r, 2) != TPM_ST_ATTEST_CERTIFY)
        return 0;
    (void)rd_2b(&r, &l);
    extra = rd_2b(&r, &l);
    if (r.bad || l != want_n || memcmp(extra, want_extra, l) != 0)
        return 0;
    (void)rd_b(&r, 17);
    (void)rd_b(&r, 8);
    name = rd_2b(&r, &nl);
    (void)rd_2b(&r, &l);
    if (r.bad || r.i != r.n || !name_hash(name_alg, &nh))
        return 0;
    dyn_hash_init(&h, dyn_hash_algo_by_id((dyn_hash_algo_id)nh));
    dyn_hash_update(&h, pa, pn);
    dyn_hash_final(&h, dg);
    {
        unsigned dl = dyn_hash_algo_by_id((dyn_hash_algo_id)nh)->digest_size;
        return nl == 2 + dl && name[0] == (uint8_t)(name_alg >> 8) && name[1] == (uint8_t)(name_alg & 0xFFu) && memcmp(name + 2, dg, dl) == 0;
    }
}

static int san_has_tpm_attrs(const wak_cert_t* c)
{
    const uint8_t* p = c->san;
    size_t n = c->san_n, used;
    wak_tlv_t t, name;
    while (n > 0) {
        const uint8_t* v;
        size_t vn;
        used = wak_der_next(p, n, &t);
        if (!used)
            return 0;
        if (t.cls == 2 && t.tag == 4 && t.cons && wak_der_next(t.v, t.vn, &name) && name.total == t.vn && name.tag == 0x10) {
            if (wak_name_attr(name.v, name.vn, OID_TPM_MFG, sizeof OID_TPM_MFG, &v, &vn)
                && wak_name_attr(name.v, name.vn, OID_TPM_PART, sizeof OID_TPM_PART, &v, &vn)
                && wak_name_attr(name.v, name.vn, OID_TPM_FW, sizeof OID_TPM_FW, &v, &vn))
                return 1;
        }
        p += used;
        n -= used;
    }
    return 0;
}

static int eku_has_aik(const wak_cert_t* c)
{
    const uint8_t* p = c->eku;
    size_t n = c->eku_n, used;
    wak_tlv_t t;
    while (n > 0) {
        used = wak_der_next(p, n, &t);
        if (!used)
            return 0;
        if (wak_der_oid_is(&t, OID_AIK_EKU, sizeof OID_AIK_EKU))
            return 1;
        p += used;
        n -= used;
    }
    return 0;
}

int wak_tpm_verify(const wak_policy_t* pol, const wak_authdata_t* ad, const wak_key_t* key,
    const uint8_t* auth_data, size_t auth_data_n, const uint8_t* cdh,
    const uint8_t* stmt, size_t stmt_n, wak_reg_t* out)
{
    const uint8_t *v, *sig, *ci, *pa;
    size_t vn, sign, cn, pn;
    int64_t alg;
    const wak_algspec_t* sp;
    wak_cert_t c;
    dyn_hash_ctx_t h;
    uint8_t dg[DYN_HASH_MAX_DIGEST];
    uint32_t name_alg;
    int hid, rc;
    if (wak_cbor_map_find_text(stmt, stmt_n, "ver", &v, &vn) != 1 || wak_cbor_get_text(v, vn, &v, &vn) || vn != 3 || memcmp(v, "2.0", 3) != 0)
        return WAK_E_ATT_STMT;
    if (wak_cbor_map_find_text(stmt, stmt_n, "alg", &v, &vn) != 1 || wak_cbor_get_int(v, vn, &alg))
        return WAK_E_ATT_STMT;
    if (wak_cbor_map_find_text(stmt, stmt_n, "sig", &v, &vn) != 1 || wak_cbor_get_bytes(v, vn, &sig, &sign))
        return WAK_E_ATT_STMT;
    if (wak_cbor_map_find_text(stmt, stmt_n, "certInfo", &v, &vn) != 1 || wak_cbor_get_bytes(v, vn, &ci, &cn))
        return WAK_E_ATT_STMT;
    if (wak_cbor_map_find_text(stmt, stmt_n, "pubArea", &v, &vn) != 1 || wak_cbor_get_bytes(v, vn, &pa, &pn))
        return WAK_E_ATT_STMT;
    if (wak_cbor_map_find_text(stmt, stmt_n, "ecdaaKeyId", &v, &vn) != 0)
        return WAK_E_ATT_STMT;
    sp = wak_alg_lookup(alg);
    if (!sp || !sig_hash(sp->hash, &hid))
        return WAK_E_ALG;
    rc = wak_att_x5c(stmt, stmt_n, out);
    if (rc == -1)
        return WAK_E_ATT_STMT;
    if (rc > 0)
        return rc;
    if (!pub_matches(pa, pn, key, &name_alg))
        return WAK_E_ATT_STMT;
    dyn_hash_init(&h, dyn_hash_algo_by_id((dyn_hash_algo_id)hid));
    dyn_hash_update(&h, auth_data, auth_data_n);
    dyn_hash_update(&h, cdh, 32);
    dyn_hash_final(&h, dg);
    if (!cert_info_ok(ci, cn, pa, pn, name_alg, dg, dyn_hash_algo_by_id((dyn_hash_algo_id)hid)->digest_size))
        return WAK_E_ATT_STMT;
    rc = wak_cert_parse(out->x5c[0], out->x5c_n[0], &c);
    if (rc)
        return rc;
    if (c.version != 3 || c.subject_n != 0 || !c.has_san || !san_has_tpm_attrs(&c) || !c.has_eku || !eku_has_aik(&c) || !c.has_bc || c.bc_ca)
        return WAK_E_ATT_CERT;
    if (c.has_aaguid && (c.aaguid_critical || memcmp(c.aaguid, ad->aaguid, 16) != 0))
        return WAK_E_ATT_CERT;
    rc = wak_att_check(pol, c.spki, c.spki_n, (int)alg, ci, cn, sig, sign);
    if (rc)
        return rc;
    out->att_type = WAK_ATT_BASIC;
    return wak_att_trust(pol, ad, out);
}
