#include <string.h>

#include "../dyn-webauthnk.h"

#define TAG_PURPOSE 1u
#define TAG_ALL_APPS 600u
#define TAG_ORIGIN 702u
#define KM_ORIGIN_GENERATED 0
#define KM_PURPOSE_SIGN 2

typedef struct {
    int has_all_apps;
    int has_origin;
    int origin_ok;
    int has_sign;
} authz_t;

static int small_int(const wak_tlv_t* t, int64_t* out)
{
    size_t i;
    int64_t v = 0;
    if (t->cls != 0 || t->tag != 2 || t->cons || t->vn == 0 || t->vn > 7 || (t->v[0] & 0x80u))
        return 0;
    for (i = 0; i < t->vn; i++)
        v = (v << 8) | t->v[i];
    *out = v;
    return 1;
}

static int scan_list(const uint8_t* p, size_t n, authz_t* z)
{
    wak_tlv_t t, in;
    size_t used;
    int64_t iv;
    memset(z, 0, sizeof *z);
    z->origin_ok = 1;
    while (n > 0) {
        used = wak_der_next(p, n, &t);
        if (!used)
            return 0;
        if (t.cls == 2 && t.cons) {
            if (t.tag == TAG_ALL_APPS) {
                z->has_all_apps = 1;
            } else if (t.tag == TAG_ORIGIN) {
                if (!wak_der_next(t.v, t.vn, &in) || in.total != t.vn || !small_int(&in, &iv))
                    return 0;
                z->has_origin = 1;
                if (iv != KM_ORIGIN_GENERATED)
                    z->origin_ok = 0;
            } else if (t.tag == TAG_PURPOSE) {
                const uint8_t* sp;
                size_t sn, su;
                if (!wak_der_next(t.v, t.vn, &in) || in.total != t.vn || in.cls != 0 || in.tag != 0x11)
                    return 0;
                sp = in.v;
                sn = in.vn;
                while (sn > 0) {
                    wak_tlv_t e;
                    su = wak_der_next(sp, sn, &e);
                    if (!su || !small_int(&e, &iv))
                        return 0;
                    if (iv == KM_PURPOSE_SIGN)
                        z->has_sign = 1;
                    sp += su;
                    sn -= su;
                }
            }
        }
        p += used;
        n -= used;
    }
    return 1;
}

static int key_desc(const uint8_t* ext, size_t en, const uint8_t* cdh, int hw, int* ok)
{
    wak_tlv_t seq, t[8];
    const uint8_t* p;
    size_t n, used, i;
    authz_t sw, tee;
    static const unsigned TAGS[8] = { 2, 10, 2, 10, 4, 4, 0x10, 0x10 };
    *ok = 0;
    if (!wak_der_next(ext, en, &seq) || seq.total != en || seq.tag != 0x10 || !seq.cons)
        return 0;
    p = seq.v;
    n = seq.vn;
    for (i = 0; i < 8; i++) {
        used = wak_der_next(p, n, &t[i]);
        if (!used || t[i].cls != 0 || t[i].tag != TAGS[i])
            return 0;
        p += used;
        n -= used;
    }
    if (n != 0 || t[4].vn != 32 || memcmp(t[4].v, cdh, 32) != 0)
        return 1;
    if (!scan_list(t[6].v, t[6].vn, &sw) || !scan_list(t[7].v, t[7].vn, &tee))
        return 0;
    if (sw.has_all_apps || tee.has_all_apps)
        return 1;
    if (hw) {
        if (!tee.has_origin || !tee.origin_ok || !tee.has_sign)
            return 1;
    } else {
        if (!(sw.has_origin || tee.has_origin) || !sw.origin_ok || !tee.origin_ok || !(sw.has_sign || tee.has_sign))
            return 1;
    }
    *ok = 1;
    return 1;
}

int wak_android_verify(const wak_policy_t* pol, const wak_authdata_t* ad, const wak_key_t* key,
    const uint8_t* auth_data, size_t auth_data_n, const uint8_t* cdh,
    const uint8_t* stmt, size_t stmt_n, wak_reg_t* out)
{
    const uint8_t *v, *sig;
    size_t vn, sign;
    int64_t alg;
    wak_cert_t c;
    int rc, ok;
    (void)key;
    if (wak_cbor_map_find_text(stmt, stmt_n, "alg", &v, &vn) != 1 || wak_cbor_get_int(v, vn, &alg))
        return WAK_E_ATT_STMT;
    if (wak_cbor_map_find_text(stmt, stmt_n, "sig", &v, &vn) != 1 || wak_cbor_get_bytes(v, vn, &sig, &sign))
        return WAK_E_ATT_STMT;
    if (!wak_alg_lookup(alg) || alg == WAK_ALG_RS1)
        return WAK_E_ALG;
    rc = wak_att_x5c(stmt, stmt_n, out);
    if (rc == -1)
        return WAK_E_ATT_STMT;
    if (rc > 0)
        return rc;
    rc = wak_cert_parse(out->x5c[0], out->x5c_n[0], &c);
    if (rc)
        return rc;
    if (c.spki_n != out->spki_n || memcmp(c.spki, out->spki, c.spki_n) != 0 || !c.ext_android)
        return WAK_E_ATT_CERT;
    if (!key_desc(c.ext_android, c.ext_android_n, cdh, (pol->policy & WAK_POL_REQUIRE_HW_KEY) != 0, &ok) || !ok)
        return WAK_E_ATT_CERT;
    rc = wak_att_signed(pol, (int)alg, c.spki, c.spki_n, auth_data, auth_data_n, cdh, sig, sign);
    if (rc)
        return rc;
    out->att_type = WAK_ATT_BASIC;
    return wak_att_trust(pol, ad, out);
}
