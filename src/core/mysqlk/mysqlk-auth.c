#include "mysqlk.h"
#include "../dyn-hash.h"

#include <string.h>

static void mysqlk_zero(void* p, size_t n)
{
    volatile uint8_t* vp = (volatile uint8_t*)p;
    for (size_t i = 0; i < n; i++)
        vp[i] = 0;
}

void mysqlk_caching_sha2_scramble(const uint8_t* pass, size_t pass_len,
    const uint8_t scramble[20], uint8_t out[32])
{
    uint8_t s1[32];
    uint8_t s2[32];
    uint8_t s3[32];
    uint8_t comb[52];

    dyn_sha256(pass, pass_len, s1);
    dyn_sha256(s1, 32, s2);
    memcpy(comb, s2, 32);
    memcpy(comb + 32, scramble, 20);
    dyn_sha256(comb, 52, s3);

    for (size_t i = 0; i < 32; i++)
        out[i] = (uint8_t)(s1[i] ^ s3[i]);

    mysqlk_zero(s1, sizeof s1);
    mysqlk_zero(s2, sizeof s2);
    mysqlk_zero(s3, sizeof s3);
    mysqlk_zero(comb, sizeof comb);
}

void mysqlk_native_scramble(const uint8_t* pass, size_t pass_len,
    const uint8_t scramble[20], uint8_t out[20])
{
    uint8_t s1[20];
    uint8_t s2[20];
    uint8_t s3[20];
    uint8_t comb[40];

    dyn_sha1(pass, pass_len, s1);
    dyn_sha1(s1, 20, s2);
    memcpy(comb, scramble, 20);
    memcpy(comb + 20, s2, 20);
    dyn_sha1(comb, 40, s3);

    for (size_t i = 0; i < 20; i++)
        out[i] = (uint8_t)(s1[i] ^ s3[i]);

    mysqlk_zero(s1, sizeof s1);
    mysqlk_zero(s2, sizeof s2);
    mysqlk_zero(s3, sizeof s3);
    mysqlk_zero(comb, sizeof comb);
}

mysqlk_err_t mysqlk_build_ssl_request(mysqlk_buf_t* out, uint8_t* seq,
    uint32_t caps, uint32_t max_pkt, uint8_t charset)
{
    uint8_t payload[32];
    uint32_t c = caps | MYSQLK_CAP_SSL;

    if (!out || !seq)
        return MYSQLK_ERR_INVAL;

    memset(payload, 0, sizeof payload);
    payload[0] = (uint8_t)(c & 0xffu);
    payload[1] = (uint8_t)((c >> 8) & 0xffu);
    payload[2] = (uint8_t)((c >> 16) & 0xffu);
    payload[3] = (uint8_t)((c >> 24) & 0xffu);
    payload[4] = (uint8_t)(max_pkt & 0xffu);
    payload[5] = (uint8_t)((max_pkt >> 8) & 0xffu);
    payload[6] = (uint8_t)((max_pkt >> 16) & 0xffu);
    payload[7] = (uint8_t)((max_pkt >> 24) & 0xffu);
    payload[8] = charset;

    return mysqlk_pkt_write(out, seq, payload, sizeof payload);
}

mysqlk_err_t mysqlk_build_handshake_resp(mysqlk_buf_t* out, uint8_t* seq,
    uint32_t caps, uint32_t max_pkt, uint8_t charset,
    const char* user, const uint8_t* auth_resp, size_t auth_len,
    const char* database, const char* auth_plugin)
{
    static const uint8_t zeros[23] = { 0 };
    mysqlk_buf_t tmp;
    mysqlk_err_t rc;
    const char* u = user ? user : "";
    int has_db = (database && database[0] != '\0');
    int has_plug = (auth_plugin && auth_plugin[0] != '\0');

    if (!out || !seq || (auth_len > 0 && !auth_resp))
        return MYSQLK_ERR_INVAL;

    if (has_db)
        caps |= MYSQLK_CAP_CONNECT_WITH_DB;
    else
        caps &= ~MYSQLK_CAP_CONNECT_WITH_DB;

    if (has_plug)
        caps |= MYSQLK_CAP_PLUGIN_AUTH;
    else
        caps &= ~MYSQLK_CAP_PLUGIN_AUTH;

    mysqlk_buf_init(&tmp);

    rc = mysqlk_buf_put_u32(&tmp, caps);
    if (rc != MYSQLK_OK)
        goto fail;
    rc = mysqlk_buf_put_u32(&tmp, max_pkt);
    if (rc != MYSQLK_OK)
        goto fail;
    rc = mysqlk_buf_put_u8(&tmp, charset);
    if (rc != MYSQLK_OK)
        goto fail;
    rc = mysqlk_buf_put_bytes(&tmp, zeros, sizeof zeros);
    if (rc != MYSQLK_OK)
        goto fail;
    rc = mysqlk_buf_put_bytes(&tmp, u, strlen(u) + 1u);
    if (rc != MYSQLK_OK)
        goto fail;

    if (caps & MYSQLK_CAP_PLUGIN_AUTH_LENENC) {
        rc = mysqlk_buf_put_lenenc_bytes(&tmp, auth_resp, auth_len);
    } else if (caps & MYSQLK_CAP_SECURE_CONN) {
        if (auth_len > 255u) {
            rc = MYSQLK_ERR_INVAL;
            goto fail;
        }
        rc = mysqlk_buf_put_u8(&tmp, (uint8_t)auth_len);
        if (rc == MYSQLK_OK && auth_len > 0)
            rc = mysqlk_buf_put_bytes(&tmp, auth_resp, auth_len);
    } else {
        rc = mysqlk_buf_put_bytes(&tmp, auth_resp, auth_len);
        if (rc == MYSQLK_OK)
            rc = mysqlk_buf_put_u8(&tmp, 0);
    }
    if (rc != MYSQLK_OK)
        goto fail;

    if (has_db) {
        rc = mysqlk_buf_put_bytes(&tmp, database, strlen(database) + 1u);
        if (rc != MYSQLK_OK)
            goto fail;
    }

    if (has_plug) {
        rc = mysqlk_buf_put_bytes(&tmp, auth_plugin, strlen(auth_plugin) + 1u);
        if (rc != MYSQLK_OK)
            goto fail;
    }

    rc = mysqlk_pkt_write(out, seq, tmp.p, tmp.len);

fail:
    mysqlk_buf_free(&tmp);
    return rc;
}

mysqlk_err_t mysqlk_parse_auth_switch(const uint8_t* p, size_t len,
    mysqlk_str_t* plugin_name, uint8_t scramble_out[20], size_t* scramble_len)
{
    const uint8_t* nul;
    size_t name_len;
    size_t rem;

    if (!p || !plugin_name || !scramble_out || !scramble_len)
        return MYSQLK_ERR_INVAL;
    if (len < 2 || p[0] != 0xfeu)
        return MYSQLK_ERR_PROTO;

    nul = (const uint8_t*)memchr(p + 1, 0, len - 1);
    if (!nul)
        return MYSQLK_ERR_PROTO;

    name_len = (size_t)(nul - (p + 1));
    plugin_name->p = p + 1;
    plugin_name->len = name_len;

    rem = len - (1u + name_len + 1u);
    if (rem > 0 && nul[rem] == 0)
        rem--;
    if (rem > 20u)
        rem = 20u;

    memset(scramble_out, 0, 20);
    if (rem > 0)
        memcpy(scramble_out, nul + 1, rem);
    *scramble_len = rem;
    return MYSQLK_OK;
}
