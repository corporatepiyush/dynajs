#include "otelk.h"
#include "../dyn-prng.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define OTELK_WT_VARINT 0u
#define OTELK_WT_FIXED64 1u
#define OTELK_WT_LD 2u
#define OTELK_WT_FIXED32 5u

static const char OTELK_HEX_LOWER[] = "0123456789abcdef";

static inline int size_add(size_t a, size_t b, size_t* out)
{
    if (b > SIZE_MAX - a)
        return 0;
    *out = a + b;
    return 1;
}

static inline size_t varint_size(uint64_t v)
{
    size_t n = 1u;
    while (v >= 0x80u) {
        v >>= 7;
        n++;
    }
    return n;
}

static inline size_t tag_size(uint32_t field_num, uint32_t wire_type)
{
    return varint_size(((uint64_t)field_num << 3) | (uint64_t)(wire_type & 7u));
}

static inline int ld_field_size(uint32_t field_num, size_t payload_len, size_t* out)
{
    size_t t = tag_size(field_num, OTELK_WT_LD);
    size_t l = varint_size((uint64_t)payload_len);
    size_t s = 0;
    if (!size_add(t, l, &s))
        return 0;
    return size_add(s, payload_len, out);
}

static inline uint8_t* wr_u8(uint8_t* p, uint8_t v)
{
    *p++ = v;
    return p;
}

static inline uint8_t* wr_bytes(uint8_t* p, const void* data, size_t len)
{
    if (len > 0) {
        memcpy(p, data, len);
        p += len;
    }
    return p;
}

static inline uint8_t* wr_varint(uint8_t* p, uint64_t v)
{
    while (v >= 0x80u) {
        *p++ = (uint8_t)((v & 0x7fu) | 0x80u);
        v >>= 7;
    }
    *p++ = (uint8_t)v;
    return p;
}

static inline uint8_t* wr_fixed32(uint8_t* p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
    p[2] = (uint8_t)((v >> 16) & 0xffu);
    p[3] = (uint8_t)((v >> 24) & 0xffu);
    return p + 4;
}

static inline uint8_t* wr_fixed64(uint8_t* p, uint64_t v)
{
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
    p[2] = (uint8_t)((v >> 16) & 0xffu);
    p[3] = (uint8_t)((v >> 24) & 0xffu);
    p[4] = (uint8_t)((v >> 32) & 0xffu);
    p[5] = (uint8_t)((v >> 40) & 0xffu);
    p[6] = (uint8_t)((v >> 48) & 0xffu);
    p[7] = (uint8_t)((v >> 56) & 0xffu);
    return p + 8;
}

static inline uint8_t* wr_double(uint8_t* p, double v)
{
    uint64_t bits = 0;
    memcpy(&bits, &v, sizeof(bits));
    return wr_fixed64(p, bits);
}

static inline uint8_t* wr_tag(uint8_t* p, uint32_t field_num, uint32_t wire_type)
{
    return wr_varint(p, ((uint64_t)field_num << 3) | (uint64_t)(wire_type & 7u));
}

static inline uint8_t* wr_ld_hdr(uint8_t* p, uint32_t field_num, size_t len)
{
    p = wr_tag(p, field_num, OTELK_WT_LD);
    return wr_varint(p, (uint64_t)len);
}

static inline uint8_t* wr_ld_bytes(uint8_t* p, uint32_t field_num, const void* data, size_t len)
{
    p = wr_ld_hdr(p, field_num, len);
    return wr_bytes(p, data, len);
}

void otelk_buf_init(otelk_buf_t* b)
{
    if (!b)
        return;
    b->p = NULL;
    b->len = 0;
    b->cap = 0;
}

void otelk_buf_free(otelk_buf_t* b)
{
    if (!b)
        return;
    free(b->p);
    b->p = NULL;
    b->len = 0;
    b->cap = 0;
}

void otelk_buf_reset(otelk_buf_t* b)
{
    if (!b)
        return;
    b->len = 0;
}

otelk_err_t otelk_buf_reserve(otelk_buf_t* b, size_t extra)
{
    size_t need;
    size_t ncap;
    uint8_t* np;

    if (!b)
        return OTELK_ERR_INVAL;
    if (extra > SIZE_MAX - b->len)
        return OTELK_ERR_OVERFLOW;
    need = b->len + extra;
    if (need <= b->cap)
        return OTELK_OK;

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
        return OTELK_ERR_NOMEM;
    b->p = np;
    b->cap = ncap;
    return OTELK_OK;
}

otelk_err_t otelk_buf_put_u8(otelk_buf_t* b, uint8_t v)
{
    otelk_err_t rc = otelk_buf_reserve(b, 1u);
    if (rc != OTELK_OK)
        return rc;
    b->p[b->len++] = v;
    return OTELK_OK;
}

otelk_err_t otelk_buf_put_bytes(otelk_buf_t* b, const void* data, size_t len)
{
    otelk_err_t rc;
    if (!b)
        return OTELK_ERR_INVAL;
    if (len == 0)
        return OTELK_OK;
    if (!data)
        return OTELK_ERR_INVAL;
    rc = otelk_buf_reserve(b, len);
    if (rc != OTELK_OK)
        return rc;
    memcpy(b->p + b->len, data, len);
    b->len += len;
    return OTELK_OK;
}

otelk_err_t otelk_buf_put_varint(otelk_buf_t* b, uint64_t v)
{
    size_t need = varint_size(v);
    otelk_err_t rc = otelk_buf_reserve(b, need);
    if (rc != OTELK_OK)
        return rc;
    wr_varint(b->p + b->len, v);
    b->len += need;
    return OTELK_OK;
}

otelk_err_t otelk_buf_put_fixed64(otelk_buf_t* b, uint64_t v)
{
    otelk_err_t rc = otelk_buf_reserve(b, 8u);
    if (rc != OTELK_OK)
        return rc;
    wr_fixed64(b->p + b->len, v);
    b->len += 8u;
    return OTELK_OK;
}

otelk_err_t otelk_buf_put_double(otelk_buf_t* b, double v)
{
    uint64_t bits = 0;
    memcpy(&bits, &v, sizeof(bits));
    return otelk_buf_put_fixed64(b, bits);
}

otelk_err_t otelk_buf_put_tag(otelk_buf_t* b, uint32_t field_num, uint32_t wire_type)
{
    if (!b || field_num == 0 || wire_type > 7u)
        return OTELK_ERR_INVAL;
    return otelk_buf_put_varint(b, ((uint64_t)field_num << 3) | (uint64_t)wire_type);
}

otelk_err_t otelk_buf_put_ld_bytes(otelk_buf_t* b, uint32_t field_num, const void* data, size_t len)
{
    size_t need = 0;
    otelk_err_t rc;
    if (!b || field_num == 0)
        return OTELK_ERR_INVAL;
    if (len > 0 && !data)
        return OTELK_ERR_INVAL;
    if (!ld_field_size(field_num, len, &need))
        return OTELK_ERR_OVERFLOW;
    rc = otelk_buf_reserve(b, need);
    if (rc != OTELK_OK)
        return rc;
    wr_ld_bytes(b->p + b->len, field_num, data, len);
    b->len += need;
    return OTELK_OK;
}

otelk_err_t otelk_buf_put_ld_str(otelk_buf_t* b, uint32_t field_num, const char* s, size_t len)
{
    return otelk_buf_put_ld_bytes(b, field_num, s, len);
}

static inline int hex_lower_val(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    return -1;
}

static int parse_hex_bytes(const char* s, uint8_t* out, size_t nbytes, uint8_t* or_acc)
{
    uint8_t acc = 0;
    for (size_t i = 0; i < nbytes; i++) {
        int hi = hex_lower_val(s[i * 2u]);
        int lo = hex_lower_val(s[i * 2u + 1u]);
        if (hi < 0 || lo < 0)
            return 0;
        out[i] = (uint8_t)((hi << 4) | lo);
        acc |= out[i];
    }
    if (or_acc)
        *or_acc = acc;
    return 1;
}

static void format_hex_bytes(const uint8_t* in, size_t nbytes, char* out)
{
    for (size_t i = 0; i < nbytes; i++) {
        out[i * 2u] = OTELK_HEX_LOWER[(in[i] >> 4) & 0x0fu];
        out[i * 2u + 1u] = OTELK_HEX_LOWER[in[i] & 0x0fu];
    }
}

static uint8_t bytes_or(const uint8_t* in, size_t n)
{
    uint8_t acc = 0;
    for (size_t i = 0; i < n; i++)
        acc |= in[i];
    return acc;
}

otelk_err_t otelk_parse_traceparent(const char* s, size_t len, otelk_traceparent_t* out)
{
    otelk_traceparent_t tmp;
    uint8_t trace_nz = 0;
    uint8_t span_nz = 0;

    if (!s || !out)
        return OTELK_ERR_INVAL;
    if (len < OTELK_TRACEPARENT_LEN)
        return OTELK_ERR_PROTO;
    if (s[2] != '-' || s[35] != '-' || s[52] != '-')
        return OTELK_ERR_PROTO;

    if (!parse_hex_bytes(s, &tmp.version, 1u, NULL))
        return OTELK_ERR_PROTO;
    if (tmp.version == 0xffu)
        return OTELK_ERR_PROTO;
    if (tmp.version == 0x00u && len != OTELK_TRACEPARENT_LEN)
        return OTELK_ERR_PROTO;
    if (tmp.version != 0x00u && len > OTELK_TRACEPARENT_LEN && s[OTELK_TRACEPARENT_LEN] != '-')
        return OTELK_ERR_PROTO;

    if (!parse_hex_bytes(s + 3, tmp.trace_id, 16u, &trace_nz) || trace_nz == 0)
        return OTELK_ERR_PROTO;
    if (!parse_hex_bytes(s + 36, tmp.span_id, 8u, &span_nz) || span_nz == 0)
        return OTELK_ERR_PROTO;
    if (!parse_hex_bytes(s + 53, &tmp.flags, 1u, NULL))
        return OTELK_ERR_PROTO;

    *out = tmp;
    return OTELK_OK;
}

otelk_err_t otelk_format_traceparent(const otelk_traceparent_t* tp, char out[56])
{
    if (!tp || !out)
        return OTELK_ERR_INVAL;
    if (tp->version == 0xffu)
        return OTELK_ERR_INVAL;
    if (bytes_or(tp->trace_id, 16u) == 0 || bytes_or(tp->span_id, 8u) == 0)
        return OTELK_ERR_INVAL;

    format_hex_bytes(&tp->version, 1u, out);
    out[2] = '-';
    format_hex_bytes(tp->trace_id, 16u, out + 3);
    out[35] = '-';
    format_hex_bytes(tp->span_id, 8u, out + 36);
    out[52] = '-';
    format_hex_bytes(&tp->flags, 1u, out + 53);
    out[55] = '\0';
    return OTELK_OK;
}

static otelk_err_t gen_nonzero_id(uint8_t* out, size_t n)
{
    if (!out || n == 0)
        return OTELK_ERR_INVAL;
    for (unsigned attempt = 0; attempt < 16u; attempt++) {
        if (dyn_os_entropy(out, n) != 0)
            return OTELK_ERR_PROTO;
        if (bytes_or(out, n) != 0)
            return OTELK_OK;
    }
    return OTELK_ERR_PROTO;
}

otelk_err_t otelk_gen_trace_id(uint8_t out[16])
{
    return gen_nonzero_id(out, 16u);
}

otelk_err_t otelk_gen_span_id(uint8_t out[8])
{
    return gen_nonzero_id(out, 8u);
}

static inline int is_lcalpha(uint8_t c)
{
    return c >= 'a' && c <= 'z';
}

static inline int is_digit(uint8_t c)
{
    return c >= '0' && c <= '9';
}

static inline int is_ts_key_char(uint8_t c)
{
    return is_lcalpha(c) || is_digit(c) || c == '_' || c == '-' || c == '*' || c == '/';
}

static int valid_tracestate_key(const char* k, size_t len)
{
    size_t at = len;

    if (!k || len == 0 || len > 256u)
        return 0;

    for (size_t i = 0; i < len; i++) {
        if (k[i] == '@') {
            if (at != len)
                return 0;
            at = i;
        }
    }

    if (at == len) {
        if (!is_lcalpha((uint8_t)k[0]))
            return 0;
        for (size_t i = 1u; i < len; i++) {
            if (!is_ts_key_char((uint8_t)k[i]))
                return 0;
        }
        return 1;
    }

    size_t tenant_len = at;
    size_t sys_len = len - at - 1u;
    if (tenant_len == 0 || tenant_len > 241u || sys_len == 0 || sys_len > 14u)
        return 0;
    if (!is_lcalpha((uint8_t)k[0]) && !is_digit((uint8_t)k[0]))
        return 0;
    for (size_t i = 1u; i < tenant_len; i++) {
        if (!is_ts_key_char((uint8_t)k[i]))
            return 0;
    }
    if (!is_lcalpha((uint8_t)k[at + 1u]))
        return 0;
    for (size_t i = at + 2u; i < len; i++) {
        if (!is_ts_key_char((uint8_t)k[i]))
            return 0;
    }
    return 1;
}

static int valid_tracestate_val(const char* v, size_t len)
{
    if (!v || len == 0 || len > 256u)
        return 0;
    for (size_t i = 0; i < len; i++) {
        uint8_t c = (uint8_t)v[i];
        if (c < 0x20u || c > 0x7eu || c == ',' || c == '=')
            return 0;
    }
    if ((uint8_t)v[len - 1u] == 0x20u)
        return 0;
    return 1;
}

static int has_duplicate_key(const otelk_tracestate_entry_t* entries, size_t count,
    const char* key, size_t key_len)
{
    for (size_t i = 0; i < count; i++) {
        if (entries[i].key_len == key_len && memcmp(entries[i].key, key, key_len) == 0)
            return 1;
    }
    return 0;
}

otelk_err_t otelk_parse_tracestate(const char* s, size_t len,
    otelk_tracestate_entry_t* out, size_t cap, size_t* out_count)
{
    otelk_tracestate_entry_t seen[OTELK_TRACESTATE_MAX_ENTRIES];
    size_t count = 0;
    size_t pos = 0;

    if (!out_count)
        return OTELK_ERR_INVAL;
    if (len > 0 && !s)
        return OTELK_ERR_INVAL;

    while (pos < len) {
        size_t end = pos;
        while (end < len && s[end] != ',')
            end++;

        size_t a = pos;
        size_t b = end;
        while (a < b && (s[a] == ' ' || s[a] == '\t'))
            a++;
        while (b > a && (s[b - 1u] == ' ' || s[b - 1u] == '\t'))
            b--;

        if (a < b) {
            size_t eq = a;
            while (eq < b && s[eq] != '=')
                eq++;
            if (eq == b)
                return OTELK_ERR_PROTO;

            const char* key = s + a;
            size_t key_len = eq - a;
            const char* val = s + eq + 1u;
            size_t val_len = b - (eq + 1u);

            if (!valid_tracestate_key(key, key_len) || !valid_tracestate_val(val, val_len))
                return OTELK_ERR_PROTO;
            if (has_duplicate_key(seen, count, key, key_len))
                return OTELK_ERR_PROTO;
            if (count >= OTELK_TRACESTATE_MAX_ENTRIES)
                return OTELK_ERR_LIMIT;
            if (out && count >= cap)
                return OTELK_ERR_LIMIT;

            seen[count].key = key;
            seen[count].key_len = key_len;
            seen[count].val = val;
            seen[count].val_len = val_len;
            if (out)
                out[count] = seen[count];
            count++;
        }

        pos = end < len ? end + 1u : len;
    }

    *out_count = count;
    return OTELK_OK;
}

otelk_err_t otelk_format_tracestate(const otelk_tracestate_entry_t* entries, size_t nentries,
    otelk_buf_t* out)
{
    size_t total = 0;
    otelk_err_t rc;
    uint8_t* p;

    if (!out)
        return OTELK_ERR_INVAL;
    if (nentries == 0)
        return OTELK_OK;
    if (!entries)
        return OTELK_ERR_INVAL;
    if (nentries > OTELK_TRACESTATE_MAX_ENTRIES)
        return OTELK_ERR_LIMIT;

    for (size_t i = 0; i < nentries; i++) {
        size_t need = 0;
        if (!valid_tracestate_key(entries[i].key, entries[i].key_len) ||
            !valid_tracestate_val(entries[i].val, entries[i].val_len))
            return OTELK_ERR_PROTO;
        if (has_duplicate_key(entries, i, entries[i].key, entries[i].key_len))
            return OTELK_ERR_PROTO;
        if (!size_add(entries[i].key_len, 1u, &need) ||
            !size_add(need, entries[i].val_len, &need) ||
            !size_add(need, i > 0 ? 1u : 0u, &need) ||
            !size_add(total, need, &total))
            return OTELK_ERR_OVERFLOW;
    }

    rc = otelk_buf_reserve(out, total);
    if (rc != OTELK_OK)
        return rc;

    p = out->p + out->len;
    for (size_t i = 0; i < nentries; i++) {
        if (i > 0)
            p = wr_u8(p, ',');
        p = wr_bytes(p, entries[i].key, entries[i].key_len);
        p = wr_u8(p, '=');
        p = wr_bytes(p, entries[i].val, entries[i].val_len);
    }
    out->len = (size_t)(p - out->p);
    return OTELK_OK;
}

int otelk_sample_ratio_decision(const uint8_t trace_id[16], double ratio)
{
    uint64_t r;
    uint64_t thresh;

    if (!trace_id || isnan(ratio) || ratio <= 0.0)
        return 0;
    if (ratio >= 1.0)
        return 1;

    r = ((uint64_t)trace_id[9] << 48) |
        ((uint64_t)trace_id[10] << 40) |
        ((uint64_t)trace_id[11] << 32) |
        ((uint64_t)trace_id[12] << 24) |
        ((uint64_t)trace_id[13] << 16) |
        ((uint64_t)trace_id[14] << 8) |
        (uint64_t)trace_id[15];

    thresh = (uint64_t)(ratio * (double)(1ULL << 56));
    return r < thresh ? 1 : 0;
}

size_t otelk_histogram_bucket(double val, const double* bounds, size_t nbounds)
{
    size_t lo = 0;
    size_t hi = nbounds;

    if (!bounds || nbounds == 0 || isnan(val))
        return nbounds;

    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2u;
        if (val <= bounds[mid])
            hi = mid;
        else
            lo = mid + 1u;
    }
    return lo;
}

static otelk_err_t size_any_value(const otelk_attr_t* a, size_t* out)
{
    size_t s = 0;
    switch (a->kind) {
    case OTELK_ATTR_STR:
        if (a->v.str.len > 0 && !a->v.str.p)
            return OTELK_ERR_INVAL;
        if (!ld_field_size(1u, a->v.str.len, &s))
            return OTELK_ERR_OVERFLOW;
        *out = s;
        return OTELK_OK;
    case OTELK_ATTR_BOOL:
        *out = tag_size(2u, OTELK_WT_VARINT) + 1u;
        return OTELK_OK;
    case OTELK_ATTR_INT:
        *out = tag_size(3u, OTELK_WT_VARINT) + varint_size((uint64_t)a->v.i64);
        return OTELK_OK;
    case OTELK_ATTR_DOUBLE:
        *out = tag_size(4u, OTELK_WT_FIXED64) + 8u;
        return OTELK_OK;
    default:
        return OTELK_ERR_INVAL;
    }
}

static uint8_t* emit_any_value(uint8_t* p, const otelk_attr_t* a)
{
    switch (a->kind) {
    case OTELK_ATTR_STR:
        return wr_ld_bytes(p, 1u, a->v.str.p, a->v.str.len);
    case OTELK_ATTR_BOOL:
        p = wr_tag(p, 2u, OTELK_WT_VARINT);
        return wr_u8(p, a->v.b ? 1u : 0u);
    case OTELK_ATTR_INT:
        p = wr_tag(p, 3u, OTELK_WT_VARINT);
        return wr_varint(p, (uint64_t)a->v.i64);
    case OTELK_ATTR_DOUBLE:
        p = wr_tag(p, 4u, OTELK_WT_FIXED64);
        return wr_double(p, a->v.f64);
    default:
        return p;
    }
}

static otelk_err_t size_kv(const otelk_attr_t* a, size_t* out)
{
    size_t ksz = 0;
    size_t avsz = 0;
    size_t vsz = 0;
    otelk_err_t rc;

    if (a->key_len > 0 && !a->key)
        return OTELK_ERR_INVAL;
    if (a->key_len > 0 && !ld_field_size(1u, a->key_len, &ksz))
        return OTELK_ERR_OVERFLOW;
    rc = size_any_value(a, &avsz);
    if (rc != OTELK_OK)
        return rc;
    if (!ld_field_size(2u, avsz, &vsz))
        return OTELK_ERR_OVERFLOW;
    if (!size_add(ksz, vsz, out))
        return OTELK_ERR_OVERFLOW;
    return OTELK_OK;
}

static uint8_t* emit_kv(uint8_t* p, const otelk_attr_t* a)
{
    size_t avsz = 0;
    (void)size_any_value(a, &avsz);
    if (a->key_len > 0)
        p = wr_ld_bytes(p, 1u, a->key, a->key_len);
    p = wr_ld_hdr(p, 2u, avsz);
    return emit_any_value(p, a);
}

static otelk_err_t size_attrs_repeated(uint32_t field_num, const otelk_attr_t* attrs,
    size_t nattrs, size_t* out)
{
    size_t total = 0;
    if (nattrs > 0 && !attrs)
        return OTELK_ERR_INVAL;
    for (size_t i = 0; i < nattrs; i++) {
        size_t kvsz = 0;
        size_t fsz = 0;
        otelk_err_t rc = size_kv(&attrs[i], &kvsz);
        if (rc != OTELK_OK)
            return rc;
        if (!ld_field_size(field_num, kvsz, &fsz) || !size_add(total, fsz, &total))
            return OTELK_ERR_OVERFLOW;
    }
    *out = total;
    return OTELK_OK;
}

static uint8_t* emit_attrs_repeated(uint8_t* p, uint32_t field_num,
    const otelk_attr_t* attrs, size_t nattrs)
{
    for (size_t i = 0; i < nattrs; i++) {
        size_t kvsz = 0;
        (void)size_kv(&attrs[i], &kvsz);
        p = wr_ld_hdr(p, field_num, kvsz);
        p = emit_kv(p, &attrs[i]);
    }
    return p;
}

static otelk_err_t size_scope(size_t name_len, size_t ver_len, size_t* out)
{
    size_t total = 0;
    size_t fsz = 0;
    if (name_len > 0) {
        if (!ld_field_size(1u, name_len, &fsz) || !size_add(total, fsz, &total))
            return OTELK_ERR_OVERFLOW;
    }
    if (ver_len > 0) {
        if (!ld_field_size(2u, ver_len, &fsz) || !size_add(total, fsz, &total))
            return OTELK_ERR_OVERFLOW;
    }
    *out = total;
    return OTELK_OK;
}

static uint8_t* emit_scope(uint8_t* p, const char* name, size_t name_len,
    const char* ver, size_t ver_len)
{
    if (name_len > 0)
        p = wr_ld_bytes(p, 1u, name, name_len);
    if (ver_len > 0)
        p = wr_ld_bytes(p, 2u, ver, ver_len);
    return p;
}

static otelk_err_t size_event(const otelk_event_t* ev, size_t* out)
{
    size_t total = 0;
    size_t fsz = 0;
    otelk_err_t rc;

    if (ev->name_len > 0 && !ev->name)
        return OTELK_ERR_INVAL;
    if (ev->time_unix_nano != 0) {
        if (!size_add(total, tag_size(1u, OTELK_WT_FIXED64) + 8u, &total))
            return OTELK_ERR_OVERFLOW;
    }
    if (ev->name_len > 0) {
        if (!ld_field_size(2u, ev->name_len, &fsz) || !size_add(total, fsz, &total))
            return OTELK_ERR_OVERFLOW;
    }
    rc = size_attrs_repeated(3u, ev->attrs, ev->nattrs, &fsz);
    if (rc != OTELK_OK)
        return rc;
    if (!size_add(total, fsz, &total))
        return OTELK_ERR_OVERFLOW;
    *out = total;
    return OTELK_OK;
}

static uint8_t* emit_event(uint8_t* p, const otelk_event_t* ev)
{
    if (ev->time_unix_nano != 0) {
        p = wr_tag(p, 1u, OTELK_WT_FIXED64);
        p = wr_fixed64(p, ev->time_unix_nano);
    }
    if (ev->name_len > 0)
        p = wr_ld_bytes(p, 2u, ev->name, ev->name_len);
    return emit_attrs_repeated(p, 3u, ev->attrs, ev->nattrs);
}

static otelk_err_t size_status(uint8_t code, const char* msg, size_t msg_len, size_t* out)
{
    size_t total = 0;
    size_t fsz = 0;
    if (code > OTELK_STATUS_ERROR)
        return OTELK_ERR_INVAL;
    if (msg_len > 0 && !msg)
        return OTELK_ERR_INVAL;
    if (msg_len > 0) {
        if (!ld_field_size(2u, msg_len, &fsz) || !size_add(total, fsz, &total))
            return OTELK_ERR_OVERFLOW;
    }
    if (code != 0) {
        if (!size_add(total, tag_size(3u, OTELK_WT_VARINT) + varint_size(code), &total))
            return OTELK_ERR_OVERFLOW;
    }
    *out = total;
    return OTELK_OK;
}

static uint8_t* emit_status(uint8_t* p, uint8_t code, const char* msg, size_t msg_len)
{
    if (msg_len > 0)
        p = wr_ld_bytes(p, 2u, msg, msg_len);
    if (code != 0) {
        p = wr_tag(p, 3u, OTELK_WT_VARINT);
        p = wr_varint(p, code);
    }
    return p;
}

static otelk_err_t size_span(const otelk_span_t* sp, size_t* out)
{
    size_t total = 0;
    size_t fsz = 0;
    otelk_err_t rc;

    if (sp->kind > OTELK_SPAN_KIND_CONSUMER)
        return OTELK_ERR_INVAL;
    if (sp->name_len > 0 && !sp->name)
        return OTELK_ERR_INVAL;
    if (sp->nevents > 0 && !sp->events)
        return OTELK_ERR_INVAL;

    if (!ld_field_size(1u, 16u, &fsz) || !size_add(total, fsz, &total))
        return OTELK_ERR_OVERFLOW;
    if (!ld_field_size(2u, 8u, &fsz) || !size_add(total, fsz, &total))
        return OTELK_ERR_OVERFLOW;
    if (sp->has_parent) {
        if (!ld_field_size(4u, 8u, &fsz) || !size_add(total, fsz, &total))
            return OTELK_ERR_OVERFLOW;
    }
    if (sp->name_len > 0) {
        if (!ld_field_size(5u, sp->name_len, &fsz) || !size_add(total, fsz, &total))
            return OTELK_ERR_OVERFLOW;
    }
    if (sp->kind != 0) {
        if (!size_add(total, tag_size(6u, OTELK_WT_VARINT) + varint_size(sp->kind), &total))
            return OTELK_ERR_OVERFLOW;
    }
    if (sp->start_time_unix_nano != 0) {
        if (!size_add(total, tag_size(7u, OTELK_WT_FIXED64) + 8u, &total))
            return OTELK_ERR_OVERFLOW;
    }
    if (sp->end_time_unix_nano != 0) {
        if (!size_add(total, tag_size(8u, OTELK_WT_FIXED64) + 8u, &total))
            return OTELK_ERR_OVERFLOW;
    }
    rc = size_attrs_repeated(9u, sp->attrs, sp->nattrs, &fsz);
    if (rc != OTELK_OK)
        return rc;
    if (!size_add(total, fsz, &total))
        return OTELK_ERR_OVERFLOW;

    for (size_t i = 0; i < sp->nevents; i++) {
        size_t evsz = 0;
        rc = size_event(&sp->events[i], &evsz);
        if (rc != OTELK_OK)
            return rc;
        if (!ld_field_size(11u, evsz, &fsz) || !size_add(total, fsz, &total))
            return OTELK_ERR_OVERFLOW;
    }

    rc = size_status(sp->status_code, sp->status_msg, sp->status_msg_len, &fsz);
    if (rc != OTELK_OK)
        return rc;
    if (fsz > 0) {
        size_t sfsz = 0;
        if (!ld_field_size(15u, fsz, &sfsz) || !size_add(total, sfsz, &total))
            return OTELK_ERR_OVERFLOW;
    }

    *out = total;
    return OTELK_OK;
}

static uint8_t* emit_span(uint8_t* p, const otelk_span_t* sp)
{
    size_t stsz = 0;

    p = wr_ld_bytes(p, 1u, sp->trace_id, 16u);
    p = wr_ld_bytes(p, 2u, sp->span_id, 8u);
    if (sp->has_parent)
        p = wr_ld_bytes(p, 4u, sp->parent_span_id, 8u);
    if (sp->name_len > 0)
        p = wr_ld_bytes(p, 5u, sp->name, sp->name_len);
    if (sp->kind != 0) {
        p = wr_tag(p, 6u, OTELK_WT_VARINT);
        p = wr_varint(p, sp->kind);
    }
    if (sp->start_time_unix_nano != 0) {
        p = wr_tag(p, 7u, OTELK_WT_FIXED64);
        p = wr_fixed64(p, sp->start_time_unix_nano);
    }
    if (sp->end_time_unix_nano != 0) {
        p = wr_tag(p, 8u, OTELK_WT_FIXED64);
        p = wr_fixed64(p, sp->end_time_unix_nano);
    }
    p = emit_attrs_repeated(p, 9u, sp->attrs, sp->nattrs);
    for (size_t i = 0; i < sp->nevents; i++) {
        size_t evsz = 0;
        (void)size_event(&sp->events[i], &evsz);
        p = wr_ld_hdr(p, 11u, evsz);
        p = emit_event(p, &sp->events[i]);
    }
    (void)size_status(sp->status_code, sp->status_msg, sp->status_msg_len, &stsz);
    if (stsz > 0) {
        p = wr_ld_hdr(p, 15u, stsz);
        p = emit_status(p, sp->status_code, sp->status_msg, sp->status_msg_len);
    }
    return p;
}

otelk_err_t otelk_encode_otlp_traces(const otelk_attr_t* resource_attrs, size_t nres,
    const char* scope_name, const char* scope_version,
    const otelk_span_t* spans, size_t nspans, otelk_buf_t* out)
{
    size_t scope_name_len = scope_name ? strlen(scope_name) : 0u;
    size_t scope_ver_len = scope_version ? strlen(scope_version) : 0u;
    size_t res_sz = 0;
    size_t scope_sz = 0;
    size_t scope_spans_sz = 0;
    size_t res_spans_sz = 0;
    size_t total_sz = 0;
    size_t fsz = 0;
    otelk_err_t rc;
    uint8_t* p;

    if (!out)
        return OTELK_ERR_INVAL;
    if (nspans > 0 && !spans)
        return OTELK_ERR_INVAL;

    rc = size_attrs_repeated(1u, resource_attrs, nres, &res_sz);
    if (rc != OTELK_OK)
        return rc;
    rc = size_scope(scope_name_len, scope_ver_len, &scope_sz);
    if (rc != OTELK_OK)
        return rc;

    if (scope_sz > 0) {
        if (!ld_field_size(1u, scope_sz, &fsz) || !size_add(scope_spans_sz, fsz, &scope_spans_sz))
            return OTELK_ERR_OVERFLOW;
    }
    for (size_t i = 0; i < nspans; i++) {
        size_t spsz = 0;
        rc = size_span(&spans[i], &spsz);
        if (rc != OTELK_OK)
            return rc;
        if (!ld_field_size(2u, spsz, &fsz) || !size_add(scope_spans_sz, fsz, &scope_spans_sz))
            return OTELK_ERR_OVERFLOW;
    }

    if (res_sz > 0) {
        if (!ld_field_size(1u, res_sz, &fsz) || !size_add(res_spans_sz, fsz, &res_spans_sz))
            return OTELK_ERR_OVERFLOW;
    }
    if (!ld_field_size(2u, scope_spans_sz, &fsz) || !size_add(res_spans_sz, fsz, &res_spans_sz))
        return OTELK_ERR_OVERFLOW;
    if (!ld_field_size(1u, res_spans_sz, &total_sz))
        return OTELK_ERR_OVERFLOW;

    rc = otelk_buf_reserve(out, total_sz);
    if (rc != OTELK_OK)
        return rc;

    p = out->p + out->len;
    p = wr_ld_hdr(p, 1u, res_spans_sz);
    if (res_sz > 0) {
        p = wr_ld_hdr(p, 1u, res_sz);
        p = emit_attrs_repeated(p, 1u, resource_attrs, nres);
    }
    p = wr_ld_hdr(p, 2u, scope_spans_sz);
    if (scope_sz > 0) {
        p = wr_ld_hdr(p, 1u, scope_sz);
        p = emit_scope(p, scope_name, scope_name_len, scope_version, scope_ver_len);
    }
    for (size_t i = 0; i < nspans; i++) {
        size_t spsz = 0;
        (void)size_span(&spans[i], &spsz);
        p = wr_ld_hdr(p, 2u, spsz);
        p = emit_span(p, &spans[i]);
    }
    out->len = (size_t)(p - out->p);
    return OTELK_OK;
}

static otelk_err_t size_number_dp(const otelk_metric_t* m, size_t* out)
{
    size_t total = 0;
    size_t fsz = 0;
    otelk_err_t rc;

    if (m->start_time_unix_nano != 0) {
        if (!size_add(total, tag_size(2u, OTELK_WT_FIXED64) + 8u, &total))
            return OTELK_ERR_OVERFLOW;
    }
    if (m->time_unix_nano != 0) {
        if (!size_add(total, tag_size(3u, OTELK_WT_FIXED64) + 8u, &total))
            return OTELK_ERR_OVERFLOW;
    }
    if (!size_add(total, tag_size(4u, OTELK_WT_FIXED64) + 8u, &total))
        return OTELK_ERR_OVERFLOW;
    rc = size_attrs_repeated(7u, m->attrs, m->nattrs, &fsz);
    if (rc != OTELK_OK)
        return rc;
    if (!size_add(total, fsz, &total))
        return OTELK_ERR_OVERFLOW;
    *out = total;
    return OTELK_OK;
}

static uint8_t* emit_number_dp(uint8_t* p, const otelk_metric_t* m)
{
    if (m->start_time_unix_nano != 0) {
        p = wr_tag(p, 2u, OTELK_WT_FIXED64);
        p = wr_fixed64(p, m->start_time_unix_nano);
    }
    if (m->time_unix_nano != 0) {
        p = wr_tag(p, 3u, OTELK_WT_FIXED64);
        p = wr_fixed64(p, m->time_unix_nano);
    }
    p = wr_tag(p, 4u, OTELK_WT_FIXED64);
    p = wr_double(p, m->value);
    return emit_attrs_repeated(p, 7u, m->attrs, m->nattrs);
}

static otelk_err_t size_hist_dp(const otelk_metric_t* m, size_t* out)
{
    size_t total = 0;
    size_t fsz = 0;
    otelk_err_t rc;

    if (m->ncounts > 0 && !m->counts)
        return OTELK_ERR_INVAL;
    if (m->nbounds > 0 && !m->bounds)
        return OTELK_ERR_INVAL;
    if (m->ncounts > SIZE_MAX / 8u || m->nbounds > SIZE_MAX / 8u)
        return OTELK_ERR_OVERFLOW;

    if (m->start_time_unix_nano != 0) {
        if (!size_add(total, tag_size(2u, OTELK_WT_FIXED64) + 8u, &total))
            return OTELK_ERR_OVERFLOW;
    }
    if (m->time_unix_nano != 0) {
        if (!size_add(total, tag_size(3u, OTELK_WT_FIXED64) + 8u, &total))
            return OTELK_ERR_OVERFLOW;
    }
    if (m->count != 0) {
        if (!size_add(total, tag_size(4u, OTELK_WT_FIXED64) + 8u, &total))
            return OTELK_ERR_OVERFLOW;
    }
    if (!size_add(total, tag_size(5u, OTELK_WT_FIXED64) + 8u, &total))
        return OTELK_ERR_OVERFLOW;
    if (m->ncounts > 0) {
        if (!ld_field_size(6u, m->ncounts * 8u, &fsz) || !size_add(total, fsz, &total))
            return OTELK_ERR_OVERFLOW;
    }
    if (m->nbounds > 0) {
        if (!ld_field_size(7u, m->nbounds * 8u, &fsz) || !size_add(total, fsz, &total))
            return OTELK_ERR_OVERFLOW;
    }
    rc = size_attrs_repeated(9u, m->attrs, m->nattrs, &fsz);
    if (rc != OTELK_OK)
        return rc;
    if (!size_add(total, fsz, &total))
        return OTELK_ERR_OVERFLOW;
    *out = total;
    return OTELK_OK;
}

static uint8_t* emit_hist_dp(uint8_t* p, const otelk_metric_t* m)
{
    if (m->start_time_unix_nano != 0) {
        p = wr_tag(p, 2u, OTELK_WT_FIXED64);
        p = wr_fixed64(p, m->start_time_unix_nano);
    }
    if (m->time_unix_nano != 0) {
        p = wr_tag(p, 3u, OTELK_WT_FIXED64);
        p = wr_fixed64(p, m->time_unix_nano);
    }
    if (m->count != 0) {
        p = wr_tag(p, 4u, OTELK_WT_FIXED64);
        p = wr_fixed64(p, m->count);
    }
    p = wr_tag(p, 5u, OTELK_WT_FIXED64);
    p = wr_double(p, m->sum);
    if (m->ncounts > 0) {
        p = wr_ld_hdr(p, 6u, m->ncounts * 8u);
        for (size_t i = 0; i < m->ncounts; i++)
            p = wr_fixed64(p, m->counts[i]);
    }
    if (m->nbounds > 0) {
        p = wr_ld_hdr(p, 7u, m->nbounds * 8u);
        for (size_t i = 0; i < m->nbounds; i++)
            p = wr_double(p, m->bounds[i]);
    }
    return emit_attrs_repeated(p, 9u, m->attrs, m->nattrs);
}

static otelk_err_t size_metric(const otelk_metric_t* m, size_t* out)
{
    size_t total = 0;
    size_t fsz = 0;
    size_t dpsz = 0;
    size_t data_sz = 0;
    otelk_err_t rc;

    if (m->name_len > 0 && !m->name)
        return OTELK_ERR_INVAL;
    if (m->description_len > 0 && !m->description)
        return OTELK_ERR_INVAL;
    if (m->unit_len > 0 && !m->unit)
        return OTELK_ERR_INVAL;

    if (m->name_len > 0) {
        if (!ld_field_size(1u, m->name_len, &fsz) || !size_add(total, fsz, &total))
            return OTELK_ERR_OVERFLOW;
    }
    if (m->description_len > 0) {
        if (!ld_field_size(2u, m->description_len, &fsz) || !size_add(total, fsz, &total))
            return OTELK_ERR_OVERFLOW;
    }
    if (m->unit_len > 0) {
        if (!ld_field_size(3u, m->unit_len, &fsz) || !size_add(total, fsz, &total))
            return OTELK_ERR_OVERFLOW;
    }

    switch (m->kind) {
    case OTELK_METRIC_GAUGE:
        rc = size_number_dp(m, &dpsz);
        if (rc != OTELK_OK)
            return rc;
        if (!ld_field_size(1u, dpsz, &data_sz) || !ld_field_size(5u, data_sz, &fsz) ||
            !size_add(total, fsz, &total))
            return OTELK_ERR_OVERFLOW;
        break;
    case OTELK_METRIC_SUM:
        rc = size_number_dp(m, &dpsz);
        if (rc != OTELK_OK)
            return rc;
        if (!ld_field_size(1u, dpsz, &data_sz))
            return OTELK_ERR_OVERFLOW;
        if (!size_add(data_sz, tag_size(2u, OTELK_WT_VARINT) + 1u, &data_sz))
            return OTELK_ERR_OVERFLOW;
        if (m->is_monotonic) {
            if (!size_add(data_sz, tag_size(3u, OTELK_WT_VARINT) + 1u, &data_sz))
                return OTELK_ERR_OVERFLOW;
        }
        if (!ld_field_size(7u, data_sz, &fsz) || !size_add(total, fsz, &total))
            return OTELK_ERR_OVERFLOW;
        break;
    case OTELK_METRIC_HISTOGRAM:
        rc = size_hist_dp(m, &dpsz);
        if (rc != OTELK_OK)
            return rc;
        if (!ld_field_size(1u, dpsz, &data_sz))
            return OTELK_ERR_OVERFLOW;
        if (!size_add(data_sz, tag_size(2u, OTELK_WT_VARINT) + 1u, &data_sz))
            return OTELK_ERR_OVERFLOW;
        if (!ld_field_size(9u, data_sz, &fsz) || !size_add(total, fsz, &total))
            return OTELK_ERR_OVERFLOW;
        break;
    default:
        return OTELK_ERR_INVAL;
    }

    *out = total;
    return OTELK_OK;
}

static uint8_t* emit_metric(uint8_t* p, const otelk_metric_t* m)
{
    size_t dpsz = 0;
    size_t data_sz = 0;

    if (m->name_len > 0)
        p = wr_ld_bytes(p, 1u, m->name, m->name_len);
    if (m->description_len > 0)
        p = wr_ld_bytes(p, 2u, m->description, m->description_len);
    if (m->unit_len > 0)
        p = wr_ld_bytes(p, 3u, m->unit, m->unit_len);

    switch (m->kind) {
    case OTELK_METRIC_GAUGE:
        (void)size_number_dp(m, &dpsz);
        (void)ld_field_size(1u, dpsz, &data_sz);
        p = wr_ld_hdr(p, 5u, data_sz);
        p = wr_ld_hdr(p, 1u, dpsz);
        return emit_number_dp(p, m);
    case OTELK_METRIC_SUM:
        (void)size_number_dp(m, &dpsz);
        (void)ld_field_size(1u, dpsz, &data_sz);
        data_sz += tag_size(2u, OTELK_WT_VARINT) + 1u;
        if (m->is_monotonic)
            data_sz += tag_size(3u, OTELK_WT_VARINT) + 1u;
        p = wr_ld_hdr(p, 7u, data_sz);
        p = wr_ld_hdr(p, 1u, dpsz);
        p = emit_number_dp(p, m);
        p = wr_tag(p, 2u, OTELK_WT_VARINT);
        p = wr_u8(p, OTELK_AGG_TEMPORALITY_CUMULATIVE);
        if (m->is_monotonic) {
            p = wr_tag(p, 3u, OTELK_WT_VARINT);
            p = wr_u8(p, 1u);
        }
        return p;
    case OTELK_METRIC_HISTOGRAM:
        (void)size_hist_dp(m, &dpsz);
        (void)ld_field_size(1u, dpsz, &data_sz);
        data_sz += tag_size(2u, OTELK_WT_VARINT) + 1u;
        p = wr_ld_hdr(p, 9u, data_sz);
        p = wr_ld_hdr(p, 1u, dpsz);
        p = emit_hist_dp(p, m);
        p = wr_tag(p, 2u, OTELK_WT_VARINT);
        return wr_u8(p, OTELK_AGG_TEMPORALITY_CUMULATIVE);
    default:
        return p;
    }
}

otelk_err_t otelk_encode_otlp_metrics(const otelk_attr_t* resource_attrs, size_t nres,
    const char* scope_name, const char* scope_version,
    const otelk_metric_t* metrics, size_t nmetrics, otelk_buf_t* out)
{
    size_t scope_name_len = scope_name ? strlen(scope_name) : 0u;
    size_t scope_ver_len = scope_version ? strlen(scope_version) : 0u;
    size_t res_sz = 0;
    size_t scope_sz = 0;
    size_t scope_metrics_sz = 0;
    size_t res_metrics_sz = 0;
    size_t total_sz = 0;
    size_t fsz = 0;
    otelk_err_t rc;
    uint8_t* p;

    if (!out)
        return OTELK_ERR_INVAL;
    if (nmetrics > 0 && !metrics)
        return OTELK_ERR_INVAL;

    rc = size_attrs_repeated(1u, resource_attrs, nres, &res_sz);
    if (rc != OTELK_OK)
        return rc;
    rc = size_scope(scope_name_len, scope_ver_len, &scope_sz);
    if (rc != OTELK_OK)
        return rc;

    if (scope_sz > 0) {
        if (!ld_field_size(1u, scope_sz, &fsz) || !size_add(scope_metrics_sz, fsz, &scope_metrics_sz))
            return OTELK_ERR_OVERFLOW;
    }
    for (size_t i = 0; i < nmetrics; i++) {
        size_t msz = 0;
        rc = size_metric(&metrics[i], &msz);
        if (rc != OTELK_OK)
            return rc;
        if (!ld_field_size(2u, msz, &fsz) || !size_add(scope_metrics_sz, fsz, &scope_metrics_sz))
            return OTELK_ERR_OVERFLOW;
    }

    if (res_sz > 0) {
        if (!ld_field_size(1u, res_sz, &fsz) || !size_add(res_metrics_sz, fsz, &res_metrics_sz))
            return OTELK_ERR_OVERFLOW;
    }
    if (!ld_field_size(2u, scope_metrics_sz, &fsz) || !size_add(res_metrics_sz, fsz, &res_metrics_sz))
        return OTELK_ERR_OVERFLOW;
    if (!ld_field_size(1u, res_metrics_sz, &total_sz))
        return OTELK_ERR_OVERFLOW;

    rc = otelk_buf_reserve(out, total_sz);
    if (rc != OTELK_OK)
        return rc;

    p = out->p + out->len;
    p = wr_ld_hdr(p, 1u, res_metrics_sz);
    if (res_sz > 0) {
        p = wr_ld_hdr(p, 1u, res_sz);
        p = emit_attrs_repeated(p, 1u, resource_attrs, nres);
    }
    p = wr_ld_hdr(p, 2u, scope_metrics_sz);
    if (scope_sz > 0) {
        p = wr_ld_hdr(p, 1u, scope_sz);
        p = emit_scope(p, scope_name, scope_name_len, scope_version, scope_ver_len);
    }
    for (size_t i = 0; i < nmetrics; i++) {
        size_t msz = 0;
        (void)size_metric(&metrics[i], &msz);
        p = wr_ld_hdr(p, 2u, msz);
        p = emit_metric(p, &metrics[i]);
    }
    out->len = (size_t)(p - out->p);
    return OTELK_OK;
}

static int bytes_nonzero(const uint8_t* p, size_t n)
{
    uint8_t acc = 0;
    for (size_t i = 0; i < n; i++)
        acc |= p[i];
    return acc != 0;
}

static otelk_err_t size_log_record(const otelk_log_t* lr, size_t* out)
{
    size_t total = 0;
    size_t fsz = 0;
    otelk_err_t rc;

    if (lr->severity_number > 24u)
        return OTELK_ERR_INVAL;
    if (lr->severity_text_len > 0 && !lr->severity_text)
        return OTELK_ERR_INVAL;
    if (lr->body_len > 0 && !lr->body)
        return OTELK_ERR_INVAL;

    if (lr->time_unix_nano != 0) {
        if (!size_add(total, tag_size(1u, OTELK_WT_FIXED64) + 8u, &total))
            return OTELK_ERR_OVERFLOW;
    }
    if (lr->severity_number != 0) {
        if (!size_add(total, tag_size(2u, OTELK_WT_VARINT) + varint_size(lr->severity_number), &total))
            return OTELK_ERR_OVERFLOW;
    }
    if (lr->severity_text_len > 0) {
        if (!ld_field_size(3u, lr->severity_text_len, &fsz) || !size_add(total, fsz, &total))
            return OTELK_ERR_OVERFLOW;
    }
    if (lr->body_len > 0) {
        size_t bsz = 0;
        if (!ld_field_size(1u, lr->body_len, &bsz) ||
            !ld_field_size(5u, bsz, &fsz) ||
            !size_add(total, fsz, &total))
            return OTELK_ERR_OVERFLOW;
    }
    rc = size_attrs_repeated(6u, lr->attrs, lr->nattrs, &fsz);
    if (rc != OTELK_OK)
        return rc;
    if (!size_add(total, fsz, &total))
        return OTELK_ERR_OVERFLOW;

    if (lr->has_trace) {
        if (lr->trace_flags != 0) {
            if (!size_add(total, tag_size(8u, OTELK_WT_FIXED32) + 4u, &total))
                return OTELK_ERR_OVERFLOW;
        }
        if (bytes_nonzero(lr->trace_id, 16u)) {
            if (!ld_field_size(9u, 16u, &fsz) || !size_add(total, fsz, &total))
                return OTELK_ERR_OVERFLOW;
        }
        if (bytes_nonzero(lr->span_id, 8u)) {
            if (!ld_field_size(10u, 8u, &fsz) || !size_add(total, fsz, &total))
                return OTELK_ERR_OVERFLOW;
        }
    }

    *out = total;
    return OTELK_OK;
}

static uint8_t* emit_log_record(uint8_t* p, const otelk_log_t* lr)
{
    if (lr->time_unix_nano != 0) {
        p = wr_tag(p, 1u, OTELK_WT_FIXED64);
        p = wr_fixed64(p, lr->time_unix_nano);
    }
    if (lr->severity_number != 0) {
        p = wr_tag(p, 2u, OTELK_WT_VARINT);
        p = wr_varint(p, lr->severity_number);
    }
    if (lr->severity_text_len > 0)
        p = wr_ld_bytes(p, 3u, lr->severity_text, lr->severity_text_len);
    if (lr->body_len > 0) {
        size_t bsz = 0;
        (void)ld_field_size(1u, lr->body_len, &bsz);
        p = wr_ld_hdr(p, 5u, bsz);
        p = wr_ld_bytes(p, 1u, lr->body, lr->body_len);
    }
    p = emit_attrs_repeated(p, 6u, lr->attrs, lr->nattrs);
    if (lr->has_trace) {
        if (lr->trace_flags != 0) {
            p = wr_tag(p, 8u, OTELK_WT_FIXED32);
            p = wr_fixed32(p, (uint32_t)lr->trace_flags);
        }
        if (bytes_nonzero(lr->trace_id, 16u))
            p = wr_ld_bytes(p, 9u, lr->trace_id, 16u);
        if (bytes_nonzero(lr->span_id, 8u))
            p = wr_ld_bytes(p, 10u, lr->span_id, 8u);
    }
    return p;
}

otelk_err_t otelk_encode_otlp_logs(const otelk_attr_t* resource_attrs, size_t nres,
    const char* scope_name, const char* scope_version,
    const otelk_log_t* logs, size_t nlogs, otelk_buf_t* out)
{
    size_t scope_name_len = scope_name ? strlen(scope_name) : 0u;
    size_t scope_ver_len = scope_version ? strlen(scope_version) : 0u;
    size_t res_sz = 0;
    size_t scope_sz = 0;
    size_t scope_logs_sz = 0;
    size_t res_logs_sz = 0;
    size_t total_sz = 0;
    size_t fsz = 0;
    otelk_err_t rc;
    uint8_t* p;

    if (!out)
        return OTELK_ERR_INVAL;
    if (nlogs > 0 && !logs)
        return OTELK_ERR_INVAL;

    rc = size_attrs_repeated(1u, resource_attrs, nres, &res_sz);
    if (rc != OTELK_OK)
        return rc;
    rc = size_scope(scope_name_len, scope_ver_len, &scope_sz);
    if (rc != OTELK_OK)
        return rc;

    if (scope_sz > 0) {
        if (!ld_field_size(1u, scope_sz, &fsz) || !size_add(scope_logs_sz, fsz, &scope_logs_sz))
            return OTELK_ERR_OVERFLOW;
    }
    for (size_t i = 0; i < nlogs; i++) {
        size_t lsz = 0;
        rc = size_log_record(&logs[i], &lsz);
        if (rc != OTELK_OK)
            return rc;
        if (!ld_field_size(2u, lsz, &fsz) || !size_add(scope_logs_sz, fsz, &scope_logs_sz))
            return OTELK_ERR_OVERFLOW;
    }

    if (res_sz > 0) {
        if (!ld_field_size(1u, res_sz, &fsz) || !size_add(res_logs_sz, fsz, &res_logs_sz))
            return OTELK_ERR_OVERFLOW;
    }
    if (!ld_field_size(2u, scope_logs_sz, &fsz) || !size_add(res_logs_sz, fsz, &res_logs_sz))
        return OTELK_ERR_OVERFLOW;
    if (!ld_field_size(1u, res_logs_sz, &total_sz))
        return OTELK_ERR_OVERFLOW;

    rc = otelk_buf_reserve(out, total_sz);
    if (rc != OTELK_OK)
        return rc;

    p = out->p + out->len;
    p = wr_ld_hdr(p, 1u, res_logs_sz);
    if (res_sz > 0) {
        p = wr_ld_hdr(p, 1u, res_sz);
        p = emit_attrs_repeated(p, 1u, resource_attrs, nres);
    }
    p = wr_ld_hdr(p, 2u, scope_logs_sz);
    if (scope_sz > 0) {
        p = wr_ld_hdr(p, 1u, scope_sz);
        p = emit_scope(p, scope_name, scope_name_len, scope_version, scope_ver_len);
    }
    for (size_t i = 0; i < nlogs; i++) {
        size_t lsz = 0;
        (void)size_log_record(&logs[i], &lsz);
        p = wr_ld_hdr(p, 2u, lsz);
        p = emit_log_record(p, &logs[i]);
    }
    out->len = (size_t)(p - out->p);
    return OTELK_OK;
}
