#include "grpck.h"

#include <stdlib.h>
#include <string.h>

#include "../dyn-codec.h"
#include "../dyn-compress.h"

static inline uint32_t wire_rd_u32be(const uint8_t* p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16)
        | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

const char* grpck_status_name(int code)
{
    static const char* const names[17] = {
        "OK",
        "CANCELLED",
        "UNKNOWN",
        "INVALID_ARGUMENT",
        "DEADLINE_EXCEEDED",
        "NOT_FOUND",
        "ALREADY_EXISTS",
        "PERMISSION_DENIED",
        "RESOURCE_EXHAUSTED",
        "FAILED_PRECONDITION",
        "ABORTED",
        "OUT_OF_RANGE",
        "UNIMPLEMENTED",
        "INTERNAL",
        "UNAVAILABLE",
        "DATA_LOSS",
        "UNAUTHENTICATED"
    };
    if (code < 0 || code > 16)
        return "UNKNOWN";
    return names[code];
}

grpck_status_t grpck_http_to_status(int http_status)
{
    switch (http_status) {
    case 400:
        return GRPCK_STATUS_INTERNAL;
    case 401:
        return GRPCK_STATUS_UNAUTHENTICATED;
    case 403:
        return GRPCK_STATUS_PERMISSION_DENIED;
    case 404:
        return GRPCK_STATUS_UNIMPLEMENTED;
    case 429:
    case 502:
    case 503:
    case 504:
        return GRPCK_STATUS_UNAVAILABLE;
    default:
        return GRPCK_STATUS_UNKNOWN;
    }
}

grpck_status_t grpck_rst_to_status(uint32_t h2_err)
{
    switch (h2_err) {
    case GRPCK_H2_REFUSED_STREAM:
        return GRPCK_STATUS_UNAVAILABLE;
    case GRPCK_H2_CANCEL:
        return GRPCK_STATUS_CANCELLED;
    case GRPCK_H2_ENHANCE_YOUR_CALM:
        return GRPCK_STATUS_RESOURCE_EXHAUSTED;
    case GRPCK_H2_INADEQUATE_SECURITY:
        return GRPCK_STATUS_PERMISSION_DENIED;
    default:
        return GRPCK_STATUS_INTERNAL;
    }
}

void grpck_buf_init(grpck_buf_t* b)
{
    if (!b)
        return;
    b->p = NULL;
    b->len = 0u;
    b->cap = 0u;
}

void grpck_buf_free(grpck_buf_t* b)
{
    if (!b)
        return;
    free(b->p);
    b->p = NULL;
    b->len = 0u;
    b->cap = 0u;
}

void grpck_buf_reset(grpck_buf_t* b)
{
    if (!b)
        return;
    b->len = 0u;
}

grpck_err_t grpck_buf_reserve(grpck_buf_t* b, size_t extra)
{
    size_t need;
    size_t ncap;
    uint8_t* np;

    if (!b)
        return GRPCK_ERR_INVAL;
    if (extra > SIZE_MAX - b->len)
        return GRPCK_ERR_OVERFLOW;
    need = b->len + extra;
    if (need <= b->cap)
        return GRPCK_OK;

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
        return GRPCK_ERR_NOMEM;
    b->p = np;
    b->cap = ncap;
    return GRPCK_OK;
}

grpck_err_t grpck_buf_put_u8(grpck_buf_t* b, uint8_t v)
{
    grpck_err_t err = grpck_buf_reserve(b, 1u);
    if (err != GRPCK_OK)
        return err;
    b->p[b->len++] = v;
    return GRPCK_OK;
}

grpck_err_t grpck_buf_put_u16be(grpck_buf_t* b, uint16_t v)
{
    grpck_err_t err = grpck_buf_reserve(b, 2u);
    if (err != GRPCK_OK)
        return err;
    b->p[b->len++] = (uint8_t)(v >> 8);
    b->p[b->len++] = (uint8_t)v;
    return GRPCK_OK;
}

grpck_err_t grpck_buf_put_u24be(grpck_buf_t* b, uint32_t v)
{
    grpck_err_t err = grpck_buf_reserve(b, 3u);
    if (err != GRPCK_OK)
        return err;
    b->p[b->len++] = (uint8_t)(v >> 16);
    b->p[b->len++] = (uint8_t)(v >> 8);
    b->p[b->len++] = (uint8_t)v;
    return GRPCK_OK;
}

grpck_err_t grpck_buf_put_u32be(grpck_buf_t* b, uint32_t v)
{
    grpck_err_t err = grpck_buf_reserve(b, 4u);
    if (err != GRPCK_OK)
        return err;
    b->p[b->len++] = (uint8_t)(v >> 24);
    b->p[b->len++] = (uint8_t)(v >> 16);
    b->p[b->len++] = (uint8_t)(v >> 8);
    b->p[b->len++] = (uint8_t)v;
    return GRPCK_OK;
}

grpck_err_t grpck_buf_put_bytes(grpck_buf_t* b, const void* data, size_t len)
{
    grpck_err_t err;
    if (!b || (len > 0u && !data))
        return GRPCK_ERR_INVAL;
    if (len == 0u)
        return GRPCK_OK;
    err = grpck_buf_reserve(b, len);
    if (err != GRPCK_OK)
        return err;
    memcpy(b->p + b->len, data, len);
    b->len += len;
    return GRPCK_OK;
}

grpck_err_t grpck_lpm_encode(grpck_buf_t* out, uint8_t compressed,
    const uint8_t* payload, size_t len, uint32_t max_msg_bytes)
{
    grpck_err_t err;

    if (!out || compressed > 1u || (len > 0u && !payload))
        return GRPCK_ERR_INVAL;
    if (len > (size_t)UINT32_MAX
        || (max_msg_bytes > 0u && len > (size_t)max_msg_bytes))
        return GRPCK_ERR_LIMIT;

    err = grpck_buf_reserve(out, 5u + len);
    if (err != GRPCK_OK)
        return err;
    err = grpck_buf_put_u8(out, compressed);
    if (err != GRPCK_OK)
        return err;
    err = grpck_buf_put_u32be(out, (uint32_t)len);
    if (err != GRPCK_OK)
        return err;
    return grpck_buf_put_bytes(out, payload, len);
}

grpck_err_t grpck_lpm_decode_one(const uint8_t* buf, size_t len,
    uint32_t max_msg_bytes, uint8_t* out_compressed,
    const uint8_t** out_payload, uint32_t* out_len, size_t* consumed)
{
    uint8_t comp;
    uint32_t mlen;

    if (!out_compressed || !out_payload || !out_len || !consumed
        || (len > 0u && !buf))
        return GRPCK_ERR_INVAL;
    if (len < 5u)
        return GRPCK_MORE;

    comp = buf[0];
    if (comp > 1u)
        return GRPCK_ERR_PROTO;
    mlen = wire_rd_u32be(buf + 1);
    if (max_msg_bytes > 0u && mlen > max_msg_bytes)
        return GRPCK_ERR_LIMIT;
    if (len - 5u < (size_t)mlen)
        return GRPCK_MORE;

    *out_compressed = comp;
    *out_payload = buf + 5u;
    *out_len = mlen;
    *consumed = 5u + (size_t)mlen;
    return GRPCK_OK;
}

void grpck_lpm_stream_init(grpck_lpm_stream_t* s, uint32_t max_msg_bytes)
{
    if (!s)
        return;
    grpck_buf_init(&s->buf);
    s->pos = 0u;
    s->max_msg_bytes = max_msg_bytes;
}

void grpck_lpm_stream_free(grpck_lpm_stream_t* s)
{
    if (!s)
        return;
    grpck_buf_free(&s->buf);
    s->pos = 0u;
    s->max_msg_bytes = 0u;
}

void grpck_lpm_stream_reset(grpck_lpm_stream_t* s)
{
    if (!s)
        return;
    grpck_buf_reset(&s->buf);
    s->pos = 0u;
}

grpck_err_t grpck_lpm_stream_push(grpck_lpm_stream_t* s, const uint8_t* data,
    size_t len)
{
    if (!s || (len > 0u && !data))
        return GRPCK_ERR_INVAL;

    if (s->pos > 0u) {
        if (s->pos >= s->buf.len) {
            s->buf.len = 0u;
            s->pos = 0u;
        } else if (s->pos >= s->buf.len / 2u) {
            size_t rem = s->buf.len - s->pos;
            memmove(s->buf.p, s->buf.p + s->pos, rem);
            s->buf.len = rem;
            s->pos = 0u;
        }
    }

    return grpck_buf_put_bytes(&s->buf, data, len);
}

grpck_err_t grpck_lpm_stream_next(grpck_lpm_stream_t* s,
    uint8_t* out_compressed, const uint8_t** out_payload, uint32_t* out_len)
{
    size_t consumed = 0u;
    grpck_err_t err;

    if (!s || !out_compressed || !out_payload || !out_len)
        return GRPCK_ERR_INVAL;

    err = grpck_lpm_decode_one(s->buf.p ? (s->buf.p + s->pos) : NULL,
        s->buf.len - s->pos, s->max_msg_bytes,
        out_compressed, out_payload, out_len, &consumed);
    if (err == GRPCK_OK)
        s->pos += consumed;
    return err;
}

grpck_err_t grpck_parse_encoding(const char* s, size_t len, grpck_enc_t* out)
{
    if (!s || !out || len == 0u)
        return GRPCK_ERR_INVAL;
    if (len == 8u && memcmp(s, "identity", 8u) == 0) {
        *out = GRPCK_ENC_IDENTITY;
        return GRPCK_OK;
    }
    if (len == 4u && memcmp(s, "gzip", 4u) == 0) {
        *out = GRPCK_ENC_GZIP;
        return GRPCK_OK;
    }
    if (len == 7u && memcmp(s, "deflate", 7u) == 0) {
        *out = GRPCK_ENC_DEFLATE;
        return GRPCK_OK;
    }
    return GRPCK_ERR_UNIMPL;
}

grpck_err_t grpck_compress(grpck_enc_t enc, const uint8_t* in, size_t in_len,
    uint8_t** out, size_t* out_len)
{
    static const uint8_t empty[1] = { 0u };
    const uint8_t* src = (in_len > 0u) ? in : empty;
    int rc;

    if (!out || !out_len || (in_len > 0u && !in))
        return GRPCK_ERR_INVAL;
    *out = NULL;
    *out_len = 0u;

    if (enc == GRPCK_ENC_IDENTITY) {
        uint8_t* copy = (uint8_t*)malloc(in_len ? in_len : 1u);
        if (!copy)
            return GRPCK_ERR_NOMEM;
        if (in_len > 0u)
            memcpy(copy, in, in_len);
        *out = copy;
        *out_len = in_len;
        return GRPCK_OK;
    }
    if (enc == GRPCK_ENC_GZIP) {
        rc = dyn_gzip_build(src, in_len, out, out_len);
        return (rc == 0) ? GRPCK_OK : GRPCK_ERR_COMPRESS;
    }
    if (enc == GRPCK_ENC_DEFLATE) {
        rc = dyn_zlib_deflate(src, in_len, 1, NULL, out, out_len);
        return (rc == 0) ? GRPCK_OK : GRPCK_ERR_COMPRESS;
    }
    return GRPCK_ERR_UNIMPL;
}

grpck_err_t grpck_decompress(grpck_enc_t enc, const uint8_t* in, size_t in_len,
    size_t max_out, uint8_t** out, size_t* out_len)
{
    dyn_outbuf_t ob;
    int rc;

    if (!out || !out_len || (in_len > 0u && !in))
        return GRPCK_ERR_INVAL;
    *out = NULL;
    *out_len = 0u;

    if (enc == GRPCK_ENC_IDENTITY) {
        uint8_t* copy;
        if (max_out > 0u && in_len > max_out)
            return GRPCK_ERR_LIMIT;
        copy = (uint8_t*)malloc(in_len ? in_len : 1u);
        if (!copy)
            return GRPCK_ERR_NOMEM;
        if (in_len > 0u)
            memcpy(copy, in, in_len);
        *out = copy;
        *out_len = in_len;
        return GRPCK_OK;
    }

    if (in_len == 0u)
        return GRPCK_ERR_COMPRESS;

    memset(&ob, 0, sizeof(ob));
    ob.limit = max_out;

    if (enc == GRPCK_ENC_GZIP) {
        rc = dyn_gunzip_decode(in, in_len, &ob);
    } else if (enc == GRPCK_ENC_DEFLATE) {
        rc = dyn_zlib_inflate(in, in_len, &ob);
    } else {
        return GRPCK_ERR_UNIMPL;
    }

    if (ob.exceeded || (max_out > 0u && ob.len > max_out)) {
        free(ob.buf);
        return GRPCK_ERR_LIMIT;
    }
    if (rc != 0) {
        free(ob.buf);
        return GRPCK_ERR_COMPRESS;
    }
    if (!ob.buf) {
        ob.buf = (uint8_t*)malloc(1u);
        if (!ob.buf)
            return GRPCK_ERR_NOMEM;
    }
    *out = ob.buf;
    *out_len = ob.len;
    return GRPCK_OK;
}

grpck_err_t grpck_timeout_encode_ms(uint64_t ms, char out[16], size_t* out_len)
{
    uint64_t val;
    char unit;
    char tmp[16];
    size_t n = 0u;
    size_t i;

    if (!out)
        return GRPCK_ERR_INVAL;

    if (ms <= 99999999ULL) {
        val = ms;
        unit = 'm';
    } else if (ms / 1000ULL <= 99999999ULL) {
        val = ms / 1000ULL;
        unit = 'S';
    } else if (ms / 60000ULL <= 99999999ULL) {
        val = ms / 60000ULL;
        unit = 'M';
    } else {
        val = ms / 3600000ULL;
        if (val > 99999999ULL)
            val = 99999999ULL;
        unit = 'H';
    }

    if (val == 0ULL) {
        tmp[n++] = '0';
    } else {
        while (val > 0ULL) {
            tmp[n++] = (char)('0' + (val % 10ULL));
            val /= 10ULL;
        }
    }

    for (i = 0; i < n; i++)
        out[i] = tmp[n - 1u - i];
    out[n++] = unit;
    out[n] = '\0';
    if (out_len)
        *out_len = n;
    return GRPCK_OK;
}

grpck_err_t grpck_timeout_decode_ns(const char* s, size_t len, uint64_t* out_ns)
{
    uint64_t val = 0ULL;
    uint64_t mult;
    size_t i;

    if (!s || !out_ns)
        return GRPCK_ERR_INVAL;
    if (len < 2u || len > 9u)
        return GRPCK_ERR_PROTO;

    for (i = 0; i < len - 1u; i++) {
        uint8_t c = (uint8_t)s[i];
        if (c < (uint8_t)'0' || c > (uint8_t)'9')
            return GRPCK_ERR_PROTO;
        val = val * 10ULL + (uint64_t)(c - (uint8_t)'0');
    }

    switch (s[len - 1u]) {
    case 'n':
        mult = 1ULL;
        break;
    case 'u':
        mult = 1000ULL;
        break;
    case 'm':
        mult = 1000000ULL;
        break;
    case 'S':
        mult = 1000000000ULL;
        break;
    case 'M':
        mult = 60000000000ULL;
        break;
    case 'H':
        mult = 3600000000000ULL;
        break;
    default:
        return GRPCK_ERR_PROTO;
    }

    if (val > UINT64_MAX / mult)
        *out_ns = UINT64_MAX;
    else
        *out_ns = val * mult;
    return GRPCK_OK;
}

static int wire_hex_val(uint8_t c)
{
    if (c >= (uint8_t)'0' && c <= (uint8_t)'9')
        return (int)(c - (uint8_t)'0');
    if (c >= (uint8_t)'a' && c <= (uint8_t)'f')
        return (int)(c - (uint8_t)'a' + 10u);
    if (c >= (uint8_t)'A' && c <= (uint8_t)'F')
        return (int)(c - (uint8_t)'A' + 10u);
    return -1;
}

grpck_err_t grpck_msg_encode(const uint8_t* in, size_t len, grpck_buf_t* out)
{
    static const char hex[] = "0123456789ABCDEF";
    size_t i;
    grpck_err_t err;

    if (!out || (len > 0u && !in))
        return GRPCK_ERR_INVAL;
    err = grpck_buf_reserve(out, len);
    if (err != GRPCK_OK)
        return err;

    for (i = 0; i < len; i++) {
        uint8_t c = in[i];
        if (c < 0x20u || c > 0x7eu || c == (uint8_t)'%') {
            uint8_t esc[3];
            esc[0] = (uint8_t)'%';
            esc[1] = (uint8_t)hex[c >> 4];
            esc[2] = (uint8_t)hex[c & 0x0fu];
            err = grpck_buf_put_bytes(out, esc, 3u);
        } else {
            err = grpck_buf_put_u8(out, c);
        }
        if (err != GRPCK_OK)
            return err;
    }
    return GRPCK_OK;
}

grpck_err_t grpck_msg_decode(const uint8_t* in, size_t len, grpck_buf_t* out)
{
    size_t i = 0u;
    grpck_err_t err;

    if (!out || (len > 0u && !in))
        return GRPCK_ERR_INVAL;
    err = grpck_buf_reserve(out, len);
    if (err != GRPCK_OK)
        return err;

    while (i < len) {
        if (in[i] == (uint8_t)'%' && i + 2u < len) {
            int hi = wire_hex_val(in[i + 1u]);
            int lo = wire_hex_val(in[i + 2u]);
            if (hi >= 0 && lo >= 0) {
                err = grpck_buf_put_u8(out, (uint8_t)((hi << 4) | lo));
                if (err != GRPCK_OK)
                    return err;
                i += 3u;
                continue;
            }
        }
        err = grpck_buf_put_u8(out, in[i]);
        if (err != GRPCK_OK)
            return err;
        i++;
    }
    return GRPCK_OK;
}

int grpck_path_valid(const char* s, size_t len)
{
    size_t i;
    size_t slash = 0u;

    if (!s || len < 4u || s[0] != '/')
        return 0;

    for (i = 1u; i < len; i++) {
        uint8_t c = (uint8_t)s[i];
        if (c <= 0x20u || c >= 0x7fu)
            return 0;
        if (c == (uint8_t)'/') {
            if (slash != 0u)
                return 0;
            slash = i;
        }
    }
    return (slash > 1u && slash < len - 1u) ? 1 : 0;
}

int grpck_meta_key_valid(const char* s, size_t len)
{
    size_t i;

    if (!s || len == 0u)
        return 0;
    if (len >= 5u && memcmp(s, "grpc-", 5u) == 0)
        return 0;

    for (i = 0; i < len; i++) {
        uint8_t c = (uint8_t)s[i];
        int ok = (c >= (uint8_t)'0' && c <= (uint8_t)'9')
            || (c >= (uint8_t)'a' && c <= (uint8_t)'z')
            || c == (uint8_t)'_' || c == (uint8_t)'.' || c == (uint8_t)'-';
        if (!ok)
            return 0;
    }
    return 1;
}

int grpck_meta_is_bin(const char* s, size_t len)
{
    if (!s || len <= 4u)
        return 0;
    return memcmp(s + len - 4u, "-bin", 4u) == 0 ? 1 : 0;
}

int grpck_meta_val_ascii_valid(const char* s, size_t len)
{
    size_t i;
    if (len > 0u && !s)
        return 0;
    for (i = 0; i < len; i++) {
        uint8_t c = (uint8_t)s[i];
        if (c < 0x20u || c > 0x7eu)
            return 0;
    }
    return 1;
}

grpck_err_t grpck_meta_b64_encode(const uint8_t* in, size_t in_len,
    grpck_buf_t* out)
{
    size_t cap;
    size_t written;
    grpck_err_t err;

    if (!out || (in_len > 0u && !in))
        return GRPCK_ERR_INVAL;
    if (in_len == 0u)
        return GRPCK_OK;
    if (in_len > (SIZE_MAX / 4u) * 3u - 3u)
        return GRPCK_ERR_OVERFLOW;

    cap = dyn_codec_base64_encode_cap(in_len);
    err = grpck_buf_reserve(out, cap);
    if (err != GRPCK_OK)
        return err;
    written = dyn_codec_base64_encode(in, in_len, (char*)(out->p + out->len));
    out->len += written;
    return GRPCK_OK;
}

grpck_err_t grpck_meta_b64_decode(const char* in, size_t in_len,
    grpck_buf_t* out)
{
    size_t rem;
    size_t padded_len;
    size_t dec_cap;
    size_t dec_len;
    const char* src = in;
    char stack_buf[512];
    char* heap_buf = NULL;
    grpck_err_t err;

    if (!out || (in_len > 0u && !in))
        return GRPCK_ERR_INVAL;
    if (in_len == 0u)
        return GRPCK_OK;

    rem = in_len % 4u;
    if (rem == 1u)
        return GRPCK_ERR_PROTO;

    if (rem != 0u) {
        size_t pad = 4u - rem;
        size_t i;
        if (memchr(in, '=', in_len) != NULL)
            return GRPCK_ERR_PROTO;
        if (in_len > SIZE_MAX - pad)
            return GRPCK_ERR_OVERFLOW;
        padded_len = in_len + pad;
        if (padded_len <= sizeof(stack_buf)) {
            memcpy(stack_buf, in, in_len);
            for (i = 0; i < pad; i++)
                stack_buf[in_len + i] = '=';
            src = stack_buf;
        } else {
            heap_buf = (char*)malloc(padded_len);
            if (!heap_buf)
                return GRPCK_ERR_NOMEM;
            memcpy(heap_buf, in, in_len);
            for (i = 0; i < pad; i++)
                heap_buf[in_len + i] = '=';
            src = heap_buf;
        }
    } else {
        padded_len = in_len;
    }

    dec_cap = dyn_codec_base64_decode_cap(padded_len);
    err = grpck_buf_reserve(out, dec_cap);
    if (err != GRPCK_OK) {
        free(heap_buf);
        return err;
    }

    dec_len = dyn_codec_base64_decode(src, padded_len, out->p + out->len);
    free(heap_buf);
    if (dec_len == DYN_CODEC_BAD)
        return GRPCK_ERR_PROTO;
    out->len += dec_len;
    return GRPCK_OK;
}
