#include "mysqlk.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static inline uint16_t rd_u16(const uint8_t* p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline uint32_t rd_u24(const uint8_t* p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16);
}

static inline uint32_t rd_u32(const uint8_t* p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline uint64_t rd_u64(const uint8_t* p)
{
    return (uint64_t)rd_u32(p) | ((uint64_t)rd_u32(p + 4) << 32);
}

void mysqlk_buf_init(mysqlk_buf_t* b)
{
    if (!b)
        return;
    b->p = NULL;
    b->len = 0;
    b->cap = 0;
}

void mysqlk_buf_free(mysqlk_buf_t* b)
{
    if (!b)
        return;
    free(b->p);
    b->p = NULL;
    b->len = 0;
    b->cap = 0;
}

void mysqlk_buf_reset(mysqlk_buf_t* b)
{
    if (!b)
        return;
    b->len = 0;
}

mysqlk_err_t mysqlk_buf_reserve(mysqlk_buf_t* b, size_t extra)
{
    size_t need;
    size_t ncap;
    uint8_t* np;

    if (!b)
        return MYSQLK_ERR_INVAL;
    if (extra > SIZE_MAX - b->len)
        return MYSQLK_ERR_OVERFLOW;
    need = b->len + extra;
    if (need <= b->cap)
        return MYSQLK_OK;

    ncap = b->cap ? b->cap : 64u;
    while (ncap < need) {
        if (ncap > SIZE_MAX / 2u) {
            ncap = need;
            break;
        }
        ncap *= 2u;
    }

    np = (uint8_t*)realloc(b->p, ncap);
    if (!np)
        return MYSQLK_ERR_NOMEM;
    b->p = np;
    b->cap = ncap;
    return MYSQLK_OK;
}

mysqlk_err_t mysqlk_buf_put_u8(mysqlk_buf_t* b, uint8_t v)
{
    mysqlk_err_t rc = mysqlk_buf_reserve(b, 1u);
    if (rc != MYSQLK_OK)
        return rc;
    b->p[b->len++] = v;
    return MYSQLK_OK;
}

mysqlk_err_t mysqlk_buf_put_u16(mysqlk_buf_t* b, uint16_t v)
{
    mysqlk_err_t rc = mysqlk_buf_reserve(b, 2u);
    if (rc != MYSQLK_OK)
        return rc;
    b->p[b->len++] = (uint8_t)(v & 0xffu);
    b->p[b->len++] = (uint8_t)((v >> 8) & 0xffu);
    return MYSQLK_OK;
}

mysqlk_err_t mysqlk_buf_put_u24(mysqlk_buf_t* b, uint32_t v)
{
    mysqlk_err_t rc = mysqlk_buf_reserve(b, 3u);
    if (rc != MYSQLK_OK)
        return rc;
    b->p[b->len++] = (uint8_t)(v & 0xffu);
    b->p[b->len++] = (uint8_t)((v >> 8) & 0xffu);
    b->p[b->len++] = (uint8_t)((v >> 16) & 0xffu);
    return MYSQLK_OK;
}

mysqlk_err_t mysqlk_buf_put_u32(mysqlk_buf_t* b, uint32_t v)
{
    mysqlk_err_t rc = mysqlk_buf_reserve(b, 4u);
    if (rc != MYSQLK_OK)
        return rc;
    b->p[b->len++] = (uint8_t)(v & 0xffu);
    b->p[b->len++] = (uint8_t)((v >> 8) & 0xffu);
    b->p[b->len++] = (uint8_t)((v >> 16) & 0xffu);
    b->p[b->len++] = (uint8_t)((v >> 24) & 0xffu);
    return MYSQLK_OK;
}

mysqlk_err_t mysqlk_buf_put_u64(mysqlk_buf_t* b, uint64_t v)
{
    mysqlk_err_t rc = mysqlk_buf_reserve(b, 8u);
    if (rc != MYSQLK_OK)
        return rc;
    b->p[b->len++] = (uint8_t)(v & 0xffu);
    b->p[b->len++] = (uint8_t)((v >> 8) & 0xffu);
    b->p[b->len++] = (uint8_t)((v >> 16) & 0xffu);
    b->p[b->len++] = (uint8_t)((v >> 24) & 0xffu);
    b->p[b->len++] = (uint8_t)((v >> 32) & 0xffu);
    b->p[b->len++] = (uint8_t)((v >> 40) & 0xffu);
    b->p[b->len++] = (uint8_t)((v >> 48) & 0xffu);
    b->p[b->len++] = (uint8_t)((v >> 56) & 0xffu);
    return MYSQLK_OK;
}

mysqlk_err_t mysqlk_buf_put_bytes(mysqlk_buf_t* b, const void* data, size_t len)
{
    mysqlk_err_t rc;
    if (!b || (len > 0 && !data))
        return MYSQLK_ERR_INVAL;
    if (len == 0)
        return MYSQLK_OK;
    rc = mysqlk_buf_reserve(b, len);
    if (rc != MYSQLK_OK)
        return rc;
    memcpy(b->p + b->len, data, len);
    b->len += len;
    return MYSQLK_OK;
}

mysqlk_err_t mysqlk_buf_put_lenenc_int(mysqlk_buf_t* b, uint64_t v)
{
    mysqlk_err_t rc;
    if (v < 0xfbu)
        return mysqlk_buf_put_u8(b, (uint8_t)v);
    if (v <= 0xffffu) {
        rc = mysqlk_buf_put_u8(b, 0xfcu);
        if (rc != MYSQLK_OK)
            return rc;
        return mysqlk_buf_put_u16(b, (uint16_t)v);
    }
    if (v <= 0xffffffu) {
        rc = mysqlk_buf_put_u8(b, 0xfdu);
        if (rc != MYSQLK_OK)
            return rc;
        return mysqlk_buf_put_u24(b, (uint32_t)v);
    }
    rc = mysqlk_buf_put_u8(b, 0xfeu);
    if (rc != MYSQLK_OK)
        return rc;
    return mysqlk_buf_put_u64(b, v);
}

mysqlk_err_t mysqlk_buf_put_lenenc_bytes(mysqlk_buf_t* b, const void* data, size_t len)
{
    mysqlk_err_t rc;
    if (!b || (len > 0 && !data))
        return MYSQLK_ERR_INVAL;
    rc = mysqlk_buf_put_lenenc_int(b, (uint64_t)len);
    if (rc != MYSQLK_OK)
        return rc;
    return mysqlk_buf_put_bytes(b, data, len);
}

mysqlk_err_t mysqlk_pkt_next(const uint8_t* buf, size_t len, size_t* consumed,
    uint8_t* seq, const uint8_t** payload, size_t* payload_len)
{
    uint32_t plen;

    if (!consumed || !seq || !payload || !payload_len)
        return MYSQLK_ERR_INVAL;
    if (len > 0 && !buf)
        return MYSQLK_ERR_INVAL;
    if (len < 4u)
        return MYSQLK_MORE;

    plen = rd_u24(buf);
    if (len - 4u < (size_t)plen)
        return MYSQLK_MORE;

    *seq = buf[3];
    *payload = buf + 4;
    *payload_len = (size_t)plen;
    *consumed = 4u + (size_t)plen;
    return MYSQLK_OK;
}

mysqlk_err_t mysqlk_pkt_write(mysqlk_buf_t* out, uint8_t* seq,
    const uint8_t* payload, size_t len)
{
    size_t npkts;
    size_t total;
    size_t chunk;
    uint8_t* dst;
    uint8_t s;
    mysqlk_err_t rc;

    if (!out || !seq || (len > 0 && !payload))
        return MYSQLK_ERR_INVAL;

    npkts = (len / MYSQLK_MAX_PKT_PAYLOAD) + 1u;
    if (npkts > SIZE_MAX / 4u || len > SIZE_MAX - npkts * 4u)
        return MYSQLK_ERR_OVERFLOW;
    total = len + npkts * 4u;

    rc = mysqlk_buf_reserve(out, total);
    if (rc != MYSQLK_OK)
        return rc;

    dst = out->p + out->len;
    s = *seq;
    do {
        chunk = len >= MYSQLK_MAX_PKT_PAYLOAD ? MYSQLK_MAX_PKT_PAYLOAD : len;
        dst[0] = (uint8_t)(chunk & 0xffu);
        dst[1] = (uint8_t)((chunk >> 8) & 0xffu);
        dst[2] = (uint8_t)((chunk >> 16) & 0xffu);
        dst[3] = s++;
        dst += 4;
        if (chunk > 0) {
            memcpy(dst, payload, chunk);
            dst += chunk;
            payload += chunk;
            len -= chunk;
        }
    } while (chunk == MYSQLK_MAX_PKT_PAYLOAD);

    out->len += total;
    *seq = s;
    return MYSQLK_OK;
}

void mysqlk_reasm_init(mysqlk_reasm_t* r, size_t max_bytes)
{
    if (!r)
        return;
    mysqlk_buf_init(&r->buf);
    r->max_bytes = max_bytes;
    r->expect_seq = 0;
    r->active = 0;
}

void mysqlk_reasm_free(mysqlk_reasm_t* r)
{
    if (!r)
        return;
    mysqlk_buf_free(&r->buf);
    r->active = 0;
    r->expect_seq = 0;
}

void mysqlk_reasm_reset(mysqlk_reasm_t* r)
{
    if (!r)
        return;
    mysqlk_buf_reset(&r->buf);
    r->active = 0;
    r->expect_seq = 0;
}

mysqlk_err_t mysqlk_reasm_feed(mysqlk_reasm_t* r, uint8_t seq,
    const uint8_t* payload, size_t payload_len,
    const uint8_t** full_payload, size_t* full_len)
{
    mysqlk_err_t rc;

    if (!r || !full_payload || !full_len || (payload_len > 0 && !payload))
        return MYSQLK_ERR_INVAL;

    if (!r->active && payload_len < MYSQLK_MAX_PKT_PAYLOAD) {
        if (r->max_bytes > 0 && payload_len > r->max_bytes)
            return MYSQLK_ERR_LIMIT;
        *full_payload = payload;
        *full_len = payload_len;
        return MYSQLK_OK;
    }

    if (!r->active) {
        mysqlk_buf_reset(&r->buf);
        r->active = 1;
        r->expect_seq = seq;
    } else if (seq != r->expect_seq) {
        mysqlk_reasm_reset(r);
        return MYSQLK_ERR_PROTO;
    }

    if (payload_len > SIZE_MAX - r->buf.len) {
        mysqlk_reasm_reset(r);
        return MYSQLK_ERR_OVERFLOW;
    }
    if (r->max_bytes > 0 && r->buf.len + payload_len > r->max_bytes) {
        mysqlk_reasm_reset(r);
        return MYSQLK_ERR_LIMIT;
    }

    rc = mysqlk_buf_put_bytes(&r->buf, payload, payload_len);
    if (rc != MYSQLK_OK) {
        mysqlk_reasm_reset(r);
        return rc;
    }

    r->expect_seq = (uint8_t)(seq + 1u);
    if (payload_len == MYSQLK_MAX_PKT_PAYLOAD)
        return MYSQLK_MORE;

    r->active = 0;
    *full_payload = r->buf.p;
    *full_len = r->buf.len;
    return MYSQLK_OK;
}

mysqlk_err_t mysqlk_read_lenenc_int(const uint8_t* p, size_t len, size_t* pos, uint64_t* out)
{
    uint8_t b;
    size_t at;

    if (!p || !pos || !out)
        return MYSQLK_ERR_INVAL;
    at = *pos;
    if (at >= len)
        return MYSQLK_ERR_PROTO;

    b = p[at];
    if (b < 0xfbu) {
        *out = b;
        *pos = at + 1u;
        return MYSQLK_OK;
    }
    if (b == 0xfcu) {
        if (len - at < 3u)
            return MYSQLK_ERR_PROTO;
        *out = rd_u16(p + at + 1u);
        *pos = at + 3u;
        return MYSQLK_OK;
    }
    if (b == 0xfdu) {
        if (len - at < 4u)
            return MYSQLK_ERR_PROTO;
        *out = rd_u24(p + at + 1u);
        *pos = at + 4u;
        return MYSQLK_OK;
    }
    if (b == 0xfeu) {
        if (len - at < 9u)
            return MYSQLK_ERR_PROTO;
        *out = rd_u64(p + at + 1u);
        *pos = at + 9u;
        return MYSQLK_OK;
    }
    return MYSQLK_ERR_PROTO;
}

mysqlk_err_t mysqlk_read_lenenc_str(const uint8_t* p, size_t len, size_t* pos,
    mysqlk_str_t* out, int* is_null)
{
    uint64_t slen;
    mysqlk_err_t rc;

    if (!p || !pos || !out)
        return MYSQLK_ERR_INVAL;
    if (*pos >= len)
        return MYSQLK_ERR_PROTO;

    if (p[*pos] == 0xfbu) {
        if (!is_null)
            return MYSQLK_ERR_PROTO;
        *is_null = 1;
        out->p = NULL;
        out->len = 0;
        *pos += 1u;
        return MYSQLK_OK;
    }
    if (is_null)
        *is_null = 0;

    rc = mysqlk_read_lenenc_int(p, len, pos, &slen);
    if (rc != MYSQLK_OK)
        return rc;
    if (slen > (uint64_t)(len - *pos))
        return MYSQLK_ERR_PROTO;

    out->p = p + *pos;
    out->len = (size_t)slen;
    *pos += (size_t)slen;
    return MYSQLK_OK;
}

mysqlk_err_t mysqlk_parse_handshake(const uint8_t* p, size_t len, mysqlk_handshake_t* out)
{
    const uint8_t* nul;
    size_t pos;
    uint32_t cap_lo;
    uint32_t cap_hi = 0;
    uint8_t auth_data_len = 0;

    if (!p || !out)
        return MYSQLK_ERR_INVAL;
    memset(out, 0, sizeof *out);

    if (len < 1u || p[0] != 10u)
        return MYSQLK_ERR_PROTO;
    out->protocol_version = p[0];

    nul = (const uint8_t*)memchr(p + 1, 0, len - 1u);
    if (!nul)
        return MYSQLK_ERR_PROTO;
    out->server_version.p = p + 1;
    out->server_version.len = (size_t)(nul - (p + 1));

    pos = (size_t)(nul - p) + 1u;
    if (len - pos < 15u)
        return MYSQLK_ERR_PROTO;

    out->connection_id = rd_u32(p + pos);
    pos += 4u;
    memcpy(out->scramble, p + pos, 8u);
    out->scramble_len = 8u;
    pos += 8u;
    pos += 1u;
    cap_lo = rd_u16(p + pos);
    pos += 2u;
    out->capabilities = cap_lo;

    if (pos == len)
        return MYSQLK_OK;
    if (len - pos < 16u)
        return MYSQLK_ERR_PROTO;

    out->charset = p[pos++];
    out->status_flags = rd_u16(p + pos);
    pos += 2u;
    cap_hi = rd_u16(p + pos);
    pos += 2u;
    out->capabilities = cap_lo | (cap_hi << 16);
    auth_data_len = p[pos++];
    pos += 10u;

    if (out->capabilities & MYSQLK_CAP_SECURE_CONN) {
        size_t part2_len = auth_data_len > 8u ? (size_t)(auth_data_len - 8u) : 13u;
        size_t copy_len;
        if (part2_len < 13u)
            part2_len = 13u;
        if (len - pos < part2_len)
            return MYSQLK_ERR_PROTO;
        copy_len = part2_len;
        if (copy_len > 0 && p[pos + copy_len - 1u] == 0)
            copy_len--;
        if (copy_len > 12u)
            copy_len = 12u;
        memcpy(out->scramble + 8, p + pos, copy_len);
        out->scramble_len = 8u + copy_len;
        pos += part2_len;
    }

    if ((out->capabilities & MYSQLK_CAP_PLUGIN_AUTH) && pos < len) {
        nul = (const uint8_t*)memchr(p + pos, 0, len - pos);
        out->auth_plugin.p = p + pos;
        out->auth_plugin.len = nul ? (size_t)(nul - (p + pos)) : (len - pos);
    }

    return MYSQLK_OK;
}

mysqlk_err_t mysqlk_parse_ok(const uint8_t* p, size_t len, uint32_t caps, mysqlk_ok_t* out)
{
    size_t pos = 1u;
    mysqlk_err_t rc;

    if (!p || !out)
        return MYSQLK_ERR_INVAL;
    memset(out, 0, sizeof *out);

    if (len < 7u)
        return MYSQLK_ERR_PROTO;
    if (p[0] != 0x00u) {
        if (!(p[0] == 0xfeu && (caps & MYSQLK_CAP_DEPRECATE_EOF) && len < MYSQLK_MAX_PKT_PAYLOAD))
            return MYSQLK_ERR_PROTO;
    }

    rc = mysqlk_read_lenenc_int(p, len, &pos, &out->affected_rows);
    if (rc != MYSQLK_OK)
        return rc;
    rc = mysqlk_read_lenenc_int(p, len, &pos, &out->last_insert_id);
    if (rc != MYSQLK_OK)
        return rc;

    if (caps & MYSQLK_CAP_PROTOCOL_41) {
        if (len - pos < 4u)
            return MYSQLK_ERR_PROTO;
        out->status_flags = rd_u16(p + pos);
        pos += 2u;
        out->warnings = rd_u16(p + pos);
        pos += 2u;
    } else if (caps & MYSQLK_CAP_TRANSACTIONS) {
        if (len - pos < 2u)
            return MYSQLK_ERR_PROTO;
        out->status_flags = rd_u16(p + pos);
        pos += 2u;
    }

    if (pos < len) {
        if (caps & MYSQLK_CAP_SESSION_TRACK) {
            rc = mysqlk_read_lenenc_str(p, len, &pos, &out->info, NULL);
            if (rc != MYSQLK_OK)
                return rc;
            if ((out->status_flags & MYSQLK_STATUS_SESSION_STATE) && pos < len) {
                rc = mysqlk_read_lenenc_str(p, len, &pos, &out->session_state, NULL);
                if (rc != MYSQLK_OK)
                    return rc;
            }
        } else {
            out->info.p = p + pos;
            out->info.len = len - pos;
        }
    }

    return MYSQLK_OK;
}

mysqlk_err_t mysqlk_parse_err(const uint8_t* p, size_t len, mysqlk_server_err_t* out)
{
    size_t pos = 3u;

    if (!p || !out)
        return MYSQLK_ERR_INVAL;
    memset(out, 0, sizeof *out);

    if (len < 3u || p[0] != 0xffu)
        return MYSQLK_ERR_PROTO;

    out->code = rd_u16(p + 1);
    if (len >= 9u && p[3] == '#') {
        memcpy(out->sqlstate, p + 4, 5u);
        out->sqlstate[5] = '\0';
        pos = 9u;
    }
    out->message.p = p + pos;
    out->message.len = len - pos;
    return MYSQLK_OK;
}

mysqlk_err_t mysqlk_parse_eof(const uint8_t* p, size_t len, mysqlk_eof_t* out)
{
    if (!p || !out)
        return MYSQLK_ERR_INVAL;
    if (len < 5u || len >= 9u || p[0] != 0xfeu)
        return MYSQLK_ERR_PROTO;
    out->warnings = rd_u16(p + 1);
    out->status_flags = rd_u16(p + 3);
    return MYSQLK_OK;
}

mysqlk_err_t mysqlk_parse_col_def(const uint8_t* p, size_t len, mysqlk_col_t* out)
{
    size_t pos = 0;
    uint64_t fix_len;
    mysqlk_err_t rc;

    if (!p || !out)
        return MYSQLK_ERR_INVAL;
    memset(out, 0, sizeof *out);

    rc = mysqlk_read_lenenc_str(p, len, &pos, &out->catalog, NULL);
    if (rc != MYSQLK_OK)
        return rc;
    rc = mysqlk_read_lenenc_str(p, len, &pos, &out->schema, NULL);
    if (rc != MYSQLK_OK)
        return rc;
    rc = mysqlk_read_lenenc_str(p, len, &pos, &out->table, NULL);
    if (rc != MYSQLK_OK)
        return rc;
    rc = mysqlk_read_lenenc_str(p, len, &pos, &out->org_table, NULL);
    if (rc != MYSQLK_OK)
        return rc;
    rc = mysqlk_read_lenenc_str(p, len, &pos, &out->name, NULL);
    if (rc != MYSQLK_OK)
        return rc;
    rc = mysqlk_read_lenenc_str(p, len, &pos, &out->org_name, NULL);
    if (rc != MYSQLK_OK)
        return rc;

    rc = mysqlk_read_lenenc_int(p, len, &pos, &fix_len);
    if (rc != MYSQLK_OK || fix_len != 0x0cu)
        return MYSQLK_ERR_PROTO;
    if (len - pos < 12u)
        return MYSQLK_ERR_PROTO;

    out->charset = rd_u16(p + pos);
    out->col_len = rd_u32(p + pos + 2u);
    out->type = p[pos + 6u];
    out->flags = rd_u16(p + pos + 7u);
    out->decimals = p[pos + 9u];
    return MYSQLK_OK;
}

mysqlk_err_t mysqlk_parse_stmt_prepare_ok(const uint8_t* p, size_t len, mysqlk_stmt_ok_t* out)
{
    if (!p || !out)
        return MYSQLK_ERR_INVAL;
    if (len < 12u || p[0] != 0x00u)
        return MYSQLK_ERR_PROTO;
    out->stmt_id = rd_u32(p + 1u);
    out->num_cols = rd_u16(p + 5u);
    out->num_params = rd_u16(p + 7u);
    out->warning_count = rd_u16(p + 10u);
    return MYSQLK_OK;
}

mysqlk_err_t mysqlk_decode_text_row(const uint8_t* p, size_t len,
    const mysqlk_col_t* cols, uint16_t ncols, mysqlk_cell_t* cells)
{
    size_t pos = 0;

    if (!p || (ncols > 0 && (!cols || !cells)))
        return MYSQLK_ERR_INVAL;

    for (size_t i = 0; i < (size_t)ncols; i++) {
        const mysqlk_col_t* col = &cols[i];
        mysqlk_cell_t* cell = &cells[i];
        int is_null = 0;
        mysqlk_str_t s = { NULL, 0 };
        mysqlk_err_t rc = mysqlk_read_lenenc_str(p, len, &pos, &s, &is_null);
        if (rc != MYSQLK_OK)
            return rc;
        cell->is_null = (uint8_t)is_null;
        cell->type = col->type;
        cell->flags = col->flags;
        cell->charset = col->charset;
        cell->v.str = s;
    }

    return pos == len ? MYSQLK_OK : MYSQLK_ERR_PROTO;
}

static mysqlk_err_t decode_bin_datetime(const uint8_t* p, size_t len, size_t* pos, mysqlk_dt_t* dt)
{
    uint8_t dlen;

    memset(dt, 0, sizeof *dt);
    if (*pos >= len)
        return MYSQLK_ERR_PROTO;
    dlen = p[(*pos)++];
    if (dlen == 0)
        return MYSQLK_OK;
    if (dlen != 4u && dlen != 7u && dlen != 11u)
        return MYSQLK_ERR_PROTO;
    if (len - *pos < (size_t)dlen)
        return MYSQLK_ERR_PROTO;

    dt->year = rd_u16(p + *pos);
    dt->month = p[*pos + 2u];
    dt->day = p[*pos + 3u];
    if (dlen >= 7u) {
        dt->hour = p[*pos + 4u];
        dt->min = p[*pos + 5u];
        dt->sec = p[*pos + 6u];
    }
    if (dlen == 11u)
        dt->usec = rd_u32(p + *pos + 7u);
    *pos += (size_t)dlen;
    return MYSQLK_OK;
}

static mysqlk_err_t decode_bin_time(const uint8_t* p, size_t len, size_t* pos, mysqlk_dt_t* dt)
{
    uint8_t tlen;

    memset(dt, 0, sizeof *dt);
    if (*pos >= len)
        return MYSQLK_ERR_PROTO;
    tlen = p[(*pos)++];
    if (tlen == 0)
        return MYSQLK_OK;
    if (tlen != 8u && tlen != 12u)
        return MYSQLK_ERR_PROTO;
    if (len - *pos < (size_t)tlen)
        return MYSQLK_ERR_PROTO;

    dt->is_neg = p[*pos];
    dt->days = rd_u32(p + *pos + 1u);
    dt->hour = p[*pos + 5u];
    dt->min = p[*pos + 6u];
    dt->sec = p[*pos + 7u];
    if (tlen == 12u)
        dt->usec = rd_u32(p + *pos + 8u);
    *pos += (size_t)tlen;
    return MYSQLK_OK;
}

mysqlk_err_t mysqlk_decode_bin_row(const uint8_t* p, size_t len,
    const mysqlk_col_t* cols, uint16_t ncols, mysqlk_cell_t* cells)
{
    size_t bitmap_len;
    const uint8_t* bitmap;
    size_t pos;

    if (!p || (ncols > 0 && (!cols || !cells)))
        return MYSQLK_ERR_INVAL;
    if (len < 1u || p[0] != 0x00u)
        return MYSQLK_ERR_PROTO;

    bitmap_len = ((size_t)ncols + 9u) / 8u;
    if (len - 1u < bitmap_len)
        return MYSQLK_ERR_PROTO;

    bitmap = p + 1;
    pos = 1u + bitmap_len;

    for (size_t i = 0; i < (size_t)ncols; i++) {
        const mysqlk_col_t* col = &cols[i];
        size_t bit = i + 2u;
        uint8_t is_null = (bitmap[bit >> 3] & (uint8_t)(1u << (bit & 7u))) != 0;
        mysqlk_cell_t* c = &cells[i];
        uint8_t type = col->type;
        uint16_t flags = col->flags;

        c->is_null = is_null;
        c->type = type;
        c->flags = flags;
        c->charset = col->charset;
        if (is_null) {
            c->v.u64 = 0;
            continue;
        }

        switch (type) {
        case MYSQLK_TYPE_NULL:
            c->is_null = 1;
            c->v.u64 = 0;
            break;
        case MYSQLK_TYPE_TINY:
            if (len - pos < 1u)
                return MYSQLK_ERR_PROTO;
            if (flags & MYSQLK_FLAG_UNSIGNED)
                c->v.u64 = p[pos];
            else
                c->v.i64 = (int8_t)p[pos];
            pos += 1u;
            break;
        case MYSQLK_TYPE_SHORT:
        case MYSQLK_TYPE_YEAR: {
            uint16_t u;
            if (len - pos < 2u)
                return MYSQLK_ERR_PROTO;
            u = rd_u16(p + pos);
            pos += 2u;
            if ((flags & MYSQLK_FLAG_UNSIGNED) || type == MYSQLK_TYPE_YEAR)
                c->v.u64 = u;
            else
                c->v.i64 = (int16_t)u;
            break;
        }
        case MYSQLK_TYPE_LONG:
        case MYSQLK_TYPE_INT24: {
            uint32_t u;
            if (len - pos < 4u)
                return MYSQLK_ERR_PROTO;
            u = rd_u32(p + pos);
            pos += 4u;
            if (flags & MYSQLK_FLAG_UNSIGNED)
                c->v.u64 = u;
            else
                c->v.i64 = (int32_t)u;
            break;
        }
        case MYSQLK_TYPE_LONGLONG: {
            uint64_t u;
            if (len - pos < 8u)
                return MYSQLK_ERR_PROTO;
            u = rd_u64(p + pos);
            pos += 8u;
            if (flags & MYSQLK_FLAG_UNSIGNED)
                c->v.u64 = u;
            else
                c->v.i64 = (int64_t)u;
            break;
        }
        case MYSQLK_TYPE_FLOAT:
            if (len - pos < 4u)
                return MYSQLK_ERR_PROTO;
            memcpy(&c->v.f32, p + pos, 4u);
            pos += 4u;
            break;
        case MYSQLK_TYPE_DOUBLE:
            if (len - pos < 8u)
                return MYSQLK_ERR_PROTO;
            memcpy(&c->v.f64, p + pos, 8u);
            pos += 8u;
            break;
        case MYSQLK_TYPE_DATE:
        case MYSQLK_TYPE_DATETIME:
        case MYSQLK_TYPE_TIMESTAMP: {
            mysqlk_err_t rc = decode_bin_datetime(p, len, &pos, &c->v.dt);
            if (rc != MYSQLK_OK)
                return rc;
            break;
        }
        case MYSQLK_TYPE_TIME: {
            mysqlk_err_t rc = decode_bin_time(p, len, &pos, &c->v.dt);
            if (rc != MYSQLK_OK)
                return rc;
            break;
        }
        case MYSQLK_TYPE_DECIMAL:
        case MYSQLK_TYPE_NEWDECIMAL:
        case MYSQLK_TYPE_VARCHAR:
        case MYSQLK_TYPE_BIT:
        case MYSQLK_TYPE_JSON:
        case MYSQLK_TYPE_ENUM:
        case MYSQLK_TYPE_SET:
        case MYSQLK_TYPE_TINY_BLOB:
        case MYSQLK_TYPE_MEDIUM_BLOB:
        case MYSQLK_TYPE_LONG_BLOB:
        case MYSQLK_TYPE_BLOB:
        case MYSQLK_TYPE_VAR_STRING:
        case MYSQLK_TYPE_STRING:
        case MYSQLK_TYPE_GEOMETRY: {
            mysqlk_err_t rc = mysqlk_read_lenenc_str(p, len, &pos, &c->v.str, NULL);
            if (rc != MYSQLK_OK)
                return rc;
            break;
        }
        default:
            return MYSQLK_ERR_PROTO;
        }
    }

    return pos == len ? MYSQLK_OK : MYSQLK_ERR_PROTO;
}

static mysqlk_err_t put_param_type(mysqlk_buf_t* b, mysqlk_param_kind_t kind)
{
    uint8_t pair[2];
    switch (kind) {
    case MYSQLK_PARAM_NULL:
        pair[0] = MYSQLK_TYPE_NULL;
        pair[1] = 0x00u;
        break;
    case MYSQLK_PARAM_INT64:
        pair[0] = MYSQLK_TYPE_LONGLONG;
        pair[1] = 0x00u;
        break;
    case MYSQLK_PARAM_UINT64:
        pair[0] = MYSQLK_TYPE_LONGLONG;
        pair[1] = 0x80u;
        break;
    case MYSQLK_PARAM_DOUBLE:
        pair[0] = MYSQLK_TYPE_DOUBLE;
        pair[1] = 0x00u;
        break;
    case MYSQLK_PARAM_STRING:
        pair[0] = MYSQLK_TYPE_VAR_STRING;
        pair[1] = 0x00u;
        break;
    case MYSQLK_PARAM_BLOB:
        pair[0] = MYSQLK_TYPE_BLOB;
        pair[1] = 0x00u;
        break;
    case MYSQLK_PARAM_DATETIME:
        pair[0] = MYSQLK_TYPE_DATETIME;
        pair[1] = 0x00u;
        break;
    default:
        return MYSQLK_ERR_INVAL;
    }
    return mysqlk_buf_put_bytes(b, pair, 2u);
}

static mysqlk_err_t put_param_val(mysqlk_buf_t* b, const mysqlk_param_t* pm)
{
    switch (pm->kind) {
    case MYSQLK_PARAM_NULL:
        return MYSQLK_OK;
    case MYSQLK_PARAM_INT64:
        return mysqlk_buf_put_u64(b, (uint64_t)pm->v.i64);
    case MYSQLK_PARAM_UINT64:
        return mysqlk_buf_put_u64(b, pm->v.u64);
    case MYSQLK_PARAM_DOUBLE: {
        uint8_t raw[8];
        memcpy(raw, &pm->v.f64, 8u);
        return mysqlk_buf_put_bytes(b, raw, 8u);
    }
    case MYSQLK_PARAM_STRING:
    case MYSQLK_PARAM_BLOB:
        return mysqlk_buf_put_lenenc_bytes(b, pm->v.str.p, pm->v.str.len);
    case MYSQLK_PARAM_DATETIME: {
        const mysqlk_dt_t* dt = &pm->v.dt;
        uint8_t dlen = dt->usec ? 11u : ((dt->hour | dt->min | dt->sec) ? 7u : 4u);
        uint8_t raw[12];
        raw[0] = dlen;
        raw[1] = (uint8_t)(dt->year & 0xffu);
        raw[2] = (uint8_t)((dt->year >> 8) & 0xffu);
        raw[3] = dt->month;
        raw[4] = dt->day;
        if (dlen >= 7u) {
            raw[5] = dt->hour;
            raw[6] = dt->min;
            raw[7] = dt->sec;
        }
        if (dlen == 11u) {
            raw[8] = (uint8_t)(dt->usec & 0xffu);
            raw[9] = (uint8_t)((dt->usec >> 8) & 0xffu);
            raw[10] = (uint8_t)((dt->usec >> 16) & 0xffu);
            raw[11] = (uint8_t)((dt->usec >> 24) & 0xffu);
        }
        return mysqlk_buf_put_bytes(b, raw, 1u + (size_t)dlen);
    }
    default:
        return MYSQLK_ERR_INVAL;
    }
}

mysqlk_err_t mysqlk_build_stmt_execute(mysqlk_buf_t* out, uint8_t* seq,
    uint32_t stmt_id, uint8_t flags,
    const mysqlk_param_t* params, uint16_t nparams)
{
    mysqlk_buf_t tmp;
    mysqlk_err_t rc;

    if (!out || !seq || (nparams > 0 && !params))
        return MYSQLK_ERR_INVAL;

    mysqlk_buf_init(&tmp);

    rc = mysqlk_buf_put_u8(&tmp, MYSQLK_COM_STMT_EXECUTE);
    if (rc != MYSQLK_OK)
        goto fail;
    rc = mysqlk_buf_put_u32(&tmp, stmt_id);
    if (rc != MYSQLK_OK)
        goto fail;
    rc = mysqlk_buf_put_u8(&tmp, flags);
    if (rc != MYSQLK_OK)
        goto fail;
    rc = mysqlk_buf_put_u32(&tmp, 1u);
    if (rc != MYSQLK_OK)
        goto fail;

    if (nparams > 0) {
        size_t bm_len = ((size_t)nparams + 7u) / 8u;
        size_t bm_off = tmp.len;

        rc = mysqlk_buf_reserve(&tmp, bm_len + 1u + (size_t)nparams * 2u);
        if (rc != MYSQLK_OK)
            goto fail;
        memset(tmp.p + bm_off, 0, bm_len);
        for (size_t i = 0; i < (size_t)nparams; i++) {
            if (params[i].kind == MYSQLK_PARAM_NULL)
                tmp.p[bm_off + (i >> 3)] |= (uint8_t)(1u << (i & 7u));
        }
        tmp.len += bm_len;
        tmp.p[tmp.len++] = 1u;

        for (size_t i = 0; i < (size_t)nparams; i++) {
            rc = put_param_type(&tmp, params[i].kind);
            if (rc != MYSQLK_OK)
                goto fail;
        }
        for (size_t i = 0; i < (size_t)nparams; i++) {
            rc = put_param_val(&tmp, &params[i]);
            if (rc != MYSQLK_OK)
                goto fail;
        }
    }

    rc = mysqlk_pkt_write(out, seq, tmp.p, tmp.len);

fail:
    mysqlk_buf_free(&tmp);
    return rc;
}

size_t mysqlk_format_datetime(const mysqlk_dt_t* dt, uint8_t type, char* buf, size_t cap)
{
    int n;

    if (!dt || !buf || cap == 0)
        return 0;

    if (type == MYSQLK_TYPE_DATE) {
        n = snprintf(buf, cap, "%04u-%02u-%02u",
            (unsigned)dt->year, (unsigned)dt->month, (unsigned)dt->day);
    } else if (type == MYSQLK_TYPE_TIME) {
        uint64_t hours = (uint64_t)dt->days * 24u + (uint64_t)dt->hour;
        const char* sign = dt->is_neg ? "-" : "";
        if (dt->usec) {
            n = snprintf(buf, cap, "%s%02llu:%02u:%02u.%06u",
                sign, (unsigned long long)hours, (unsigned)dt->min,
                (unsigned)dt->sec, (unsigned)dt->usec);
        } else {
            n = snprintf(buf, cap, "%s%02llu:%02u:%02u",
                sign, (unsigned long long)hours, (unsigned)dt->min, (unsigned)dt->sec);
        }
    } else {
        if (dt->usec) {
            n = snprintf(buf, cap, "%04u-%02u-%02uT%02u:%02u:%02u.%06u",
                (unsigned)dt->year, (unsigned)dt->month, (unsigned)dt->day,
                (unsigned)dt->hour, (unsigned)dt->min, (unsigned)dt->sec,
                (unsigned)dt->usec);
        } else {
            n = snprintf(buf, cap, "%04u-%02u-%02uT%02u:%02u:%02u",
                (unsigned)dt->year, (unsigned)dt->month, (unsigned)dt->day,
                (unsigned)dt->hour, (unsigned)dt->min, (unsigned)dt->sec);
        }
    }

    if (n < 0 || (size_t)n >= cap) {
        buf[0] = '\0';
        return 0;
    }
    return (size_t)n;
}

static int hex_val(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

static mysqlk_err_t uri_pct_decode(const char* s, size_t n, char** out)
{
    char* dst = (char*)malloc(n + 1u);
    size_t i = 0;
    size_t j = 0;

    if (!dst)
        return MYSQLK_ERR_NOMEM;

    while (i < n) {
        if (s[i] == '%') {
            int hi, lo;
            uint8_t byte;
            if (i + 2u >= n) {
                free(dst);
                return MYSQLK_ERR_INVAL;
            }
            hi = hex_val(s[i + 1u]);
            lo = hex_val(s[i + 2u]);
            if (hi < 0 || lo < 0) {
                free(dst);
                return MYSQLK_ERR_INVAL;
            }
            byte = (uint8_t)((hi << 4) | lo);
            if (byte == 0) {
                free(dst);
                return MYSQLK_ERR_INVAL;
            }
            dst[j++] = (char)byte;
            i += 3u;
        } else {
            dst[j++] = s[i++];
        }
    }
    dst[j] = '\0';
    *out = dst;
    return MYSQLK_OK;
}

static mysqlk_err_t parse_u16_port(const char* s, size_t n, uint16_t* out)
{
    uint32_t v = 0;
    if (n == 0 || n > 5u)
        return MYSQLK_ERR_INVAL;
    for (size_t i = 0; i < n; i++) {
        unsigned char ch = (unsigned char)s[i];
        if (ch < '0' || ch > '9')
            return MYSQLK_ERR_INVAL;
        v = v * 10u + (uint32_t)(ch - '0');
    }
    if (v == 0 || v > 65535u)
        return MYSQLK_ERR_INVAL;
    *out = (uint16_t)v;
    return MYSQLK_OK;
}

static mysqlk_err_t parse_u32_dec(const char* s, size_t n, uint32_t* out)
{
    uint64_t v = 0;
    if (n == 0 || n > 10u)
        return MYSQLK_ERR_INVAL;
    for (size_t i = 0; i < n; i++) {
        unsigned char ch = (unsigned char)s[i];
        if (ch < '0' || ch > '9')
            return MYSQLK_ERR_INVAL;
        v = v * 10u + (uint64_t)(ch - '0');
        if (v > UINT32_MAX)
            return MYSQLK_ERR_OVERFLOW;
    }
    *out = (uint32_t)v;
    return MYSQLK_OK;
}

static int ci_eq(const char* a, size_t an, const char* b)
{
    size_t bn = strlen(b);
    if (an != bn)
        return 0;
    for (size_t i = 0; i < an; i++) {
        unsigned char ca = (unsigned char)a[i];
        unsigned char cb = (unsigned char)b[i];
        if (ca >= 'A' && ca <= 'Z')
            ca = (unsigned char)(ca - 'A' + 'a');
        if (cb >= 'A' && cb <= 'Z')
            cb = (unsigned char)(cb - 'A' + 'a');
        if (ca != cb)
            return 0;
    }
    return 1;
}

static mysqlk_err_t parse_query_kv(const char* k, size_t kn, const char* v, size_t vn,
    mysqlk_uri_t* out)
{
    char* dec = NULL;
    mysqlk_err_t rc;

    if (ci_eq(k, kn, "socket") || ci_eq(k, kn, "path")) {
        rc = uri_pct_decode(v, vn, &dec);
        if (rc != MYSQLK_OK)
            return rc;
        free(out->socket_path);
        out->socket_path = dec;
        return MYSQLK_OK;
    }
    if (ci_eq(k, kn, "charset")) {
        rc = uri_pct_decode(v, vn, &dec);
        if (rc != MYSQLK_OK)
            return rc;
        free(out->charset);
        out->charset = dec;
        return MYSQLK_OK;
    }
    if (ci_eq(k, kn, "ssl") || ci_eq(k, kn, "tls") || ci_eq(k, kn, "ssl-mode") || ci_eq(k, kn, "sslmode")) {
        if (ci_eq(v, vn, "0") || ci_eq(v, vn, "false") || ci_eq(v, vn, "disabled") || ci_eq(v, vn, "off") || ci_eq(v, vn, "no")) {
            out->tls = 0;
            out->tls_verify = 0;
        } else if (ci_eq(v, vn, "1") || ci_eq(v, vn, "true") || ci_eq(v, vn, "required") || ci_eq(v, vn, "preferred") || ci_eq(v, vn, "on") || ci_eq(v, vn, "yes")) {
            out->tls = 1;
        } else if (ci_eq(v, vn, "verify_ca") || ci_eq(v, vn, "verify_identity") || ci_eq(v, vn, "verify-full") || ci_eq(v, vn, "strict")) {
            out->tls = 1;
            out->tls_verify = 1;
        } else {
            return MYSQLK_ERR_INVAL;
        }
        return MYSQLK_OK;
    }
    if (ci_eq(k, kn, "connectTimeout") || ci_eq(k, kn, "connect_timeout")) {
        return parse_u32_dec(v, vn, &out->connect_timeout_ms);
    }
    return MYSQLK_OK;
}

void mysqlk_uri_free(mysqlk_uri_t* out)
{
    if (!out)
        return;
    free(out->host);
    free(out->user);
    if (out->password) {
        volatile unsigned char* v = (volatile unsigned char*)out->password;
        size_t n = strlen(out->password);
        while (n--)
            *v++ = 0;
        free(out->password);
    }
    free(out->database);
    free(out->socket_path);
    free(out->charset);
    memset(out, 0, sizeof *out);
}

mysqlk_err_t mysqlk_parse_uri(const char* uri, mysqlk_uri_t* out)
{
    const char* p;
    const char* end;
    const char* auth_end;
    const char* qmark;
    const char* slash;
    const char* at = NULL;
    const char* host_s;
    const char* host_e;
    mysqlk_err_t rc;

    if (!uri || !out)
        return MYSQLK_ERR_INVAL;
    memset(out, 0, sizeof *out);
    out->port = MYSQLK_DEFAULT_PORT;

    if (strncmp(uri, "mysql://", 8u) == 0) {
        p = uri + 8u;
    } else if (strncmp(uri, "mysqls://", 9u) == 0) {
        p = uri + 9u;
        out->tls = 1;
    } else {
        return MYSQLK_ERR_INVAL;
    }

    end = p + strlen(p);
    qmark = (const char*)memchr(p, '?', (size_t)(end - p));
    slash = (const char*)memchr(p, '/', (size_t)((qmark ? qmark : end) - p));
    auth_end = slash ? slash : (qmark ? qmark : end);

    for (const char* s = p; s < auth_end;) {
        const char* m = (const char*)memchr(s, '@', (size_t)(auth_end - s));
        if (!m)
            break;
        at = m;
        s = m + 1;
    }

    if (at) {
        const char* colon = (const char*)memchr(p, ':', (size_t)(at - p));
        if (colon) {
            rc = uri_pct_decode(p, (size_t)(colon - p), &out->user);
            if (rc != MYSQLK_OK)
                goto fail;
            rc = uri_pct_decode(colon + 1, (size_t)(at - (colon + 1)), &out->password);
            if (rc != MYSQLK_OK)
                goto fail;
        } else {
            rc = uri_pct_decode(p, (size_t)(at - p), &out->user);
            if (rc != MYSQLK_OK)
                goto fail;
        }
        host_s = at + 1;
    } else {
        host_s = p;
    }
    host_e = auth_end;

    if (host_s < host_e) {
        if (*host_s == '[') {
            const char* rbr = (const char*)memchr(host_s + 1, ']', (size_t)(host_e - (host_s + 1)));
            if (!rbr || rbr == host_s + 1) {
                rc = MYSQLK_ERR_INVAL;
                goto fail;
            }
            rc = uri_pct_decode(host_s + 1, (size_t)(rbr - (host_s + 1)), &out->host);
            if (rc != MYSQLK_OK)
                goto fail;
            if (rbr + 1 < host_e) {
                if (rbr[1] != ':') {
                    rc = MYSQLK_ERR_INVAL;
                    goto fail;
                }
                rc = parse_u16_port(rbr + 2, (size_t)(host_e - (rbr + 2)), &out->port);
                if (rc != MYSQLK_OK)
                    goto fail;
            }
        } else {
            const char* colon = (const char*)memchr(host_s, ':', (size_t)(host_e - host_s));
            const char* h_end = colon ? colon : host_e;
            if (h_end > host_s) {
                rc = uri_pct_decode(host_s, (size_t)(h_end - host_s), &out->host);
                if (rc != MYSQLK_OK)
                    goto fail;
            }
            if (colon) {
                rc = parse_u16_port(colon + 1, (size_t)(host_e - (colon + 1)), &out->port);
                if (rc != MYSQLK_OK)
                    goto fail;
            }
        }
    }

    if (slash) {
        const char* db_s = slash + 1;
        const char* db_e = qmark ? qmark : end;
        if (db_e > db_s) {
            rc = uri_pct_decode(db_s, (size_t)(db_e - db_s), &out->database);
            if (rc != MYSQLK_OK)
                goto fail;
        }
    }

    if (qmark) {
        const char* qs = qmark + 1;
        while (qs < end) {
            const char* amp = (const char*)memchr(qs, '&', (size_t)(end - qs));
            const char* qe = amp ? amp : end;
            if (qe > qs) {
                const char* eq = (const char*)memchr(qs, '=', (size_t)(qe - qs));
                const char* k = qs;
                size_t kn = eq ? (size_t)(eq - qs) : (size_t)(qe - qs);
                const char* v = eq ? eq + 1 : qe;
                size_t vn = eq ? (size_t)(qe - (eq + 1)) : 0;
                rc = parse_query_kv(k, kn, v, vn, out);
                if (rc != MYSQLK_OK)
                    goto fail;
            }
            qs = amp ? amp + 1 : end;
        }
    }

    if (!out->host && !out->socket_path) {
        rc = MYSQLK_ERR_INVAL;
        goto fail;
    }

    return MYSQLK_OK;

fail:
    mysqlk_uri_free(out);
    return rc;
}
