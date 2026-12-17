#include <stdlib.h>
#include <string.h>

#include "../dyn-hash.h"
#include "../dyn-webauthnk.h"

#define WAK_CHALLENGE_MAX 1024

static const struct {
    const char* name;
    int id;
} FORMATS[] = {
    { "none", WAK_FMT_NONE }, { "packed", WAK_FMT_PACKED }, { "tpm", WAK_FMT_TPM },
    { "android-key", WAK_FMT_ANDROID_KEY }, { "apple", WAK_FMT_APPLE }, { "fido-u2f", WAK_FMT_FIDO_U2F }
};

static int alg_allowed(const wak_policy_t* pol, int alg)
{
    size_t i;
    if (pol->nalgs == 0)
        return alg != WAK_ALG_RS1;
    for (i = 0; i < pol->nalgs; i++) {
        if (pol->algs[i] == alg)
            return 1;
    }
    return 0;
}

static int check_client(const wak_policy_t* pol, const char* want_type, uint8_t* cdh)
{
    wak_client_t c;
    char b64[(WAK_CHALLENGE_MAX + 2) / 3 * 4 + 4];
    size_t bl, i;
    int rc, found = 0;
    if (pol->challenge_n == 0 || pol->challenge_n > WAK_CHALLENGE_MAX || !pol->origins || pol->norigins == 0 || !pol->rp_id)
        return WAK_E_ARG;
    rc = wak_client_parse(pol->client_json, pol->client_json_n, &c);
    if (rc)
        return rc;
    rc = WAK_OK;
    if (strcmp(c.type, want_type) != 0) {
        rc = WAK_E_TYPE;
        goto done;
    }
    bl = wak_b64url_encode(pol->challenge, pol->challenge_n, b64);
    if (strlen(c.challenge) != bl || !dyn_ct_equal((const uint8_t*)c.challenge, (const uint8_t*)b64, bl)) {
        rc = WAK_E_CHALLENGE;
        goto done;
    }
    for (i = 0; i < pol->norigins; i++) {
        if (strcmp(c.origin, pol->origins[i]) == 0)
            found = 1;
    }
    if (!found) {
        rc = WAK_E_ORIGIN;
        goto done;
    }
    if (c.has_cross && c.cross && !(pol->policy & WAK_POL_ALLOW_CROSS)) {
        rc = WAK_E_CROSS_ORIGIN;
        goto done;
    }
    if (c.top_origin) {
        found = 0;
        if (!c.cross || !(pol->policy & WAK_POL_ALLOW_CROSS)) {
            rc = WAK_E_TOP_ORIGIN;
            goto done;
        }
        for (i = 0; i < pol->ntop; i++) {
            if (strcmp(c.top_origin, pol->top_origins[i]) == 0)
                found = 1;
        }
        if (!found)
            rc = WAK_E_TOP_ORIGIN;
    }
done:
    wak_client_free(&c);
    if (rc == WAK_OK)
        dyn_hash_oneshot(dyn_hash_algo_by_id(DYN_HASH_SHA256), pol->client_json, pol->client_json_n, cdh);
    return rc;
}

static int check_flags(const wak_policy_t* pol, const wak_authdata_t* ad)
{
    uint8_t h[32];
    dyn_hash_oneshot(dyn_hash_algo_by_id(DYN_HASH_SHA256), (const uint8_t*)pol->rp_id, strlen(pol->rp_id), h);
    if (!dyn_ct_equal(h, ad->rp_id_hash, 32))
        return WAK_E_RPID;
    if (!(pol->policy & WAK_POL_NO_UP) && !(ad->flags & WAK_FLAG_UP))
        return WAK_E_UP;
    if ((pol->policy & WAK_POL_REQUIRE_UV) && !(ad->flags & WAK_FLAG_UV))
        return WAK_E_UV;
    if (!(ad->flags & WAK_FLAG_BE) && (ad->flags & WAK_FLAG_BS))
        return WAK_E_BE_BS;
    if ((pol->policy & WAK_POL_REQUIRE_BE) && !(ad->flags & WAK_FLAG_BE))
        return WAK_E_BE_BS;
    if ((pol->policy & WAK_POL_FORBID_BE) && (ad->flags & WAK_FLAG_BE))
        return WAK_E_BE_BS;
    return WAK_OK;
}

static int key_prepare(const wak_policy_t* pol, const uint8_t* cose, size_t cose_n, wak_key_t* key, uint8_t* spki, size_t* spki_n)
{
    int rc = wak_cose_parse(cose, cose_n, key);
    if (rc)
        return rc;
    if (!alg_allowed(pol, key->alg))
        return WAK_E_ALG;
    rc = wak_cose_spki(key, spki, WAK_SPKI_MAX, spki_n);
    if (rc)
        return rc;
    if (pol->ops->key_ok && pol->ops->key_ok(pol->ops->u, spki, *spki_n) != 1)
        return WAK_E_COSE;
    return WAK_OK;
}

int wak_verify_registration(const wak_policy_t* pol, const uint8_t* att_obj, size_t att_obj_n, wak_reg_t* out)
{
    uint8_t cdh[32];
    const uint8_t *v, *fmt, *stmt;
    size_t vn, fmt_n, stmt_n, len, i;
    int rc, fid = 0;
    memset(out, 0, sizeof *out);
    if (!pol->ops || !pol->ops->verify)
        return WAK_E_ARG;
    rc = check_client(pol, "webauthn.create", cdh);
    if (rc)
        return rc;
    if (att_obj_n == 0 || att_obj_n > 262144u)
        return WAK_E_LIMIT;
    rc = wak_cbor_item_len(att_obj, att_obj_n, 0, &len);
    if (rc == WAK_E_LIMIT)
        return rc;
    if (rc || len != att_obj_n || !wak_cbor_is_map(att_obj, att_obj_n))
        return WAK_E_CBOR;
    out->att_obj = att_obj;
    out->att_obj_n = att_obj_n;
    if (wak_cbor_map_find_text(att_obj, att_obj_n, "fmt", &v, &vn) != 1 || wak_cbor_get_text(v, vn, &fmt, &fmt_n))
        return WAK_E_CBOR;
    if (wak_cbor_map_find_text(att_obj, att_obj_n, "authData", &v, &vn) != 1 || wak_cbor_get_bytes(v, vn, &out->auth_data, &out->auth_data_n))
        return WAK_E_CBOR;
    if (wak_cbor_map_find_text(att_obj, att_obj_n, "attStmt", &stmt, &stmt_n) != 1 || !wak_cbor_is_map(stmt, stmt_n))
        return WAK_E_CBOR;
    rc = wak_authdata_parse(out->auth_data, out->auth_data_n, 1, &out->ad);
    if (rc)
        return rc;
    rc = check_flags(pol, &out->ad);
    if (rc)
        return rc;
    rc = key_prepare(pol, out->ad.cose, out->ad.cose_n, &out->key, out->spki, &out->spki_n);
    if (rc)
        return rc;
    for (i = 0; i < sizeof FORMATS / sizeof FORMATS[0]; i++) {
        if (strlen(FORMATS[i].name) == fmt_n && memcmp(FORMATS[i].name, fmt, fmt_n) == 0)
            fid = FORMATS[i].id;
    }
    if (!fid || !(pol->formats & (unsigned)fid))
        return WAK_E_FORMAT;
    return wak_att_verify(pol, &out->ad, &out->key, out->auth_data, out->auth_data_n, cdh, fid, stmt, stmt_n, out);
}

int wak_verify_assertion(const wak_policy_t* pol, const wak_assert_in_t* in, wak_assert_t* out)
{
    uint8_t cdh[32], spki[WAK_SPKI_MAX];
    size_t spki_n, mn;
    uint8_t* msg;
    const wak_algspec_t* sp;
    int rc, ok;
    memset(out, 0, sizeof *out);
    if (!pol->ops || !pol->ops->verify)
        return WAK_E_ARG;
    rc = check_client(pol, "webauthn.get", cdh);
    if (rc)
        return rc;
    if (in->auth_data_n > 65536u)
        return WAK_E_LIMIT;
    rc = wak_authdata_parse(in->auth_data, in->auth_data_n, 0, &out->ad);
    if (rc)
        return rc;
    rc = check_flags(pol, &out->ad);
    if (rc)
        return rc;
    if (in->check_be && ((out->ad.flags & WAK_FLAG_BE) != 0) != (in->stored_be != 0))
        return WAK_E_BE_BS;
    rc = key_prepare(pol, in->cose, in->cose_n, &out->key, spki, &spki_n);
    if (rc)
        return rc;
    sp = wak_alg_lookup(out->key.alg);
    if (!sp || in->signature_n == 0 || in->signature_n > 8192u)
        return WAK_E_SIG;
    mn = in->auth_data_n + 32;
    msg = (uint8_t*)malloc(mn);
    if (!msg)
        return WAK_E_NOMEM;
    memcpy(msg, in->auth_data, in->auth_data_n);
    memcpy(msg + in->auth_data_n, cdh, 32);
    ok = pol->ops->verify(pol->ops->u, spki, spki_n, sp->sig, sp->hash, msg, mn, in->signature, in->signature_n);
    free(msg);
    if (ok != 1)
        return WAK_E_SIG;
    if (out->ad.sign_count != 0 || in->stored_count != 0) {
        if (out->ad.sign_count <= in->stored_count) {
            out->regression = 1;
            if (!(pol->policy & WAK_POL_ALLOW_REGRESSION))
                return WAK_E_COUNTER;
        }
    }
    return WAK_OK;
}
