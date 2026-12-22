#include <stdlib.h>
#include <string.h>

#include "../dyn-ctapk.h"

#define CMD_MAKE_CREDENTIAL 0x01
#define CMD_GET_ASSERTION 0x02
#define CMD_GET_INFO 0x04
#define CMD_CLIENT_PIN 0x06
#define CMD_GET_NEXT_ASSERTION 0x08
#define CMD_CRED_MGMT 0x0A
#define CMD_CRED_MGMT_PRE 0x41

#define SUB_PIN_RETRIES 1
#define SUB_KEY_AGREEMENT 2
#define SUB_SET_PIN 3
#define SUB_CHANGE_PIN 4
#define SUB_PIN_TOKEN 5
#define SUB_UV_TOKEN 6
#define SUB_UV_RETRIES 7
#define SUB_PIN_PERM_TOKEN 9

#define CM_META 1
#define CM_RPS_BEGIN 2
#define CM_RPS_NEXT 3
#define CM_CREDS_BEGIN 4
#define CM_CREDS_NEXT 5
#define CM_DELETE 6

#define PERM_MC 1u
#define PERM_GA 2u
#define PERM_CM 4u

typedef struct {
    int has_param;
    int opt_uv;
    uint8_t param[32];
    size_t param_len;
} auth_t;

static void w_uint(dyn_sb_t* b, uint64_t v) { wak_w_head(b, 0, v); }

static void w_map(dyn_sb_t* b, size_t n) { wak_w_head(b, 5, n); }

static void w_str(dyn_sb_t* b, const char* s) { wak_w_text(b, s, strlen(s)); }

static void w_descriptors(dyn_sb_t* b, const ctap_bytes_t* const* list, size_t n)
{
    size_t i;
    wak_w_head(b, 4, n);
    for (i = 0; i < n; i++) {
        w_map(b, 2);
        w_str(b, "id");
        wak_w_bytes(b, list[i]->id, list[i]->n);
        w_str(b, "type");
        w_str(b, "public-key");
    }
}

/* Sends one CTAP2 command; on success `out` owns a copy of the response map (empty when there is none). */
static int call(ctap_op_t* op, const uint8_t* req, size_t n, ctap_blob_t* out)
{
    const uint8_t* r;
    size_t rn, len;
    int rc;
    if (n > CTAP_MSG_MAX || (uint64_t)n > op->info.max_msg)
        return CTAP_E_LIMIT;
    rc = ctap_hid_transact(&op->ch, CTAPHID_CBOR, req, n);
    if (rc == CTAP_E_HID)
        op->status = op->ch.hid_error;
    if (rc)
        return rc;
    r = op->ch.rx.buf;
    rn = op->ch.rx.total;
    if (rn < 1)
        return CTAP_E_PROTOCOL;
    if (r[0]) {
        op->status = r[0];
        return CTAP_E_STATUS;
    }
    if (rn > 1) {
        if (wak_cbor_item_len(r + 1, rn - 1, 0, &len) || len != rn - 1 || !wak_cbor_is_map(r + 1, len))
            return CTAP_E_PROTOCOL;
        out->p = (uint8_t*)malloc(rn - 1);
        if (!out->p)
            return CTAP_E_NOMEM;
        memcpy(out->p, r + 1, rn - 1);
        out->n = rn - 1;
    }
    return CTAP_OK;
}

static int call_sb(ctap_op_t* op, dyn_sb_t* b, ctap_blob_t* out)
{
    int rc = b->oom ? CTAP_E_NOMEM : call(op, (const uint8_t*)b->p, b->n, out);
    dyn_sb_free(b);
    return rc;
}

static int begin(ctap_op_t* op)
{
    const uint8_t req = CMD_GET_INFO;
    uint8_t nonce[8];
    int rc;
    op->status = 0;
    op->info.max_msg = 1024;
    op->ch.io = op->io;
    op->ch.deadline = op->io->now_ms(op->io->u) + op->timeout_ms;
    if (op->crypto->random(op->crypto->u, nonce, sizeof nonce))
        return CTAP_E_CRYPTO;
    rc = ctap_hid_open_channel(&op->ch, nonce);
    if (rc == CTAP_E_HID)
        op->status = op->ch.hid_error;
    if (rc)
        return rc;
    rc = call(op, &req, 1, &op->info_raw);
    if (rc)
        return rc;
    return ctap_info_parse(op->info_raw.p, op->info_raw.n, &op->info);
}

static uint8_t sel_proto(const ctap_op_t* op)
{
    if (op->info.proto2)
        return 2;
    if (op->info.proto1)
        return 1;
    return 0;
}

static void w_cose_ec2_pub(dyn_sb_t* b, const uint8_t own[64])
{
    w_map(b, 5);
    wak_w_int(b, 1);
    wak_w_int(b, WAK_KTY_EC2);
    wak_w_int(b, 3);
    wak_w_int(b, -25);
    wak_w_int(b, -1);
    wak_w_int(b, 1);
    wak_w_int(b, -2);
    wak_w_bytes(b, own, 32);
    wak_w_int(b, -3);
    wak_w_bytes(b, own + 32, 32);
}

static int kdf_for(const ctap_crypto_t* c, uint8_t proto, const uint8_t z[32], uint8_t keys[64])
{
    static const char hmac_info[] = "CTAP2 HMAC key\001";
    static const char aes_info[] = "CTAP2 AES key\001";
    const uint8_t salt[32] = { 0 };
    uint8_t prk[32];
    int rc;
    if (proto == 1) {
        if (c->sha256(c->u, z, 32, keys))
            return CTAP_E_CRYPTO;
        memcpy(keys + 32, keys, 32);
        return CTAP_OK;
    }
    rc = c->hmac256(c->u, salt, 32, z, 32, prk)
        || c->hmac256(c->u, prk, 32, (const uint8_t*)hmac_info, sizeof hmac_info - 1, keys)
        || c->hmac256(c->u, prk, 32, (const uint8_t*)aes_info, sizeof aes_info - 1, keys + 32);
    ctap_wipe(prk, sizeof prk);
    return rc ? CTAP_E_CRYPTO : CTAP_OK;
}

static int proto_encrypt(const ctap_op_t* op, const uint8_t* pt, size_t n, uint8_t* out, size_t* out_n)
{
    const ctap_crypto_t* c = op->crypto;
    static const uint8_t zero_iv[16] = { 0 };
    if (op->auth_proto == 1) {
        if (c->aes256cbc(c->u, 1, op->sec.keys + 32, zero_iv, pt, n, out))
            return CTAP_E_CRYPTO;
        *out_n = n;
        return CTAP_OK;
    }
    if (c->random(c->u, out, 16) || c->aes256cbc(c->u, 1, op->sec.keys + 32, out, pt, n, out + 16))
        return CTAP_E_CRYPTO;
    *out_n = 16u + n;
    return CTAP_OK;
}

static int proto_decrypt(const ctap_op_t* op, const uint8_t* in, size_t n, uint8_t* out, size_t* out_n)
{
    const ctap_crypto_t* c = op->crypto;
    static const uint8_t zero_iv[16] = { 0 };
    if (op->auth_proto == 1) {
        if (!n || (n % 16u) || c->aes256cbc(c->u, 0, op->sec.keys + 32, zero_iv, in, n, out))
            return CTAP_E_CRYPTO;
        *out_n = n;
        return CTAP_OK;
    }
    if (n < 32u || ((n - 16u) % 16u) || c->aes256cbc(c->u, 0, op->sec.keys + 32, in, in + 16, n - 16u, out))
        return CTAP_E_CRYPTO;
    *out_n = n - 16u;
    return CTAP_OK;
}

static int proto_mac(const ctap_op_t* op, const uint8_t key[32], const uint8_t* msg, size_t mn, uint8_t out[32], size_t* out_n)
{
    uint8_t full[32];
    if (op->crypto->hmac256(op->crypto->u, key, 32, msg, mn, full))
        return CTAP_E_CRYPTO;
    *out_n = op->auth_proto == 1 ? 16u : 32u;
    memcpy(out, full, *out_n);
    ctap_wipe(full, sizeof full);
    return CTAP_OK;
}

static int key_agreement(ctap_op_t* op, uint8_t own_xy[64])
{
    const ctap_crypto_t* c = op->crypto;
    ctap_blob_t resp = { NULL, 0 };
    const uint8_t* v;
    size_t vn;
    uint8_t peer[64];
    dyn_sb_t b;
    int rc;
    dyn_sb_init(&b);
    dyn_sb_putc(&b, CMD_CLIENT_PIN);
    w_map(&b, 2);
    w_uint(&b, 1);
    w_uint(&b, op->auth_proto);
    w_uint(&b, 2);
    w_uint(&b, SUB_KEY_AGREEMENT);
    rc = call_sb(op, &b, &resp);
    if (rc)
        return rc;
    if (!resp.p || wak_cbor_map_find_int(resp.p, resp.n, 1, &v, &vn) != 1)
        rc = CTAP_E_PROTOCOL;
    else
        rc = ctap_ec2_parse(v, vn, peer);
    free(resp.p);
    if (rc)
        return rc;
    if (c->ecdh_p256(c->u, peer, own_xy, op->sec.z))
        return CTAP_E_PROTOCOL;
    return kdf_for(c, op->auth_proto, op->sec.z, op->sec.keys);
}

static int pin_hash_enc(ctap_op_t* op, uint8_t enc[32], size_t* enc_n)
{
    if (op->crypto->sha256(op->crypto->u, op->pin, op->pin_n, op->sec.pin_hash))
        return CTAP_E_CRYPTO;
    return proto_encrypt(op, op->sec.pin_hash, 16, enc, enc_n);
}

static int fetch_token(ctap_op_t* op, unsigned perm, const char* rp_id, uint8_t own[64], int keep_own)
{
    ctap_blob_t resp = { NULL, 0 };
    const uint8_t *v, *t;
    size_t vn, tn, enc_n = 0, want_tn, pt_n = 0;
    uint8_t enc[32], tok_pt[48];
    dyn_sb_t b;
    int sub, with_pin = op->pin != NULL, has_perm = 0, rc;
    rc = key_agreement(op, own);
    if (rc)
        return rc;
    if (with_pin) {
        rc = pin_hash_enc(op, enc, &enc_n);
        if (rc)
            return rc;
    }
    if (!with_pin) {
        sub = SUB_UV_TOKEN;
        has_perm = 1;
    } else if (op->info.puat == 1) {
        sub = SUB_PIN_PERM_TOKEN;
        has_perm = rp_id != NULL;
    } else {
        sub = SUB_PIN_TOKEN;
    }
    dyn_sb_init(&b);
    dyn_sb_putc(&b, CMD_CLIENT_PIN);
    w_map(&b, 3u + (with_pin ? 1u : 0u) + (sub != SUB_PIN_TOKEN ? (has_perm ? 2u : 1u) : 0u));
    w_uint(&b, 1);
    w_uint(&b, op->auth_proto);
    w_uint(&b, 2);
    w_uint(&b, (uint64_t)sub);
    w_uint(&b, 3);
    w_cose_ec2_pub(&b, own);
    if (with_pin) {
        w_uint(&b, 6);
        wak_w_bytes(&b, enc, enc_n);
    }
    if (sub != SUB_PIN_TOKEN) {
        w_uint(&b, 9);
        w_uint(&b, perm);
        if (has_perm) {
            w_uint(&b, 10);
            w_str(&b, rp_id);
        }
    }
    rc = call_sb(op, &b, &resp);
    (void)keep_own;
    if (rc)
        return rc;
    want_tn = op->auth_proto == 1 ? 32u : 48u;
    if (!resp.p || wak_cbor_map_find_int(resp.p, resp.n, 2, &v, &vn) != 1 || wak_cbor_get_bytes(v, vn, &t, &tn)
        || tn != want_tn) {
        rc = CTAP_E_PROTOCOL;
    } else {
        rc = proto_decrypt(op, t, tn, tok_pt, &pt_n);
        if (rc == CTAP_OK && pt_n != 32u)
            rc = CTAP_E_PROTOCOL;
        if (rc == CTAP_OK)
            memcpy(op->sec.token, tok_pt, 32);
        ctap_wipe(tok_pt, sizeof tok_pt);
    }
    free(resp.p);
    return rc;
}

static int authorize(ctap_op_t* op, unsigned perm, const char* rp_id, const uint8_t* cdh, auth_t* a, uint8_t own[64], int* have_keys)
{
    const ctap_info_t* in = &op->info;
    uint64_t min = in->min_pin > 4 ? in->min_pin : 4;
    int rc;
    memset(a, 0, sizeof *a);
    *have_keys = 0;
    if (!op->pin && !op->uv)
        return CTAP_OK;
    if (op->uv) {
        if (in->uv != 1)
            return CTAP_E_UNSUPPORTED;
        if (in->puat != 1) {
            a->opt_uv = 1;
            return CTAP_OK;
        }
    } else {
        if (in->client_pin == 0)
            return CTAP_E_PIN_NOT_SET;
        if (in->client_pin != 1 || (in->no_mcga == 1 && (perm & (PERM_MC | PERM_GA))))
            return CTAP_E_UNSUPPORTED;
        if ((uint64_t)op->pin_points < min || op->pin_n > CTAP_PIN_MAX)
            return CTAP_E_PIN_POLICY;
    }
    op->auth_proto = sel_proto(op);
    if (!op->auth_proto)
        return CTAP_E_UNSUPPORTED;
    rc = fetch_token(op, perm, rp_id, own, 1);
    if (rc)
        return rc;
    *have_keys = 1;
    if (cdh) {
        if (proto_mac(op, op->sec.token, cdh, 32, a->param, &a->param_len))
            return CTAP_E_CRYPTO;
        a->has_param = 1;
    }
    return CTAP_OK;
}

static int select_list(const ctap_info_t* in, const ctap_bytes_t* list, size_t n, const ctap_bytes_t** sel, size_t* nsel)
{
    size_t i, k = 0;
    if (n > CTAP_LIST_MAX)
        return CTAP_E_LIMIT;
    for (i = 0; i < n; i++) {
        if (!in->max_id || (uint64_t)list[i].n <= in->max_id)
            sel[k++] = &list[i];
    }
    if (in->max_list && (uint64_t)k > in->max_list)
        return CTAP_E_LIMIT;
    *nsel = k;
    return CTAP_OK;
}

static int rp_hash_ok(ctap_op_t* op, const char* rp_id, const uint8_t* got)
{
    const ctap_crypto_t* c = op->crypto;
    uint8_t h[32];
    if (c->sha256(c->u, (const uint8_t*)rp_id, strlen(rp_id), h))
        return 0;
    return memcmp(h, got, 32) == 0;
}

static int check_attestation(ctap_op_t* op, const ctap_mc_params_t* p, const auth_t* a)
{
    ctap_att_t att;
    size_t i;
    unsigned want = WAK_FLAG_UP | (a->has_param || a->opt_uv ? WAK_FLAG_UV : 0u);
    if (!op->resp[0].p || ctap_att_parse(op->resp[0].p, op->resp[0].n, &att))
        return CTAP_E_PROTOCOL;
    if (!rp_hash_ok(op, p->rp_id, att.ad.rp_id_hash) || (att.ad.flags & want) != want)
        return CTAP_E_PROTOCOL;
    for (i = 0; i < p->nalgs; i++) {
        if (p->algs[i] == att.key.alg)
            return CTAP_OK;
    }
    return CTAP_E_PROTOCOL;
}

static int make_credential(ctap_op_t* op, const ctap_mc_params_t* p)
{
    const ctap_bytes_t* sel[CTAP_LIST_MAX];
    size_t nsel = 0, i;
    auth_t a;
    uint8_t own[64];
    int have_keys = 0;
    dyn_sb_t b;
    int rc, nopt, nexts;
    rc = begin(op);
    if (rc)
        return rc;
    rc = select_list(&op->info, p->exclude, p->nexclude, sel, &nsel);
    if (rc)
        return rc;
    rc = authorize(op, PERM_MC, p->rp_id, p->cdh, &a, own, &have_keys);
    if (rc)
        return rc;
    nopt = (p->rk ? 1 : 0) + (a.opt_uv ? 1 : 0);
    nexts = (p->ext_cred_protect ? 1 : 0) + (p->ext_hmac_secret ? 1 : 0) + (p->ext_min_pin_len ? 1 : 0);
    dyn_sb_init(&b);
    dyn_sb_putc(&b, CMD_MAKE_CREDENTIAL);
    w_map(&b, 4u + (nsel ? 1u : 0u) + (nexts ? 1u : 0u) + (nopt ? 1u : 0u) + (a.has_param ? 2u : 0u));
    w_uint(&b, 1);
    wak_w_bytes(&b, p->cdh, 32);
    w_uint(&b, 2);
    w_map(&b, p->rp_name ? 2u : 1u);
    w_str(&b, "id");
    w_str(&b, p->rp_id);
    if (p->rp_name) {
        w_str(&b, "name");
        w_str(&b, p->rp_name);
    }
    w_uint(&b, 3);
    w_map(&b, 1u + (p->user_name ? 1u : 0u) + (p->user_display ? 1u : 0u));
    w_str(&b, "id");
    wak_w_bytes(&b, p->user_id, p->user_id_n);
    if (p->user_name) {
        w_str(&b, "name");
        w_str(&b, p->user_name);
    }
    if (p->user_display) {
        w_str(&b, "displayName");
        w_str(&b, p->user_display);
    }
    w_uint(&b, 4);
    wak_w_head(&b, 4, p->nalgs);
    for (i = 0; i < p->nalgs; i++) {
        w_map(&b, 2);
        w_str(&b, "alg");
        wak_w_int(&b, p->algs[i]);
        w_str(&b, "type");
        w_str(&b, "public-key");
    }
    if (nsel) {
        w_uint(&b, 5);
        w_descriptors(&b, sel, nsel);
    }
    if (nexts) {
        w_uint(&b, 6);
        w_map(&b, (size_t)nexts);
        if (p->ext_cred_protect) {
            w_str(&b, "credProtect");
            w_uint(&b, (uint64_t)p->ext_cred_protect);
        }
        if (p->ext_hmac_secret) {
            w_str(&b, "hmac-secret");
            wak_w_bool(&b, 1);
        }
        if (p->ext_min_pin_len) {
            w_str(&b, "minPinLength");
            wak_w_bool(&b, 1);
        }
    }
    if (nopt) {
        w_uint(&b, 7);
        w_map(&b, (size_t)nopt);
        if (p->rk) {
            w_str(&b, "rk");
            wak_w_bool(&b, 1);
        }
        if (a.opt_uv) {
            w_str(&b, "uv");
            wak_w_bool(&b, 1);
        }
    }
    if (a.has_param) {
        w_uint(&b, 8);
        wak_w_bytes(&b, a.param, a.param_len);
        w_uint(&b, 9);
        w_uint(&b, op->auth_proto);
    }
    rc = call_sb(op, &b, &op->resp[0]);
    if (rc)
        return rc;
    op->nresp = 1;
    return check_attestation(op, p, &a);
}

static int check_assertion(ctap_op_t* op, const ctap_ga_params_t* p, const auth_t* a, const ctap_bytes_t* const* sel,
    size_t nsel, size_t idx, uint64_t* count)
{
    ctap_assert_t as;
    size_t i;
    unsigned want = (p->up ? WAK_FLAG_UP : 0u) | (a->has_param || a->opt_uv ? WAK_FLAG_UV : 0u);
    if (!op->resp[idx].p || ctap_assert_parse(op->resp[idx].p, op->resp[idx].n, &as))
        return CTAP_E_PROTOCOL;
    if (!rp_hash_ok(op, p->rp_id, as.ad.rp_id_hash) || (as.ad.flags & want) != want)
        return CTAP_E_PROTOCOL;
    if (idx == 0 && p->ext_hmac_secret && as.ad.ext && as.ad.ext_n) {
        const uint8_t *ev = NULL, *eb = NULL;
        size_t evn = 0, ebn = 0;
        if (wak_cbor_map_find_text(as.ad.ext, as.ad.ext_n, "hmac-secret", &ev, &evn) == 1) {
            if (wak_cbor_get_bytes(ev, evn, &eb, &ebn) || ebn > 80u)
                return CTAP_E_PROTOCOL;
            if (proto_decrypt(op, eb, ebn, op->hmac_out, &op->hmac_out_len) != CTAP_OK
                || (op->hmac_out_len != 32u && op->hmac_out_len != 64u))
                return CTAP_E_PROTOCOL;
        }
    }
    if (count)
        *count = as.count;
    if (!as.cred_id)
        return nsel == 1 ? CTAP_OK : CTAP_E_PROTOCOL;
    for (i = 0; i < nsel; i++) {
        if (sel[i]->n == as.cred_id_n && memcmp(sel[i]->id, as.cred_id, as.cred_id_n) == 0)
            return CTAP_OK;
    }
    return nsel ? CTAP_E_PROTOCOL : CTAP_OK;
}

static int get_assertion(ctap_op_t* op, const ctap_ga_params_t* p)
{
    const ctap_bytes_t* sel[CTAP_LIST_MAX];
    size_t nsel = 0, i, salt_enc_n = 0, salt_auth_n = 0;
    uint64_t count = 1;
    auth_t a;
    uint8_t own[64], salt_plain[64], salt_enc[80], salt_auth[32];
    int have_keys = 0;
    dyn_sb_t b;
    int rc, opt;
    rc = begin(op);
    if (rc)
        return rc;
    rc = select_list(&op->info, p->allow, p->nallow, sel, &nsel);
    if (rc)
        return rc;
    if (p->nallow && !nsel)
        return CTAP_E_NO_CREDENTIALS;
    rc = authorize(op, PERM_GA, p->rp_id, p->cdh, &a, own, &have_keys);
    if (rc)
        return rc;
    if (p->ext_hmac_secret) {
        size_t slen = p->has_salt2 ? 64u : 32u;
        if (!op->auth_proto) {
            op->auth_proto = sel_proto(op);
            if (!op->auth_proto)
                return CTAP_E_UNSUPPORTED;
        }
        if (!have_keys) {
            rc = key_agreement(op, own);
            if (rc)
                return rc;
        }
        memcpy(salt_plain, p->hmac_salt1, 32);
        if (p->has_salt2)
            memcpy(salt_plain + 32, p->hmac_salt2, 32);
        rc = proto_encrypt(op, salt_plain, slen, salt_enc, &salt_enc_n);
        ctap_wipe(salt_plain, sizeof salt_plain);
        if (rc)
            return rc;
        if (proto_mac(op, op->sec.keys, salt_enc, salt_enc_n, salt_auth, &salt_auth_n))
            return CTAP_E_CRYPTO;
    }
    op->only = nsel == 1 ? sel[0] : NULL;
    opt = !p->up || a.opt_uv;
    dyn_sb_init(&b);
    dyn_sb_putc(&b, CMD_GET_ASSERTION);
    w_map(&b, 2u + (nsel ? 1u : 0u) + (p->ext_hmac_secret ? 1u : 0u) + (opt ? 1u : 0u) + (a.has_param ? 2u : 0u));
    w_uint(&b, 1);
    w_str(&b, p->rp_id);
    w_uint(&b, 2);
    wak_w_bytes(&b, p->cdh, 32);
    if (nsel) {
        w_uint(&b, 3);
        w_descriptors(&b, sel, nsel);
    }
    if (p->ext_hmac_secret) {
        w_uint(&b, 4);
        w_map(&b, 1);
        w_str(&b, "hmac-secret");
        w_map(&b, op->auth_proto == 2 ? 4u : 3u);
        w_uint(&b, 1);
        w_cose_ec2_pub(&b, own);
        w_uint(&b, 2);
        wak_w_bytes(&b, salt_enc, salt_enc_n);
        w_uint(&b, 3);
        wak_w_bytes(&b, salt_auth, salt_auth_n);
        if (op->auth_proto == 2) {
            w_uint(&b, 4);
            w_uint(&b, op->auth_proto);
        }
    }
    if (opt) {
        w_uint(&b, 5);
        w_map(&b, (p->up ? 0u : 1u) + (a.opt_uv ? 1u : 0u));
        if (!p->up) {
            w_str(&b, "up");
            wak_w_bool(&b, 0);
        }
        if (a.opt_uv) {
            w_str(&b, "uv");
            wak_w_bool(&b, 1);
        }
    }
    if (a.has_param) {
        w_uint(&b, 6);
        wak_w_bytes(&b, a.param, a.param_len);
        w_uint(&b, 7);
        w_uint(&b, op->auth_proto);
    }
    rc = call_sb(op, &b, &op->resp[0]);
    if (rc)
        return rc;
    op->nresp = 1;
    rc = check_assertion(op, p, &a, sel, nsel, 0, &count);
    if (rc)
        return rc;
    if (count > CTAP_ASSERT_MAX)
        return CTAP_E_LIMIT;
    for (i = 1; i < (size_t)count; i++) {
        const uint8_t next = CMD_GET_NEXT_ASSERTION;
        rc = call(op, &next, 1, &op->resp[i]);
        if (rc)
            return rc;
        op->nresp = i + 1;
        rc = check_assertion(op, p, &a, sel, nsel, i, NULL);
        if (rc)
            return rc;
    }
    return CTAP_OK;
}

static int get_retries_common(ctap_op_t* op, int uv)
{
    ctap_blob_t resp = { NULL, 0 };
    const uint8_t* v;
    size_t vn;
    int64_t r = 0;
    int pwr = -1, rc;
    dyn_sb_t b;
    rc = begin(op);
    if (rc)
        return rc;
    if (uv ? op->info.uv < 0 : op->info.client_pin != 1)
        return uv ? CTAP_E_UNSUPPORTED : CTAP_E_PIN_NOT_SET;
    op->auth_proto = sel_proto(op);
    dyn_sb_init(&b);
    dyn_sb_putc(&b, CMD_CLIENT_PIN);
    w_map(&b, 2);
    w_uint(&b, 1);
    w_uint(&b, op->auth_proto ? op->auth_proto : 1u);
    w_uint(&b, 2);
    w_uint(&b, uv ? SUB_UV_RETRIES : SUB_PIN_RETRIES);
    rc = call_sb(op, &b, &resp);
    if (rc)
        return rc;
    if (!resp.p || wak_cbor_map_find_int(resp.p, resp.n, uv ? 5 : 3, &v, &vn) != 1 || wak_cbor_get_int(v, vn, &r) || r < 0) {
        free(resp.p);
        return CTAP_E_PROTOCOL;
    }
    if (!uv) {
        int pr = wak_cbor_map_find_int(resp.p, resp.n, 4, &v, &vn);
        if (pr < 0 || (pr == 1 && wak_cbor_get_bool(v, vn, &pwr))) {
            free(resp.p);
            return CTAP_E_PROTOCOL;
        }
        op->pin_retries = (int)r;
        op->pin_power_cycle = pwr;
    } else {
        op->uv_retries = (int)r;
    }
    free(resp.p);
    return CTAP_OK;
}

static int set_or_change_pin(ctap_op_t* op, int is_change, const uint8_t* new_pin, size_t new_n, size_t new_points)
{
    const ctap_info_t* in = &op->info;
    uint64_t min;
    uint8_t own[64], padded[64], enc_new[80], enc_old[32], mac_in[112], auth[32];
    size_t enc_new_n = 0, enc_old_n = 0, auth_n = 0;
    ctap_blob_t resp = { NULL, 0 };
    dyn_sb_t b;
    int rc;
    rc = begin(op);
    if (rc)
        return rc;
    if (!is_change && in->client_pin == 1)
        return CTAP_E_PIN_POLICY;
    if (is_change && in->client_pin != 1)
        return CTAP_E_PIN_NOT_SET;
    min = in->min_pin > 4 ? in->min_pin : 4;
    if (new_points < min || new_n == 0 || new_n > CTAP_PIN_MAX)
        return CTAP_E_PIN_POLICY;
    if (is_change && (!op->pin || op->pin_points < min || op->pin_n > CTAP_PIN_MAX))
        return CTAP_E_PIN_POLICY;
    op->auth_proto = sel_proto(op);
    if (!op->auth_proto)
        return CTAP_E_UNSUPPORTED;
    rc = key_agreement(op, own);
    if (rc)
        return rc;
    memset(padded, 0, sizeof padded);
    memcpy(padded, new_pin, new_n);
    rc = proto_encrypt(op, padded, sizeof padded, enc_new, &enc_new_n);
    ctap_wipe(padded, sizeof padded);
    if (rc)
        return rc;
    memcpy(mac_in, enc_new, enc_new_n);
    if (is_change) {
        rc = pin_hash_enc(op, enc_old, &enc_old_n);
        if (rc)
            return rc;
        memcpy(mac_in + enc_new_n, enc_old, enc_old_n);
    }
    if (proto_mac(op, op->sec.keys, mac_in, enc_new_n + enc_old_n, auth, &auth_n))
        return CTAP_E_CRYPTO;
    dyn_sb_init(&b);
    dyn_sb_putc(&b, CMD_CLIENT_PIN);
    w_map(&b, is_change ? 6u : 5u);
    w_uint(&b, 1);
    w_uint(&b, op->auth_proto);
    w_uint(&b, 2);
    w_uint(&b, is_change ? SUB_CHANGE_PIN : SUB_SET_PIN);
    w_uint(&b, 3);
    w_cose_ec2_pub(&b, own);
    w_uint(&b, 4);
    wak_w_bytes(&b, auth, auth_n);
    w_uint(&b, 5);
    wak_w_bytes(&b, enc_new, enc_new_n);
    if (is_change) {
        w_uint(&b, 6);
        wak_w_bytes(&b, enc_old, enc_old_n);
    }
    rc = call_sb(op, &b, &resp);
    free(resp.p);
    return rc;
}

static uint8_t cm_cmd(const ctap_info_t* in)
{
    if (in->cred_mgmt == 1)
        return CMD_CRED_MGMT;
    if (in->cred_mgmt_pre == 1)
        return CMD_CRED_MGMT_PRE;
    return 0;
}

static int cm_call(ctap_op_t* op, uint8_t cmd, uint8_t sub, const uint8_t* params_cbor, size_t params_n, int use_auth, ctap_blob_t* out)
{
    dyn_sb_t b;
    uint8_t auth[32];
    size_t auth_n = 0;
    if (use_auth) {
        uint8_t msg[512];
        if (1u + params_n > sizeof msg)
            return CTAP_E_LIMIT;
        msg[0] = sub;
        if (params_n)
            memcpy(msg + 1, params_cbor, params_n);
        if (proto_mac(op, op->sec.token, msg, 1u + params_n, auth, &auth_n))
            return CTAP_E_CRYPTO;
    }
    dyn_sb_init(&b);
    dyn_sb_putc(&b, cmd);
    w_map(&b, 1u + (params_n ? 1u : 0u) + (use_auth ? 2u : 0u));
    w_uint(&b, 1);
    w_uint(&b, sub);
    if (params_n) {
        w_uint(&b, 2);
        dyn_sb_put(&b, (const char*)params_cbor, params_n);
    }
    if (use_auth) {
        w_uint(&b, 3);
        w_uint(&b, op->auth_proto);
        w_uint(&b, 4);
        wak_w_bytes(&b, auth, auth_n);
    }
    return call_sb(op, &b, out);
}

static char* dup_text(const uint8_t* m, size_t n, const char* key, int* err)
{
    const uint8_t *v, *t;
    size_t vn, tn;
    char* s;
    int r = wak_cbor_map_find_text(m, n, key, &v, &vn);
    if (r < 0) {
        *err = 1;
        return NULL;
    }
    if (r == 0)
        return NULL;
    if (wak_cbor_get_text(v, vn, &t, &tn)) {
        *err = 1;
        return NULL;
    }
    s = malloc(tn + 1u);
    if (!s) {
        *err = 2;
        return NULL;
    }
    if (tn)
        memcpy(s, t, tn);
    s[tn] = 0;
    return s;
}

static int cm_auth_setup(ctap_op_t* op, uint8_t* cmd_out)
{
    auth_t a;
    uint8_t own[64];
    int have_keys = 0, rc;
    rc = begin(op);
    if (rc)
        return rc;
    *cmd_out = cm_cmd(&op->info);
    if (!*cmd_out)
        return CTAP_E_UNSUPPORTED;
    rc = authorize(op, PERM_CM, NULL, NULL, &a, own, &have_keys);
    if (rc)
        return rc;
    if (!have_keys)
        return CTAP_E_PIN_NOT_SET;
    return CTAP_OK;
}

static int cm_push_cred(ctap_op_t* op, const uint8_t rp_id_hash[32], const char* rp_id, const char* rp_name, const uint8_t* m, size_t mn)
{
    ctap_cm_cred_t c, *nc;
    const uint8_t *v, *id, *pub, *uid;
    size_t vn, idn, pubn, uidn;
    wak_key_t wk;
    int r, perr = 0;
    memset(&c, 0, sizeof c);
    memcpy(c.rp_id_hash, rp_id_hash, 32);
    if (rp_id) {
        c.rp_id = strdup(rp_id);
        if (!c.rp_id)
            return CTAP_E_NOMEM;
    }
    if (rp_name) {
        c.rp_name = strdup(rp_name);
        if (!c.rp_name)
            goto nomem;
    }
    r = wak_cbor_map_find_int(m, mn, 6, &v, &vn);
    if (r == 1 && wak_cbor_is_map(v, vn)) {
        const uint8_t* u;
        size_t un;
        if (wak_cbor_map_find_text(v, vn, "id", &u, &un) == 1 && !wak_cbor_get_bytes(u, un, &uid, &uidn) && uidn <= 64u) {
            memcpy(c.user_id, uid, uidn);
            c.user_id_n = uidn;
        }
        c.user_name = dup_text(v, vn, "name", &perr);
        c.user_display = dup_text(v, vn, "displayName", &perr);
        if (perr)
            goto fail;
    }
    if (wak_cbor_map_find_int(m, mn, 7, &v, &vn) != 1 || !wak_cbor_is_map(v, vn)
        || wak_cbor_map_find_text(v, vn, "id", &v, &vn) != 1 || wak_cbor_get_bytes(v, vn, &id, &idn)
        || !idn || idn > WAK_CRED_ID_MAX)
        goto proto;
    memcpy(c.cred_id, id, idn);
    c.cred_id_n = idn;
    if (wak_cbor_map_find_int(m, mn, 8, &v, &vn) != 1 || wak_cose_parse(v, vn, &wk))
        goto proto;
    pub = v;
    pubn = vn;
    c.alg = wk.alg;
    c.cose_pub = malloc(pubn);
    if (!c.cose_pub)
        goto nomem;
    memcpy(c.cose_pub, pub, pubn);
    c.cose_pub_n = pubn;
    {
        int64_t cp = 0;
        if (wak_cbor_map_find_int(m, mn, 10, &v, &vn) == 1 && !wak_cbor_get_int(v, vn, &cp) && cp >= 1 && cp <= 3)
            c.cred_protect = (int)cp;
    }
    if (op->cm_ncreds >= (SIZE_MAX / sizeof *nc) - 1u)
        goto nomem;
    nc = realloc(op->cm_creds, (op->cm_ncreds + 1u) * sizeof *nc);
    if (!nc)
        goto nomem;
    op->cm_creds = nc;
    op->cm_creds[op->cm_ncreds++] = c;
    return CTAP_OK;
nomem:
    perr = 2;
fail:
    free(c.rp_id);
    free(c.rp_name);
    free(c.user_name);
    free(c.user_display);
    free(c.cose_pub);
    return perr == 2 ? CTAP_E_NOMEM : CTAP_E_PROTOCOL;
proto:
    perr = 1;
    goto fail;
}

int ctap_op_get_info(ctap_op_t* op)
{
    return begin(op);
}

int ctap_op_make_credential(ctap_op_t* op, const ctap_mc_params_t* p)
{
    int rc = make_credential(op, p);
    ctap_wipe(&op->sec, sizeof op->sec);
    return rc;
}

int ctap_op_get_assertion(ctap_op_t* op, const ctap_ga_params_t* p)
{
    int rc = get_assertion(op, p);
    ctap_wipe(&op->sec, sizeof op->sec);
    return rc;
}

int ctap_op_get_pin_retries(ctap_op_t* op)
{
    int rc = get_retries_common(op, 0);
    ctap_wipe(&op->sec, sizeof op->sec);
    return rc;
}

int ctap_op_get_uv_retries(ctap_op_t* op)
{
    int rc = get_retries_common(op, 1);
    ctap_wipe(&op->sec, sizeof op->sec);
    return rc;
}

int ctap_op_set_pin(ctap_op_t* op, const uint8_t* new_pin, size_t new_n, size_t new_points)
{
    int rc = set_or_change_pin(op, 0, new_pin, new_n, new_points);
    ctap_wipe(&op->sec, sizeof op->sec);
    return rc;
}

int ctap_op_change_pin(ctap_op_t* op, const uint8_t* new_pin, size_t new_n, size_t new_points)
{
    int rc = set_or_change_pin(op, 1, new_pin, new_n, new_points);
    ctap_wipe(&op->sec, sizeof op->sec);
    return rc;
}

int ctap_op_cred_meta(ctap_op_t* op)
{
    uint8_t cmd = 0;
    ctap_blob_t resp = { NULL, 0 };
    const uint8_t* v;
    size_t vn;
    int64_t ex = 0, rem = 0;
    int rc = cm_auth_setup(op, &cmd);
    if (rc)
        goto out;
    rc = cm_call(op, cmd, CM_META, NULL, 0, 1, &resp);
    if (rc)
        goto out;
    if (!resp.p || wak_cbor_map_find_int(resp.p, resp.n, 1, &v, &vn) != 1 || wak_cbor_get_int(v, vn, &ex) || ex < 0
        || wak_cbor_map_find_int(resp.p, resp.n, 2, &v, &vn) != 1 || wak_cbor_get_int(v, vn, &rem) || rem < 0) {
        rc = CTAP_E_PROTOCOL;
        goto out;
    }
    op->cm_existing = (uint64_t)ex;
    op->cm_remaining = (uint64_t)rem;
out:
    free(resp.p);
    ctap_wipe(&op->sec, sizeof op->sec);
    return rc;
}

int ctap_op_cred_enum(ctap_op_t* op)
{
    typedef struct {
        uint8_t hash[32];
        char* id;
        char* name;
        size_t total_creds;
    } cm_rp_t;
    cm_rp_t* rps = NULL;
    size_t nrps = 0, i;
    uint8_t cmd = 0;
    int rc = cm_auth_setup(op, &cmd);
    if (rc)
        goto done;
    {
        ctap_blob_t r = { NULL, 0 };
        const uint8_t *v, *rh;
        size_t vn, rhn;
        int64_t cnt = 0;
        rc = cm_call(op, cmd, CM_RPS_BEGIN, NULL, 0, 1, &r);
        if (rc == CTAP_E_STATUS && op->status == 0x2E) {
            rc = CTAP_OK;
            goto done;
        }
        if (rc)
            goto done;
        if (r.p && wak_cbor_map_find_int(r.p, r.n, 5, &v, &vn) == 1 && !wak_cbor_get_int(v, vn, &cnt) && cnt > 0) {
            size_t tot = (size_t)cnt;
            if (tot > 256u) {
                free(r.p);
                rc = CTAP_E_LIMIT;
                goto done;
            }
            rps = calloc(tot, sizeof *rps);
            if (!rps) {
                free(r.p);
                rc = CTAP_E_NOMEM;
                goto done;
            }
            for (i = 0; i < tot; i++) {
                int err = 0;
                if (i > 0) {
                    free(r.p);
                    r.p = NULL;
                    r.n = 0;
                    rc = cm_call(op, cmd, CM_RPS_NEXT, NULL, 0, 0, &r);
                    if (rc)
                        goto rp_done;
                }
                if (!r.p || wak_cbor_map_find_int(r.p, r.n, 4, &v, &vn) != 1 || wak_cbor_get_bytes(v, vn, &rh, &rhn) || rhn != 32u) {
                    rc = CTAP_E_PROTOCOL;
                    goto rp_done;
                }
                memcpy(rps[nrps].hash, rh, 32);
                if (wak_cbor_map_find_int(r.p, r.n, 3, &v, &vn) == 1 && wak_cbor_is_map(v, vn)) {
                    rps[nrps].id = dup_text(v, vn, "id", &err);
                    rps[nrps].name = dup_text(v, vn, "name", &err);
                    if (err) {
                        rc = err == 2 ? CTAP_E_NOMEM : CTAP_E_PROTOCOL;
                        goto rp_done;
                    }
                }
                nrps++;
            }
        }
rp_done:
        free(r.p);
        if (rc)
            goto done;
    }
    for (i = 0; i < nrps; i++) {
        dyn_sb_t pb;
        ctap_blob_t r = { NULL, 0 };
        const uint8_t* v;
        size_t vn, k, tot = 1;
        int64_t cnt = 0;
        dyn_sb_init(&pb);
        w_map(&pb, 1);
        w_uint(&pb, 1);
        wak_w_bytes(&pb, rps[i].hash, 32);
        if (pb.oom) {
            dyn_sb_free(&pb);
            rc = CTAP_E_NOMEM;
            goto done;
        }
        rc = cm_call(op, cmd, CM_CREDS_BEGIN, (const uint8_t*)pb.p, pb.n, 1, &r);
        dyn_sb_free(&pb);
        if (rc == CTAP_E_STATUS && op->status == 0x2E) {
            rc = CTAP_OK;
            free(r.p);
            continue;
        }
        if (rc) {
            free(r.p);
            goto done;
        }
        if (r.p && wak_cbor_map_find_int(r.p, r.n, 9, &v, &vn) == 1 && !wak_cbor_get_int(v, vn, &cnt) && cnt > 0)
            tot = (size_t)cnt;
        if (tot > 256u) {
            free(r.p);
            rc = CTAP_E_LIMIT;
            goto done;
        }
        for (k = 0; k < tot; k++) {
            if (k > 0) {
                free(r.p);
                r.p = NULL;
                r.n = 0;
                rc = cm_call(op, cmd, CM_CREDS_NEXT, NULL, 0, 0, &r);
                if (rc) {
                    free(r.p);
                    goto done;
                }
            }
            if (!r.p) {
                rc = CTAP_E_PROTOCOL;
                goto done;
            }
            rc = cm_push_cred(op, rps[i].hash, rps[i].id, rps[i].name, r.p, r.n);
            if (rc) {
                free(r.p);
                goto done;
            }
        }
        free(r.p);
    }
done:
    for (i = 0; i < nrps; i++) {
        free(rps[i].id);
        free(rps[i].name);
    }
    free(rps);
    ctap_wipe(&op->sec, sizeof op->sec);
    return rc;
}

int ctap_op_cred_delete(ctap_op_t* op, const uint8_t* cred_id, size_t cred_id_n)
{
    uint8_t cmd = 0;
    dyn_sb_t pb;
    ctap_blob_t resp = { NULL, 0 };
    int rc;
    if (!cred_id || !cred_id_n || cred_id_n > WAK_CRED_ID_MAX)
        return CTAP_E_LIMIT;
    rc = cm_auth_setup(op, &cmd);
    if (rc)
        goto out;
    dyn_sb_init(&pb);
    w_map(&pb, 1);
    w_uint(&pb, 2);
    w_map(&pb, 2);
    w_str(&pb, "id");
    wak_w_bytes(&pb, cred_id, cred_id_n);
    w_str(&pb, "type");
    w_str(&pb, "public-key");
    if (pb.oom) {
        dyn_sb_free(&pb);
        rc = CTAP_E_NOMEM;
        goto out;
    }
    rc = cm_call(op, cmd, CM_DELETE, (const uint8_t*)pb.p, pb.n, 1, &resp);
    dyn_sb_free(&pb);
out:
    free(resp.p);
    ctap_wipe(&op->sec, sizeof op->sec);
    return rc;
}

void ctap_op_free(ctap_op_t* op)
{
    size_t i;
    free(op->info_raw.p);
    op->info_raw.p = NULL;
    for (i = 0; i < CTAP_ASSERT_MAX; i++) {
        free(op->resp[i].p);
        op->resp[i].p = NULL;
    }
    op->nresp = 0;
    for (i = 0; i < op->cm_ncreds; i++) {
        free(op->cm_creds[i].rp_id);
        free(op->cm_creds[i].rp_name);
        free(op->cm_creds[i].user_name);
        free(op->cm_creds[i].user_display);
        free(op->cm_creds[i].cose_pub);
    }
    free(op->cm_creds);
    op->cm_creds = NULL;
    op->cm_ncreds = 0;
    ctap_wipe(&op->sec, sizeof op->sec);
    ctap_wipe(op->hmac_out, sizeof op->hmac_out);
    ctap_wipe(op->ch.rx.buf, sizeof op->ch.rx.buf);
}
