#include <string.h>

#include "../dyn-ctapk.h"

const char* ctap_err_name(int err)
{
    static const char* const names[CTAP_E_COUNT] = {
        "OK", "STATUS", "HID_ERROR", "TIMEOUT", "CANCELLED", "TRANSPORT", "PROTOCOL", "UNSUPPORTED",
        "PIN_NOT_SET", "PIN_POLICY_VIOLATION", "LIMIT", "NO_CREDENTIALS", "CRYPTO", "NOMEM", "ABORT"
    };
    if (err < 0 || err >= CTAP_E_COUNT)
        return "PROTOCOL";
    return names[err];
}

const char* ctap_status_name(int status)
{
    static const struct {
        int code;
        const char* name;
    } names[] = {
        { 0x01, "INVALID_COMMAND" }, { 0x02, "INVALID_PARAMETER" }, { 0x03, "INVALID_LENGTH" }, { 0x04, "INVALID_SEQ" },
        { 0x05, "DEVICE_TIMEOUT" }, { 0x06, "CHANNEL_BUSY" }, { 0x0A, "LOCK_REQUIRED" }, { 0x0B, "INVALID_CHANNEL" },
        { 0x11, "CBOR_UNEXPECTED_TYPE" }, { 0x12, "INVALID_CBOR" }, { 0x14, "MISSING_PARAMETER" }, { 0x15, "LIMIT_EXCEEDED" },
        { 0x19, "CREDENTIAL_EXCLUDED" }, { 0x21, "PROCESSING" }, { 0x22, "INVALID_CREDENTIAL" }, { 0x23, "USER_ACTION_PENDING" },
        { 0x24, "OPERATION_PENDING" }, { 0x25, "NO_OPERATIONS" }, { 0x26, "UNSUPPORTED_ALGORITHM" }, { 0x27, "OPERATION_DENIED" },
        { 0x28, "KEY_STORE_FULL" }, { 0x2B, "UNSUPPORTED_OPTION" }, { 0x2C, "INVALID_OPTION" }, { 0x2D, "KEEPALIVE_CANCEL" },
        { 0x2E, "NO_CREDENTIALS" }, { 0x2F, "USER_ACTION_TIMEOUT" }, { 0x30, "NOT_ALLOWED" }, { 0x31, "PIN_INVALID" },
        { 0x32, "PIN_BLOCKED" }, { 0x33, "PIN_AUTH_INVALID" }, { 0x34, "PIN_AUTH_BLOCKED" }, { 0x35, "PIN_NOT_SET" },
        { 0x36, "PUAT_REQUIRED" }, { 0x37, "PIN_POLICY_VIOLATION" }, { 0x39, "REQUEST_TOO_LARGE" }, { 0x3A, "ACTION_TIMEOUT" },
        { 0x3B, "UP_REQUIRED" }, { 0x3C, "UV_BLOCKED" }, { 0x3D, "INTEGRITY_FAILURE" }, { 0x3E, "INVALID_SUBCOMMAND" },
        { 0x3F, "UV_INVALID" }, { 0x40, "UNAUTHORIZED_PERMISSION" }, { 0x7F, "OTHER" }
    };
    size_t i;
    for (i = 0; i < sizeof names / sizeof names[0]; i++) {
        if (names[i].code == status)
            return names[i].name;
    }
    return "UNKNOWN_STATUS";
}

int ctap_iter_init(ctap_iter_t* it, const uint8_t* p, size_t n, unsigned major)
{
    wak_head_t h;
    size_t hl = wak_cbor_head(p, n, &h);
    if (hl == 0 || h.major != major || h.v > (uint64_t)n)
        return -1;
    it->p = p;
    it->n = n;
    it->pos = hl;
    it->left = (size_t)h.v;
    it->map = major == 5;
    return 0;
}

static int iter_item(ctap_iter_t* it, const uint8_t** v, size_t* vn)
{
    size_t len;
    if (it->pos >= it->n || wak_cbor_item_len(it->p + it->pos, it->n - it->pos, 0, &len))
        return -1;
    *v = it->p + it->pos;
    *vn = len;
    it->pos += len;
    return 0;
}

int ctap_iter_next(ctap_iter_t* it, const uint8_t** k, size_t* kn, const uint8_t** v, size_t* vn)
{
    if (!it->left)
        return 0;
    it->left--;
    if (it->map) {
        if (iter_item(it, k, kn))
            return -1;
    } else {
        *k = NULL;
        *kn = 0;
    }
    return iter_item(it, v, vn) ? -1 : 1;
}

static int whole_map(const uint8_t* p, size_t n)
{
    size_t len;
    return n && !wak_cbor_item_len(p, n, 0, &len) && len == n && wak_cbor_is_map(p, n);
}

static int get_uint(const uint8_t* p, size_t n, uint64_t* out)
{
    int64_t v;
    if (wak_cbor_get_int(p, n, &v) || v < 0)
        return -1;
    *out = (uint64_t)v;
    return 0;
}

static int find_uint(const uint8_t* m, size_t n, int64_t key, uint64_t* out)
{
    const uint8_t* v;
    size_t vn;
    int r = wak_cbor_map_find_int(m, n, key, &v, &vn);
    if (r != 1)
        return r;
    return get_uint(v, vn, out) ? -1 : 1;
}

static int find_bytes(const uint8_t* m, size_t n, int64_t key, const uint8_t** b, size_t* bn)
{
    const uint8_t* v;
    size_t vn;
    int r = wak_cbor_map_find_int(m, n, key, &v, &vn);
    if (r != 1)
        return r;
    return wak_cbor_get_bytes(v, vn, b, bn) ? -1 : 1;
}

static int find_bool(const uint8_t* m, size_t n, int64_t key, int* out)
{
    const uint8_t* v;
    size_t vn;
    int r = wak_cbor_map_find_int(m, n, key, &v, &vn);
    if (r != 1)
        return r;
    return wak_cbor_get_bool(v, vn, out) ? -1 : 1;
}

static int text_is(const uint8_t* p, size_t n, const char* s)
{
    const uint8_t* t;
    size_t tn;
    return !wak_cbor_get_text(p, n, &t, &tn) && tn == strlen(s) && memcmp(t, s, tn) == 0;
}

static int parse_options(const uint8_t* p, size_t n, ctap_info_t* o)
{
    static const char* const names[] = { "rk", "up", "uv", "plat", "clientPin", "pinUvAuthToken",
        "noMcGaPermissionsWithClientPin", "alwaysUv", "makeCredUvNotRqd", "credMgmt", "credentialMgmtPreview" };
    int* slot[11];
    ctap_iter_t it;
    const uint8_t *k, *v;
    size_t kn, vn, i;
    int r;
    slot[0] = &o->rk;
    slot[1] = &o->up;
    slot[2] = &o->uv;
    slot[3] = &o->plat;
    slot[4] = &o->client_pin;
    slot[5] = &o->puat;
    slot[6] = &o->no_mcga;
    slot[7] = &o->always_uv;
    slot[8] = &o->mc_uv_not_rqd;
    slot[9] = &o->cred_mgmt;
    slot[10] = &o->cred_mgmt_pre;
    if (ctap_iter_init(&it, p, n, 5))
        return -1;
    while ((r = ctap_iter_next(&it, &k, &kn, &v, &vn)) == 1) {
        for (i = 0; i < 11; i++) {
            if (text_is(k, kn, names[i]) && wak_cbor_get_bool(v, vn, slot[i]))
                return -1;
        }
    }
    return r;
}

int ctap_info_parse(const uint8_t* p, size_t n, ctap_info_t* o)
{
    const uint8_t *v, *k, *item;
    size_t vn, kn, itemn;
    ctap_iter_t it;
    uint64_t u;
    int r;
    memset(o, 0, sizeof *o);
    o->rk = o->up = o->uv = o->plat = o->client_pin = o->puat = o->no_mcga = o->always_uv = o->mc_uv_not_rqd = -1;
    o->cred_mgmt = o->cred_mgmt_pre = -1;
    o->max_msg = 1024;
    if (!whole_map(p, n))
        return CTAP_E_PROTOCOL;
    if (wak_cbor_map_find_int(p, n, 1, &v, &vn) != 1 || ctap_iter_init(&it, v, vn, 4))
        return CTAP_E_PROTOCOL;
    while ((r = ctap_iter_next(&it, &k, &kn, &item, &itemn)) == 1) {
        const uint8_t* t;
        size_t tn;
        if (wak_cbor_get_text(item, itemn, &t, &tn))
            return CTAP_E_PROTOCOL;
    }
    if (r)
        return CTAP_E_PROTOCOL;
    r = wak_cbor_map_find_int(p, n, 2, &v, &vn);
    if (r < 0)
        return CTAP_E_PROTOCOL;
    if (r == 1) {
        if (ctap_iter_init(&it, v, vn, 4))
            return CTAP_E_PROTOCOL;
        while ((r = ctap_iter_next(&it, &k, &kn, &item, &itemn)) == 1) {
            if (text_is(item, itemn, "hmac-secret"))
                o->ext_hmac_secret = 1;
            else if (text_is(item, itemn, "credProtect"))
                o->ext_cred_protect = 1;
            else if (text_is(item, itemn, "minPinLength"))
                o->ext_min_pin_len = 1;
        }
        if (r)
            return CTAP_E_PROTOCOL;
    }
    if (find_bytes(p, n, 3, &o->aaguid, &vn) != 1 || vn != 16)
        return CTAP_E_PROTOCOL;
    r = wak_cbor_map_find_int(p, n, 4, &v, &vn);
    if (r < 0 || (r == 1 && parse_options(v, vn, o)))
        return CTAP_E_PROTOCOL;
    r = find_uint(p, n, 5, &u);
    if (r < 0)
        return CTAP_E_PROTOCOL;
    if (r == 1 && u)
        o->max_msg = u;
    r = wak_cbor_map_find_int(p, n, 6, &v, &vn);
    if (r < 0)
        return CTAP_E_PROTOCOL;
    if (r == 1) {
        if (ctap_iter_init(&it, v, vn, 4))
            return CTAP_E_PROTOCOL;
        while ((r = ctap_iter_next(&it, &k, &kn, &item, &itemn)) == 1) {
            if (get_uint(item, itemn, &u))
                return CTAP_E_PROTOCOL;
            if (u == 1)
                o->proto1 = 1;
            else if (u == 2)
                o->proto2 = 1;
        }
        if (r)
            return CTAP_E_PROTOCOL;
    }
    if (find_uint(p, n, 7, &o->max_list) < 0 || find_uint(p, n, 8, &o->max_id) < 0
        || find_bool(p, n, 12, &o->force_pin_change) < 0 || find_uint(p, n, 13, &o->min_pin) < 0)
        return CTAP_E_PROTOCOL;
    return CTAP_OK;
}

int ctap_att_parse(const uint8_t* p, size_t n, ctap_att_t* o)
{
    const uint8_t* v;
    size_t vn;
    int r;
    memset(o, 0, sizeof *o);
    if (!whole_map(p, n))
        return CTAP_E_PROTOCOL;
    if (wak_cbor_map_find_int(p, n, 1, &v, &vn) != 1 || wak_cbor_get_text(v, vn, &o->fmt, &o->fmt_n))
        return CTAP_E_PROTOCOL;
    if (find_bytes(p, n, 2, &o->auth_data, &o->auth_data_n) != 1)
        return CTAP_E_PROTOCOL;
    r = wak_cbor_map_find_int(p, n, 3, &v, &vn);
    if (r < 0 || (r == 1 && !wak_cbor_is_map(v, vn)))
        return CTAP_E_PROTOCOL;
    if (r == 1) {
        o->att_stmt = v;
        o->att_stmt_n = vn;
    }
    if (wak_authdata_parse(o->auth_data, o->auth_data_n, 1, &o->ad) || wak_cose_parse(o->ad.cose, o->ad.cose_n, &o->key))
        return CTAP_E_PROTOCOL;
    return CTAP_OK;
}

static int parse_user(const uint8_t* p, size_t n, ctap_assert_t* o)
{
    const uint8_t* v;
    size_t vn;
    int r;
    if (!wak_cbor_is_map(p, n) || wak_cbor_map_find_text(p, n, "id", &v, &vn) != 1
        || wak_cbor_get_bytes(v, vn, &o->user_id, &o->user_id_n))
        return -1;
    r = wak_cbor_map_find_text(p, n, "name", &v, &vn);
    if (r < 0 || (r == 1 && wak_cbor_get_text(v, vn, &o->user_name, &o->user_name_n)))
        return -1;
    r = wak_cbor_map_find_text(p, n, "displayName", &v, &vn);
    if (r < 0 || (r == 1 && wak_cbor_get_text(v, vn, &o->display, &o->display_n)))
        return -1;
    return 0;
}

int ctap_assert_parse(const uint8_t* p, size_t n, ctap_assert_t* o)
{
    const uint8_t* v;
    size_t vn;
    int r;
    memset(o, 0, sizeof *o);
    o->count = 1;
    o->selected = -1;
    if (!whole_map(p, n))
        return CTAP_E_PROTOCOL;
    r = wak_cbor_map_find_int(p, n, 1, &v, &vn);
    if (r < 0)
        return CTAP_E_PROTOCOL;
    if (r == 1) {
        const uint8_t* id;
        size_t idn;
        if (!wak_cbor_is_map(v, vn) || wak_cbor_map_find_text(v, vn, "id", &id, &idn) != 1
            || wak_cbor_get_bytes(id, idn, &o->cred_id, &o->cred_id_n) || !o->cred_id_n || o->cred_id_n > WAK_CRED_ID_MAX)
            return CTAP_E_PROTOCOL;
    }
    if (find_bytes(p, n, 2, &o->auth_data, &o->auth_data_n) != 1 || find_bytes(p, n, 3, &o->sig, &o->sig_n) != 1 || !o->sig_n)
        return CTAP_E_PROTOCOL;
    r = wak_cbor_map_find_int(p, n, 4, &v, &vn);
    if (r < 0 || (r == 1 && parse_user(v, vn, o)))
        return CTAP_E_PROTOCOL;
    r = find_uint(p, n, 5, &o->count);
    if (r < 0 || !o->count || find_bool(p, n, 6, &o->selected) < 0)
        return CTAP_E_PROTOCOL;
    if (wak_authdata_parse(o->auth_data, o->auth_data_n, 0, &o->ad))
        return CTAP_E_PROTOCOL;
    return CTAP_OK;
}

int ctap_ec2_parse(const uint8_t* p, size_t n, uint8_t xy[64])
{
    const uint8_t *x, *y, *v;
    size_t xn, yn, vn;
    int64_t kty, crv;
    if (!whole_map(p, n))
        return CTAP_E_PROTOCOL;
    if (wak_cbor_map_find_int(p, n, 1, &v, &vn) != 1 || wak_cbor_get_int(v, vn, &kty) || kty != WAK_KTY_EC2)
        return CTAP_E_PROTOCOL;
    if (wak_cbor_map_find_int(p, n, -1, &v, &vn) != 1 || wak_cbor_get_int(v, vn, &crv) || crv != 1)
        return CTAP_E_PROTOCOL;
    if (find_bytes(p, n, -2, &x, &xn) != 1 || find_bytes(p, n, -3, &y, &yn) != 1 || xn != 32 || yn != 32)
        return CTAP_E_PROTOCOL;
    memcpy(xy, x, 32);
    memcpy(xy + 32, y, 32);
    return CTAP_OK;
}
