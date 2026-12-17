#include "parquetk.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

void parquetk_buf_init(parquetk_buf_t* b)
{
    b->p = NULL;
    b->len = 0;
    b->cap = 0;
}

void parquetk_buf_free(parquetk_buf_t* b)
{
    free(b->p);
    b->p = NULL;
    b->len = 0;
    b->cap = 0;
}

parquetk_err_t parquetk_buf_reserve(parquetk_buf_t* b, size_t extra)
{
    size_t need, ncap;
    uint8_t* np;

    if (extra > SIZE_MAX - b->len)
        return PARQUETK_ERR_OVERFLOW;
    need = b->len + extra;
    if (need <= b->cap)
        return PARQUETK_OK;
    ncap = b->cap ? b->cap : 256u;
    while (ncap < need) {
        if (ncap > SIZE_MAX / 2u) {
            ncap = need;
            break;
        }
        ncap *= 2u;
    }
    np = (uint8_t*)realloc(b->p, ncap);
    if (!np)
        return PARQUETK_ERR_NOMEM;
    b->p = np;
    b->cap = ncap;
    return PARQUETK_OK;
}

parquetk_err_t parquetk_buf_put_u8(parquetk_buf_t* b, uint8_t v)
{
    parquetk_err_t err = parquetk_buf_reserve(b, 1u);
    if (err != PARQUETK_OK)
        return err;
    b->p[b->len++] = v;
    return PARQUETK_OK;
}

parquetk_err_t parquetk_buf_put_u32_le(parquetk_buf_t* b, uint32_t v)
{
    parquetk_err_t err = parquetk_buf_reserve(b, 4u);
    uint8_t tmp[4];
    if (err != PARQUETK_OK)
        return err;
    tmp[0] = (uint8_t)(v & 0xffu);
    tmp[1] = (uint8_t)((v >> 8) & 0xffu);
    tmp[2] = (uint8_t)((v >> 16) & 0xffu);
    tmp[3] = (uint8_t)((v >> 24) & 0xffu);
    memcpy(b->p + b->len, tmp, 4u);
    b->len += 4u;
    return PARQUETK_OK;
}

parquetk_err_t parquetk_buf_put_u64_le(parquetk_buf_t* b, uint64_t v)
{
    parquetk_err_t err = parquetk_buf_reserve(b, 8u);
    uint8_t tmp[8];
    if (err != PARQUETK_OK)
        return err;
    tmp[0] = (uint8_t)(v & 0xffu);
    tmp[1] = (uint8_t)((v >> 8) & 0xffu);
    tmp[2] = (uint8_t)((v >> 16) & 0xffu);
    tmp[3] = (uint8_t)((v >> 24) & 0xffu);
    tmp[4] = (uint8_t)((v >> 32) & 0xffu);
    tmp[5] = (uint8_t)((v >> 40) & 0xffu);
    tmp[6] = (uint8_t)((v >> 48) & 0xffu);
    tmp[7] = (uint8_t)((v >> 56) & 0xffu);
    memcpy(b->p + b->len, tmp, 8u);
    b->len += 8u;
    return PARQUETK_OK;
}

parquetk_err_t parquetk_buf_put_bytes(parquetk_buf_t* b, const void* data, size_t len)
{
    parquetk_err_t err;
    if (len == 0)
        return PARQUETK_OK;
    if (!data)
        return PARQUETK_ERR_INVAL;
    err = parquetk_buf_reserve(b, len);
    if (err != PARQUETK_OK)
        return err;
    memcpy(b->p + b->len, data, len);
    b->len += len;
    return PARQUETK_OK;
}

uint64_t parquetk_zigzag_enc64(int64_t v)
{
    uint64_t u = (uint64_t)v;
    return (u << 1) ^ (0u - (u >> 63));
}

int64_t parquetk_zigzag_dec64(uint64_t u)
{
    return (int64_t)((u >> 1) ^ (0u - (u & 1u)));
}

uint32_t parquetk_zigzag_enc32(int32_t v)
{
    uint32_t u = (uint32_t)v;
    return (u << 1) ^ (0u - (u >> 31));
}

int32_t parquetk_zigzag_dec32(uint32_t u)
{
    return (int32_t)((u >> 1) ^ (0u - (u & 1u)));
}

parquetk_err_t parquetk_varint_enc(uint64_t u, uint8_t out[10], size_t* out_len)
{
    size_t n = 0;
    if (!out || !out_len)
        return PARQUETK_ERR_INVAL;
    while (u >= 0x80u) {
        out[n++] = (uint8_t)((u & 0x7fu) | 0x80u);
        u >>= 7;
    }
    out[n++] = (uint8_t)u;
    *out_len = n;
    return PARQUETK_OK;
}

parquetk_err_t parquetk_varint_dec(const uint8_t* p, size_t len, uint64_t* out_u, size_t* consumed)
{
    uint64_t v = 0;
    unsigned shift = 0;
    size_t i = 0;

    if (!p || !out_u || !consumed)
        return PARQUETK_ERR_INVAL;
    while (i < len && i < 10u) {
        uint8_t b = p[i++];
        if (shift == 63u && b > 1u)
            return PARQUETK_ERR_OVERFLOW;
        v |= (uint64_t)(b & 0x7fu) << shift;
        if ((b & 0x80u) == 0) {
            *out_u = v;
            *consumed = i;
            return PARQUETK_OK;
        }
        shift += 7u;
    }
    return (i >= 10u) ? PARQUETK_ERR_OVERFLOW : PARQUETK_ERR_PROTO;
}

void parquetk_treader_init(parquetk_treader_t* r, const uint8_t* p, size_t len)
{
    memset(r, 0, sizeof(*r));
    r->p = p;
    r->len = len;
}

static parquetk_err_t tr_read_varint(parquetk_treader_t* r, uint64_t* out)
{
    size_t n = 0;
    parquetk_err_t err;
    if (r->pos >= r->len)
        return PARQUETK_ERR_PROTO;
    err = parquetk_varint_dec(r->p + r->pos, r->len - r->pos, out, &n);
    if (err != PARQUETK_OK)
        return err;
    r->pos += n;
    return PARQUETK_OK;
}

parquetk_err_t parquetk_treader_struct_begin(parquetk_treader_t* r)
{
    if (r->depth >= PARQUETK_THRIFT_MAX_DEPTH)
        return PARQUETK_ERR_LIMIT;
    r->last_id[r->depth++] = 0;
    return PARQUETK_OK;
}

parquetk_err_t parquetk_treader_struct_end(parquetk_treader_t* r)
{
    if (r->depth == 0)
        return PARQUETK_ERR_PROTO;
    r->depth--;
    return PARQUETK_OK;
}

parquetk_err_t parquetk_treader_next_field(parquetk_treader_t* r, int16_t* field_id, uint8_t* type)
{
    uint8_t b, ftype, delta;
    int16_t fid;

    if (r->depth == 0 || r->pos >= r->len)
        return PARQUETK_ERR_PROTO;
    b = r->p[r->pos++];
    if (b == PARQUETK_THRIFT_STOP) {
        *field_id = 0;
        *type = PARQUETK_THRIFT_STOP;
        return PARQUETK_OK;
    }
    ftype = (uint8_t)(b & 0x0fu);
    delta = (uint8_t)(b >> 4);
    if (ftype == 0 || ftype > PARQUETK_THRIFT_UUID)
        return PARQUETK_ERR_PROTO;
    if (delta != 0) {
        int32_t next_id = (int32_t)r->last_id[r->depth - 1u] + (int32_t)delta;
        if (next_id > INT16_MAX)
            return PARQUETK_ERR_OVERFLOW;
        fid = (int16_t)next_id;
    } else {
        parquetk_err_t err = parquetk_treader_read_i16(r, &fid);
        if (err != PARQUETK_OK)
            return err;
    }
    r->last_id[r->depth - 1u] = fid;
    *field_id = fid;
    *type = ftype;
    return PARQUETK_OK;
}

parquetk_err_t parquetk_treader_read_byte(parquetk_treader_t* r, int8_t* out)
{
    if (r->pos >= r->len)
        return PARQUETK_ERR_PROTO;
    *out = (int8_t)r->p[r->pos++];
    return PARQUETK_OK;
}

parquetk_err_t parquetk_treader_read_i16(parquetk_treader_t* r, int16_t* out)
{
    uint64_t u = 0;
    int32_t v;
    parquetk_err_t err = tr_read_varint(r, &u);
    if (err != PARQUETK_OK)
        return err;
    if (u > 0xffffffffu)
        return PARQUETK_ERR_OVERFLOW;
    v = parquetk_zigzag_dec32((uint32_t)u);
    if (v < INT16_MIN || v > INT16_MAX)
        return PARQUETK_ERR_OVERFLOW;
    *out = (int16_t)v;
    return PARQUETK_OK;
}

parquetk_err_t parquetk_treader_read_i32(parquetk_treader_t* r, int32_t* out)
{
    uint64_t u = 0;
    parquetk_err_t err = tr_read_varint(r, &u);
    if (err != PARQUETK_OK)
        return err;
    if (u > 0xffffffffu)
        return PARQUETK_ERR_OVERFLOW;
    *out = parquetk_zigzag_dec32((uint32_t)u);
    return PARQUETK_OK;
}

parquetk_err_t parquetk_treader_read_i64(parquetk_treader_t* r, int64_t* out)
{
    uint64_t u = 0;
    parquetk_err_t err = tr_read_varint(r, &u);
    if (err != PARQUETK_OK)
        return err;
    *out = parquetk_zigzag_dec64(u);
    return PARQUETK_OK;
}

parquetk_err_t parquetk_treader_read_double(parquetk_treader_t* r, double* out)
{
    uint64_t bits;
    double d;
    const uint8_t* s;

    if (r->len - r->pos < 8u)
        return PARQUETK_ERR_PROTO;
    s = r->p + r->pos;
    bits = (uint64_t)s[0]
        | ((uint64_t)s[1] << 8)
        | ((uint64_t)s[2] << 16)
        | ((uint64_t)s[3] << 24)
        | ((uint64_t)s[4] << 32)
        | ((uint64_t)s[5] << 40)
        | ((uint64_t)s[6] << 48)
        | ((uint64_t)s[7] << 56);
    memcpy(&d, &bits, 8u);
    r->pos += 8u;
    *out = d;
    return PARQUETK_OK;
}

parquetk_err_t parquetk_treader_read_binary(parquetk_treader_t* r,
    const uint8_t** out_p, size_t* out_len)
{
    uint64_t n = 0;
    parquetk_err_t err = tr_read_varint(r, &n);
    if (err != PARQUETK_OK)
        return err;
    if (n > (uint64_t)(r->len - r->pos))
        return PARQUETK_ERR_PROTO;
    *out_p = r->p + r->pos;
    *out_len = (size_t)n;
    r->pos += (size_t)n;
    return PARQUETK_OK;
}

parquetk_err_t parquetk_treader_read_list_hdr(parquetk_treader_t* r,
    uint8_t* elem_type, uint32_t* count)
{
    uint8_t b, sz_nib, et;
    uint64_t n;
    parquetk_err_t err;

    if (r->pos >= r->len)
        return PARQUETK_ERR_PROTO;
    b = r->p[r->pos++];
    sz_nib = (uint8_t)(b >> 4);
    et = (uint8_t)(b & 0x0fu);
    if (et == 0 || et > PARQUETK_THRIFT_UUID)
        return PARQUETK_ERR_PROTO;
    if (sz_nib < 15u) {
        n = sz_nib;
    } else {
        err = tr_read_varint(r, &n);
        if (err != PARQUETK_OK)
            return err;
        if (n > (uint64_t)INT32_MAX)
            return PARQUETK_ERR_OVERFLOW;
    }
    *elem_type = et;
    *count = (uint32_t)n;
    return PARQUETK_OK;
}

static parquetk_err_t tr_skip_val(parquetk_treader_t* r, uint8_t type, int in_container, uint32_t skip_depth)
{
    parquetk_err_t err;

    if (skip_depth >= PARQUETK_THRIFT_MAX_DEPTH)
        return PARQUETK_ERR_LIMIT;

    switch (type) {
    case PARQUETK_THRIFT_BOOL_TRUE:
    case PARQUETK_THRIFT_BOOL_FALSE:
        if (in_container) {
            int8_t b;
            return parquetk_treader_read_byte(r, &b);
        }
        return PARQUETK_OK;
    case PARQUETK_THRIFT_BYTE: {
        int8_t b;
        return parquetk_treader_read_byte(r, &b);
    }
    case PARQUETK_THRIFT_I16: {
        int16_t v;
        return parquetk_treader_read_i16(r, &v);
    }
    case PARQUETK_THRIFT_I32: {
        int32_t v;
        return parquetk_treader_read_i32(r, &v);
    }
    case PARQUETK_THRIFT_I64: {
        int64_t v;
        return parquetk_treader_read_i64(r, &v);
    }
    case PARQUETK_THRIFT_DOUBLE: {
        double d;
        return parquetk_treader_read_double(r, &d);
    }
    case PARQUETK_THRIFT_BINARY: {
        const uint8_t* p;
        size_t n;
        return parquetk_treader_read_binary(r, &p, &n);
    }
    case PARQUETK_THRIFT_UUID:
        if (r->len - r->pos < 16u)
            return PARQUETK_ERR_PROTO;
        r->pos += 16u;
        return PARQUETK_OK;
    case PARQUETK_THRIFT_LIST:
    case PARQUETK_THRIFT_SET: {
        uint8_t et = 0;
        uint32_t cnt = 0, i;
        err = parquetk_treader_read_list_hdr(r, &et, &cnt);
        if (err != PARQUETK_OK)
            return err;
        if ((size_t)cnt > r->len - r->pos)
            return PARQUETK_ERR_PROTO;
        for (i = 0; i < cnt; i++) {
            err = tr_skip_val(r, et, 1, skip_depth + 1u);
            if (err != PARQUETK_OK)
                return err;
        }
        return PARQUETK_OK;
    }
    case PARQUETK_THRIFT_MAP: {
        uint64_t cnt = 0, i;
        uint8_t kv, kt, vt;
        err = tr_read_varint(r, &cnt);
        if (err != PARQUETK_OK)
            return err;
        if (cnt == 0)
            return PARQUETK_OK;
        if (r->pos >= r->len)
            return PARQUETK_ERR_PROTO;
        kv = r->p[r->pos++];
        kt = (uint8_t)(kv >> 4);
        vt = (uint8_t)(kv & 0x0fu);
        if (kt == 0 || kt > PARQUETK_THRIFT_UUID || vt == 0 || vt > PARQUETK_THRIFT_UUID)
            return PARQUETK_ERR_PROTO;
        if (cnt > (uint64_t)(r->len - r->pos))
            return PARQUETK_ERR_PROTO;
        for (i = 0; i < cnt; i++) {
            err = tr_skip_val(r, kt, 1, skip_depth + 1u);
            if (err != PARQUETK_OK)
                return err;
            err = tr_skip_val(r, vt, 1, skip_depth + 1u);
            if (err != PARQUETK_OK)
                return err;
        }
        return PARQUETK_OK;
    }
    case PARQUETK_THRIFT_STRUCT: {
        int16_t fid = 0;
        uint8_t ft = 0;
        err = parquetk_treader_struct_begin(r);
        if (err != PARQUETK_OK)
            return err;
        for (;;) {
            err = parquetk_treader_next_field(r, &fid, &ft);
            if (err != PARQUETK_OK) {
                (void)parquetk_treader_struct_end(r);
                return err;
            }
            if (ft == PARQUETK_THRIFT_STOP)
                break;
            err = tr_skip_val(r, ft, 0, skip_depth + 1u);
            if (err != PARQUETK_OK) {
                (void)parquetk_treader_struct_end(r);
                return err;
            }
        }
        return parquetk_treader_struct_end(r);
    }
    default:
        return PARQUETK_ERR_PROTO;
    }
}

parquetk_err_t parquetk_treader_skip(parquetk_treader_t* r, uint8_t type)
{
    return tr_skip_val(r, type, 0, 0);
}

void parquetk_twriter_init(parquetk_twriter_t* w)
{
    memset(w, 0, sizeof(*w));
    parquetk_buf_init(&w->buf);
}

void parquetk_twriter_free(parquetk_twriter_t* w)
{
    parquetk_buf_free(&w->buf);
    w->depth = 0;
}

static parquetk_err_t tw_put_varint(parquetk_twriter_t* w, uint64_t u)
{
    uint8_t tmp[10];
    size_t n = 0;
    parquetk_err_t err = parquetk_varint_enc(u, tmp, &n);
    if (err != PARQUETK_OK)
        return err;
    return parquetk_buf_put_bytes(&w->buf, tmp, n);
}

static parquetk_err_t tw_put_field_hdr(parquetk_twriter_t* w, int16_t field_id, uint8_t type)
{
    int32_t delta;
    parquetk_err_t err;

    if (w->depth == 0)
        return PARQUETK_ERR_INVAL;
    delta = (int32_t)field_id - (int32_t)w->last_id[w->depth - 1u];
    if (delta > 0 && delta <= 15) {
        err = parquetk_buf_put_u8(&w->buf, (uint8_t)(((uint32_t)delta << 4) | (type & 0x0fu)));
    } else {
        err = parquetk_buf_put_u8(&w->buf, (uint8_t)(type & 0x0fu));
        if (err == PARQUETK_OK)
            err = tw_put_varint(w, (uint64_t)parquetk_zigzag_enc32((int32_t)field_id));
    }
    if (err == PARQUETK_OK)
        w->last_id[w->depth - 1u] = field_id;
    return err;
}

parquetk_err_t parquetk_twriter_struct_begin(parquetk_twriter_t* w)
{
    if (w->depth >= PARQUETK_THRIFT_MAX_DEPTH)
        return PARQUETK_ERR_LIMIT;
    w->last_id[w->depth++] = 0;
    return PARQUETK_OK;
}

parquetk_err_t parquetk_twriter_struct_end(parquetk_twriter_t* w)
{
    parquetk_err_t err;
    if (w->depth == 0)
        return PARQUETK_ERR_INVAL;
    err = parquetk_buf_put_u8(&w->buf, PARQUETK_THRIFT_STOP);
    if (err != PARQUETK_OK)
        return err;
    w->depth--;
    return PARQUETK_OK;
}

parquetk_err_t parquetk_twriter_field_bool(parquetk_twriter_t* w, int16_t field_id, int val)
{
    return tw_put_field_hdr(w, field_id,
        val ? PARQUETK_THRIFT_BOOL_TRUE : PARQUETK_THRIFT_BOOL_FALSE);
}

parquetk_err_t parquetk_twriter_field_byte(parquetk_twriter_t* w, int16_t field_id, int8_t val)
{
    parquetk_err_t err = tw_put_field_hdr(w, field_id, PARQUETK_THRIFT_BYTE);
    if (err != PARQUETK_OK)
        return err;
    return parquetk_buf_put_u8(&w->buf, (uint8_t)val);
}

parquetk_err_t parquetk_twriter_field_i16(parquetk_twriter_t* w, int16_t field_id, int16_t val)
{
    parquetk_err_t err = tw_put_field_hdr(w, field_id, PARQUETK_THRIFT_I16);
    if (err != PARQUETK_OK)
        return err;
    return tw_put_varint(w, (uint64_t)parquetk_zigzag_enc32((int32_t)val));
}

parquetk_err_t parquetk_twriter_field_i32(parquetk_twriter_t* w, int16_t field_id, int32_t val)
{
    parquetk_err_t err = tw_put_field_hdr(w, field_id, PARQUETK_THRIFT_I32);
    if (err != PARQUETK_OK)
        return err;
    return tw_put_varint(w, (uint64_t)parquetk_zigzag_enc32(val));
}

parquetk_err_t parquetk_twriter_field_i64(parquetk_twriter_t* w, int16_t field_id, int64_t val)
{
    parquetk_err_t err = tw_put_field_hdr(w, field_id, PARQUETK_THRIFT_I64);
    if (err != PARQUETK_OK)
        return err;
    return tw_put_varint(w, parquetk_zigzag_enc64(val));
}

parquetk_err_t parquetk_twriter_field_double(parquetk_twriter_t* w, int16_t field_id, double val)
{
    uint64_t bits;
    parquetk_err_t err = tw_put_field_hdr(w, field_id, PARQUETK_THRIFT_DOUBLE);
    if (err != PARQUETK_OK)
        return err;
    memcpy(&bits, &val, 8u);
    return parquetk_buf_put_u64_le(&w->buf, bits);
}

parquetk_err_t parquetk_twriter_write_binary(parquetk_twriter_t* w, const uint8_t* data, size_t len)
{
    parquetk_err_t err = tw_put_varint(w, (uint64_t)len);
    if (err != PARQUETK_OK)
        return err;
    return parquetk_buf_put_bytes(&w->buf, data, len);
}

parquetk_err_t parquetk_twriter_write_str(parquetk_twriter_t* w, const char* s)
{
    size_t n = s ? strlen(s) : 0;
    return parquetk_twriter_write_binary(w, (const uint8_t*)s, n);
}

parquetk_err_t parquetk_twriter_write_i32(parquetk_twriter_t* w, int32_t val)
{
    return tw_put_varint(w, (uint64_t)parquetk_zigzag_enc32(val));
}

parquetk_err_t parquetk_twriter_field_binary(parquetk_twriter_t* w, int16_t field_id,
    const uint8_t* data, size_t len)
{
    parquetk_err_t err = tw_put_field_hdr(w, field_id, PARQUETK_THRIFT_BINARY);
    if (err != PARQUETK_OK)
        return err;
    return parquetk_twriter_write_binary(w, data, len);
}

parquetk_err_t parquetk_twriter_field_str(parquetk_twriter_t* w, int16_t field_id, const char* s)
{
    size_t n = s ? strlen(s) : 0;
    return parquetk_twriter_field_binary(w, field_id, (const uint8_t*)s, n);
}

parquetk_err_t parquetk_twriter_field_struct_begin(parquetk_twriter_t* w, int16_t field_id)
{
    parquetk_err_t err = tw_put_field_hdr(w, field_id, PARQUETK_THRIFT_STRUCT);
    if (err != PARQUETK_OK)
        return err;
    return parquetk_twriter_struct_begin(w);
}

parquetk_err_t parquetk_twriter_field_list_begin(parquetk_twriter_t* w, int16_t field_id,
    uint8_t elem_type, uint32_t count)
{
    parquetk_err_t err = tw_put_field_hdr(w, field_id, PARQUETK_THRIFT_LIST);
    if (err != PARQUETK_OK)
        return err;
    if (count < 15u) {
        return parquetk_buf_put_u8(&w->buf,
            (uint8_t)((count << 4) | (elem_type & 0x0fu)));
    }
    err = parquetk_buf_put_u8(&w->buf, (uint8_t)(0xf0u | (elem_type & 0x0fu)));
    if (err != PARQUETK_OK)
        return err;
    return tw_put_varint(w, (uint64_t)count);
}
