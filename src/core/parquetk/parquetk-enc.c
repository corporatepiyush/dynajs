#include "parquetk.h"

#include <string.h>

#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
#define PARQUETK_BIG_ENDIAN 1
#else
#define PARQUETK_BIG_ENDIAN 0
#endif

#if PARQUETK_BIG_ENDIAN
static uint32_t load_u32_le(const uint8_t* p)
{
    uint32_t v;
    memcpy(&v, p, 4u);
    return __builtin_bswap32(v);
}

static uint64_t load_u64_le(const uint8_t* p)
{
    uint64_t v;
    memcpy(&v, p, 8u);
    return __builtin_bswap64(v);
}
#endif

static void pack_group8(const uint32_t vals[8], unsigned bw, uint8_t* dst)
{
    uint64_t acc = 0;
    unsigned bits = 0;
    size_t out_idx = 0;
    uint32_t mask = (bw == 32u) ? 0xffffffffu : ((1u << bw) - 1u);
    unsigned i;

    for (i = 0; i < 8u; i++) {
        acc |= ((uint64_t)(vals[i] & mask)) << bits;
        bits += bw;
        while (bits >= 8u) {
            dst[out_idx++] = (uint8_t)(acc & 0xffu);
            acc >>= 8;
            bits -= 8u;
        }
    }
}

static void unpack_group8(const uint8_t* src, unsigned bw, uint32_t out[8])
{
    uint64_t acc = 0;
    unsigned bits = 0;
    size_t in_idx = 0;
    uint32_t mask = (bw == 32u) ? 0xffffffffu : ((1u << bw) - 1u);
    unsigned i;

    for (i = 0; i < 8u; i++) {
        while (bits < bw) {
            acc |= ((uint64_t)src[in_idx++]) << bits;
            bits += 8u;
        }
        out[i] = (uint32_t)(acc & mask);
        acc >>= bw;
        bits -= bw;
    }
}

static parquetk_err_t emit_varint(parquetk_buf_t* out, uint64_t u)
{
    uint8_t tmp[10];
    size_t n = 0;
    parquetk_err_t err = parquetk_varint_enc(u, tmp, &n);
    if (err != PARQUETK_OK)
        return err;
    return parquetk_buf_put_bytes(out, tmp, n);
}

static parquetk_err_t flush_bitpacked(const uint32_t* vals, size_t start, size_t nvals,
    unsigned bw, parquetk_buf_t* out)
{
    size_t ngroups = (nvals + 7u) / 8u;
    size_t g;
    parquetk_err_t err;

    err = emit_varint(out, ((uint64_t)ngroups << 1) | 1u);
    if (err != PARQUETK_OK)
        return err;
    err = parquetk_buf_reserve(out, ngroups * (size_t)bw);
    if (err != PARQUETK_OK)
        return err;
    for (g = 0; g < ngroups; g++) {
        uint32_t grp[8];
        size_t base = start + g * 8u;
        size_t rem = (base < start + nvals) ? (start + nvals - base) : 0;
        if (rem >= 8u) {
            memcpy(grp, vals + base, 8u * sizeof(uint32_t));
        } else {
            memset(grp, 0, sizeof(grp));
            if (rem > 0)
                memcpy(grp, vals + base, rem * sizeof(uint32_t));
        }
        pack_group8(grp, bw, out->p + out->len);
        out->len += (size_t)bw;
    }
    return PARQUETK_OK;
}

parquetk_err_t parquetk_rle_encode(const uint32_t* vals, size_t count, unsigned bit_width,
    parquetk_buf_t* out)
{
    size_t i = 0;
    unsigned byte_width;

    if (!out || bit_width > 32u)
        return PARQUETK_ERR_INVAL;
    if (count == 0 || bit_width == 0)
        return PARQUETK_OK;
    if (!vals)
        return PARQUETK_ERR_INVAL;

    byte_width = (bit_width + 7u) / 8u;

    while (i < count) {
        size_t run = 1u;
        while (i + run < count && vals[i + run] == vals[i])
            run++;

        if (run >= 8u) {
            uint32_t v = vals[i];
            uint8_t le[4];
            parquetk_err_t err = emit_varint(out, (uint64_t)run << 1);
            if (err != PARQUETK_OK)
                return err;
            le[0] = (uint8_t)(v & 0xffu);
            le[1] = (uint8_t)((v >> 8) & 0xffu);
            le[2] = (uint8_t)((v >> 16) & 0xffu);
            le[3] = (uint8_t)((v >> 24) & 0xffu);
            err = parquetk_buf_put_bytes(out, le, byte_width);
            if (err != PARQUETK_OK)
                return err;
            i += run;
        } else {
            size_t bp_start = i;
            size_t bp_len = 0;
            while (i + bp_len < count) {
                size_t r = 1u;
                while (i + bp_len + r < count && vals[i + bp_len + r] == vals[i + bp_len])
                    r++;
                if (r >= 8u && (bp_len % 8u) == 0)
                    break;
                bp_len++;
                if (bp_len == 504u)
                    break;
            }
            {
                parquetk_err_t err = flush_bitpacked(vals, bp_start, bp_len, bit_width, out);
                if (err != PARQUETK_OK)
                    return err;
            }
            i += bp_len;
        }
    }
    return PARQUETK_OK;
}

parquetk_err_t parquetk_rle_decode(const uint8_t* data, size_t len, unsigned bit_width,
    uint32_t* out, size_t count, size_t* consumed)
{
    size_t pos = 0;
    size_t written = 0;
    uint32_t mask;
    unsigned byte_width;

    if (bit_width > 32u || (count > 0 && !out))
        return PARQUETK_ERR_INVAL;
    if (count == 0) {
        if (consumed)
            *consumed = 0;
        return PARQUETK_OK;
    }
    if (bit_width == 0) {
        memset(out, 0, count * sizeof(uint32_t));
        if (consumed)
            *consumed = 0;
        return PARQUETK_OK;
    }
    if (!data)
        return PARQUETK_ERR_INVAL;

    mask = (bit_width == 32u) ? 0xffffffffu : ((1u << bit_width) - 1u);
    byte_width = (bit_width + 7u) / 8u;

    while (written < count) {
        uint64_t hdr = 0;
        size_t n = 0;
        parquetk_err_t err;

        if (pos >= len)
            return PARQUETK_ERR_PROTO;
        err = parquetk_varint_dec(data + pos, len - pos, &hdr, &n);
        if (err != PARQUETK_OK)
            return err;
        pos += n;

        if ((hdr & 1u) == 0) {
            uint64_t run_len = hdr >> 1;
            uint32_t val = 0;
            unsigned b;
            size_t j;

            if (run_len == 0 || run_len > (uint64_t)(count - written))
                return PARQUETK_ERR_PROTO;
            if (len - pos < byte_width)
                return PARQUETK_ERR_PROTO;
            for (b = 0; b < byte_width; b++)
                val |= ((uint32_t)data[pos + b]) << (b * 8u);
            pos += byte_width;
            val &= mask;
            for (j = 0; j < (size_t)run_len; j++)
                out[written + j] = val;
            written += (size_t)run_len;
        } else {
            uint64_t ngroups = hdr >> 1;
            size_t g;

            if (ngroups == 0)
                return PARQUETK_ERR_PROTO;
            if (ngroups > (uint64_t)((len - pos) / (size_t)bit_width))
                return PARQUETK_ERR_PROTO;

            // Spec allows trailing padding groups in bit-packed runs (e.g. DuckDB SIMD blocks).
            for (g = 0; g < (size_t)ngroups; g++) {
                uint32_t grp[8];
                size_t rem = count - written;
                size_t take;
                if (rem == 0) {
                    pos += ((size_t)ngroups - g) * (size_t)bit_width;
                    break;
                }
                take = rem < 8u ? rem : 8u;
                unpack_group8(data + pos, bit_width, grp);
                pos += (size_t)bit_width;
                memcpy(out + written, grp, take * sizeof(uint32_t));
                written += take;
            }
        }
    }

    if (consumed)
        *consumed = pos;
    return PARQUETK_OK;
}

parquetk_err_t parquetk_plain_encode_bool(const uint8_t* vals, size_t count, parquetk_buf_t* out)
{
    size_t nbytes, i;
    parquetk_err_t err;
    uint8_t* dst;

    if (!out || (count > 0 && !vals))
        return PARQUETK_ERR_INVAL;
    if (count == 0)
        return PARQUETK_OK;
    nbytes = (count + 7u) / 8u;
    err = parquetk_buf_reserve(out, nbytes);
    if (err != PARQUETK_OK)
        return err;
    dst = out->p + out->len;
    memset(dst, 0, nbytes);
    for (i = 0; i < count; i++) {
        if (vals[i])
            dst[i >> 3] |= (uint8_t)(1u << (i & 7u));
    }
    out->len += nbytes;
    return PARQUETK_OK;
}

parquetk_err_t parquetk_plain_decode_bool(const uint8_t* data, size_t len,
    uint8_t* out, size_t count, size_t* consumed)
{
    size_t nbytes, i;

    if ((count > 0 && (!data || !out)))
        return PARQUETK_ERR_INVAL;
    nbytes = (count + 7u) / 8u;
    if (len < nbytes)
        return PARQUETK_ERR_PROTO;
    for (i = 0; i < count; i++)
        out[i] = (uint8_t)((data[i >> 3] >> (i & 7u)) & 1u);
    if (consumed)
        *consumed = nbytes;
    return PARQUETK_OK;
}

parquetk_err_t parquetk_plain_encode_i32(const int32_t* vals, size_t count, parquetk_buf_t* out)
{
    size_t nbytes;
    parquetk_err_t err;

    if (!out || (count > 0 && !vals))
        return PARQUETK_ERR_INVAL;
    if (count == 0)
        return PARQUETK_OK;
    if (count > SIZE_MAX / 4u)
        return PARQUETK_ERR_OVERFLOW;
    nbytes = count * 4u;
    err = parquetk_buf_reserve(out, nbytes);
    if (err != PARQUETK_OK)
        return err;
#if PARQUETK_BIG_ENDIAN
    {
        size_t i;
        for (i = 0; i < count; i++)
            (void)parquetk_buf_put_u32_le(out, (uint32_t)vals[i]);
    }
#else
    memcpy(out->p + out->len, vals, nbytes);
    out->len += nbytes;
#endif
    return PARQUETK_OK;
}

parquetk_err_t parquetk_plain_decode_i32(const uint8_t* data, size_t len,
    int32_t* out, size_t count, size_t* consumed)
{
    size_t nbytes;

    if (count > 0 && (!data || !out))
        return PARQUETK_ERR_INVAL;
    if (count > SIZE_MAX / 4u)
        return PARQUETK_ERR_OVERFLOW;
    nbytes = count * 4u;
    if (len < nbytes)
        return PARQUETK_ERR_PROTO;
#if PARQUETK_BIG_ENDIAN
    {
        size_t i;
        for (i = 0; i < count; i++)
            out[i] = (int32_t)load_u32_le(data + i * 4u);
    }
#else
    if (nbytes > 0)
        memcpy(out, data, nbytes);
#endif
    if (consumed)
        *consumed = nbytes;
    return PARQUETK_OK;
}

parquetk_err_t parquetk_plain_encode_i64(const int64_t* vals, size_t count, parquetk_buf_t* out)
{
    size_t nbytes;
    parquetk_err_t err;

    if (!out || (count > 0 && !vals))
        return PARQUETK_ERR_INVAL;
    if (count == 0)
        return PARQUETK_OK;
    if (count > SIZE_MAX / 8u)
        return PARQUETK_ERR_OVERFLOW;
    nbytes = count * 8u;
    err = parquetk_buf_reserve(out, nbytes);
    if (err != PARQUETK_OK)
        return err;
#if PARQUETK_BIG_ENDIAN
    {
        size_t i;
        for (i = 0; i < count; i++)
            (void)parquetk_buf_put_u64_le(out, (uint64_t)vals[i]);
    }
#else
    memcpy(out->p + out->len, vals, nbytes);
    out->len += nbytes;
#endif
    return PARQUETK_OK;
}

parquetk_err_t parquetk_plain_decode_i64(const uint8_t* data, size_t len,
    int64_t* out, size_t count, size_t* consumed)
{
    size_t nbytes;

    if (count > 0 && (!data || !out))
        return PARQUETK_ERR_INVAL;
    if (count > SIZE_MAX / 8u)
        return PARQUETK_ERR_OVERFLOW;
    nbytes = count * 8u;
    if (len < nbytes)
        return PARQUETK_ERR_PROTO;
#if PARQUETK_BIG_ENDIAN
    {
        size_t i;
        for (i = 0; i < count; i++)
            out[i] = (int64_t)load_u64_le(data + i * 8u);
    }
#else
    if (nbytes > 0)
        memcpy(out, data, nbytes);
#endif
    if (consumed)
        *consumed = nbytes;
    return PARQUETK_OK;
}

parquetk_err_t parquetk_plain_encode_f32(const float* vals, size_t count, parquetk_buf_t* out)
{
    size_t nbytes;
    parquetk_err_t err;

    if (!out || (count > 0 && !vals))
        return PARQUETK_ERR_INVAL;
    if (count == 0)
        return PARQUETK_OK;
    if (count > SIZE_MAX / 4u)
        return PARQUETK_ERR_OVERFLOW;
    nbytes = count * 4u;
    err = parquetk_buf_reserve(out, nbytes);
    if (err != PARQUETK_OK)
        return err;
#if PARQUETK_BIG_ENDIAN
    {
        size_t i;
        for (i = 0; i < count; i++) {
            uint32_t u;
            memcpy(&u, &vals[i], 4u);
            (void)parquetk_buf_put_u32_le(out, u);
        }
    }
#else
    memcpy(out->p + out->len, vals, nbytes);
    out->len += nbytes;
#endif
    return PARQUETK_OK;
}

parquetk_err_t parquetk_plain_decode_f32(const uint8_t* data, size_t len,
    float* out, size_t count, size_t* consumed)
{
    size_t nbytes;

    if (count > 0 && (!data || !out))
        return PARQUETK_ERR_INVAL;
    if (count > SIZE_MAX / 4u)
        return PARQUETK_ERR_OVERFLOW;
    nbytes = count * 4u;
    if (len < nbytes)
        return PARQUETK_ERR_PROTO;
#if PARQUETK_BIG_ENDIAN
    {
        size_t i;
        for (i = 0; i < count; i++) {
            uint32_t u = load_u32_le(data + i * 4u);
            memcpy(&out[i], &u, 4u);
        }
    }
#else
    if (nbytes > 0)
        memcpy(out, data, nbytes);
#endif
    if (consumed)
        *consumed = nbytes;
    return PARQUETK_OK;
}

parquetk_err_t parquetk_plain_encode_f64(const double* vals, size_t count, parquetk_buf_t* out)
{
    size_t nbytes;
    parquetk_err_t err;

    if (!out || (count > 0 && !vals))
        return PARQUETK_ERR_INVAL;
    if (count == 0)
        return PARQUETK_OK;
    if (count > SIZE_MAX / 8u)
        return PARQUETK_ERR_OVERFLOW;
    nbytes = count * 8u;
    err = parquetk_buf_reserve(out, nbytes);
    if (err != PARQUETK_OK)
        return err;
#if PARQUETK_BIG_ENDIAN
    {
        size_t i;
        for (i = 0; i < count; i++) {
            uint64_t u;
            memcpy(&u, &vals[i], 8u);
            (void)parquetk_buf_put_u64_le(out, u);
        }
    }
#else
    memcpy(out->p + out->len, vals, nbytes);
    out->len += nbytes;
#endif
    return PARQUETK_OK;
}

parquetk_err_t parquetk_plain_decode_f64(const uint8_t* data, size_t len,
    double* out, size_t count, size_t* consumed)
{
    size_t nbytes;

    if (count > 0 && (!data || !out))
        return PARQUETK_ERR_INVAL;
    if (count > SIZE_MAX / 8u)
        return PARQUETK_ERR_OVERFLOW;
    nbytes = count * 8u;
    if (len < nbytes)
        return PARQUETK_ERR_PROTO;
#if PARQUETK_BIG_ENDIAN
    {
        size_t i;
        for (i = 0; i < count; i++) {
            uint64_t u = load_u64_le(data + i * 8u);
            memcpy(&out[i], &u, 8u);
        }
    }
#else
    if (nbytes > 0)
        memcpy(out, data, nbytes);
#endif
    if (consumed)
        *consumed = nbytes;
    return PARQUETK_OK;
}

parquetk_err_t parquetk_plain_encode_fixed(const uint8_t* vals, size_t count, uint32_t fixed_len,
    parquetk_buf_t* out)
{
    size_t nbytes;
    if (!out || fixed_len == 0 || (count > 0 && !vals))
        return PARQUETK_ERR_INVAL;
    if (count == 0)
        return PARQUETK_OK;
    if (count > SIZE_MAX / (size_t)fixed_len)
        return PARQUETK_ERR_OVERFLOW;
    nbytes = count * (size_t)fixed_len;
    return parquetk_buf_put_bytes(out, vals, nbytes);
}

parquetk_err_t parquetk_plain_decode_fixed(const uint8_t* data, size_t len, uint32_t fixed_len,
    uint8_t* out, size_t count, size_t* consumed)
{
    size_t nbytes;
    if (fixed_len == 0 || (count > 0 && (!data || !out)))
        return PARQUETK_ERR_INVAL;
    if (count > SIZE_MAX / (size_t)fixed_len)
        return PARQUETK_ERR_OVERFLOW;
    nbytes = count * (size_t)fixed_len;
    if (len < nbytes)
        return PARQUETK_ERR_PROTO;
    if (nbytes > 0)
        memcpy(out, data, nbytes);
    if (consumed)
        *consumed = nbytes;
    return PARQUETK_OK;
}

parquetk_err_t parquetk_plain_encode_byte_array(const uint32_t* offsets, const uint8_t* bytes,
    size_t count, parquetk_buf_t* out)
{
    size_t i;
    parquetk_err_t err;

    if (!out || (count > 0 && !offsets))
        return PARQUETK_ERR_INVAL;
    for (i = 0; i < count; i++) {
        uint32_t s = offsets[i];
        uint32_t e = offsets[i + 1u];
        uint32_t slen;
        if (e < s)
            return PARQUETK_ERR_INVAL;
        slen = e - s;
        err = parquetk_buf_put_u32_le(out, slen);
        if (err != PARQUETK_OK)
            return err;
        if (slen > 0) {
            if (!bytes)
                return PARQUETK_ERR_INVAL;
            err = parquetk_buf_put_bytes(out, bytes + s, slen);
            if (err != PARQUETK_OK)
                return err;
        }
    }
    return PARQUETK_OK;
}

static uint64_t read_bits_u64(const uint8_t* p, size_t bit_offset, unsigned bw)
{
    uint64_t v = 0;
    unsigned got = 0;
    size_t byte_pos = bit_offset >> 3;
    unsigned bit_in_byte = (unsigned)(bit_offset & 7u);

    while (got < bw) {
        unsigned avail = 8u - bit_in_byte;
        unsigned take = (bw - got) < avail ? (bw - got) : avail;
        uint64_t chunk = (uint64_t)((p[byte_pos] >> bit_in_byte) & ((1u << take) - 1u));
        v |= chunk << got;
        got += take;
        byte_pos++;
        bit_in_byte = 0;
    }
    return v;
}

static parquetk_err_t delta_bp_decode_common(const uint8_t* data, size_t len,
    int is_i64, void* out, size_t count, size_t* consumed)
{
    size_t pos = 0, n = 0, emitted = 0;
    uint64_t block_size = 0, miniblocks = 0, total_count = 0, first_zz = 0;
    uint64_t vals_per_mb;
    uint64_t prev;
    unsigned max_bw = is_i64 ? 64u : 32u;
    parquetk_err_t err;

    if (count > 0 && (!data || !out))
        return PARQUETK_ERR_INVAL;
    if (!data)
        return PARQUETK_ERR_INVAL;

    err = parquetk_varint_dec(data + pos, len - pos, &block_size, &n);
    if (err != PARQUETK_OK)
        return err;
    pos += n;
    err = parquetk_varint_dec(data + pos, len - pos, &miniblocks, &n);
    if (err != PARQUETK_OK)
        return err;
    pos += n;
    err = parquetk_varint_dec(data + pos, len - pos, &total_count, &n);
    if (err != PARQUETK_OK)
        return err;
    pos += n;
    err = parquetk_varint_dec(data + pos, len - pos, &first_zz, &n);
    if (err != PARQUETK_OK)
        return err;
    pos += n;

    if (block_size < 128u || block_size > 65536u || (block_size % 128u) != 0)
        return PARQUETK_ERR_PROTO;
    if (miniblocks == 0 || miniblocks > 512u || (block_size % miniblocks) != 0)
        return PARQUETK_ERR_PROTO;
    vals_per_mb = block_size / miniblocks;
    if (vals_per_mb < 32u || (vals_per_mb % 32u) != 0)
        return PARQUETK_ERR_PROTO;
    if (total_count != (uint64_t)count)
        return PARQUETK_ERR_PROTO;

    if (count == 0) {
        if (consumed)
            *consumed = pos;
        return PARQUETK_OK;
    }

    prev = (uint64_t)parquetk_zigzag_dec64(first_zz);
    if (is_i64)
        ((int64_t*)out)[0] = (int64_t)prev;
    else
        ((int32_t*)out)[0] = (int32_t)(uint32_t)prev;
    emitted = 1u;

    while (emitted < count) {
        uint64_t min_delta_zz = 0;
        uint64_t min_delta;
        uint8_t bws[512];
        uint64_t m;

        if (pos >= len)
            return PARQUETK_ERR_PROTO;
        err = parquetk_varint_dec(data + pos, len - pos, &min_delta_zz, &n);
        if (err != PARQUETK_OK)
            return err;
        pos += n;
        min_delta = (uint64_t)parquetk_zigzag_dec64(min_delta_zz);

        if (len - pos < (size_t)miniblocks)
            return PARQUETK_ERR_PROTO;
        memcpy(bws, data + pos, (size_t)miniblocks);
        pos += (size_t)miniblocks;

        for (m = 0; m < miniblocks && emitted < count; m++) {
            unsigned bw = bws[m];
            size_t mb_bytes;
            uint64_t j;

            if (bw > max_bw)
                return PARQUETK_ERR_PROTO;
            mb_bytes = (size_t)((vals_per_mb * (uint64_t)bw) / 8u);
            if (len - pos < mb_bytes)
                return PARQUETK_ERR_PROTO;

            if (is_i64) {
                int64_t* dst64 = (int64_t*)out;
                for (j = 0; j < vals_per_mb && emitted < count; j++) {
                    uint64_t d = (bw == 0) ? 0u : read_bits_u64(data + pos, (size_t)j * bw, bw);
                    prev = prev + min_delta + d;
                    dst64[emitted++] = (int64_t)prev;
                }
            } else {
                int32_t* dst32 = (int32_t*)out;
                uint32_t prev32 = (uint32_t)prev;
                uint32_t md32 = (uint32_t)min_delta;
                for (j = 0; j < vals_per_mb && emitted < count; j++) {
                    uint32_t d = (bw == 0) ? 0u : (uint32_t)read_bits_u64(data + pos, (size_t)j * bw, bw);
                    prev32 = prev32 + md32 + d;
                    dst32[emitted++] = (int32_t)prev32;
                }
                prev = (uint64_t)prev32;
            }
            pos += mb_bytes;
        }
    }

    if (consumed)
        *consumed = pos;
    return PARQUETK_OK;
}

parquetk_err_t parquetk_delta_bp_decode_i32(const uint8_t* data, size_t len,
    int32_t* out, size_t count, size_t* consumed)
{
    return delta_bp_decode_common(data, len, 0, out, count, consumed);
}

parquetk_err_t parquetk_delta_bp_decode_i64(const uint8_t* data, size_t len,
    int64_t* out, size_t count, size_t* consumed)
{
    return delta_bp_decode_common(data, len, 1, out, count, consumed);
}
