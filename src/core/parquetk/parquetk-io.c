#include "parquetk.h"

#include "../dyn-compress.h"
#include "../dyn-snappy.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

#if defined(CONFIG_ZSTD)
#include <zstd.h>
#endif

#define PARQUETK_MAGIC_LEN 4u
#define PARQUETK_MIN_FILE_LEN 12u
#define PARQUETK_MAX_COLS 16384u
#define PARQUETK_MAX_RGS 65536u
#define PARQUETK_MAX_DICT_ENTRIES 65536u

static uint32_t rd_u32_le(const uint8_t* p)
{
    return (uint32_t)p[0]
        | ((uint32_t)p[1] << 8)
        | ((uint32_t)p[2] << 16)
        | ((uint32_t)p[3] << 24);
}

static char* dup_str(const uint8_t* p, size_t n)
{
    char* s = (char*)malloc(n + 1u);
    if (!s)
        return NULL;
    if (n > 0)
        memcpy(s, p, n);
    s[n] = '\0';
    return s;
}

static uint64_t fnv1a_bytes(const uint8_t* p, size_t n)
{
    uint64_t h = 14695981039346656037ULL;
    size_t i;
    for (i = 0; i < n; i++) {
        h ^= (uint64_t)p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

static unsigned bit_width_for_count(uint32_t n)
{
    unsigned bw = 0;
    uint32_t v;
    if (n <= 1u)
        return 0;
    v = n - 1u;
    while (v > 0) {
        bw++;
        v >>= 1;
    }
    return bw;
}

static parquetk_err_t compress_page(parquetk_codec_t codec,
    const uint8_t* src, size_t src_len,
    uint8_t** out, size_t* out_len)
{
    *out = NULL;
    *out_len = 0;

    switch (codec) {
    case PARQUETK_CODEC_UNCOMPRESSED: {
        uint8_t* cp = (uint8_t*)malloc(src_len ? src_len : 1u);
        if (!cp)
            return PARQUETK_ERR_NOMEM;
        if (src_len > 0)
            memcpy(cp, src, src_len);
        *out = cp;
        *out_len = src_len;
        return PARQUETK_OK;
    }
    case PARQUETK_CODEC_SNAPPY:
        if (dyn_snappy_compress(src, src_len, out, out_len) != 0)
            return PARQUETK_ERR_COMPRESS;
        return PARQUETK_OK;
    case PARQUETK_CODEC_GZIP:
        if (dyn_gzip_build(src, src_len, out, out_len) != 0)
            return PARQUETK_ERR_COMPRESS;
        return PARQUETK_OK;
    case PARQUETK_CODEC_LZ4_RAW:
        if (dyn_lz4_compress(src, src_len, NULL, 0, 1, NULL, out, out_len) != 0)
            return PARQUETK_ERR_COMPRESS;
        return PARQUETK_OK;
    case PARQUETK_CODEC_ZSTD:
#if defined(CONFIG_ZSTD)
    {
        size_t bound = ZSTD_compressBound(src_len);
        uint8_t* dst = (uint8_t*)malloc(bound ? bound : 1u);
        size_t zrc;
        if (!dst)
            return PARQUETK_ERR_NOMEM;
        zrc = ZSTD_compress(dst, bound, src, src_len, 3);
        if (ZSTD_isError(zrc)) {
            free(dst);
            return PARQUETK_ERR_COMPRESS;
        }
        *out = dst;
        *out_len = zrc;
        return PARQUETK_OK;
    }
#else
        return PARQUETK_ERR_UNSUP;
#endif
    default:
        return PARQUETK_ERR_UNSUP;
    }
}

static parquetk_err_t decompress_page(parquetk_codec_t codec,
    const uint8_t* src, size_t src_len,
    size_t expected_len, size_t budget,
    uint8_t** out)
{
    *out = NULL;
    if (expected_len > budget)
        return PARQUETK_ERR_LIMIT;

    switch (codec) {
    case PARQUETK_CODEC_UNCOMPRESSED: {
        uint8_t* cp;
        if (src_len != expected_len)
            return PARQUETK_ERR_PROTO;
        cp = (uint8_t*)malloc(expected_len ? expected_len : 1u);
        if (!cp)
            return PARQUETK_ERR_NOMEM;
        if (expected_len > 0)
            memcpy(cp, src, expected_len);
        *out = cp;
        return PARQUETK_OK;
    }
    case PARQUETK_CODEC_SNAPPY: {
        dyn_outbuf_t o;
        size_t lim = expected_len ? expected_len : 1u;
        memset(&o, 0, sizeof(o));
        o.limit = lim;
        if (dyn_snappy_decompress(src, src_len, lim, &o) != 0) {
            int exc = o.exceeded;
            free(o.buf);
            return exc ? PARQUETK_ERR_LIMIT : PARQUETK_ERR_COMPRESS;
        }
        if (o.exceeded) {
            free(o.buf);
            return PARQUETK_ERR_LIMIT;
        }
        if (o.len != expected_len) {
            free(o.buf);
            return PARQUETK_ERR_PROTO;
        }
        if (!o.buf) {
            if (expected_len > 0)
                return PARQUETK_ERR_COMPRESS;
            o.buf = (uint8_t*)calloc(1u, 1u);
            if (!o.buf)
                return PARQUETK_ERR_NOMEM;
        }
        *out = o.buf;
        return PARQUETK_OK;
    }
    case PARQUETK_CODEC_GZIP: {
        dyn_outbuf_t o;
        memset(&o, 0, sizeof(o));
        o.limit = expected_len ? expected_len : 1u;
        if (dyn_gunzip_decode(src, src_len, &o) != 0) {
            int exc = o.exceeded;
            free(o.buf);
            return exc ? PARQUETK_ERR_LIMIT : PARQUETK_ERR_COMPRESS;
        }
        if (o.exceeded) {
            free(o.buf);
            return PARQUETK_ERR_LIMIT;
        }
        if (o.len != expected_len) {
            free(o.buf);
            return PARQUETK_ERR_PROTO;
        }
        if (!o.buf) {
            if (expected_len > 0)
                return PARQUETK_ERR_COMPRESS;
            o.buf = (uint8_t*)calloc(1u, 1u);
            if (!o.buf)
                return PARQUETK_ERR_NOMEM;
        }
        *out = o.buf;
        return PARQUETK_OK;
    }
    case PARQUETK_CODEC_LZ4_RAW: {
        dyn_outbuf_t o;
        memset(&o, 0, sizeof(o));
        o.limit = expected_len ? expected_len : 1u;
        if (dyn_lz4_decompress(src, src_len, NULL, 0, &o) != 0) {
            int exc = o.exceeded;
            free(o.buf);
            return exc ? PARQUETK_ERR_LIMIT : PARQUETK_ERR_COMPRESS;
        }
        if (o.exceeded) {
            free(o.buf);
            return PARQUETK_ERR_LIMIT;
        }
        if (o.len != expected_len) {
            free(o.buf);
            return PARQUETK_ERR_PROTO;
        }
        if (!o.buf) {
            if (expected_len > 0)
                return PARQUETK_ERR_COMPRESS;
            o.buf = (uint8_t*)calloc(1u, 1u);
            if (!o.buf)
                return PARQUETK_ERR_NOMEM;
        }
        *out = o.buf;
        return PARQUETK_OK;
    }
    case PARQUETK_CODEC_ZSTD:
#if defined(CONFIG_ZSTD)
    {
        uint8_t* dst = (uint8_t*)malloc(expected_len ? expected_len : 1u);
        size_t zrc;
        if (!dst)
            return PARQUETK_ERR_NOMEM;
        zrc = ZSTD_decompress(dst, expected_len, src, src_len);
        if (ZSTD_isError(zrc) || zrc != expected_len) {
            free(dst);
            return PARQUETK_ERR_COMPRESS;
        }
        *out = dst;
        return PARQUETK_OK;
    }
#else
        return PARQUETK_ERR_UNSUP;
#endif
    default:
        return PARQUETK_ERR_UNSUP;
    }
}

void parquetk_meta_free(parquetk_meta_t* meta)
{
    uint32_t i;
    if (!meta)
        return;
    if (meta->schema) {
        for (i = 0; i < meta->num_cols; i++)
            free(meta->schema[i].name);
        free(meta->schema);
    }
    if (meta->row_groups) {
        for (i = 0; i < meta->num_row_groups; i++)
            free(meta->row_groups[i].cols);
        free(meta->row_groups);
    }
    memset(meta, 0, sizeof(*meta));
}

void parquetk_table_free(parquetk_col_schema_t* schema, parquetk_col_data_t* cols, uint32_t ncols)
{
    uint32_t i;
    if (schema) {
        for (i = 0; i < ncols; i++)
            free(schema[i].name);
        free(schema);
    }
    if (cols) {
        for (i = 0; i < ncols; i++) {
            free(cols[i].v.raw);
            free(cols[i].offsets);
            free(cols[i].bytes);
            free(cols[i].validity);
        }
        free(cols);
    }
}

static parquetk_logical_t converted_to_logical(int32_t ct)
{
    switch (ct) {
    case 0: return PARQUETK_LOG_UTF8;
    case 6: return PARQUETK_LOG_DATE;
    case 9: return PARQUETK_LOG_TIMESTAMP_MS;
    case 10: return PARQUETK_LOG_TIMESTAMP_US;
    case 11: return PARQUETK_LOG_UINT8;
    case 12: return PARQUETK_LOG_UINT16;
    case 13: return PARQUETK_LOG_UINT32;
    case 14: return PARQUETK_LOG_UINT64;
    case 15: return PARQUETK_LOG_INT8;
    case 16: return PARQUETK_LOG_INT16;
    case 17: return PARQUETK_LOG_INT32;
    case 18: return PARQUETK_LOG_INT64;
    case 19: return PARQUETK_LOG_JSON;
    default: return PARQUETK_LOG_NONE;
    }
}

static parquetk_err_t parse_logical_type(parquetk_treader_t* r, parquetk_logical_t* out)
{
    int16_t fid = 0;
    uint8_t ft = 0;
    parquetk_err_t err = parquetk_treader_struct_begin(r);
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

        if (fid == 1 && ft == PARQUETK_THRIFT_STRUCT) {
            *out = PARQUETK_LOG_UTF8;
            err = parquetk_treader_skip(r, ft);
        } else if (fid == 6 && ft == PARQUETK_THRIFT_STRUCT) {
            *out = PARQUETK_LOG_DATE;
            err = parquetk_treader_skip(r, ft);
        } else if (fid == 12 && ft == PARQUETK_THRIFT_STRUCT) {
            *out = PARQUETK_LOG_JSON;
            err = parquetk_treader_skip(r, ft);
        } else if (fid == 14 && ft == PARQUETK_THRIFT_STRUCT) {
            *out = PARQUETK_LOG_UUID;
            err = parquetk_treader_skip(r, ft);
        } else if (fid == 8 && ft == PARQUETK_THRIFT_STRUCT) {
            int16_t tfid = 0;
            uint8_t tft = 0;
            err = parquetk_treader_struct_begin(r);
            while (err == PARQUETK_OK) {
                err = parquetk_treader_next_field(r, &tfid, &tft);
                if (err != PARQUETK_OK || tft == PARQUETK_THRIFT_STOP)
                    break;
                if (tfid == 2 && tft == PARQUETK_THRIFT_STRUCT) {
                    int16_t ufid = 0;
                    uint8_t uft = 0;
                    err = parquetk_treader_struct_begin(r);
                    while (err == PARQUETK_OK) {
                        err = parquetk_treader_next_field(r, &ufid, &uft);
                        if (err != PARQUETK_OK || uft == PARQUETK_THRIFT_STOP)
                            break;
                        if (ufid == 1)
                            *out = PARQUETK_LOG_TIMESTAMP_MS;
                        else if (ufid == 2)
                            *out = PARQUETK_LOG_TIMESTAMP_US;
                        else if (ufid == 3)
                            *out = PARQUETK_LOG_TIMESTAMP_NS;
                        err = parquetk_treader_skip(r, uft);
                    }
                    if (err == PARQUETK_OK)
                        err = parquetk_treader_struct_end(r);
                } else {
                    err = parquetk_treader_skip(r, tft);
                }
            }
            if (err == PARQUETK_OK)
                err = parquetk_treader_struct_end(r);
        } else if (fid == 10 && ft == PARQUETK_THRIFT_STRUCT) {
            int16_t ifid = 0;
            uint8_t ift = 0;
            int8_t bw = 0;
            int is_signed = 0;
            err = parquetk_treader_struct_begin(r);
            while (err == PARQUETK_OK) {
                err = parquetk_treader_next_field(r, &ifid, &ift);
                if (err != PARQUETK_OK || ift == PARQUETK_THRIFT_STOP)
                    break;
                if (ifid == 1 && ift == PARQUETK_THRIFT_BYTE) {
                    err = parquetk_treader_read_byte(r, &bw);
                } else if (ifid == 2 && (ift == PARQUETK_THRIFT_BOOL_TRUE || ift == PARQUETK_THRIFT_BOOL_FALSE)) {
                    is_signed = (ift == PARQUETK_THRIFT_BOOL_TRUE);
                } else {
                    err = parquetk_treader_skip(r, ift);
                }
            }
            if (err == PARQUETK_OK) {
                err = parquetk_treader_struct_end(r);
                if (bw == 8)
                    *out = is_signed ? PARQUETK_LOG_INT8 : PARQUETK_LOG_UINT8;
                else if (bw == 16)
                    *out = is_signed ? PARQUETK_LOG_INT16 : PARQUETK_LOG_UINT16;
                else if (bw == 32)
                    *out = is_signed ? PARQUETK_LOG_INT32 : PARQUETK_LOG_UINT32;
                else if (bw == 64)
                    *out = is_signed ? PARQUETK_LOG_INT64 : PARQUETK_LOG_UINT64;
            }
        } else {
            err = parquetk_treader_skip(r, ft);
        }
        if (err != PARQUETK_OK) {
            (void)parquetk_treader_struct_end(r);
            return err;
        }
    }
    return parquetk_treader_struct_end(r);
}

typedef struct {
    char* name;
    int32_t phys;
    int32_t fixed_len;
    int32_t rep;
    int32_t num_children;
    int32_t converted;
    parquetk_logical_t logical;
    int has_type;
    int has_rep;
    int has_children;
    int has_converted;
    int has_logical;
} raw_schema_elem_t;

static parquetk_err_t parse_schema_elem(parquetk_treader_t* r, raw_schema_elem_t* out)
{
    int16_t fid = 0;
    uint8_t ft = 0;
    parquetk_err_t err;

    memset(out, 0, sizeof(*out));
    err = parquetk_treader_struct_begin(r);
    if (err != PARQUETK_OK)
        return err;

    for (;;) {
        err = parquetk_treader_next_field(r, &fid, &ft);
        if (err != PARQUETK_OK)
            goto fail;
        if (ft == PARQUETK_THRIFT_STOP)
            break;

        if (fid == 1 && ft == PARQUETK_THRIFT_I32) {
            err = parquetk_treader_read_i32(r, &out->phys);
            out->has_type = 1;
        } else if (fid == 2 && ft == PARQUETK_THRIFT_I32) {
            err = parquetk_treader_read_i32(r, &out->fixed_len);
        } else if (fid == 3 && ft == PARQUETK_THRIFT_I32) {
            err = parquetk_treader_read_i32(r, &out->rep);
            out->has_rep = 1;
        } else if (fid == 4 && ft == PARQUETK_THRIFT_BINARY) {
            const uint8_t* p = NULL;
            size_t n = 0;
            err = parquetk_treader_read_binary(r, &p, &n);
            if (err == PARQUETK_OK) {
                free(out->name);
                out->name = dup_str(p, n);
                if (!out->name)
                    err = PARQUETK_ERR_NOMEM;
            }
        } else if (fid == 5 && ft == PARQUETK_THRIFT_I32) {
            err = parquetk_treader_read_i32(r, &out->num_children);
            out->has_children = 1;
        } else if (fid == 6 && ft == PARQUETK_THRIFT_I32) {
            err = parquetk_treader_read_i32(r, &out->converted);
            out->has_converted = 1;
        } else if (fid == 10 && ft == PARQUETK_THRIFT_STRUCT) {
            err = parse_logical_type(r, &out->logical);
            out->has_logical = (out->logical != PARQUETK_LOG_NONE);
        } else {
            err = parquetk_treader_skip(r, ft);
        }
        if (err != PARQUETK_OK)
            goto fail;
    }

    err = parquetk_treader_struct_end(r);
    if (err != PARQUETK_OK) {
        free(out->name);
        out->name = NULL;
    }
    return err;

fail:
    (void)parquetk_treader_struct_end(r);
    free(out->name);
    out->name = NULL;
    return err;
}

static parquetk_err_t parse_statistics(parquetk_treader_t* r, int64_t* null_count, int* has_null_count)
{
    int16_t fid = 0;
    uint8_t ft = 0;
    parquetk_err_t err = parquetk_treader_struct_begin(r);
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
        if (fid == 3 && ft == PARQUETK_THRIFT_I64) {
            err = parquetk_treader_read_i64(r, null_count);
            *has_null_count = 1;
        } else {
            err = parquetk_treader_skip(r, ft);
        }
        if (err != PARQUETK_OK) {
            (void)parquetk_treader_struct_end(r);
            return err;
        }
    }
    return parquetk_treader_struct_end(r);
}

static parquetk_err_t parse_col_meta(parquetk_treader_t* r, parquetk_chunk_meta_t* out)
{
    int16_t fid = 0;
    uint8_t ft = 0;
    parquetk_err_t err = parquetk_treader_struct_begin(r);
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

        if (fid == 4 && ft == PARQUETK_THRIFT_I32) {
            int32_t c = 0;
            err = parquetk_treader_read_i32(r, &c);
            out->codec = (parquetk_codec_t)c;
        } else if (fid == 5 && ft == PARQUETK_THRIFT_I64) {
            err = parquetk_treader_read_i64(r, &out->num_values);
        } else if (fid == 6 && ft == PARQUETK_THRIFT_I64) {
            err = parquetk_treader_read_i64(r, &out->uncompressed_size);
        } else if (fid == 7 && ft == PARQUETK_THRIFT_I64) {
            err = parquetk_treader_read_i64(r, &out->compressed_size);
        } else if (fid == 9 && ft == PARQUETK_THRIFT_I64) {
            err = parquetk_treader_read_i64(r, &out->data_page_offset);
        } else if (fid == 11 && ft == PARQUETK_THRIFT_I64) {
            err = parquetk_treader_read_i64(r, &out->dict_page_offset);
            out->has_dict_page = 1;
        } else if (fid == 12 && ft == PARQUETK_THRIFT_STRUCT) {
            err = parse_statistics(r, &out->null_count, &out->has_null_count);
        } else {
            err = parquetk_treader_skip(r, ft);
        }
        if (err != PARQUETK_OK) {
            (void)parquetk_treader_struct_end(r);
            return err;
        }
    }
    return parquetk_treader_struct_end(r);
}

static parquetk_err_t parse_col_chunk(parquetk_treader_t* r, parquetk_chunk_meta_t* out)
{
    int16_t fid = 0;
    uint8_t ft = 0;
    parquetk_err_t err;

    memset(out, 0, sizeof(*out));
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
        if (fid == 3 && ft == PARQUETK_THRIFT_STRUCT) {
            err = parse_col_meta(r, out);
        } else {
            err = parquetk_treader_skip(r, ft);
        }
        if (err != PARQUETK_OK) {
            (void)parquetk_treader_struct_end(r);
            return err;
        }
    }
    return parquetk_treader_struct_end(r);
}

static parquetk_err_t parse_row_group(parquetk_treader_t* r, parquetk_rg_meta_t* out)
{
    int16_t fid = 0;
    uint8_t ft = 0;
    parquetk_err_t err;

    memset(out, 0, sizeof(*out));
    err = parquetk_treader_struct_begin(r);
    if (err != PARQUETK_OK)
        return err;

    for (;;) {
        err = parquetk_treader_next_field(r, &fid, &ft);
        if (err != PARQUETK_OK)
            goto fail;
        if (ft == PARQUETK_THRIFT_STOP)
            break;

        if (fid == 1 && ft == PARQUETK_THRIFT_LIST) {
            uint8_t et = 0;
            uint32_t cnt = 0, i;
            err = parquetk_treader_read_list_hdr(r, &et, &cnt);
            if (err != PARQUETK_OK)
                goto fail;
            if (et != PARQUETK_THRIFT_STRUCT || cnt > PARQUETK_MAX_COLS) {
                err = PARQUETK_ERR_PROTO;
                goto fail;
            }
            free(out->cols);
            out->cols = cnt ? (parquetk_chunk_meta_t*)calloc(cnt, sizeof(parquetk_chunk_meta_t)) : NULL;
            if (cnt && !out->cols) {
                err = PARQUETK_ERR_NOMEM;
                goto fail;
            }
            out->num_cols = cnt;
            for (i = 0; i < cnt; i++) {
                err = parse_col_chunk(r, &out->cols[i]);
                if (err != PARQUETK_OK)
                    goto fail;
            }
        } else if (fid == 2 && ft == PARQUETK_THRIFT_I64) {
            int64_t sz = 0;
            err = parquetk_treader_read_i64(r, &sz);
            if (err == PARQUETK_OK && sz < 0)
                err = PARQUETK_ERR_PROTO;
            out->total_byte_size = (uint64_t)sz;
        } else if (fid == 3 && ft == PARQUETK_THRIFT_I64) {
            int64_t nr = 0;
            err = parquetk_treader_read_i64(r, &nr);
            if (err == PARQUETK_OK && nr < 0)
                err = PARQUETK_ERR_PROTO;
            out->num_rows = (uint64_t)nr;
        } else {
            err = parquetk_treader_skip(r, ft);
        }
        if (err != PARQUETK_OK)
            goto fail;
    }

    return parquetk_treader_struct_end(r);

fail:
    (void)parquetk_treader_struct_end(r);
    free(out->cols);
    out->cols = NULL;
    out->num_cols = 0;
    return err;
}

static int is_valid_phys(int32_t t)
{
    return t == PARQUETK_BOOL || t == PARQUETK_INT32 || t == PARQUETK_INT64
        || t == PARQUETK_FLOAT || t == PARQUETK_DOUBLE
        || t == PARQUETK_BYTE_ARRAY || t == PARQUETK_FIXED_LEN_BYTE_ARRAY;
}

parquetk_err_t parquetk_read_metadata(const uint8_t* data, size_t len, parquetk_meta_t* out)
{
    uint32_t footer_len;
    size_t footer_off;
    parquetk_treader_t r;
    int16_t fid = 0;
    uint8_t ft = 0;
    parquetk_err_t err;

    if (!data || !out)
        return PARQUETK_ERR_INVAL;
    memset(out, 0, sizeof(*out));

    if (len < PARQUETK_MIN_FILE_LEN)
        return PARQUETK_ERR_PROTO;
    if (memcmp(data, "PAR1", 4u) != 0 || memcmp(data + len - 4u, "PAR1", 4u) != 0)
        return PARQUETK_ERR_PROTO;

    footer_len = rd_u32_le(data + len - 8u);
    if ((size_t)footer_len > len - PARQUETK_MIN_FILE_LEN)
        return PARQUETK_ERR_PROTO;
    footer_off = len - 8u - (size_t)footer_len;

    parquetk_treader_init(&r, data + footer_off, (size_t)footer_len);
    err = parquetk_treader_struct_begin(&r);
    if (err != PARQUETK_OK)
        return err;

    for (;;) {
        err = parquetk_treader_next_field(&r, &fid, &ft);
        if (err != PARQUETK_OK)
            goto fail;
        if (ft == PARQUETK_THRIFT_STOP)
            break;

        if (fid == 1 && ft == PARQUETK_THRIFT_I32) {
            err = parquetk_treader_read_i32(&r, &out->version);
        } else if (fid == 2 && ft == PARQUETK_THRIFT_LIST) {
            uint8_t et = 0;
            uint32_t cnt = 0, i;
            raw_schema_elem_t root;
            err = parquetk_treader_read_list_hdr(&r, &et, &cnt);
            if (err != PARQUETK_OK)
                goto fail;
            if (et != PARQUETK_THRIFT_STRUCT || cnt < 1u || cnt - 1u > PARQUETK_MAX_COLS) {
                err = PARQUETK_ERR_PROTO;
                goto fail;
            }
            err = parse_schema_elem(&r, &root);
            if (err != PARQUETK_OK)
                goto fail;
            free(root.name);
            if (!root.has_children || root.num_children < 0 || (uint32_t)root.num_children != cnt - 1u) {
                err = PARQUETK_ERR_UNSUP;
                goto fail;
            }
            if (out->schema) {
                uint32_t k;
                for (k = 0; k < out->num_cols; k++)
                    free(out->schema[k].name);
                free(out->schema);
                out->schema = NULL;
                out->num_cols = 0;
            }
            out->num_cols = cnt - 1u;
            if (out->num_cols > 0) {
                out->schema = (parquetk_col_schema_t*)calloc(out->num_cols, sizeof(parquetk_col_schema_t));
                if (!out->schema) {
                    out->num_cols = 0;
                    err = PARQUETK_ERR_NOMEM;
                    goto fail;
                }
            }
            for (i = 0; i < out->num_cols; i++) {
                raw_schema_elem_t el;
                err = parse_schema_elem(&r, &el);
                if (err != PARQUETK_OK)
                    goto fail;
                if (el.has_children && el.num_children > 0) {
                    free(el.name);
                    err = PARQUETK_ERR_UNSUP;
                    goto fail;
                }
                if (!el.has_type || !is_valid_phys(el.phys) || el.rep == 2) {
                    free(el.name);
                    err = PARQUETK_ERR_UNSUP;
                    goto fail;
                }
                if (el.phys == PARQUETK_FIXED_LEN_BYTE_ARRAY && el.fixed_len <= 0) {
                    free(el.name);
                    err = PARQUETK_ERR_PROTO;
                    goto fail;
                }
                out->schema[i].name = el.name ? el.name : dup_str((const uint8_t*)"", 0);
                if (!out->schema[i].name) {
                    err = PARQUETK_ERR_NOMEM;
                    goto fail;
                }
                out->schema[i].phys = (parquetk_phys_t)el.phys;
                out->schema[i].fixed_len = el.fixed_len;
                out->schema[i].nullable = (el.has_rep && el.rep == 1) ? 1 : 0;
                if (el.has_logical)
                    out->schema[i].logical = el.logical;
                else if (el.has_converted)
                    out->schema[i].logical = converted_to_logical(el.converted);
                else
                    out->schema[i].logical = PARQUETK_LOG_NONE;
            }
        } else if (fid == 3 && ft == PARQUETK_THRIFT_I64) {
            int64_t nr = 0;
            err = parquetk_treader_read_i64(&r, &nr);
            if (err == PARQUETK_OK && nr < 0)
                err = PARQUETK_ERR_PROTO;
            out->num_rows = (uint64_t)nr;
        } else if (fid == 4 && ft == PARQUETK_THRIFT_LIST) {
            uint8_t et = 0;
            uint32_t cnt = 0, i;
            err = parquetk_treader_read_list_hdr(&r, &et, &cnt);
            if (err != PARQUETK_OK)
                goto fail;
            if (et != PARQUETK_THRIFT_STRUCT || cnt > PARQUETK_MAX_RGS) {
                err = PARQUETK_ERR_PROTO;
                goto fail;
            }
            if (out->row_groups) {
                uint32_t k;
                for (k = 0; k < out->num_row_groups; k++)
                    free(out->row_groups[k].cols);
                free(out->row_groups);
                out->row_groups = NULL;
                out->num_row_groups = 0;
            }
            out->num_row_groups = cnt;
            if (cnt > 0) {
                out->row_groups = (parquetk_rg_meta_t*)calloc(cnt, sizeof(parquetk_rg_meta_t));
                if (!out->row_groups) {
                    out->num_row_groups = 0;
                    err = PARQUETK_ERR_NOMEM;
                    goto fail;
                }
            }
            for (i = 0; i < cnt; i++) {
                err = parse_row_group(&r, &out->row_groups[i]);
                if (err != PARQUETK_OK)
                    goto fail;
            }
        } else {
            err = parquetk_treader_skip(&r, ft);
        }
        if (err != PARQUETK_OK)
            goto fail;
    }

    err = parquetk_treader_struct_end(&r);
    if (err != PARQUETK_OK)
        goto fail;
    return PARQUETK_OK;

fail:
    parquetk_meta_free(out);
    return err;
}

typedef struct {
    int32_t page_type;
    int32_t uncompressed_size;
    int32_t compressed_size;
    int32_t num_values;
    int32_t num_nulls;
    int32_t num_rows;
    int32_t encoding;
    int32_t def_level_encoding;
    int32_t def_levels_byte_len;
    int32_t rep_levels_byte_len;
    int is_compressed;
} page_hdr_t;

static parquetk_err_t parse_page_header(parquetk_treader_t* r, page_hdr_t* h)
{
    int16_t fid = 0;
    uint8_t ft = 0;
    parquetk_err_t err;

    memset(h, 0, sizeof(*h));
    h->page_type = -1;
    h->is_compressed = 1;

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

        if (fid == 1 && ft == PARQUETK_THRIFT_I32) {
            err = parquetk_treader_read_i32(r, &h->page_type);
        } else if (fid == 2 && ft == PARQUETK_THRIFT_I32) {
            err = parquetk_treader_read_i32(r, &h->uncompressed_size);
        } else if (fid == 3 && ft == PARQUETK_THRIFT_I32) {
            err = parquetk_treader_read_i32(r, &h->compressed_size);
        } else if (fid == 5 && ft == PARQUETK_THRIFT_STRUCT) {
            int16_t dfid = 0;
            uint8_t dft = 0;
            err = parquetk_treader_struct_begin(r);
            while (err == PARQUETK_OK) {
                err = parquetk_treader_next_field(r, &dfid, &dft);
                if (err != PARQUETK_OK || dft == PARQUETK_THRIFT_STOP)
                    break;
                if (dfid == 1 && dft == PARQUETK_THRIFT_I32)
                    err = parquetk_treader_read_i32(r, &h->num_values);
                else if (dfid == 2 && dft == PARQUETK_THRIFT_I32)
                    err = parquetk_treader_read_i32(r, &h->encoding);
                else if (dfid == 3 && dft == PARQUETK_THRIFT_I32)
                    err = parquetk_treader_read_i32(r, &h->def_level_encoding);
                else
                    err = parquetk_treader_skip(r, dft);
            }
            if (err == PARQUETK_OK)
                err = parquetk_treader_struct_end(r);
        } else if (fid == 7 && ft == PARQUETK_THRIFT_STRUCT) {
            int16_t dfid = 0;
            uint8_t dft = 0;
            err = parquetk_treader_struct_begin(r);
            while (err == PARQUETK_OK) {
                err = parquetk_treader_next_field(r, &dfid, &dft);
                if (err != PARQUETK_OK || dft == PARQUETK_THRIFT_STOP)
                    break;
                if (dfid == 1 && dft == PARQUETK_THRIFT_I32)
                    err = parquetk_treader_read_i32(r, &h->num_values);
                else if (dfid == 2 && dft == PARQUETK_THRIFT_I32)
                    err = parquetk_treader_read_i32(r, &h->encoding);
                else
                    err = parquetk_treader_skip(r, dft);
            }
            if (err == PARQUETK_OK)
                err = parquetk_treader_struct_end(r);
        } else if (fid == 8 && ft == PARQUETK_THRIFT_STRUCT) {
            int16_t dfid = 0;
            uint8_t dft = 0;
            err = parquetk_treader_struct_begin(r);
            while (err == PARQUETK_OK) {
                err = parquetk_treader_next_field(r, &dfid, &dft);
                if (err != PARQUETK_OK || dft == PARQUETK_THRIFT_STOP)
                    break;
                if (dfid == 1 && dft == PARQUETK_THRIFT_I32)
                    err = parquetk_treader_read_i32(r, &h->num_values);
                else if (dfid == 2 && dft == PARQUETK_THRIFT_I32)
                    err = parquetk_treader_read_i32(r, &h->num_nulls);
                else if (dfid == 3 && dft == PARQUETK_THRIFT_I32)
                    err = parquetk_treader_read_i32(r, &h->num_rows);
                else if (dfid == 4 && dft == PARQUETK_THRIFT_I32)
                    err = parquetk_treader_read_i32(r, &h->encoding);
                else if (dfid == 5 && dft == PARQUETK_THRIFT_I32)
                    err = parquetk_treader_read_i32(r, &h->def_levels_byte_len);
                else if (dfid == 6 && dft == PARQUETK_THRIFT_I32)
                    err = parquetk_treader_read_i32(r, &h->rep_levels_byte_len);
                else if (dfid == 7 && (dft == PARQUETK_THRIFT_BOOL_TRUE || dft == PARQUETK_THRIFT_BOOL_FALSE))
                    h->is_compressed = (dft == PARQUETK_THRIFT_BOOL_TRUE);
                else
                    err = parquetk_treader_skip(r, dft);
            }
            if (err == PARQUETK_OK)
                err = parquetk_treader_struct_end(r);
        } else {
            err = parquetk_treader_skip(r, ft);
        }
        if (err != PARQUETK_OK) {
            (void)parquetk_treader_struct_end(r);
            return err;
        }
    }

    return parquetk_treader_struct_end(r);
}

typedef struct {
    void* fixed_vals;
    uint32_t* ba_off;
    uint8_t* ba_bytes;
    uint32_t count;
    int loaded;
} dict_state_t;

static void dict_state_free(dict_state_t* d)
{
    free(d->fixed_vals);
    free(d->ba_off);
    free(d->ba_bytes);
    memset(d, 0, sizeof(*d));
}

static parquetk_err_t decode_dict_page(const parquetk_col_schema_t* sc,
    const uint8_t* payload, size_t payload_len, uint32_t count,
    size_t* budget, dict_state_t* d)
{
    size_t consumed = 0;
    size_t min_elem = 0;
    parquetk_err_t err = PARQUETK_OK;

    dict_state_free(d);
    if (count == 0) {
        d->loaded = 1;
        return PARQUETK_OK;
    }

    switch (sc->phys) {
    case PARQUETK_INT32:
    case PARQUETK_FLOAT:
    case PARQUETK_BYTE_ARRAY:
        min_elem = 4u;
        break;
    case PARQUETK_INT64:
    case PARQUETK_DOUBLE:
        min_elem = 8u;
        break;
    case PARQUETK_FIXED_LEN_BYTE_ARRAY:
        if (sc->fixed_len <= 0)
            return PARQUETK_ERR_PROTO;
        min_elem = (size_t)sc->fixed_len;
        break;
    case PARQUETK_BOOL:
    default:
        return PARQUETK_ERR_UNSUP;
    }

    if ((size_t)count > payload_len / min_elem)
        return PARQUETK_ERR_PROTO;

    switch (sc->phys) {
    case PARQUETK_INT32: {
        size_t need = (size_t)count * sizeof(int32_t);
        if (need > *budget)
            return PARQUETK_ERR_LIMIT;
        *budget -= need;
        d->fixed_vals = malloc(need);
        if (!d->fixed_vals)
            return PARQUETK_ERR_NOMEM;
        err = parquetk_plain_decode_i32(payload, payload_len, (int32_t*)d->fixed_vals, count, &consumed);
        break;
    }
    case PARQUETK_INT64: {
        size_t need = (size_t)count * sizeof(int64_t);
        if (need > *budget)
            return PARQUETK_ERR_LIMIT;
        *budget -= need;
        d->fixed_vals = malloc(need);
        if (!d->fixed_vals)
            return PARQUETK_ERR_NOMEM;
        err = parquetk_plain_decode_i64(payload, payload_len, (int64_t*)d->fixed_vals, count, &consumed);
        break;
    }
    case PARQUETK_FLOAT: {
        size_t need = (size_t)count * sizeof(float);
        if (need > *budget)
            return PARQUETK_ERR_LIMIT;
        *budget -= need;
        d->fixed_vals = malloc(need);
        if (!d->fixed_vals)
            return PARQUETK_ERR_NOMEM;
        err = parquetk_plain_decode_f32(payload, payload_len, (float*)d->fixed_vals, count, &consumed);
        break;
    }
    case PARQUETK_DOUBLE: {
        size_t need = (size_t)count * sizeof(double);
        if (need > *budget)
            return PARQUETK_ERR_LIMIT;
        *budget -= need;
        d->fixed_vals = malloc(need);
        if (!d->fixed_vals)
            return PARQUETK_ERR_NOMEM;
        err = parquetk_plain_decode_f64(payload, payload_len, (double*)d->fixed_vals, count, &consumed);
        break;
    }
    case PARQUETK_FIXED_LEN_BYTE_ARRAY: {
        size_t fl = (size_t)sc->fixed_len;
        size_t need;
        if ((size_t)count > SIZE_MAX / fl)
            return PARQUETK_ERR_OVERFLOW;
        need = (size_t)count * fl;
        if (need > *budget)
            return PARQUETK_ERR_LIMIT;
        *budget -= need;
        d->fixed_vals = malloc(need);
        if (!d->fixed_vals)
            return PARQUETK_ERR_NOMEM;
        err = parquetk_plain_decode_fixed(payload, payload_len, (uint32_t)fl,
            (uint8_t*)d->fixed_vals, count, &consumed);
        break;
    }
    case PARQUETK_BYTE_ARRAY: {
        size_t pos = 0, total_bytes = 0;
        uint64_t off_bytes64;
        size_t off_bytes;
        uint32_t i;
        off_bytes64 = ((uint64_t)count + 1u) * (uint64_t)sizeof(uint32_t);
        if (off_bytes64 > (uint64_t)*budget)
            return PARQUETK_ERR_LIMIT;
        off_bytes = (size_t)off_bytes64;
        *budget -= off_bytes;
        d->ba_off = (uint32_t*)malloc(off_bytes);
        if (!d->ba_off)
            return PARQUETK_ERR_NOMEM;
        for (i = 0; i < count; i++) {
            uint32_t slen;
            if (payload_len - pos < 4u) {
                err = PARQUETK_ERR_PROTO;
                break;
            }
            slen = rd_u32_le(payload + pos);
            pos += 4u;
            if ((size_t)slen > payload_len - pos) {
                err = PARQUETK_ERR_PROTO;
                break;
            }
            if ((size_t)slen > (size_t)UINT32_MAX - total_bytes) {
                err = PARQUETK_ERR_OVERFLOW;
                break;
            }
            total_bytes += slen;
            pos += slen;
        }
        if (err != PARQUETK_OK)
            break;
        if (total_bytes > *budget) {
            err = PARQUETK_ERR_LIMIT;
            break;
        }
        *budget -= total_bytes;
        d->ba_bytes = (uint8_t*)malloc(total_bytes ? total_bytes : 1u);
        if (!d->ba_bytes) {
            err = PARQUETK_ERR_NOMEM;
            break;
        }
        pos = 0;
        total_bytes = 0;
        d->ba_off[0] = 0;
        for (i = 0; i < count; i++) {
            uint32_t slen = rd_u32_le(payload + pos);
            pos += 4u;
            if (slen > 0)
                memcpy(d->ba_bytes + total_bytes, payload + pos, slen);
            pos += slen;
            total_bytes += slen;
            d->ba_off[i + 1u] = (uint32_t)total_bytes;
        }
        break;
    }
    case PARQUETK_BOOL:
    default:
        return PARQUETK_ERR_UNSUP;
    }

    if (err != PARQUETK_OK) {
        dict_state_free(d);
        return err;
    }
    d->count = count;
    d->loaded = 1;
    return PARQUETK_OK;
}

static parquetk_err_t scatter_fixed_values(parquetk_phys_t phys, int32_t fixed_len,
    parquetk_col_data_t* col, uint64_t row_base, uint32_t num_rows,
    const uint32_t* def_levels, const void* dense_vals, uint32_t non_nulls)
{
    uint32_t i, vi = 0;

    if (!def_levels) {
        if (non_nulls != num_rows)
            return PARQUETK_ERR_PROTO;
        if (num_rows == 0)
            return PARQUETK_OK;
        if (!dense_vals)
            return PARQUETK_ERR_PROTO;
        switch (phys) {
        case PARQUETK_BOOL:
            memcpy(col->v.bools + row_base, dense_vals, num_rows);
            return PARQUETK_OK;
        case PARQUETK_INT32:
            memcpy(col->v.i32 + row_base, dense_vals, (size_t)num_rows * 4u);
            return PARQUETK_OK;
        case PARQUETK_INT64:
            memcpy(col->v.i64 + row_base, dense_vals, (size_t)num_rows * 8u);
            return PARQUETK_OK;
        case PARQUETK_FLOAT:
            memcpy(col->v.f32 + row_base, dense_vals, (size_t)num_rows * 4u);
            return PARQUETK_OK;
        case PARQUETK_DOUBLE:
            memcpy(col->v.f64 + row_base, dense_vals, (size_t)num_rows * 8u);
            return PARQUETK_OK;
        case PARQUETK_FIXED_LEN_BYTE_ARRAY:
            memcpy(col->v.fixed + row_base * (size_t)fixed_len, dense_vals,
                (size_t)num_rows * (size_t)fixed_len);
            return PARQUETK_OK;
        case PARQUETK_BYTE_ARRAY:
        default:
            return PARQUETK_ERR_UNSUP;
        }
    }

    if (non_nulls > 0 && !dense_vals)
        return PARQUETK_ERR_PROTO;

    switch (phys) {
    case PARQUETK_BOOL: {
        const uint8_t* src = (const uint8_t*)dense_vals;
        for (i = 0; i < num_rows; i++) {
            uint64_t r = row_base + i;
            if (def_levels[i]) {
                if (!src || vi >= non_nulls)
                    return PARQUETK_ERR_PROTO;
                parquetk_validity_set(col->validity, (size_t)r, 1);
                col->v.bools[r] = src[vi++];
            } else {
                parquetk_validity_set(col->validity, (size_t)r, 0);
                col->v.bools[r] = 0;
                col->null_count++;
            }
        }
        return PARQUETK_OK;
    }
    case PARQUETK_INT32: {
        const int32_t* src = (const int32_t*)dense_vals;
        for (i = 0; i < num_rows; i++) {
            uint64_t r = row_base + i;
            if (def_levels[i]) {
                if (!src || vi >= non_nulls)
                    return PARQUETK_ERR_PROTO;
                parquetk_validity_set(col->validity, (size_t)r, 1);
                col->v.i32[r] = src[vi++];
            } else {
                parquetk_validity_set(col->validity, (size_t)r, 0);
                col->v.i32[r] = 0;
                col->null_count++;
            }
        }
        return PARQUETK_OK;
    }
    case PARQUETK_INT64: {
        const int64_t* src = (const int64_t*)dense_vals;
        for (i = 0; i < num_rows; i++) {
            uint64_t r = row_base + i;
            if (def_levels[i]) {
                if (!src || vi >= non_nulls)
                    return PARQUETK_ERR_PROTO;
                parquetk_validity_set(col->validity, (size_t)r, 1);
                col->v.i64[r] = src[vi++];
            } else {
                parquetk_validity_set(col->validity, (size_t)r, 0);
                col->v.i64[r] = 0;
                col->null_count++;
            }
        }
        return PARQUETK_OK;
    }
    case PARQUETK_FLOAT: {
        const float* src = (const float*)dense_vals;
        for (i = 0; i < num_rows; i++) {
            uint64_t r = row_base + i;
            if (def_levels[i]) {
                if (!src || vi >= non_nulls)
                    return PARQUETK_ERR_PROTO;
                parquetk_validity_set(col->validity, (size_t)r, 1);
                col->v.f32[r] = src[vi++];
            } else {
                parquetk_validity_set(col->validity, (size_t)r, 0);
                col->v.f32[r] = 0.0f;
                col->null_count++;
            }
        }
        return PARQUETK_OK;
    }
    case PARQUETK_DOUBLE: {
        const double* src = (const double*)dense_vals;
        for (i = 0; i < num_rows; i++) {
            uint64_t r = row_base + i;
            if (def_levels[i]) {
                if (!src || vi >= non_nulls)
                    return PARQUETK_ERR_PROTO;
                parquetk_validity_set(col->validity, (size_t)r, 1);
                col->v.f64[r] = src[vi++];
            } else {
                parquetk_validity_set(col->validity, (size_t)r, 0);
                col->v.f64[r] = 0.0;
                col->null_count++;
            }
        }
        return PARQUETK_OK;
    }
    case PARQUETK_FIXED_LEN_BYTE_ARRAY: {
        const uint8_t* src = (const uint8_t*)dense_vals;
        size_t fl = (size_t)fixed_len;
        for (i = 0; i < num_rows; i++) {
            uint64_t r = row_base + i;
            if (def_levels[i]) {
                if (!src || vi >= non_nulls)
                    return PARQUETK_ERR_PROTO;
                parquetk_validity_set(col->validity, (size_t)r, 1);
                memcpy(col->v.fixed + r * fl, src + (size_t)vi * fl, fl);
                vi++;
            } else {
                parquetk_validity_set(col->validity, (size_t)r, 0);
                memset(col->v.fixed + r * fl, 0, fl);
                col->null_count++;
            }
        }
        return PARQUETK_OK;
    }
    case PARQUETK_BYTE_ARRAY:
    default:
        return PARQUETK_ERR_UNSUP;
    }
}

static parquetk_err_t decode_data_page_values(const parquetk_col_schema_t* sc,
    int32_t encoding, const dict_state_t* dict,
    const uint8_t* vals_buf, size_t vals_len,
    const uint32_t* def_levels, uint32_t num_rows, uint32_t non_nulls,
    parquetk_col_data_t* col, parquetk_buf_t* ba_buf, uint64_t row_base,
    size_t* budget)
{
    parquetk_err_t err = PARQUETK_OK;
    uint32_t i;

    if (encoding == PARQUETK_ENC_RLE_DICT || encoding == PARQUETK_ENC_PLAIN_DICT) {
        uint32_t* indices = NULL;
        unsigned bw;
        size_t consumed = 0;
        uint32_t vi = 0;

        if (!dict->loaded)
            return PARQUETK_ERR_PROTO;
        if (non_nulls > 0) {
            if (vals_len < 1u)
                return PARQUETK_ERR_PROTO;
            bw = vals_buf[0];
            if (bw > 32u)
                return PARQUETK_ERR_PROTO;
            indices = (uint32_t*)malloc((size_t)non_nulls * sizeof(uint32_t));
            if (!indices)
                return PARQUETK_ERR_NOMEM;
            err = parquetk_rle_decode(vals_buf + 1u, vals_len - 1u, bw, indices, non_nulls, &consumed);
            if (err != PARQUETK_OK) {
                free(indices);
                return err;
            }
            for (i = 0; i < non_nulls; i++) {
                if (indices[i] >= dict->count) {
                    free(indices);
                    return PARQUETK_ERR_PROTO;
                }
            }
        }

        if (sc->phys == PARQUETK_BYTE_ARRAY) {
            for (i = 0; i < num_rows; i++) {
                uint64_t r = row_base + i;
                if (!def_levels || def_levels[i]) {
                    uint32_t idx, s, e, slen;
                    if (!indices || vi >= non_nulls) {
                        free(indices);
                        return PARQUETK_ERR_PROTO;
                    }
                    idx = indices[vi++];
                    s = dict->ba_off[idx];
                    e = dict->ba_off[idx + 1u];
                    slen = e - s;
                    if (sc->nullable)
                        parquetk_validity_set(col->validity, (size_t)r, 1);
                    if ((size_t)slen > *budget) {
                        free(indices);
                        return PARQUETK_ERR_LIMIT;
                    }
                    if (ba_buf->len > (size_t)UINT32_MAX - slen) {
                        free(indices);
                        return PARQUETK_ERR_OVERFLOW;
                    }
                    err = parquetk_buf_put_bytes(ba_buf, dict->ba_bytes + s, slen);
                    if (err != PARQUETK_OK) {
                        free(indices);
                        return err;
                    }
                    *budget -= slen;
                    col->offsets[r + 1u] = (uint32_t)ba_buf->len;
                } else {
                    parquetk_validity_set(col->validity, (size_t)r, 0);
                    col->null_count++;
                    col->offsets[r + 1u] = (uint32_t)ba_buf->len;
                }
            }
            free(indices);
            return PARQUETK_OK;
        }

        switch (sc->phys) {
        case PARQUETK_INT32: {
            const int32_t* dv = (const int32_t*)dict->fixed_vals;
            for (i = 0; i < num_rows; i++) {
                uint64_t r = row_base + i;
                if (!def_levels || def_levels[i]) {
                    if (!indices || vi >= non_nulls) {
                        free(indices);
                        return PARQUETK_ERR_PROTO;
                    }
                    if (sc->nullable)
                        parquetk_validity_set(col->validity, (size_t)r, 1);
                    col->v.i32[r] = dv[indices[vi++]];
                } else {
                    parquetk_validity_set(col->validity, (size_t)r, 0);
                    col->v.i32[r] = 0;
                    col->null_count++;
                }
            }
            break;
        }
        case PARQUETK_INT64: {
            const int64_t* dv = (const int64_t*)dict->fixed_vals;
            for (i = 0; i < num_rows; i++) {
                uint64_t r = row_base + i;
                if (!def_levels || def_levels[i]) {
                    if (!indices || vi >= non_nulls) {
                        free(indices);
                        return PARQUETK_ERR_PROTO;
                    }
                    if (sc->nullable)
                        parquetk_validity_set(col->validity, (size_t)r, 1);
                    col->v.i64[r] = dv[indices[vi++]];
                } else {
                    parquetk_validity_set(col->validity, (size_t)r, 0);
                    col->v.i64[r] = 0;
                    col->null_count++;
                }
            }
            break;
        }
        case PARQUETK_FLOAT: {
            const float* dv = (const float*)dict->fixed_vals;
            for (i = 0; i < num_rows; i++) {
                uint64_t r = row_base + i;
                if (!def_levels || def_levels[i]) {
                    if (!indices || vi >= non_nulls) {
                        free(indices);
                        return PARQUETK_ERR_PROTO;
                    }
                    if (sc->nullable)
                        parquetk_validity_set(col->validity, (size_t)r, 1);
                    col->v.f32[r] = dv[indices[vi++]];
                } else {
                    parquetk_validity_set(col->validity, (size_t)r, 0);
                    col->v.f32[r] = 0.0f;
                    col->null_count++;
                }
            }
            break;
        }
        case PARQUETK_DOUBLE: {
            const double* dv = (const double*)dict->fixed_vals;
            for (i = 0; i < num_rows; i++) {
                uint64_t r = row_base + i;
                if (!def_levels || def_levels[i]) {
                    if (!indices || vi >= non_nulls) {
                        free(indices);
                        return PARQUETK_ERR_PROTO;
                    }
                    if (sc->nullable)
                        parquetk_validity_set(col->validity, (size_t)r, 1);
                    col->v.f64[r] = dv[indices[vi++]];
                } else {
                    parquetk_validity_set(col->validity, (size_t)r, 0);
                    col->v.f64[r] = 0.0;
                    col->null_count++;
                }
            }
            break;
        }
        case PARQUETK_FIXED_LEN_BYTE_ARRAY: {
            const uint8_t* dv = (const uint8_t*)dict->fixed_vals;
            size_t fl = (size_t)sc->fixed_len;
            for (i = 0; i < num_rows; i++) {
                uint64_t r = row_base + i;
                if (!def_levels || def_levels[i]) {
                    if (!indices || vi >= non_nulls) {
                        free(indices);
                        return PARQUETK_ERR_PROTO;
                    }
                    if (sc->nullable)
                        parquetk_validity_set(col->validity, (size_t)r, 1);
                    memcpy(col->v.fixed + r * fl, dv + (size_t)indices[vi++] * fl, fl);
                } else {
                    parquetk_validity_set(col->validity, (size_t)r, 0);
                    memset(col->v.fixed + r * fl, 0, fl);
                    col->null_count++;
                }
            }
            break;
        }
        case PARQUETK_BOOL:
        case PARQUETK_BYTE_ARRAY:
        default:
            free(indices);
            return PARQUETK_ERR_UNSUP;
        }
        free(indices);
        return PARQUETK_OK;
    }

    if (encoding == PARQUETK_ENC_DELTA_BINARY_PACKED) {
        size_t consumed = 0;
        if (sc->phys == PARQUETK_INT32) {
            int32_t* tmp = non_nulls ? (int32_t*)malloc((size_t)non_nulls * sizeof(int32_t)) : NULL;
            if (non_nulls && !tmp)
                return PARQUETK_ERR_NOMEM;
            err = parquetk_delta_bp_decode_i32(vals_buf, vals_len, tmp, non_nulls, &consumed);
            if (err == PARQUETK_OK)
                err = scatter_fixed_values(sc->phys, 0, col, row_base, num_rows, def_levels, tmp, non_nulls);
            free(tmp);
            return err;
        }
        if (sc->phys == PARQUETK_INT64) {
            int64_t* tmp = non_nulls ? (int64_t*)malloc((size_t)non_nulls * sizeof(int64_t)) : NULL;
            if (non_nulls && !tmp)
                return PARQUETK_ERR_NOMEM;
            err = parquetk_delta_bp_decode_i64(vals_buf, vals_len, tmp, non_nulls, &consumed);
            if (err == PARQUETK_OK)
                err = scatter_fixed_values(sc->phys, 0, col, row_base, num_rows, def_levels, tmp, non_nulls);
            free(tmp);
            return err;
        }
        return PARQUETK_ERR_UNSUP;
    }

    if (encoding == PARQUETK_ENC_RLE && sc->phys == PARQUETK_BOOL) {
        uint32_t* tmp32 = non_nulls ? (uint32_t*)malloc((size_t)non_nulls * sizeof(uint32_t)) : NULL;
        uint8_t* tmp8 = non_nulls ? (uint8_t*)malloc((size_t)non_nulls) : NULL;
        size_t consumed = 0;
        if (non_nulls && (!tmp32 || !tmp8)) {
            free(tmp32);
            free(tmp8);
            return PARQUETK_ERR_NOMEM;
        }
        if (non_nulls > 0) {
            uint32_t rle_len;
            if (vals_len < 4u) {
                free(tmp32);
                free(tmp8);
                return PARQUETK_ERR_PROTO;
            }
            rle_len = rd_u32_le(vals_buf);
            if ((size_t)rle_len > vals_len - 4u) {
                free(tmp32);
                free(tmp8);
                return PARQUETK_ERR_PROTO;
            }
            err = parquetk_rle_decode(vals_buf + 4u, rle_len, 1u, tmp32, non_nulls, &consumed);
            if (err == PARQUETK_OK) {
                for (i = 0; i < non_nulls; i++)
                    tmp8[i] = (uint8_t)(tmp32[i] & 1u);
            }
        }
        if (err == PARQUETK_OK)
            err = scatter_fixed_values(PARQUETK_BOOL, 0, col, row_base, num_rows, def_levels, tmp8, non_nulls);
        free(tmp32);
        free(tmp8);
        return err;
    }

    if (encoding != PARQUETK_ENC_PLAIN)
        return PARQUETK_ERR_UNSUP;

    if (sc->phys == PARQUETK_BYTE_ARRAY) {
        size_t pos = 0;
        for (i = 0; i < num_rows; i++) {
            uint64_t r = row_base + i;
            if (!def_levels || def_levels[i]) {
                uint32_t slen;
                if (sc->nullable)
                    parquetk_validity_set(col->validity, (size_t)r, 1);
                if (vals_len - pos < 4u)
                    return PARQUETK_ERR_PROTO;
                slen = rd_u32_le(vals_buf + pos);
                pos += 4u;
                if ((size_t)slen > vals_len - pos)
                    return PARQUETK_ERR_PROTO;
                if ((size_t)slen > *budget)
                    return PARQUETK_ERR_LIMIT;
                if (ba_buf->len > (size_t)UINT32_MAX - slen)
                    return PARQUETK_ERR_OVERFLOW;
                err = parquetk_buf_put_bytes(ba_buf, vals_buf + pos, slen);
                if (err != PARQUETK_OK)
                    return err;
                *budget -= slen;
                pos += slen;
                col->offsets[r + 1u] = (uint32_t)ba_buf->len;
            } else {
                parquetk_validity_set(col->validity, (size_t)r, 0);
                col->null_count++;
                col->offsets[r + 1u] = (uint32_t)ba_buf->len;
            }
        }
        return PARQUETK_OK;
    }

    {
        size_t esz = 1u;
        void* tmp = NULL;
        size_t consumed = 0;

        if (!def_levels) {
            if (non_nulls != num_rows)
                return PARQUETK_ERR_PROTO;
            if (num_rows == 0)
                return PARQUETK_OK;
            switch (sc->phys) {
            case PARQUETK_BOOL:
                return parquetk_plain_decode_bool(vals_buf, vals_len, col->v.bools + row_base, num_rows, &consumed);
            case PARQUETK_INT32:
                return parquetk_plain_decode_i32(vals_buf, vals_len, col->v.i32 + row_base, num_rows, &consumed);
            case PARQUETK_INT64:
                return parquetk_plain_decode_i64(vals_buf, vals_len, col->v.i64 + row_base, num_rows, &consumed);
            case PARQUETK_FLOAT:
                return parquetk_plain_decode_f32(vals_buf, vals_len, col->v.f32 + row_base, num_rows, &consumed);
            case PARQUETK_DOUBLE:
                return parquetk_plain_decode_f64(vals_buf, vals_len, col->v.f64 + row_base, num_rows, &consumed);
            case PARQUETK_FIXED_LEN_BYTE_ARRAY:
                return parquetk_plain_decode_fixed(vals_buf, vals_len, (uint32_t)sc->fixed_len,
                    col->v.fixed + row_base * (size_t)sc->fixed_len, num_rows, &consumed);
            case PARQUETK_BYTE_ARRAY:
            default:
                return PARQUETK_ERR_UNSUP;
            }
        }

        if (sc->phys == PARQUETK_INT32 || sc->phys == PARQUETK_FLOAT)
            esz = 4u;
        else if (sc->phys == PARQUETK_INT64 || sc->phys == PARQUETK_DOUBLE)
            esz = 8u;
        else if (sc->phys == PARQUETK_FIXED_LEN_BYTE_ARRAY)
            esz = (size_t)sc->fixed_len;

        if (non_nulls > 0) {
            if ((size_t)non_nulls > SIZE_MAX / esz)
                return PARQUETK_ERR_OVERFLOW;
            tmp = malloc((size_t)non_nulls * esz);
            if (!tmp)
                return PARQUETK_ERR_NOMEM;
            switch (sc->phys) {
            case PARQUETK_BOOL:
                err = parquetk_plain_decode_bool(vals_buf, vals_len, (uint8_t*)tmp, non_nulls, &consumed);
                break;
            case PARQUETK_INT32:
                err = parquetk_plain_decode_i32(vals_buf, vals_len, (int32_t*)tmp, non_nulls, &consumed);
                break;
            case PARQUETK_INT64:
                err = parquetk_plain_decode_i64(vals_buf, vals_len, (int64_t*)tmp, non_nulls, &consumed);
                break;
            case PARQUETK_FLOAT:
                err = parquetk_plain_decode_f32(vals_buf, vals_len, (float*)tmp, non_nulls, &consumed);
                break;
            case PARQUETK_DOUBLE:
                err = parquetk_plain_decode_f64(vals_buf, vals_len, (double*)tmp, non_nulls, &consumed);
                break;
            case PARQUETK_FIXED_LEN_BYTE_ARRAY:
                err = parquetk_plain_decode_fixed(vals_buf, vals_len, (uint32_t)sc->fixed_len,
                    (uint8_t*)tmp, non_nulls, &consumed);
                break;
            case PARQUETK_BYTE_ARRAY:
            default:
                err = PARQUETK_ERR_UNSUP;
                break;
            }
        }
        if (err == PARQUETK_OK)
            err = scatter_fixed_values(sc->phys, sc->fixed_len, col, row_base, num_rows, def_levels, tmp, non_nulls);
        free(tmp);
        return err;
    }
}

static parquetk_err_t read_column_chunk(const uint8_t* file_data, size_t file_len,
    const parquetk_col_schema_t* sc, const parquetk_chunk_meta_t* cm,
    uint64_t rg_rows, parquetk_col_data_t* col, parquetk_buf_t* ba_buf,
    uint64_t row_base, size_t* budget)
{
    dict_state_t dict;
    size_t pos;
    uint64_t rows_done = 0;
    parquetk_err_t err = PARQUETK_OK;

    memset(&dict, 0, sizeof(dict));

    if (cm->data_page_offset < (int64_t)PARQUETK_MAGIC_LEN
        || (uint64_t)cm->data_page_offset >= file_len)
        return PARQUETK_ERR_PROTO;

    if (cm->has_dict_page) {
        parquetk_treader_t dr;
        page_hdr_t dh;
        uint8_t* raw = NULL;

        if (cm->dict_page_offset < (int64_t)PARQUETK_MAGIC_LEN
            || (uint64_t)cm->dict_page_offset >= file_len)
            return PARQUETK_ERR_PROTO;
        pos = (size_t)cm->dict_page_offset;
        parquetk_treader_init(&dr, file_data + pos, file_len - pos);
        err = parse_page_header(&dr, &dh);
        if (err != PARQUETK_OK)
            return err;
        pos += dr.pos;
        if (dh.page_type != 2 || dh.compressed_size < 0 || dh.uncompressed_size < 0 || dh.num_values < 0)
            return PARQUETK_ERR_PROTO;
        if ((size_t)dh.compressed_size > file_len - pos)
            return PARQUETK_ERR_PROTO;
        err = decompress_page(cm->codec, file_data + pos, (size_t)dh.compressed_size,
            (size_t)dh.uncompressed_size, *budget, &raw);
        if (err != PARQUETK_OK)
            return err;
        *budget -= (size_t)dh.uncompressed_size;
        err = decode_dict_page(sc, raw, (size_t)dh.uncompressed_size, (uint32_t)dh.num_values, budget, &dict);
        free(raw);
        if (err != PARQUETK_OK)
            return err;
    }

    pos = (size_t)cm->data_page_offset;
    while (rows_done < rg_rows) {
        parquetk_treader_t pr;
        page_hdr_t ph;

        if (pos >= file_len) {
            err = PARQUETK_ERR_PROTO;
            break;
        }
        parquetk_treader_init(&pr, file_data + pos, file_len - pos);
        err = parse_page_header(&pr, &ph);
        if (err != PARQUETK_OK)
            break;
        pos += pr.pos;

        if (ph.compressed_size < 0 || ph.uncompressed_size < 0 || ph.num_values < 0) {
            err = PARQUETK_ERR_PROTO;
            break;
        }
        if ((size_t)ph.compressed_size > file_len - pos) {
            err = PARQUETK_ERR_PROTO;
            break;
        }

        if (ph.page_type == 2) {
            uint8_t* raw = NULL;
            err = decompress_page(cm->codec, file_data + pos, (size_t)ph.compressed_size,
                (size_t)ph.uncompressed_size, *budget, &raw);
            if (err != PARQUETK_OK)
                break;
            *budget -= (size_t)ph.uncompressed_size;
            err = decode_dict_page(sc, raw, (size_t)ph.uncompressed_size, (uint32_t)ph.num_values, budget, &dict);
            free(raw);
            if (err != PARQUETK_OK)
                break;
            pos += (size_t)ph.compressed_size;
            continue;
        }

        if (ph.page_type != 0 && ph.page_type != 3) {
            pos += (size_t)ph.compressed_size;
            continue;
        }

        if ((uint64_t)ph.num_values > rg_rows - rows_done) {
            err = PARQUETK_ERR_PROTO;
            break;
        }

        if (ph.page_type == 0) {
            uint8_t* raw = NULL;
            size_t raw_len = (size_t)ph.uncompressed_size;
            size_t off = 0;
            uint32_t* def_levels = NULL;
            uint32_t non_nulls = (uint32_t)ph.num_values;

            err = decompress_page(cm->codec, file_data + pos, (size_t)ph.compressed_size,
                raw_len, *budget, &raw);
            if (err != PARQUETK_OK)
                break;
            *budget -= raw_len;
            pos += (size_t)ph.compressed_size;

            if (sc->nullable && ph.num_values > 0) {
                uint32_t def_bytes;
                size_t consumed = 0;
                uint32_t i;
                if (raw_len - off < 4u) {
                    free(raw);
                    err = PARQUETK_ERR_PROTO;
                    break;
                }
                def_bytes = rd_u32_le(raw + off);
                off += 4u;
                if ((size_t)def_bytes > raw_len - off) {
                    free(raw);
                    err = PARQUETK_ERR_PROTO;
                    break;
                }
                def_levels = (uint32_t*)malloc((size_t)ph.num_values * sizeof(uint32_t));
                if (!def_levels) {
                    free(raw);
                    err = PARQUETK_ERR_NOMEM;
                    break;
                }
                err = parquetk_rle_decode(raw + off, def_bytes, 1u, def_levels, (size_t)ph.num_values, &consumed);
                if (err != PARQUETK_OK) {
                    free(def_levels);
                    free(raw);
                    break;
                }
                off += def_bytes;
                non_nulls = 0;
                for (i = 0; i < (uint32_t)ph.num_values; i++)
                    non_nulls += (def_levels[i] != 0) ? 1u : 0u;
            }

            err = decode_data_page_values(sc, ph.encoding, &dict,
                raw + off, raw_len - off,
                def_levels, (uint32_t)ph.num_values, non_nulls,
                col, ba_buf, row_base + rows_done, budget);
            free(def_levels);
            free(raw);
            if (err != PARQUETK_OK)
                break;
            rows_done += (uint64_t)ph.num_values;
        } else {
            size_t comp_len = (size_t)ph.compressed_size;
            size_t uncomp_len = (size_t)ph.uncompressed_size;
            size_t rep_len, def_len, levels_len;
            uint32_t* def_levels = NULL;
            uint32_t non_nulls = (uint32_t)ph.num_values;
            uint8_t* raw_vals = NULL;
            const uint8_t* vals_ptr;
            size_t vals_len;

            if (ph.rep_levels_byte_len < 0 || ph.def_levels_byte_len < 0) {
                err = PARQUETK_ERR_PROTO;
                break;
            }
            rep_len = (size_t)ph.rep_levels_byte_len;
            def_len = (size_t)ph.def_levels_byte_len;
            if (rep_len > comp_len || def_len > comp_len - rep_len) {
                err = PARQUETK_ERR_PROTO;
                break;
            }
            levels_len = rep_len + def_len;
            if (levels_len > uncomp_len) {
                err = PARQUETK_ERR_PROTO;
                break;
            }

            if (sc->nullable && ph.num_values > 0) {
                size_t consumed = 0;
                uint32_t i;
                def_levels = (uint32_t*)malloc((size_t)ph.num_values * sizeof(uint32_t));
                if (!def_levels) {
                    err = PARQUETK_ERR_NOMEM;
                    break;
                }
                err = parquetk_rle_decode(file_data + pos + rep_len, def_len, 1u,
                    def_levels, (size_t)ph.num_values, &consumed);
                if (err != PARQUETK_OK) {
                    free(def_levels);
                    break;
                }
                non_nulls = 0;
                for (i = 0; i < (uint32_t)ph.num_values; i++)
                    non_nulls += (def_levels[i] != 0) ? 1u : 0u;
            }

            vals_len = uncomp_len - levels_len;
            if (ph.is_compressed && cm->codec != PARQUETK_CODEC_UNCOMPRESSED) {
                err = decompress_page(cm->codec, file_data + pos + levels_len,
                    comp_len - levels_len, vals_len, *budget, &raw_vals);
                if (err != PARQUETK_OK) {
                    free(def_levels);
                    break;
                }
                *budget -= vals_len;
                vals_ptr = raw_vals;
            } else {
                if (comp_len - levels_len != vals_len) {
                    free(def_levels);
                    err = PARQUETK_ERR_PROTO;
                    break;
                }
                vals_ptr = file_data + pos + levels_len;
            }
            pos += comp_len;

            err = decode_data_page_values(sc, ph.encoding, &dict,
                vals_ptr, vals_len,
                def_levels, (uint32_t)ph.num_values, non_nulls,
                col, ba_buf, row_base + rows_done, budget);
            free(raw_vals);
            free(def_levels);
            if (err != PARQUETK_OK)
                break;
            rows_done += (uint64_t)ph.num_values;
        }
    }

    dict_state_free(&dict);
    return err;
}

static parquetk_err_t alloc_col_storage(const parquetk_col_schema_t* sc, uint64_t nrows,
    parquetk_col_data_t* col, size_t* budget)
{
    size_t need = 0;

    memset(col, 0, sizeof(*col));
    col->nrows = nrows;

    if (sc->nullable && nrows > 0) {
        size_t vbytes = (size_t)((nrows + 7u) / 8u);
        if (vbytes > *budget)
            return PARQUETK_ERR_LIMIT;
        col->validity = (uint8_t*)calloc(vbytes, 1u);
        if (!col->validity)
            return PARQUETK_ERR_NOMEM;
        *budget -= vbytes;
    }

    if (sc->phys == PARQUETK_BYTE_ARRAY) {
        if (nrows > (uint64_t)(SIZE_MAX / sizeof(uint32_t)) - 1u)
            return PARQUETK_ERR_OVERFLOW;
        need = ((size_t)nrows + 1u) * sizeof(uint32_t);
        if (need > *budget)
            return PARQUETK_ERR_LIMIT;
        col->offsets = (uint32_t*)calloc((size_t)nrows + 1u, sizeof(uint32_t));
        if (!col->offsets)
            return PARQUETK_ERR_NOMEM;
        *budget -= need;
        return PARQUETK_OK;
    }

    if (nrows == 0)
        return PARQUETK_OK;

    {
        size_t esz = 1u;
        if (sc->phys == PARQUETK_INT32 || sc->phys == PARQUETK_FLOAT)
            esz = 4u;
        else if (sc->phys == PARQUETK_INT64 || sc->phys == PARQUETK_DOUBLE)
            esz = 8u;
        else if (sc->phys == PARQUETK_FIXED_LEN_BYTE_ARRAY)
            esz = (size_t)sc->fixed_len;

        if (nrows > (uint64_t)(SIZE_MAX / esz))
            return PARQUETK_ERR_OVERFLOW;
        need = (size_t)nrows * esz;
        if (need > *budget)
            return PARQUETK_ERR_LIMIT;
        col->v.raw = calloc(1u, need);
        if (!col->v.raw)
            return PARQUETK_ERR_NOMEM;
        *budget -= need;
    }
    return PARQUETK_OK;
}

parquetk_err_t parquetk_read(const uint8_t* data, size_t len,
    const parquetk_read_opts_t* opts,
    parquetk_col_schema_t** out_schema, parquetk_col_data_t** out_cols,
    uint32_t* out_ncols, uint64_t* out_nrows)
{
    parquetk_meta_t meta;
    parquetk_err_t err;
    uint32_t* col_map = NULL;
    uint32_t sel_ncols = 0;
    uint32_t* rg_list = NULL;
    uint32_t sel_nrgs = 0;
    uint64_t total_rows = 0;
    parquetk_col_schema_t* sc_out = NULL;
    parquetk_col_data_t* cols_out = NULL;
    parquetk_buf_t* ba_bufs = NULL;
    size_t budget;
    uint32_t i, rgi;

    if (!data || !out_schema || !out_cols || !out_ncols || !out_nrows)
        return PARQUETK_ERR_INVAL;
    *out_schema = NULL;
    *out_cols = NULL;
    *out_ncols = 0;
    *out_nrows = 0;

    budget = (opts && opts->max_bytes > 0) ? opts->max_bytes : PARQUETK_DEFAULT_MAX_BYTES;

    err = parquetk_read_metadata(data, len, &meta);
    if (err != PARQUETK_OK)
        return err;

    if (opts && opts->columns && opts->ncolumns > 0) {
        sel_ncols = opts->ncolumns;
        col_map = (uint32_t*)malloc((size_t)sel_ncols * sizeof(uint32_t));
        if (!col_map) {
            err = PARQUETK_ERR_NOMEM;
            goto fail;
        }
        for (i = 0; i < sel_ncols; i++) {
            uint32_t k;
            int found = 0;
            if (!opts->columns[i]) {
                err = PARQUETK_ERR_INVAL;
                goto fail;
            }
            for (k = 0; k < meta.num_cols; k++) {
                if (strcmp(meta.schema[k].name, opts->columns[i]) == 0) {
                    col_map[i] = k;
                    found = 1;
                    break;
                }
            }
            if (!found) {
                err = PARQUETK_ERR_INVAL;
                goto fail;
            }
        }
    } else {
        sel_ncols = meta.num_cols;
        if (sel_ncols > 0) {
            col_map = (uint32_t*)malloc((size_t)sel_ncols * sizeof(uint32_t));
            if (!col_map) {
                err = PARQUETK_ERR_NOMEM;
                goto fail;
            }
            for (i = 0; i < sel_ncols; i++)
                col_map[i] = i;
        }
    }

    if (opts && opts->row_groups && opts->nrow_groups > 0) {
        sel_nrgs = opts->nrow_groups;
        rg_list = (uint32_t*)malloc((size_t)sel_nrgs * sizeof(uint32_t));
        if (!rg_list) {
            err = PARQUETK_ERR_NOMEM;
            goto fail;
        }
        for (i = 0; i < sel_nrgs; i++) {
            if (opts->row_groups[i] >= meta.num_row_groups) {
                err = PARQUETK_ERR_INVAL;
                goto fail;
            }
            rg_list[i] = opts->row_groups[i];
        }
    } else {
        sel_nrgs = meta.num_row_groups;
        if (sel_nrgs > 0) {
            rg_list = (uint32_t*)malloc((size_t)sel_nrgs * sizeof(uint32_t));
            if (!rg_list) {
                err = PARQUETK_ERR_NOMEM;
                goto fail;
            }
            for (i = 0; i < sel_nrgs; i++)
                rg_list[i] = i;
        }
    }

    for (i = 0; i < sel_nrgs; i++) {
        uint64_t r = meta.row_groups[rg_list[i]].num_rows;
        if (r > UINT64_MAX - total_rows) {
            err = PARQUETK_ERR_OVERFLOW;
            goto fail;
        }
        total_rows += r;
    }

    if (sel_ncols > 0) {
        sc_out = (parquetk_col_schema_t*)calloc(sel_ncols, sizeof(parquetk_col_schema_t));
        cols_out = (parquetk_col_data_t*)calloc(sel_ncols, sizeof(parquetk_col_data_t));
        ba_bufs = (parquetk_buf_t*)calloc(sel_ncols, sizeof(parquetk_buf_t));
        if (!sc_out || !cols_out || !ba_bufs) {
            err = PARQUETK_ERR_NOMEM;
            goto fail;
        }
        for (i = 0; i < sel_ncols; i++) {
            const parquetk_col_schema_t* src = &meta.schema[col_map[i]];
            sc_out[i] = *src;
            sc_out[i].name = dup_str((const uint8_t*)src->name, strlen(src->name));
            if (!sc_out[i].name) {
                err = PARQUETK_ERR_NOMEM;
                goto fail;
            }
            parquetk_buf_init(&ba_bufs[i]);
            err = alloc_col_storage(&sc_out[i], total_rows, &cols_out[i], &budget);
            if (err != PARQUETK_OK)
                goto fail;
        }
    }

    {
        uint64_t row_base = 0;
        for (rgi = 0; rgi < sel_nrgs; rgi++) {
            const parquetk_rg_meta_t* rg = &meta.row_groups[rg_list[rgi]];
            for (i = 0; i < sel_ncols; i++) {
                uint32_t src_col = col_map[i];
                if (src_col >= rg->num_cols) {
                    err = PARQUETK_ERR_PROTO;
                    goto fail;
                }
                err = read_column_chunk(data, len, &sc_out[i], &rg->cols[src_col],
                    rg->num_rows, &cols_out[i], &ba_bufs[i], row_base, &budget);
                if (err != PARQUETK_OK)
                    goto fail;
            }
            row_base += rg->num_rows;
        }
    }

    for (i = 0; i < sel_ncols; i++) {
        if (sc_out[i].phys == PARQUETK_BYTE_ARRAY) {
            cols_out[i].bytes = ba_bufs[i].p;
            cols_out[i].bytes_len = ba_bufs[i].len;
            ba_bufs[i].p = NULL;
        }
    }

    free(ba_bufs);
    free(rg_list);
    free(col_map);
    parquetk_meta_free(&meta);

    *out_schema = sc_out;
    *out_cols = cols_out;
    *out_ncols = sel_ncols;
    *out_nrows = total_rows;
    return PARQUETK_OK;

fail:
    if (ba_bufs) {
        for (i = 0; i < sel_ncols; i++)
            parquetk_buf_free(&ba_bufs[i]);
        free(ba_bufs);
    }
    parquetk_table_free(sc_out, cols_out, sel_ncols);
    free(rg_list);
    free(col_map);
    parquetk_meta_free(&meta);
    return err;
}

static parquetk_err_t write_page_header_v1(parquetk_buf_t* file,
    int32_t page_type, int32_t uncomp_sz, int32_t comp_sz,
    int32_t num_values, int32_t encoding)
{
    parquetk_twriter_t w;
    parquetk_err_t err;

    parquetk_twriter_init(&w);
    err = parquetk_twriter_struct_begin(&w);
    if (err == PARQUETK_OK)
        err = parquetk_twriter_field_i32(&w, 1, page_type);
    if (err == PARQUETK_OK)
        err = parquetk_twriter_field_i32(&w, 2, uncomp_sz);
    if (err == PARQUETK_OK)
        err = parquetk_twriter_field_i32(&w, 3, comp_sz);

    if (err == PARQUETK_OK && page_type == 0) {
        err = parquetk_twriter_field_struct_begin(&w, 5);
        if (err == PARQUETK_OK)
            err = parquetk_twriter_field_i32(&w, 1, num_values);
        if (err == PARQUETK_OK)
            err = parquetk_twriter_field_i32(&w, 2, encoding);
        if (err == PARQUETK_OK)
            err = parquetk_twriter_field_i32(&w, 3, PARQUETK_ENC_RLE);
        if (err == PARQUETK_OK)
            err = parquetk_twriter_field_i32(&w, 4, PARQUETK_ENC_RLE);
        if (err == PARQUETK_OK)
            err = parquetk_twriter_struct_end(&w);
    } else if (err == PARQUETK_OK && page_type == 2) {
        err = parquetk_twriter_field_struct_begin(&w, 7);
        if (err == PARQUETK_OK)
            err = parquetk_twriter_field_i32(&w, 1, num_values);
        if (err == PARQUETK_OK)
            err = parquetk_twriter_field_i32(&w, 2, PARQUETK_ENC_PLAIN);
        if (err == PARQUETK_OK)
            err = parquetk_twriter_struct_end(&w);
    }

    if (err == PARQUETK_OK)
        err = parquetk_twriter_struct_end(&w);
    if (err == PARQUETK_OK)
        err = parquetk_buf_put_bytes(file, w.buf.p, w.buf.len);
    parquetk_twriter_free(&w);
    return err;
}

typedef struct {
    int64_t data_page_offset;
    int64_t dict_page_offset;
    int64_t total_uncompressed;
    int64_t total_compressed;
    int64_t num_values;
    int64_t null_count;
    int has_dict;
    int32_t data_enc;
} written_chunk_t;

static int try_build_dict_i32(const int32_t* vals, uint64_t row_start, uint32_t rg_rows,
    const uint8_t* validity, int nullable,
    parquetk_buf_t* dict_buf, uint32_t* indices, uint32_t* out_dict_cnt, uint32_t* out_nn)
{
    uint32_t cap = 256u;
    int32_t* keys = NULL;
    uint32_t* slots = NULL;
    int32_t* dict_vals = NULL;
    uint32_t dict_cnt = 0;
    uint32_t nn = 0;
    uint32_t i;

    while (cap < rg_rows * 2u && cap < 131072u)
        cap <<= 1;
    keys = (int32_t*)calloc(cap, sizeof(int32_t));
    slots = (uint32_t*)calloc(cap, sizeof(uint32_t));
    dict_vals = (int32_t*)malloc((size_t)(rg_rows < PARQUETK_MAX_DICT_ENTRIES ? rg_rows : PARQUETK_MAX_DICT_ENTRIES) * sizeof(int32_t));
    if (!keys || !slots || !dict_vals) {
        free(keys);
        free(slots);
        free(dict_vals);
        return 0;
    }

    for (i = 0; i < rg_rows; i++) {
        uint64_t r = row_start + i;
        int32_t v;
        uint32_t h, idx;
        if (nullable && !parquetk_validity_get(validity, (size_t)r))
            continue;
        v = vals[r];
        h = (uint32_t)(((uint32_t)v * 2654435761u) & (cap - 1u));
        for (;;) {
            if (slots[h] == 0) {
                if (dict_cnt >= PARQUETK_MAX_DICT_ENTRIES || dict_cnt * 2u >= cap) {
                    free(keys);
                    free(slots);
                    free(dict_vals);
                    return 0;
                }
                idx = dict_cnt++;
                keys[h] = v;
                slots[h] = idx + 1u;
                dict_vals[idx] = v;
                break;
            }
            if (keys[h] == v) {
                idx = slots[h] - 1u;
                break;
            }
            h = (h + 1u) & (cap - 1u);
        }
        indices[nn++] = idx;
    }

    if (nn == 0 || parquetk_plain_encode_i32(dict_vals, dict_cnt, dict_buf) != PARQUETK_OK) {
        free(keys);
        free(slots);
        free(dict_vals);
        return 0;
    }
    *out_dict_cnt = dict_cnt;
    *out_nn = nn;
    free(keys);
    free(slots);
    free(dict_vals);
    return 1;
}

static int try_build_dict_i64(const int64_t* vals, uint64_t row_start, uint32_t rg_rows,
    const uint8_t* validity, int nullable,
    parquetk_buf_t* dict_buf, uint32_t* indices, uint32_t* out_dict_cnt, uint32_t* out_nn)
{
    uint32_t cap = 256u;
    int64_t* keys = NULL;
    uint32_t* slots = NULL;
    int64_t* dict_vals = NULL;
    uint32_t dict_cnt = 0;
    uint32_t nn = 0;
    uint32_t i;

    while (cap < rg_rows * 2u && cap < 131072u)
        cap <<= 1;
    keys = (int64_t*)calloc(cap, sizeof(int64_t));
    slots = (uint32_t*)calloc(cap, sizeof(uint32_t));
    dict_vals = (int64_t*)malloc((size_t)(rg_rows < PARQUETK_MAX_DICT_ENTRIES ? rg_rows : PARQUETK_MAX_DICT_ENTRIES) * sizeof(int64_t));
    if (!keys || !slots || !dict_vals) {
        free(keys);
        free(slots);
        free(dict_vals);
        return 0;
    }

    for (i = 0; i < rg_rows; i++) {
        uint64_t r = row_start + i;
        int64_t v;
        uint32_t h, idx;
        if (nullable && !parquetk_validity_get(validity, (size_t)r))
            continue;
        v = vals[r];
        h = (uint32_t)((((uint64_t)v * 11400714819323198485ULL) >> 32) & (cap - 1u));
        for (;;) {
            if (slots[h] == 0) {
                if (dict_cnt >= PARQUETK_MAX_DICT_ENTRIES || dict_cnt * 2u >= cap) {
                    free(keys);
                    free(slots);
                    free(dict_vals);
                    return 0;
                }
                idx = dict_cnt++;
                keys[h] = v;
                slots[h] = idx + 1u;
                dict_vals[idx] = v;
                break;
            }
            if (keys[h] == v) {
                idx = slots[h] - 1u;
                break;
            }
            h = (h + 1u) & (cap - 1u);
        }
        indices[nn++] = idx;
    }

    if (nn == 0 || parquetk_plain_encode_i64(dict_vals, dict_cnt, dict_buf) != PARQUETK_OK) {
        free(keys);
        free(slots);
        free(dict_vals);
        return 0;
    }
    *out_dict_cnt = dict_cnt;
    *out_nn = nn;
    free(keys);
    free(slots);
    free(dict_vals);
    return 1;
}

static int try_build_dict_ba(const parquetk_col_data_t* col, uint64_t row_start, uint32_t rg_rows,
    int nullable, parquetk_buf_t* dict_buf, uint32_t* indices, uint32_t* out_dict_cnt, uint32_t* out_nn)
{
    uint32_t cap = 256u;
    uint64_t* slot_row = NULL;
    uint32_t* slot_id = NULL;
    uint32_t dict_cnt = 0;
    uint32_t nn = 0;
    uint32_t i;

    while (cap < rg_rows * 2u && cap < 131072u)
        cap <<= 1;
    slot_row = (uint64_t*)calloc(cap, sizeof(uint64_t));
    slot_id = (uint32_t*)calloc(cap, sizeof(uint32_t));
    if (!slot_row || !slot_id) {
        free(slot_row);
        free(slot_id);
        return 0;
    }

    for (i = 0; i < rg_rows; i++) {
        uint64_t r = row_start + i;
        uint32_t s, e, slen, h, idx;
        const uint8_t* ptr;
        if (nullable && !parquetk_validity_get(col->validity, (size_t)r))
            continue;
        s = col->offsets[r];
        e = col->offsets[r + 1u];
        if (e < s) {
            free(slot_row);
            free(slot_id);
            return 0;
        }
        slen = e - s;
        ptr = slen ? (col->bytes + s) : (const uint8_t*)"";
        h = (uint32_t)(fnv1a_bytes(ptr, slen) & (cap - 1u));
        for (;;) {
            if (slot_id[h] == 0) {
                if (dict_cnt >= PARQUETK_MAX_DICT_ENTRIES || dict_cnt * 2u >= cap) {
                    free(slot_row);
                    free(slot_id);
                    return 0;
                }
                idx = dict_cnt++;
                slot_row[h] = r;
                slot_id[h] = idx + 1u;
                if (parquetk_buf_put_u32_le(dict_buf, slen) != PARQUETK_OK
                    || (slen > 0 && parquetk_buf_put_bytes(dict_buf, ptr, slen) != PARQUETK_OK)) {
                    free(slot_row);
                    free(slot_id);
                    return 0;
                }
                break;
            }
            {
                uint64_t er = slot_row[h];
                uint32_t es = col->offsets[er];
                uint32_t ee = col->offsets[er + 1u];
                if (ee - es == slen && (slen == 0 || memcmp(col->bytes + es, ptr, slen) == 0)) {
                    idx = slot_id[h] - 1u;
                    break;
                }
            }
            h = (h + 1u) & (cap - 1u);
        }
        indices[nn++] = idx;
    }

    free(slot_row);
    free(slot_id);
    if (nn == 0)
        return 0;
    *out_dict_cnt = dict_cnt;
    *out_nn = nn;
    return 1;
}

static parquetk_err_t write_column_chunk(parquetk_buf_t* file,
    const parquetk_col_schema_t* sc, const parquetk_col_data_t* col,
    uint64_t row_start, uint32_t rg_rows,
    parquetk_codec_t codec, int use_dict,
    written_chunk_t* wc)
{
    parquetk_buf_t page_raw;
    parquetk_buf_t def_buf;
    parquetk_buf_t dict_raw;
    uint32_t* def_levels = NULL;
    uint32_t* dict_indices = NULL;
    uint32_t non_nulls = 0;
    uint32_t dict_cnt = 0;
    uint32_t i;
    int used_dict = 0;
    parquetk_err_t err = PARQUETK_OK;

    memset(wc, 0, sizeof(*wc));
    wc->num_values = (int64_t)rg_rows;
    wc->data_enc = PARQUETK_ENC_PLAIN;
    parquetk_buf_init(&page_raw);
    parquetk_buf_init(&def_buf);
    parquetk_buf_init(&dict_raw);

    if (sc->nullable && rg_rows > 0) {
        def_levels = (uint32_t*)malloc((size_t)rg_rows * sizeof(uint32_t));
        if (!def_levels)
            return PARQUETK_ERR_NOMEM;
        for (i = 0; i < rg_rows; i++) {
            int ok = parquetk_validity_get(col->validity, (size_t)(row_start + i));
            def_levels[i] = ok ? 1u : 0u;
            non_nulls += ok ? 1u : 0u;
        }
        wc->null_count = (int64_t)(rg_rows - non_nulls);
        err = parquetk_rle_encode(def_levels, rg_rows, 1u, &def_buf);
        if (err != PARQUETK_OK)
            goto done;
        if (def_buf.len > (size_t)INT32_MAX) {
            err = PARQUETK_ERR_OVERFLOW;
            goto done;
        }
        err = parquetk_buf_put_u32_le(&page_raw, (uint32_t)def_buf.len);
        if (err == PARQUETK_OK)
            err = parquetk_buf_put_bytes(&page_raw, def_buf.p, def_buf.len);
        if (err != PARQUETK_OK)
            goto done;
    } else {
        non_nulls = rg_rows;
    }

    if (use_dict && non_nulls > 0
        && (sc->phys == PARQUETK_INT32 || sc->phys == PARQUETK_INT64 || sc->phys == PARQUETK_BYTE_ARRAY)) {
        dict_indices = (uint32_t*)malloc((size_t)non_nulls * sizeof(uint32_t));
        if (dict_indices) {
            uint32_t nn_check = 0;
            if (sc->phys == PARQUETK_INT32)
                used_dict = try_build_dict_i32(col->v.i32, row_start, rg_rows,
                    col->validity, sc->nullable, &dict_raw, dict_indices, &dict_cnt, &nn_check);
            else if (sc->phys == PARQUETK_INT64)
                used_dict = try_build_dict_i64(col->v.i64, row_start, rg_rows,
                    col->validity, sc->nullable, &dict_raw, dict_indices, &dict_cnt, &nn_check);
            else
                used_dict = try_build_dict_ba(col, row_start, rg_rows,
                    sc->nullable, &dict_raw, dict_indices, &dict_cnt, &nn_check);
            if (!used_dict) {
                parquetk_buf_free(&dict_raw);
                parquetk_buf_init(&dict_raw);
            }
        }
    }

    if (used_dict) {
        uint8_t* dcomp = NULL;
        size_t dcomp_len = 0;
        size_t hdr_start = file->len;
        unsigned bw = bit_width_for_count(dict_cnt);

        wc->has_dict = 1;
        wc->dict_page_offset = (int64_t)file->len;
        wc->data_enc = PARQUETK_ENC_RLE_DICT;

        err = compress_page(codec, dict_raw.p, dict_raw.len, &dcomp, &dcomp_len);
        if (err != PARQUETK_OK)
            goto done;
        if (dict_raw.len > (size_t)INT32_MAX || dcomp_len > (size_t)INT32_MAX || dict_cnt > (uint32_t)INT32_MAX) {
            free(dcomp);
            err = PARQUETK_ERR_OVERFLOW;
            goto done;
        }
        err = write_page_header_v1(file, 2, (int32_t)dict_raw.len, (int32_t)dcomp_len, (int32_t)dict_cnt, PARQUETK_ENC_PLAIN);
        if (err == PARQUETK_OK)
            err = parquetk_buf_put_bytes(file, dcomp, dcomp_len);
        free(dcomp);
        if (err != PARQUETK_OK)
            goto done;
        {
            size_t hdr_len = (file->len - dcomp_len) - hdr_start;
            wc->total_uncompressed += (int64_t)(hdr_len + dict_raw.len);
            wc->total_compressed += (int64_t)(hdr_len + dcomp_len);
        }

        err = parquetk_buf_put_u8(&page_raw, (uint8_t)bw);
        if (err == PARQUETK_OK)
            err = parquetk_rle_encode(dict_indices, non_nulls, bw, &page_raw);
        if (err != PARQUETK_OK)
            goto done;
    } else if (non_nulls > 0) {
        if (!sc->nullable || !def_levels) {
            switch (sc->phys) {
            case PARQUETK_BOOL:
                err = parquetk_plain_encode_bool(col->v.bools + row_start, rg_rows, &page_raw);
                break;
            case PARQUETK_INT32:
                err = parquetk_plain_encode_i32(col->v.i32 + row_start, rg_rows, &page_raw);
                break;
            case PARQUETK_INT64:
                err = parquetk_plain_encode_i64(col->v.i64 + row_start, rg_rows, &page_raw);
                break;
            case PARQUETK_FLOAT:
                err = parquetk_plain_encode_f32(col->v.f32 + row_start, rg_rows, &page_raw);
                break;
            case PARQUETK_DOUBLE:
                err = parquetk_plain_encode_f64(col->v.f64 + row_start, rg_rows, &page_raw);
                break;
            case PARQUETK_FIXED_LEN_BYTE_ARRAY:
                err = parquetk_plain_encode_fixed(col->v.fixed + row_start * (size_t)sc->fixed_len,
                    rg_rows, (uint32_t)sc->fixed_len, &page_raw);
                break;
            case PARQUETK_BYTE_ARRAY:
                err = parquetk_plain_encode_byte_array(col->offsets + row_start, col->bytes, rg_rows, &page_raw);
                break;
            default:
                err = PARQUETK_ERR_UNSUP;
                break;
            }
        } else {
            switch (sc->phys) {
            case PARQUETK_BOOL: {
                uint8_t* tmp = (uint8_t*)malloc(non_nulls);
                uint32_t vi = 0;
                if (!tmp) {
                    err = PARQUETK_ERR_NOMEM;
                    break;
                }
                for (i = 0; i < rg_rows; i++) {
                    if (def_levels[i])
                        tmp[vi++] = col->v.bools[row_start + i];
                }
                err = parquetk_plain_encode_bool(tmp, non_nulls, &page_raw);
                free(tmp);
                break;
            }
            case PARQUETK_INT32: {
                int32_t* tmp = (int32_t*)malloc((size_t)non_nulls * sizeof(int32_t));
                uint32_t vi = 0;
                if (!tmp) {
                    err = PARQUETK_ERR_NOMEM;
                    break;
                }
                for (i = 0; i < rg_rows; i++) {
                    if (def_levels[i])
                        tmp[vi++] = col->v.i32[row_start + i];
                }
                err = parquetk_plain_encode_i32(tmp, non_nulls, &page_raw);
                free(tmp);
                break;
            }
            case PARQUETK_INT64: {
                int64_t* tmp = (int64_t*)malloc((size_t)non_nulls * sizeof(int64_t));
                uint32_t vi = 0;
                if (!tmp) {
                    err = PARQUETK_ERR_NOMEM;
                    break;
                }
                for (i = 0; i < rg_rows; i++) {
                    if (def_levels[i])
                        tmp[vi++] = col->v.i64[row_start + i];
                }
                err = parquetk_plain_encode_i64(tmp, non_nulls, &page_raw);
                free(tmp);
                break;
            }
            case PARQUETK_FLOAT: {
                float* tmp = (float*)malloc((size_t)non_nulls * sizeof(float));
                uint32_t vi = 0;
                if (!tmp) {
                    err = PARQUETK_ERR_NOMEM;
                    break;
                }
                for (i = 0; i < rg_rows; i++) {
                    if (def_levels[i])
                        tmp[vi++] = col->v.f32[row_start + i];
                }
                err = parquetk_plain_encode_f32(tmp, non_nulls, &page_raw);
                free(tmp);
                break;
            }
            case PARQUETK_DOUBLE: {
                double* tmp = (double*)malloc((size_t)non_nulls * sizeof(double));
                uint32_t vi = 0;
                if (!tmp) {
                    err = PARQUETK_ERR_NOMEM;
                    break;
                }
                for (i = 0; i < rg_rows; i++) {
                    if (def_levels[i])
                        tmp[vi++] = col->v.f64[row_start + i];
                }
                err = parquetk_plain_encode_f64(tmp, non_nulls, &page_raw);
                free(tmp);
                break;
            }
            case PARQUETK_FIXED_LEN_BYTE_ARRAY: {
                size_t fl = (size_t)sc->fixed_len;
                for (i = 0; i < rg_rows; i++) {
                    if (def_levels[i]) {
                        err = parquetk_buf_put_bytes(&page_raw,
                            col->v.fixed + (row_start + i) * fl, fl);
                        if (err != PARQUETK_OK)
                            break;
                    }
                }
                break;
            }
            case PARQUETK_BYTE_ARRAY:
                for (i = 0; i < rg_rows; i++) {
                    if (def_levels[i]) {
                        uint32_t s = col->offsets[row_start + i];
                        uint32_t e = col->offsets[row_start + i + 1u];
                        if (e < s) {
                            err = PARQUETK_ERR_INVAL;
                            break;
                        }
                        err = parquetk_buf_put_u32_le(&page_raw, e - s);
                        if (err == PARQUETK_OK && e > s)
                            err = parquetk_buf_put_bytes(&page_raw, col->bytes + s, e - s);
                        if (err != PARQUETK_OK)
                            break;
                    }
                }
                break;
            default:
                err = PARQUETK_ERR_UNSUP;
                break;
            }
        }
        if (err != PARQUETK_OK)
            goto done;
    }

    {
        uint8_t* comp = NULL;
        size_t comp_len = 0;
        size_t hdr_start = file->len;

        wc->data_page_offset = (int64_t)file->len;
        err = compress_page(codec, page_raw.p ? page_raw.p : (const uint8_t*)"", page_raw.len, &comp, &comp_len);
        if (err != PARQUETK_OK)
            goto done;
        if (page_raw.len > (size_t)INT32_MAX || comp_len > (size_t)INT32_MAX || rg_rows > (uint32_t)INT32_MAX) {
            free(comp);
            err = PARQUETK_ERR_OVERFLOW;
            goto done;
        }
        err = write_page_header_v1(file, 0, (int32_t)page_raw.len, (int32_t)comp_len, (int32_t)rg_rows, wc->data_enc);
        if (err == PARQUETK_OK)
            err = parquetk_buf_put_bytes(file, comp, comp_len);
        free(comp);
        if (err != PARQUETK_OK)
            goto done;
        {
            size_t hdr_len = (file->len - comp_len) - hdr_start;
            wc->total_uncompressed += (int64_t)(hdr_len + page_raw.len);
            wc->total_compressed += (int64_t)(hdr_len + comp_len);
        }
    }

done:
    free(dict_indices);
    free(def_levels);
    parquetk_buf_free(&dict_raw);
    parquetk_buf_free(&def_buf);
    parquetk_buf_free(&page_raw);
    return err;
}

static parquetk_err_t write_schema_logical(parquetk_twriter_t* w, parquetk_logical_t log)
{
    parquetk_err_t err = PARQUETK_OK;
    int32_t ct = -1;

    switch (log) {
    case PARQUETK_LOG_NONE:
        break;
    case PARQUETK_LOG_UTF8: ct = 0; break;
    case PARQUETK_LOG_DATE: ct = 6; break;
    case PARQUETK_LOG_TIMESTAMP_MS: ct = 9; break;
    case PARQUETK_LOG_TIMESTAMP_US: ct = 10; break;
    case PARQUETK_LOG_UINT8: ct = 11; break;
    case PARQUETK_LOG_UINT16: ct = 12; break;
    case PARQUETK_LOG_UINT32: ct = 13; break;
    case PARQUETK_LOG_UINT64: ct = 14; break;
    case PARQUETK_LOG_INT8: ct = 15; break;
    case PARQUETK_LOG_INT16: ct = 16; break;
    case PARQUETK_LOG_INT32: ct = 17; break;
    case PARQUETK_LOG_INT64: ct = 18; break;
    case PARQUETK_LOG_JSON: ct = 19; break;
    case PARQUETK_LOG_TIMESTAMP_NS:
    case PARQUETK_LOG_UUID:
    default: break;
    }

    if (ct >= 0) {
        err = parquetk_twriter_field_i32(w, 6, ct);
        if (err != PARQUETK_OK)
            return err;
    }

    if (log == PARQUETK_LOG_NONE)
        return PARQUETK_OK;

    err = parquetk_twriter_field_struct_begin(w, 10);
    if (err != PARQUETK_OK)
        return err;

    switch (log) {
    case PARQUETK_LOG_NONE:
        break;
    case PARQUETK_LOG_UTF8:
        err = parquetk_twriter_field_struct_begin(w, 1);
        if (err == PARQUETK_OK)
            err = parquetk_twriter_struct_end(w);
        break;
    case PARQUETK_LOG_DATE:
        err = parquetk_twriter_field_struct_begin(w, 6);
        if (err == PARQUETK_OK)
            err = parquetk_twriter_struct_end(w);
        break;
    case PARQUETK_LOG_JSON:
        err = parquetk_twriter_field_struct_begin(w, 12);
        if (err == PARQUETK_OK)
            err = parquetk_twriter_struct_end(w);
        break;
    case PARQUETK_LOG_UUID:
        err = parquetk_twriter_field_struct_begin(w, 14);
        if (err == PARQUETK_OK)
            err = parquetk_twriter_struct_end(w);
        break;
    case PARQUETK_LOG_TIMESTAMP_MS:
    case PARQUETK_LOG_TIMESTAMP_US:
    case PARQUETK_LOG_TIMESTAMP_NS: {
        int16_t unit_fid = (log == PARQUETK_LOG_TIMESTAMP_MS) ? 1
            : ((log == PARQUETK_LOG_TIMESTAMP_US) ? 2 : 3);
        err = parquetk_twriter_field_struct_begin(w, 8);
        if (err == PARQUETK_OK)
            err = parquetk_twriter_field_bool(w, 1, 1);
        if (err == PARQUETK_OK)
            err = parquetk_twriter_field_struct_begin(w, 2);
        if (err == PARQUETK_OK)
            err = parquetk_twriter_field_struct_begin(w, unit_fid);
        if (err == PARQUETK_OK)
            err = parquetk_twriter_struct_end(w);
        if (err == PARQUETK_OK)
            err = parquetk_twriter_struct_end(w);
        if (err == PARQUETK_OK)
            err = parquetk_twriter_struct_end(w);
        break;
    }
    case PARQUETK_LOG_INT8:
    case PARQUETK_LOG_INT16:
    case PARQUETK_LOG_INT32:
    case PARQUETK_LOG_INT64:
    case PARQUETK_LOG_UINT8:
    case PARQUETK_LOG_UINT16:
    case PARQUETK_LOG_UINT32:
    case PARQUETK_LOG_UINT64: {
        int8_t bw = 32;
        int is_signed = 1;
        if (log == PARQUETK_LOG_INT8 || log == PARQUETK_LOG_UINT8) bw = 8;
        else if (log == PARQUETK_LOG_INT16 || log == PARQUETK_LOG_UINT16) bw = 16;
        else if (log == PARQUETK_LOG_INT64 || log == PARQUETK_LOG_UINT64) bw = 64;
        if (log >= PARQUETK_LOG_UINT8) is_signed = 0;
        err = parquetk_twriter_field_struct_begin(w, 10);
        if (err == PARQUETK_OK)
            err = parquetk_twriter_field_byte(w, 1, bw);
        if (err == PARQUETK_OK)
            err = parquetk_twriter_field_bool(w, 2, is_signed);
        if (err == PARQUETK_OK)
            err = parquetk_twriter_struct_end(w);
        break;
    }
    default:
        break;
    }

    if (err != PARQUETK_OK)
        return err;
    return parquetk_twriter_struct_end(w);
}

parquetk_err_t parquetk_write(const parquetk_col_schema_t* schema,
    const parquetk_col_data_t* cols, uint32_t ncols, uint64_t nrows,
    const parquetk_write_opts_t* opts, uint8_t** out, size_t* out_len)
{
    parquetk_codec_t codec = opts ? opts->codec : PARQUETK_CODEC_UNCOMPRESSED;
    uint32_t rg_size = (opts && opts->row_group_size > 0) ? opts->row_group_size : PARQUETK_DEFAULT_ROW_GROUP_SIZE;
    int use_dict = opts ? opts->use_dictionary : 0;
    uint32_t nrgs = 0;
    written_chunk_t* chunks = NULL;
    uint64_t* rg_nrows = NULL;
    parquetk_buf_t file;
    parquetk_twriter_t fw;
    parquetk_err_t err = PARQUETK_OK;
    uint32_t rgi, ci;

    if (!out || !out_len || (ncols > 0 && (!schema || !cols)))
        return PARQUETK_ERR_INVAL;
    if (ncols > PARQUETK_MAX_COLS)
        return PARQUETK_ERR_LIMIT;
    *out = NULL;
    *out_len = 0;

    for (ci = 0; ci < ncols; ci++) {
        if (!schema[ci].name || !is_valid_phys((int32_t)schema[ci].phys))
            return PARQUETK_ERR_INVAL;
        if (schema[ci].phys == PARQUETK_FIXED_LEN_BYTE_ARRAY && schema[ci].fixed_len <= 0)
            return PARQUETK_ERR_INVAL;
    }

    if (nrows > 0) {
        uint64_t n = (nrows - 1u) / (uint64_t)rg_size + 1u;
        if (n > PARQUETK_MAX_RGS)
            return PARQUETK_ERR_LIMIT;
        nrgs = (uint32_t)n;
    }

    parquetk_buf_init(&file);
    parquetk_twriter_init(&fw);

    err = parquetk_buf_put_bytes(&file, "PAR1", 4u);
    if (err != PARQUETK_OK)
        goto fail;

    if (nrgs > 0 && ncols > 0) {
        chunks = (written_chunk_t*)calloc((size_t)nrgs * (size_t)ncols, sizeof(written_chunk_t));
        rg_nrows = (uint64_t*)calloc(nrgs, sizeof(uint64_t));
        if (!chunks || !rg_nrows) {
            err = PARQUETK_ERR_NOMEM;
            goto fail;
        }
        for (rgi = 0; rgi < nrgs; rgi++) {
            uint64_t rstart = (uint64_t)rgi * (uint64_t)rg_size;
            uint64_t rem = nrows - rstart;
            uint32_t rcnt = rem > (uint64_t)rg_size ? rg_size : (uint32_t)rem;
            rg_nrows[rgi] = rcnt;
            for (ci = 0; ci < ncols; ci++) {
                err = write_column_chunk(&file, &schema[ci], &cols[ci],
                    rstart, rcnt, codec, use_dict, &chunks[(size_t)rgi * ncols + ci]);
                if (err != PARQUETK_OK)
                    goto fail;
            }
        }
    } else if (nrgs > 0) {
        rg_nrows = (uint64_t*)calloc(nrgs, sizeof(uint64_t));
        if (!rg_nrows) {
            err = PARQUETK_ERR_NOMEM;
            goto fail;
        }
        for (rgi = 0; rgi < nrgs; rgi++) {
            uint64_t rstart = (uint64_t)rgi * (uint64_t)rg_size;
            uint64_t rem = nrows - rstart;
            rg_nrows[rgi] = rem > (uint64_t)rg_size ? rg_size : rem;
        }
    }

    err = parquetk_twriter_struct_begin(&fw);
    if (err == PARQUETK_OK)
        err = parquetk_twriter_field_i32(&fw, 1, 1);
    if (err == PARQUETK_OK)
        err = parquetk_twriter_field_list_begin(&fw, 2, PARQUETK_THRIFT_STRUCT, ncols + 1u);
    if (err != PARQUETK_OK)
        goto fail;

    err = parquetk_twriter_struct_begin(&fw);
    if (err == PARQUETK_OK)
        err = parquetk_twriter_field_str(&fw, 4, "schema");
    if (err == PARQUETK_OK)
        err = parquetk_twriter_field_i32(&fw, 5, (int32_t)ncols);
    if (err == PARQUETK_OK)
        err = parquetk_twriter_struct_end(&fw);
    if (err != PARQUETK_OK)
        goto fail;

    for (ci = 0; ci < ncols; ci++) {
        err = parquetk_twriter_struct_begin(&fw);
        if (err == PARQUETK_OK)
            err = parquetk_twriter_field_i32(&fw, 1, (int32_t)schema[ci].phys);
        if (err == PARQUETK_OK && schema[ci].phys == PARQUETK_FIXED_LEN_BYTE_ARRAY)
            err = parquetk_twriter_field_i32(&fw, 2, schema[ci].fixed_len);
        if (err == PARQUETK_OK)
            err = parquetk_twriter_field_i32(&fw, 3, schema[ci].nullable ? 1 : 0);
        if (err == PARQUETK_OK)
            err = parquetk_twriter_field_str(&fw, 4, schema[ci].name);
        if (err == PARQUETK_OK)
            err = write_schema_logical(&fw, schema[ci].logical);
        if (err == PARQUETK_OK)
            err = parquetk_twriter_struct_end(&fw);
        if (err != PARQUETK_OK)
            goto fail;
    }

    err = parquetk_twriter_field_i64(&fw, 3, (int64_t)nrows);
    if (err == PARQUETK_OK)
        err = parquetk_twriter_field_list_begin(&fw, 4, PARQUETK_THRIFT_STRUCT, nrgs);
    if (err != PARQUETK_OK)
        goto fail;

    for (rgi = 0; rgi < nrgs; rgi++) {
        int64_t rg_bytes = 0;
        err = parquetk_twriter_struct_begin(&fw);
        if (err == PARQUETK_OK)
            err = parquetk_twriter_field_list_begin(&fw, 1, PARQUETK_THRIFT_STRUCT, ncols);
        if (err != PARQUETK_OK)
            goto fail;
        for (ci = 0; ci < ncols; ci++) {
            const written_chunk_t* wc = &chunks[(size_t)rgi * ncols + ci];
            int64_t first_off = wc->has_dict ? wc->dict_page_offset : wc->data_page_offset;
            rg_bytes += wc->total_uncompressed;

            err = parquetk_twriter_struct_begin(&fw);
            if (err == PARQUETK_OK)
                err = parquetk_twriter_field_i64(&fw, 2, first_off);
            if (err == PARQUETK_OK)
                err = parquetk_twriter_field_struct_begin(&fw, 3);
            if (err == PARQUETK_OK)
                err = parquetk_twriter_field_i32(&fw, 1, (int32_t)schema[ci].phys);
            if (err == PARQUETK_OK) {
                uint32_t nenc = wc->has_dict ? 3u : 2u;
                err = parquetk_twriter_field_list_begin(&fw, 2, PARQUETK_THRIFT_I32, nenc);
                if (err == PARQUETK_OK)
                    err = parquetk_twriter_write_i32(&fw, PARQUETK_ENC_PLAIN);
                if (err == PARQUETK_OK && wc->has_dict)
                    err = parquetk_twriter_write_i32(&fw, PARQUETK_ENC_RLE_DICT);
                if (err == PARQUETK_OK)
                    err = parquetk_twriter_write_i32(&fw, PARQUETK_ENC_RLE);
            }
            if (err == PARQUETK_OK)
                err = parquetk_twriter_field_list_begin(&fw, 3, PARQUETK_THRIFT_BINARY, 1u);
            if (err == PARQUETK_OK)
                err = parquetk_twriter_write_str(&fw, schema[ci].name);
            if (err == PARQUETK_OK)
                err = parquetk_twriter_field_i32(&fw, 4, (int32_t)codec);
            if (err == PARQUETK_OK)
                err = parquetk_twriter_field_i64(&fw, 5, wc->num_values);
            if (err == PARQUETK_OK)
                err = parquetk_twriter_field_i64(&fw, 6, wc->total_uncompressed);
            if (err == PARQUETK_OK)
                err = parquetk_twriter_field_i64(&fw, 7, wc->total_compressed);
            if (err == PARQUETK_OK)
                err = parquetk_twriter_field_i64(&fw, 9, wc->data_page_offset);
            if (err == PARQUETK_OK && wc->has_dict)
                err = parquetk_twriter_field_i64(&fw, 11, wc->dict_page_offset);
            if (err == PARQUETK_OK) {
                err = parquetk_twriter_field_struct_begin(&fw, 12);
                if (err == PARQUETK_OK)
                    err = parquetk_twriter_field_i64(&fw, 3, wc->null_count);
                if (err == PARQUETK_OK)
                    err = parquetk_twriter_struct_end(&fw);
            }
            if (err == PARQUETK_OK)
                err = parquetk_twriter_struct_end(&fw);
            if (err == PARQUETK_OK)
                err = parquetk_twriter_struct_end(&fw);
            if (err != PARQUETK_OK)
                goto fail;
        }
        err = parquetk_twriter_field_i64(&fw, 2, rg_bytes);
        if (err == PARQUETK_OK)
            err = parquetk_twriter_field_i64(&fw, 3, (int64_t)rg_nrows[rgi]);
        if (err == PARQUETK_OK)
            err = parquetk_twriter_struct_end(&fw);
        if (err != PARQUETK_OK)
            goto fail;
    }

    err = parquetk_twriter_field_str(&fw, 6, "dynajs-parquetk");
    if (err == PARQUETK_OK)
        err = parquetk_twriter_struct_end(&fw);
    if (err != PARQUETK_OK)
        goto fail;

    if (fw.buf.len > (size_t)UINT32_MAX) {
        err = PARQUETK_ERR_OVERFLOW;
        goto fail;
    }
    err = parquetk_buf_put_bytes(&file, fw.buf.p, fw.buf.len);
    if (err == PARQUETK_OK)
        err = parquetk_buf_put_u32_le(&file, (uint32_t)fw.buf.len);
    if (err == PARQUETK_OK)
        err = parquetk_buf_put_bytes(&file, "PAR1", 4u);
    if (err != PARQUETK_OK)
        goto fail;

    free(chunks);
    free(rg_nrows);
    parquetk_twriter_free(&fw);
    *out = file.p;
    *out_len = file.len;
    return PARQUETK_OK;

fail:
    free(chunks);
    free(rg_nrows);
    parquetk_twriter_free(&fw);
    parquetk_buf_free(&file);
    return err;
}
