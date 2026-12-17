#include "mqttk.h"

#include <stdlib.h>
#include <string.h>

#define MQTTK_PROP_PAYLOAD_FORMAT 0x01u
#define MQTTK_PROP_MSG_EXPIRY 0x02u
#define MQTTK_PROP_CONTENT_TYPE 0x03u
#define MQTTK_PROP_RESPONSE_TOPIC 0x08u
#define MQTTK_PROP_CORRELATION_DATA 0x09u
#define MQTTK_PROP_SUB_ID 0x0bu
#define MQTTK_PROP_SESSION_EXPIRY 0x11u
#define MQTTK_PROP_ASSIGNED_CLIENT_ID 0x12u
#define MQTTK_PROP_SERVER_KEEP_ALIVE 0x13u
#define MQTTK_PROP_AUTH_METHOD 0x15u
#define MQTTK_PROP_AUTH_DATA 0x16u
#define MQTTK_PROP_REQ_PROBLEM_INFO 0x17u
#define MQTTK_PROP_WILL_DELAY 0x18u
#define MQTTK_PROP_REQ_RESP_INFO 0x19u
#define MQTTK_PROP_RESP_INFO 0x1au
#define MQTTK_PROP_SERVER_REF 0x1cu
#define MQTTK_PROP_REASON_STR 0x1fu
#define MQTTK_PROP_RECV_MAX 0x21u
#define MQTTK_PROP_TOPIC_ALIAS_MAX 0x22u
#define MQTTK_PROP_TOPIC_ALIAS 0x23u
#define MQTTK_PROP_MAX_QOS 0x24u
#define MQTTK_PROP_RETAIN_AVAIL 0x25u
#define MQTTK_PROP_USER_PROP 0x26u
#define MQTTK_PROP_MAX_PKT_SIZE 0x27u
#define MQTTK_PROP_WILDCARD_SUB_AVAIL 0x28u
#define MQTTK_PROP_SUB_ID_AVAIL 0x29u
#define MQTTK_PROP_SHARED_SUB_AVAIL 0x2au

static inline uint16_t rd_u16be(const uint8_t* p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static inline uint32_t rd_u32be(const uint8_t* p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static inline void wr_u8(uint8_t** dst, uint8_t v)
{
    **dst = v;
    (*dst)++;
}

static inline void wr_u16be(uint8_t** dst, uint16_t v)
{
    (*dst)[0] = (uint8_t)((v >> 8) & 0xffu);
    (*dst)[1] = (uint8_t)(v & 0xffu);
    *dst += 2u;
}

static inline void wr_u32be(uint8_t** dst, uint32_t v)
{
    (*dst)[0] = (uint8_t)((v >> 24) & 0xffu);
    (*dst)[1] = (uint8_t)((v >> 16) & 0xffu);
    (*dst)[2] = (uint8_t)((v >> 8) & 0xffu);
    (*dst)[3] = (uint8_t)(v & 0xffu);
    *dst += 4u;
}

static inline void wr_bytes(uint8_t** dst, const void* data, size_t len)
{
    if (len > 0u) {
        memcpy(*dst, data, len);
        *dst += len;
    }
}

static inline void wr_u16_bytes(uint8_t** dst, const void* data, size_t len)
{
    wr_u16be(dst, (uint16_t)len);
    wr_bytes(dst, data, len);
}

static int utf8_valid_bytes(const char* s, size_t len)
{
    if (len > MQTTK_MAX_STR_LEN)
        return 0;
    if (len == 0u)
        return 1;
    if (!s)
        return 0;
    return memchr(s, 0, len) == NULL ? 1 : 0;
}

static int version_valid(uint8_t version)
{
    return version == MQTTK_VER_311 || version == MQTTK_VER_50;
}

static int pkt_flags_valid(uint8_t type, uint8_t flags)
{
    if (type == 0u || type > MQTTK_PKT_AUTH)
        return 0;
    if (type == MQTTK_PKT_PUBLISH) {
        uint8_t qos = (uint8_t)((flags >> 1) & 0x03u);
        uint8_t dup = (uint8_t)((flags >> 3) & 0x01u);
        if (qos == 3u)
            return 0;
        if (qos == 0u && dup != 0u)
            return 0;
        return 1;
    }
    if (type == MQTTK_PKT_PUBREL || type == MQTTK_PKT_SUBSCRIBE || type == MQTTK_PKT_UNSUBSCRIBE)
        return flags == 0x02u;
    return flags == 0x00u;
}

void mqttk_buf_init(mqttk_buf_t* b)
{
    if (!b)
        return;
    b->p = NULL;
    b->len = 0u;
    b->cap = 0u;
}

void mqttk_buf_free(mqttk_buf_t* b)
{
    if (!b)
        return;
    free(b->p);
    b->p = NULL;
    b->len = 0u;
    b->cap = 0u;
}

void mqttk_buf_reset(mqttk_buf_t* b)
{
    if (!b)
        return;
    b->len = 0u;
}

mqttk_err_t mqttk_buf_reserve(mqttk_buf_t* b, size_t extra)
{
    size_t need;
    size_t ncap;
    uint8_t* np;

    if (!b)
        return MQTTK_ERR_INVAL;
    if (extra > SIZE_MAX - b->len)
        return MQTTK_ERR_OVERFLOW;
    need = b->len + extra;
    if (need <= b->cap)
        return MQTTK_OK;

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
        return MQTTK_ERR_NOMEM;
    b->p = np;
    b->cap = ncap;
    return MQTTK_OK;
}

mqttk_err_t mqttk_buf_put_u8(mqttk_buf_t* b, uint8_t v)
{
    mqttk_err_t rc = mqttk_buf_reserve(b, 1u);
    if (rc != MQTTK_OK)
        return rc;
    b->p[b->len++] = v;
    return MQTTK_OK;
}

mqttk_err_t mqttk_buf_put_u16be(mqttk_buf_t* b, uint16_t v)
{
    mqttk_err_t rc = mqttk_buf_reserve(b, 2u);
    if (rc != MQTTK_OK)
        return rc;
    b->p[b->len++] = (uint8_t)((v >> 8) & 0xffu);
    b->p[b->len++] = (uint8_t)(v & 0xffu);
    return MQTTK_OK;
}

mqttk_err_t mqttk_buf_put_u32be(mqttk_buf_t* b, uint32_t v)
{
    mqttk_err_t rc = mqttk_buf_reserve(b, 4u);
    if (rc != MQTTK_OK)
        return rc;
    b->p[b->len++] = (uint8_t)((v >> 24) & 0xffu);
    b->p[b->len++] = (uint8_t)((v >> 16) & 0xffu);
    b->p[b->len++] = (uint8_t)((v >> 8) & 0xffu);
    b->p[b->len++] = (uint8_t)(v & 0xffu);
    return MQTTK_OK;
}

mqttk_err_t mqttk_buf_put_bytes(mqttk_buf_t* b, const void* data, size_t len)
{
    mqttk_err_t rc;
    if (!b || (len > 0u && !data))
        return MQTTK_ERR_INVAL;
    if (len == 0u)
        return MQTTK_OK;
    rc = mqttk_buf_reserve(b, len);
    if (rc != MQTTK_OK)
        return rc;
    memcpy(b->p + b->len, data, len);
    b->len += len;
    return MQTTK_OK;
}

mqttk_err_t mqttk_buf_put_utf8(mqttk_buf_t* b, const char* s, size_t len)
{
    mqttk_err_t rc;
    if (!b || !utf8_valid_bytes(s, len))
        return MQTTK_ERR_INVAL;
    rc = mqttk_buf_reserve(b, 2u + len);
    if (rc != MQTTK_OK)
        return rc;
    b->p[b->len++] = (uint8_t)((len >> 8) & 0xffu);
    b->p[b->len++] = (uint8_t)(len & 0xffu);
    if (len > 0u) {
        memcpy(b->p + b->len, s, len);
        b->len += len;
    }
    return MQTTK_OK;
}

mqttk_err_t mqttk_vbi_encode(uint32_t v, uint8_t out[4], size_t* out_len)
{
    size_t n = 0u;
    if (!out || !out_len)
        return MQTTK_ERR_INVAL;
    if (v > MQTTK_VBI_MAX)
        return MQTTK_ERR_OVERFLOW;
    do {
        uint8_t byte = (uint8_t)(v & 0x7fu);
        v >>= 7;
        if (v > 0u)
            byte |= 0x80u;
        out[n++] = byte;
    } while (v > 0u);
    *out_len = n;
    return MQTTK_OK;
}

mqttk_err_t mqttk_vbi_decode(const uint8_t* p, size_t len, uint32_t* out_v, size_t* consumed)
{
    uint32_t val = 0u;
    size_t i;

    if ((!p && len > 0u) || !out_v || !consumed)
        return MQTTK_ERR_INVAL;
    if (len == 0u)
        return MQTTK_MORE;

    for (i = 0u; i < 4u; i++) {
        uint8_t b;
        if (i >= len)
            return MQTTK_MORE;
        b = p[i];
        val |= (uint32_t)(b & 0x7fu) << (i * 7u);
        if ((b & 0x80u) == 0u) {
            if (i > 0u && b == 0u)
                return MQTTK_ERR_PROTO;
            *out_v = val;
            *consumed = i + 1u;
            return MQTTK_OK;
        }
    }
    return MQTTK_ERR_PROTO;
}

mqttk_err_t mqttk_pkt_next(const uint8_t* buf, size_t len, uint32_t max_pkt_bytes,
    size_t* consumed, mqttk_pkt_t* out)
{
    uint8_t hdr;
    uint8_t type;
    uint8_t flags;
    uint32_t rem_len = 0u;
    size_t vbi_len = 0u;
    size_t total_len;
    mqttk_err_t rc;

    if ((!buf && len > 0u) || !consumed || !out)
        return MQTTK_ERR_INVAL;
    if (len < 2u)
        return MQTTK_MORE;

    hdr = buf[0];
    type = (uint8_t)(hdr >> 4);
    flags = (uint8_t)(hdr & 0x0fu);
    if (!pkt_flags_valid(type, flags))
        return MQTTK_ERR_PROTO;

    rc = mqttk_vbi_decode(buf + 1u, len - 1u, &rem_len, &vbi_len);
    if (rc != MQTTK_OK)
        return rc;

    total_len = 1u + vbi_len + (size_t)rem_len;
    if (max_pkt_bytes > 0u && total_len > (size_t)max_pkt_bytes)
        return MQTTK_ERR_LIMIT;
    if (len < total_len)
        return MQTTK_MORE;

    out->type = type;
    out->flags = flags;
    out->body = buf + 1u + vbi_len;
    out->body_len = (size_t)rem_len;
    *consumed = total_len;
    return MQTTK_OK;
}

int mqttk_topic_name_valid(const char* s, size_t len)
{
    size_t i;
    if (!s || len == 0u || len > MQTTK_MAX_STR_LEN)
        return 0;
    for (i = 0u; i < len; i++) {
        char c = s[i];
        if (c == '\0' || c == '+' || c == '#')
            return 0;
    }
    return 1;
}

int mqttk_topic_filter_valid(const char* s, size_t len)
{
    size_t i;
    if (!s || len == 0u || len > MQTTK_MAX_STR_LEN)
        return 0;
    for (i = 0u; i < len; i++) {
        char c = s[i];
        if (c == '\0')
            return 0;
        if (c == '#') {
            if (i + 1u != len)
                return 0;
            if (i > 0u && s[i - 1u] != '/')
                return 0;
        } else if (c == '+') {
            if (i > 0u && s[i - 1u] != '/')
                return 0;
            if (i + 1u < len && s[i + 1u] != '/')
                return 0;
        }
    }
    return 1;
}

int mqttk_topic_match(const char* filter, size_t flen, const char* topic, size_t tlen)
{
    size_t fi = 0u;
    size_t ti = 0u;

    if (!mqttk_topic_filter_valid(filter, flen) || !mqttk_topic_name_valid(topic, tlen))
        return 0;
    if (topic[0] == '$' && (filter[0] == '#' || filter[0] == '+'))
        return 0;

    for (;;) {
        size_t f_end = fi;
        size_t t_end = ti;
        size_t f_l;
        size_t t_l;
        int f_more;
        int t_more;

        while (f_end < flen && filter[f_end] != '/')
            f_end++;
        f_l = f_end - fi;

        if (f_l == 1u && filter[fi] == '#')
            return 1;

        while (t_end < tlen && topic[t_end] != '/')
            t_end++;
        t_l = t_end - ti;

        if (!(f_l == 1u && filter[fi] == '+')) {
            if (f_l != t_l || (f_l > 0u && memcmp(filter + fi, topic + ti, f_l) != 0))
                return 0;
        }

        f_more = (f_end < flen);
        t_more = (t_end < tlen);

        if (!f_more && !t_more)
            return 1;
        if (!f_more)
            return 0;
        if (!t_more)
            return (f_end + 2u == flen && filter[f_end + 1u] == '#') ? 1 : 0;

        fi = f_end + 1u;
        ti = t_end + 1u;
    }
}

static mqttk_err_t rd_utf8_span(const uint8_t* p, size_t end, size_t* pos,
    const char** out_s, size_t* out_len)
{
    uint16_t slen;
    const char* s;
    if (end - *pos < 2u)
        return MQTTK_ERR_PROTO;
    slen = rd_u16be(p + *pos);
    *pos += 2u;
    if (end - *pos < (size_t)slen)
        return MQTTK_ERR_PROTO;
    s = (const char*)(p + *pos);
    if (slen > 0u && memchr(s, 0, (size_t)slen) != NULL)
        return MQTTK_ERR_PROTO;
    *pos += (size_t)slen;
    if (out_s)
        *out_s = s;
    if (out_len)
        *out_len = (size_t)slen;
    return MQTTK_OK;
}

static mqttk_err_t rd_bin_span(const uint8_t* p, size_t end, size_t* pos)
{
    uint16_t blen;
    if (end - *pos < 2u)
        return MQTTK_ERR_PROTO;
    blen = rd_u16be(p + *pos);
    *pos += 2u;
    if (end - *pos < (size_t)blen)
        return MQTTK_ERR_PROTO;
    *pos += (size_t)blen;
    return MQTTK_OK;
}

static mqttk_err_t skip_v5_prop(const uint8_t* p, size_t end, size_t* pos, uint8_t prop_id)
{
    switch (prop_id) {
    case MQTTK_PROP_PAYLOAD_FORMAT:
    case MQTTK_PROP_REQ_PROBLEM_INFO:
    case MQTTK_PROP_REQ_RESP_INFO:
    case MQTTK_PROP_MAX_QOS:
    case MQTTK_PROP_RETAIN_AVAIL:
    case MQTTK_PROP_WILDCARD_SUB_AVAIL:
    case MQTTK_PROP_SUB_ID_AVAIL:
    case MQTTK_PROP_SHARED_SUB_AVAIL:
        if (end - *pos < 1u)
            return MQTTK_ERR_PROTO;
        *pos += 1u;
        return MQTTK_OK;

    case MQTTK_PROP_SERVER_KEEP_ALIVE:
    case MQTTK_PROP_RECV_MAX:
    case MQTTK_PROP_TOPIC_ALIAS_MAX:
    case MQTTK_PROP_TOPIC_ALIAS:
        if (end - *pos < 2u)
            return MQTTK_ERR_PROTO;
        *pos += 2u;
        return MQTTK_OK;

    case MQTTK_PROP_MSG_EXPIRY:
    case MQTTK_PROP_SESSION_EXPIRY:
    case MQTTK_PROP_WILL_DELAY:
    case MQTTK_PROP_MAX_PKT_SIZE:
        if (end - *pos < 4u)
            return MQTTK_ERR_PROTO;
        *pos += 4u;
        return MQTTK_OK;

    case MQTTK_PROP_SUB_ID: {
        uint32_t v = 0u;
        size_t vlen = 0u;
        mqttk_err_t rc = mqttk_vbi_decode(p + *pos, end - *pos, &v, &vlen);
        if (rc != MQTTK_OK || v == 0u)
            return MQTTK_ERR_PROTO;
        *pos += vlen;
        return MQTTK_OK;
    }

    case MQTTK_PROP_CONTENT_TYPE:
    case MQTTK_PROP_RESPONSE_TOPIC:
    case MQTTK_PROP_ASSIGNED_CLIENT_ID:
    case MQTTK_PROP_AUTH_METHOD:
    case MQTTK_PROP_RESP_INFO:
    case MQTTK_PROP_SERVER_REF:
    case MQTTK_PROP_REASON_STR:
        return rd_utf8_span(p, end, pos, NULL, NULL);

    case MQTTK_PROP_CORRELATION_DATA:
    case MQTTK_PROP_AUTH_DATA:
        return rd_bin_span(p, end, pos);

    case MQTTK_PROP_USER_PROP: {
        mqttk_err_t rc = rd_utf8_span(p, end, pos, NULL, NULL);
        if (rc != MQTTK_OK)
            return rc;
        return rd_utf8_span(p, end, pos, NULL, NULL);
    }

    default:
        return MQTTK_ERR_PROTO;
    }
}

static mqttk_err_t skip_v5_props_block(const uint8_t* p, size_t len, size_t* pos)
{
    uint32_t prop_len = 0u;
    size_t vlen = 0u;
    size_t end;
    mqttk_err_t rc;

    rc = mqttk_vbi_decode(p + *pos, len - *pos, &prop_len, &vlen);
    if (rc != MQTTK_OK)
        return MQTTK_ERR_PROTO;
    *pos += vlen;
    if (len - *pos < (size_t)prop_len)
        return MQTTK_ERR_PROTO;
    end = *pos + (size_t)prop_len;
    while (*pos < end) {
        uint8_t id = p[(*pos)++];
        rc = skip_v5_prop(p, end, pos, id);
        if (rc != MQTTK_OK)
            return rc;
    }
    return MQTTK_OK;
}

static mqttk_err_t begin_packet(mqttk_buf_t* out, uint8_t hdr, size_t body_len, uint8_t** dst)
{
    uint8_t vbi[4];
    size_t vbi_len = 0u;
    size_t total;
    mqttk_err_t rc;

    if (body_len > (size_t)MQTTK_VBI_MAX)
        return MQTTK_ERR_OVERFLOW;
    rc = mqttk_vbi_encode((uint32_t)body_len, vbi, &vbi_len);
    if (rc != MQTTK_OK)
        return rc;
    total = 1u + vbi_len + body_len;
    rc = mqttk_buf_reserve(out, total);
    if (rc != MQTTK_OK)
        return rc;

    *dst = out->p + out->len;
    wr_u8(dst, hdr);
    wr_bytes(dst, vbi, vbi_len);
    out->len += total;
    return MQTTK_OK;
}

mqttk_err_t mqttk_encode_connect(mqttk_buf_t* out, const mqttk_connect_opts_t* opts)
{
    int has_will;
    int has_user;
    int has_pass;
    int emit_sess_exp;
    uint8_t flags = 0u;
    uint8_t prop_vbi[4];
    size_t prop_vbi_len = 0u;
    size_t prop_len = 0u;
    size_t body_len;
    uint8_t* dst = NULL;
    mqttk_err_t rc;

    if (!out || !opts || !version_valid(opts->version))
        return MQTTK_ERR_INVAL;
    if (!utf8_valid_bytes(opts->client_id, opts->client_id_len))
        return MQTTK_ERR_INVAL;

    has_will = (opts->will_topic != NULL && opts->will_topic_len > 0u);
    has_user = (opts->username != NULL);
    has_pass = (opts->password != NULL);

    if (opts->version == MQTTK_VER_311 && has_pass && !has_user)
        return MQTTK_ERR_INVAL;
    if (has_will) {
        if (!mqttk_topic_name_valid(opts->will_topic, opts->will_topic_len))
            return MQTTK_ERR_INVAL;
        if (opts->will_qos > 2u || opts->will_payload_len > MQTTK_MAX_STR_LEN)
            return MQTTK_ERR_INVAL;
        if (opts->will_payload_len > 0u && !opts->will_payload)
            return MQTTK_ERR_INVAL;
    }
    if (has_user && !utf8_valid_bytes(opts->username, opts->username_len))
        return MQTTK_ERR_INVAL;
    if (has_pass && opts->password_len > MQTTK_MAX_STR_LEN)
        return MQTTK_ERR_INVAL;

    if (opts->clean_session)
        flags |= 0x02u;
    if (has_will) {
        flags |= 0x04u;
        flags |= (uint8_t)((opts->will_qos & 0x03u) << 3);
        if (opts->will_retain)
            flags |= 0x20u;
    }
    if (has_pass)
        flags |= 0x40u;
    if (has_user)
        flags |= 0x80u;

    emit_sess_exp = (opts->version == MQTTK_VER_50)
        && (opts->has_session_expiry || opts->session_expiry > 0u);
    if (opts->version == MQTTK_VER_50) {
        prop_len = emit_sess_exp ? 5u : 0u;
        rc = mqttk_vbi_encode((uint32_t)prop_len, prop_vbi, &prop_vbi_len);
        if (rc != MQTTK_OK)
            return rc;
    }

    body_len = 10u + prop_vbi_len + prop_len + 2u + opts->client_id_len;
    if (has_will) {
        if (opts->version == MQTTK_VER_50)
            body_len += 1u;
        body_len += 2u + opts->will_topic_len + 2u + opts->will_payload_len;
    }
    if (has_user)
        body_len += 2u + opts->username_len;
    if (has_pass)
        body_len += 2u + opts->password_len;

    rc = begin_packet(out, (uint8_t)(MQTTK_PKT_CONNECT << 4), body_len, &dst);
    if (rc != MQTTK_OK)
        return rc;

    wr_u16be(&dst, 4u);
    wr_bytes(&dst, "MQTT", 4u);
    wr_u8(&dst, opts->version);
    wr_u8(&dst, flags);
    wr_u16be(&dst, opts->keep_alive);

    if (opts->version == MQTTK_VER_50) {
        wr_bytes(&dst, prop_vbi, prop_vbi_len);
        if (emit_sess_exp) {
            wr_u8(&dst, MQTTK_PROP_SESSION_EXPIRY);
            wr_u32be(&dst, opts->session_expiry);
        }
    }

    wr_u16_bytes(&dst, opts->client_id, opts->client_id_len);
    if (has_will) {
        if (opts->version == MQTTK_VER_50)
            wr_u8(&dst, 0u);
        wr_u16_bytes(&dst, opts->will_topic, opts->will_topic_len);
        wr_u16_bytes(&dst, opts->will_payload, opts->will_payload_len);
    }
    if (has_user)
        wr_u16_bytes(&dst, opts->username, opts->username_len);
    if (has_pass)
        wr_u16_bytes(&dst, opts->password, opts->password_len);

    return MQTTK_OK;
}

mqttk_err_t mqttk_decode_connack(const mqttk_pkt_t* pkt, uint8_t version, mqttk_connack_t* out)
{
    size_t pos;
    uint32_t prop_len = 0u;
    size_t vlen = 0u;
    size_t end;
    mqttk_err_t rc;

    if (!pkt || !out || !version_valid(version))
        return MQTTK_ERR_INVAL;
    if (pkt->type != MQTTK_PKT_CONNACK || pkt->flags != 0u)
        return MQTTK_ERR_PROTO;
    if (pkt->body_len < 2u || !pkt->body)
        return MQTTK_ERR_PROTO;
    if ((pkt->body[0] & 0xfeu) != 0u)
        return MQTTK_ERR_PROTO;

    memset(out, 0, sizeof(*out));
    out->session_present = (uint8_t)(pkt->body[0] & 0x01u);
    out->reason_code = pkt->body[1];

    if (version == MQTTK_VER_311)
        return pkt->body_len == 2u ? MQTTK_OK : MQTTK_ERR_PROTO;

    if (pkt->body_len < 3u)
        return MQTTK_ERR_PROTO;

    pos = 2u;
    rc = mqttk_vbi_decode(pkt->body + pos, pkt->body_len - pos, &prop_len, &vlen);
    if (rc != MQTTK_OK)
        return MQTTK_ERR_PROTO;
    pos += vlen;
    if (pkt->body_len - pos != (size_t)prop_len)
        return MQTTK_ERR_PROTO;

    end = pos + (size_t)prop_len;
    while (pos < end) {
        uint8_t id = pkt->body[pos++];
        if (id == MQTTK_PROP_SERVER_KEEP_ALIVE) {
            if (end - pos < 2u)
                return MQTTK_ERR_PROTO;
            out->keep_alive = rd_u16be(pkt->body + pos);
            out->has_keep_alive = 1u;
            pos += 2u;
        } else if (id == MQTTK_PROP_MAX_PKT_SIZE) {
            uint32_t v;
            if (end - pos < 4u)
                return MQTTK_ERR_PROTO;
            v = rd_u32be(pkt->body + pos);
            if (v == 0u)
                return MQTTK_ERR_PROTO;
            out->max_pkt_size = v;
            out->has_max_pkt_size = 1u;
            pos += 4u;
        } else if (id == MQTTK_PROP_TOPIC_ALIAS_MAX) {
            if (end - pos < 2u)
                return MQTTK_ERR_PROTO;
            out->topic_alias_max = rd_u16be(pkt->body + pos);
            out->has_topic_alias_max = 1u;
            pos += 2u;
        } else {
            rc = skip_v5_prop(pkt->body, end, &pos, id);
            if (rc != MQTTK_OK)
                return rc;
        }
    }
    return MQTTK_OK;
}

mqttk_err_t mqttk_encode_publish(mqttk_buf_t* out, uint8_t version, const mqttk_publish_t* pub)
{
    uint8_t hdr;
    uint8_t prop_vbi[4];
    size_t prop_vbi_len = 0u;
    size_t prop_len = 0u;
    size_t body_len;
    int emit_expiry;
    int emit_resp;
    int emit_ctype;
    uint8_t* dst = NULL;
    mqttk_err_t rc;

    if (!out || !pub || !version_valid(version))
        return MQTTK_ERR_INVAL;
    if (pub->qos > 2u)
        return MQTTK_ERR_INVAL;
    if (pub->qos == 0u && pub->dup != 0u)
        return MQTTK_ERR_INVAL;
    if (pub->qos > 0u && pub->packet_id == 0u)
        return MQTTK_ERR_INVAL;
    if (!mqttk_topic_name_valid(pub->topic, pub->topic_len))
        return MQTTK_ERR_INVAL;
    if (pub->payload_len > 0u && !pub->payload)
        return MQTTK_ERR_INVAL;
    if (pub->payload_len > (size_t)MQTTK_VBI_MAX)
        return MQTTK_ERR_OVERFLOW;

    emit_expiry = (version == MQTTK_VER_50)
        && (pub->has_message_expiry || pub->message_expiry > 0u);
    emit_resp = (version == MQTTK_VER_50) && pub->response_topic != NULL && pub->response_topic_len > 0u;
    emit_ctype = (version == MQTTK_VER_50) && pub->content_type != NULL && pub->content_type_len > 0u;

    if (emit_resp && !mqttk_topic_name_valid(pub->response_topic, pub->response_topic_len))
        return MQTTK_ERR_INVAL;
    if (emit_ctype && !utf8_valid_bytes(pub->content_type, pub->content_type_len))
        return MQTTK_ERR_INVAL;

    if (version == MQTTK_VER_50) {
        if (emit_expiry)
            prop_len += 5u;
        if (emit_resp)
            prop_len += 3u + pub->response_topic_len;
        if (emit_ctype)
            prop_len += 3u + pub->content_type_len;
        rc = mqttk_vbi_encode((uint32_t)prop_len, prop_vbi, &prop_vbi_len);
        if (rc != MQTTK_OK)
            return rc;
    }

    body_len = 2u + pub->topic_len + (pub->qos > 0u ? 2u : 0u) + prop_vbi_len + prop_len
        + pub->payload_len;
    hdr = (uint8_t)((MQTTK_PKT_PUBLISH << 4)
        | ((pub->dup ? 1u : 0u) << 3)
        | ((pub->qos & 0x03u) << 1)
        | (pub->retain ? 1u : 0u));

    rc = begin_packet(out, hdr, body_len, &dst);
    if (rc != MQTTK_OK)
        return rc;

    wr_u16_bytes(&dst, pub->topic, pub->topic_len);
    if (pub->qos > 0u)
        wr_u16be(&dst, pub->packet_id);

    if (version == MQTTK_VER_50) {
        wr_bytes(&dst, prop_vbi, prop_vbi_len);
        if (emit_expiry) {
            wr_u8(&dst, MQTTK_PROP_MSG_EXPIRY);
            wr_u32be(&dst, pub->message_expiry);
        }
        if (emit_resp) {
            wr_u8(&dst, MQTTK_PROP_RESPONSE_TOPIC);
            wr_u16_bytes(&dst, pub->response_topic, pub->response_topic_len);
        }
        if (emit_ctype) {
            wr_u8(&dst, MQTTK_PROP_CONTENT_TYPE);
            wr_u16_bytes(&dst, pub->content_type, pub->content_type_len);
        }
    }

    wr_bytes(&dst, pub->payload, pub->payload_len);
    return MQTTK_OK;
}

mqttk_err_t mqttk_decode_publish(const mqttk_pkt_t* pkt, uint8_t version, mqttk_publish_t* out)
{
    size_t pos = 0u;
    uint8_t qos;
    uint8_t dup;
    mqttk_err_t rc;

    if (!pkt || !out || !version_valid(version))
        return MQTTK_ERR_INVAL;
    if (pkt->type != MQTTK_PKT_PUBLISH || !pkt_flags_valid(pkt->type, pkt->flags))
        return MQTTK_ERR_PROTO;
    if (!pkt->body || pkt->body_len < 3u)
        return MQTTK_ERR_PROTO;

    memset(out, 0, sizeof(*out));
    dup = (uint8_t)((pkt->flags >> 3) & 0x01u);
    qos = (uint8_t)((pkt->flags >> 1) & 0x03u);
    out->dup = dup;
    out->qos = qos;
    out->retain = (uint8_t)(pkt->flags & 0x01u);

    rc = rd_utf8_span(pkt->body, pkt->body_len, &pos, &out->topic, &out->topic_len);
    if (rc != MQTTK_OK)
        return rc;
    if (!mqttk_topic_name_valid(out->topic, out->topic_len))
        return MQTTK_ERR_PROTO;

    if (qos > 0u) {
        if (pkt->body_len - pos < 2u)
            return MQTTK_ERR_PROTO;
        out->packet_id = rd_u16be(pkt->body + pos);
        pos += 2u;
        if (out->packet_id == 0u)
            return MQTTK_ERR_PROTO;
    }

    if (version == MQTTK_VER_50) {
        uint32_t prop_len = 0u;
        size_t vlen = 0u;
        size_t end;

        rc = mqttk_vbi_decode(pkt->body + pos, pkt->body_len - pos, &prop_len, &vlen);
        if (rc != MQTTK_OK)
            return MQTTK_ERR_PROTO;
        pos += vlen;
        if (pkt->body_len - pos < (size_t)prop_len)
            return MQTTK_ERR_PROTO;
        end = pos + (size_t)prop_len;
        while (pos < end) {
            uint8_t id = pkt->body[pos++];
            if (id == MQTTK_PROP_MSG_EXPIRY) {
                if (end - pos < 4u)
                    return MQTTK_ERR_PROTO;
                out->message_expiry = rd_u32be(pkt->body + pos);
                out->has_message_expiry = 1u;
                pos += 4u;
            } else if (id == MQTTK_PROP_RESPONSE_TOPIC) {
                rc = rd_utf8_span(pkt->body, end, &pos,
                    &out->response_topic, &out->response_topic_len);
                if (rc != MQTTK_OK)
                    return rc;
            } else if (id == MQTTK_PROP_CONTENT_TYPE) {
                rc = rd_utf8_span(pkt->body, end, &pos,
                    &out->content_type, &out->content_type_len);
                if (rc != MQTTK_OK)
                    return rc;
            } else {
                rc = skip_v5_prop(pkt->body, end, &pos, id);
                if (rc != MQTTK_OK)
                    return rc;
            }
        }
    }

    out->payload_len = pkt->body_len - pos;
    out->payload = out->payload_len > 0u ? (pkt->body + pos) : NULL;
    return MQTTK_OK;
}

static mqttk_err_t encode_ack_pkt(mqttk_buf_t* out, uint8_t pkt_type, uint8_t flags,
    uint8_t version, uint16_t packet_id, uint8_t reason_code)
{
    size_t body_len;
    uint8_t* dst = NULL;
    mqttk_err_t rc;

    if (!out || !version_valid(version) || packet_id == 0u)
        return MQTTK_ERR_INVAL;

    body_len = (version == MQTTK_VER_50 && reason_code != 0u) ? 3u : 2u;
    rc = begin_packet(out, (uint8_t)((pkt_type << 4) | flags), body_len, &dst);
    if (rc != MQTTK_OK)
        return rc;

    wr_u16be(&dst, packet_id);
    if (body_len == 3u)
        wr_u8(&dst, reason_code);
    return MQTTK_OK;
}

mqttk_err_t mqttk_encode_puback(mqttk_buf_t* out, uint8_t version, uint16_t packet_id,
    uint8_t reason_code)
{
    return encode_ack_pkt(out, MQTTK_PKT_PUBACK, 0x00u, version, packet_id, reason_code);
}

mqttk_err_t mqttk_encode_pubrec(mqttk_buf_t* out, uint8_t version, uint16_t packet_id,
    uint8_t reason_code)
{
    return encode_ack_pkt(out, MQTTK_PKT_PUBREC, 0x00u, version, packet_id, reason_code);
}

mqttk_err_t mqttk_encode_pubrel(mqttk_buf_t* out, uint8_t version, uint16_t packet_id,
    uint8_t reason_code)
{
    return encode_ack_pkt(out, MQTTK_PKT_PUBREL, 0x02u, version, packet_id, reason_code);
}

mqttk_err_t mqttk_encode_pubcomp(mqttk_buf_t* out, uint8_t version, uint16_t packet_id,
    uint8_t reason_code)
{
    return encode_ack_pkt(out, MQTTK_PKT_PUBCOMP, 0x00u, version, packet_id, reason_code);
}

mqttk_err_t mqttk_decode_ack(const mqttk_pkt_t* pkt, uint8_t version, mqttk_ack_t* out)
{
    size_t pos;
    mqttk_err_t rc;

    if (!pkt || !out || !version_valid(version))
        return MQTTK_ERR_INVAL;
    if (pkt->type != MQTTK_PKT_PUBACK && pkt->type != MQTTK_PKT_PUBREC
        && pkt->type != MQTTK_PKT_PUBREL && pkt->type != MQTTK_PKT_PUBCOMP)
        return MQTTK_ERR_PROTO;
    if (!pkt_flags_valid(pkt->type, pkt->flags))
        return MQTTK_ERR_PROTO;
    if (!pkt->body || pkt->body_len < 2u)
        return MQTTK_ERR_PROTO;

    memset(out, 0, sizeof(*out));
    out->packet_id = rd_u16be(pkt->body);
    if (out->packet_id == 0u)
        return MQTTK_ERR_PROTO;

    if (version == MQTTK_VER_311)
        return pkt->body_len == 2u ? MQTTK_OK : MQTTK_ERR_PROTO;

    if (pkt->body_len == 2u)
        return MQTTK_OK;

    out->reason_code = pkt->body[2];
    if (pkt->body_len == 3u)
        return MQTTK_OK;

    pos = 3u;
    rc = skip_v5_props_block(pkt->body, pkt->body_len, &pos);
    if (rc != MQTTK_OK)
        return rc;
    return pos == pkt->body_len ? MQTTK_OK : MQTTK_ERR_PROTO;
}

mqttk_err_t mqttk_encode_subscribe(mqttk_buf_t* out, uint8_t version, uint16_t packet_id,
    const mqttk_sub_t* subs, size_t nsubs)
{
    size_t body_len;
    size_t i;
    uint8_t* dst = NULL;
    mqttk_err_t rc;

    if (!out || !version_valid(version) || packet_id == 0u || !subs || nsubs == 0u)
        return MQTTK_ERR_INVAL;

    body_len = 2u + (version == MQTTK_VER_50 ? 1u : 0u);
    for (i = 0u; i < nsubs; i++) {
        const mqttk_sub_t* s = &subs[i];
        size_t add;
        if (!mqttk_topic_filter_valid(s->filter, s->filter_len))
            return MQTTK_ERR_INVAL;
        if (s->qos > 2u)
            return MQTTK_ERR_INVAL;
        add = 3u + s->filter_len;
        if (add > (size_t)MQTTK_VBI_MAX - body_len)
            return MQTTK_ERR_OVERFLOW;
        body_len += add;
    }

    rc = begin_packet(out, (uint8_t)((MQTTK_PKT_SUBSCRIBE << 4) | 0x02u), body_len, &dst);
    if (rc != MQTTK_OK)
        return rc;

    wr_u16be(&dst, packet_id);
    if (version == MQTTK_VER_50)
        wr_u8(&dst, 0u);
    for (i = 0u; i < nsubs; i++) {
        const mqttk_sub_t* s = &subs[i];
        wr_u16_bytes(&dst, s->filter, s->filter_len);
        wr_u8(&dst, s->qos);
    }
    return MQTTK_OK;
}

mqttk_err_t mqttk_decode_suback(const mqttk_pkt_t* pkt, uint8_t version, mqttk_suback_t* out)
{
    size_t pos;
    size_t count;

    if (!pkt || !out || !version_valid(version))
        return MQTTK_ERR_INVAL;
    if (pkt->type != MQTTK_PKT_SUBACK || pkt->flags != 0u)
        return MQTTK_ERR_PROTO;
    if (!pkt->body || pkt->body_len < 3u)
        return MQTTK_ERR_PROTO;

    memset(out, 0, sizeof(*out));
    out->packet_id = rd_u16be(pkt->body);
    if (out->packet_id == 0u)
        return MQTTK_ERR_PROTO;

    pos = 2u;
    if (version == MQTTK_VER_50) {
        mqttk_err_t rc = skip_v5_props_block(pkt->body, pkt->body_len, &pos);
        if (rc != MQTTK_OK)
            return rc;
    }

    count = pkt->body_len - pos;
    if (count == 0u)
        return MQTTK_ERR_PROTO;

    if (version == MQTTK_VER_311) {
        size_t i;
        for (i = 0u; i < count; i++) {
            uint8_t c = pkt->body[pos + i];
            if (c != 0x00u && c != 0x01u && c != 0x02u && c != 0x80u)
                return MQTTK_ERR_PROTO;
        }
    }

    out->reason_codes = pkt->body + pos;
    out->count = count;
    return MQTTK_OK;
}

mqttk_err_t mqttk_encode_unsubscribe(mqttk_buf_t* out, uint8_t version, uint16_t packet_id,
    const mqttk_str_t* filters, size_t nfilters)
{
    size_t body_len;
    size_t i;
    uint8_t* dst = NULL;
    mqttk_err_t rc;

    if (!out || !version_valid(version) || packet_id == 0u || !filters || nfilters == 0u)
        return MQTTK_ERR_INVAL;

    body_len = 2u + (version == MQTTK_VER_50 ? 1u : 0u);
    for (i = 0u; i < nfilters; i++) {
        const mqttk_str_t* f = &filters[i];
        size_t add;
        if (!mqttk_topic_filter_valid(f->p, f->len))
            return MQTTK_ERR_INVAL;
        add = 2u + f->len;
        if (add > (size_t)MQTTK_VBI_MAX - body_len)
            return MQTTK_ERR_OVERFLOW;
        body_len += add;
    }

    rc = begin_packet(out, (uint8_t)((MQTTK_PKT_UNSUBSCRIBE << 4) | 0x02u), body_len, &dst);
    if (rc != MQTTK_OK)
        return rc;

    wr_u16be(&dst, packet_id);
    if (version == MQTTK_VER_50)
        wr_u8(&dst, 0u);
    for (i = 0u; i < nfilters; i++) {
        const mqttk_str_t* f = &filters[i];
        wr_u16_bytes(&dst, f->p, f->len);
    }
    return MQTTK_OK;
}

mqttk_err_t mqttk_decode_unsuback(const mqttk_pkt_t* pkt, uint8_t version, mqttk_unsuback_t* out)
{
    size_t pos;
    size_t count;

    if (!pkt || !out || !version_valid(version))
        return MQTTK_ERR_INVAL;
    if (pkt->type != MQTTK_PKT_UNSUBACK || pkt->flags != 0u)
        return MQTTK_ERR_PROTO;
    if (!pkt->body || pkt->body_len < 2u)
        return MQTTK_ERR_PROTO;

    memset(out, 0, sizeof(*out));
    out->packet_id = rd_u16be(pkt->body);
    if (out->packet_id == 0u)
        return MQTTK_ERR_PROTO;

    if (version == MQTTK_VER_311)
        return pkt->body_len == 2u ? MQTTK_OK : MQTTK_ERR_PROTO;

    pos = 2u;
    if (skip_v5_props_block(pkt->body, pkt->body_len, &pos) != MQTTK_OK)
        return MQTTK_ERR_PROTO;

    count = pkt->body_len - pos;
    if (count == 0u)
        return MQTTK_ERR_PROTO;

    out->reason_codes = pkt->body + pos;
    out->count = count;
    return MQTTK_OK;
}

mqttk_err_t mqttk_encode_pingreq(mqttk_buf_t* out)
{
    uint8_t* dst = NULL;
    if (!out)
        return MQTTK_ERR_INVAL;
    return begin_packet(out, (uint8_t)(MQTTK_PKT_PINGREQ << 4), 0u, &dst);
}

mqttk_err_t mqttk_encode_pingresp(mqttk_buf_t* out)
{
    uint8_t* dst = NULL;
    if (!out)
        return MQTTK_ERR_INVAL;
    return begin_packet(out, (uint8_t)(MQTTK_PKT_PINGRESP << 4), 0u, &dst);
}

mqttk_err_t mqttk_encode_disconnect(mqttk_buf_t* out, uint8_t version, uint8_t reason_code)
{
    size_t body_len;
    uint8_t* dst = NULL;
    mqttk_err_t rc;

    if (!out || !version_valid(version))
        return MQTTK_ERR_INVAL;

    body_len = (version == MQTTK_VER_50 && reason_code != 0u) ? 1u : 0u;
    rc = begin_packet(out, (uint8_t)(MQTTK_PKT_DISCONNECT << 4), body_len, &dst);
    if (rc != MQTTK_OK)
        return rc;

    if (body_len == 1u)
        wr_u8(&dst, reason_code);
    return MQTTK_OK;
}
