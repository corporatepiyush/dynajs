#ifndef PARQUETK_H
#define PARQUETK_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    PARQUETK_OK = 0,
    PARQUETK_ERR_PROTO = -1,
    PARQUETK_ERR_OVERFLOW = -2,
    PARQUETK_ERR_NOMEM = -3,
    PARQUETK_ERR_INVAL = -4,
    PARQUETK_ERR_LIMIT = -5,
    PARQUETK_ERR_COMPRESS = -6,
    PARQUETK_ERR_UNSUP = -7
} parquetk_err_t;

typedef enum {
    PARQUETK_BOOL = 0,
    PARQUETK_INT32 = 1,
    PARQUETK_INT64 = 2,
    PARQUETK_FLOAT = 4,
    PARQUETK_DOUBLE = 5,
    PARQUETK_BYTE_ARRAY = 6,
    PARQUETK_FIXED_LEN_BYTE_ARRAY = 7
} parquetk_phys_t;

typedef enum {
    PARQUETK_LOG_NONE = 0,
    PARQUETK_LOG_UTF8 = 1,
    PARQUETK_LOG_DATE = 2,
    PARQUETK_LOG_TIMESTAMP_MS = 3,
    PARQUETK_LOG_TIMESTAMP_US = 4,
    PARQUETK_LOG_TIMESTAMP_NS = 5,
    PARQUETK_LOG_JSON = 6,
    PARQUETK_LOG_UUID = 7,
    PARQUETK_LOG_INT8 = 8,
    PARQUETK_LOG_INT16 = 9,
    PARQUETK_LOG_INT32 = 10,
    PARQUETK_LOG_INT64 = 11,
    PARQUETK_LOG_UINT8 = 12,
    PARQUETK_LOG_UINT16 = 13,
    PARQUETK_LOG_UINT32 = 14,
    PARQUETK_LOG_UINT64 = 15
} parquetk_logical_t;

typedef enum {
    PARQUETK_CODEC_UNCOMPRESSED = 0,
    PARQUETK_CODEC_SNAPPY = 1,
    PARQUETK_CODEC_GZIP = 2,
    PARQUETK_CODEC_ZSTD = 6,
    PARQUETK_CODEC_LZ4_RAW = 7
} parquetk_codec_t;

typedef enum {
    PARQUETK_ENC_PLAIN = 0,
    PARQUETK_ENC_PLAIN_DICT = 2,
    PARQUETK_ENC_RLE = 3,
    PARQUETK_ENC_DELTA_BINARY_PACKED = 5,
    PARQUETK_ENC_RLE_DICT = 8
} parquetk_enc_t;

#define PARQUETK_THRIFT_STOP 0u
#define PARQUETK_THRIFT_BOOL_TRUE 1u
#define PARQUETK_THRIFT_BOOL_FALSE 2u
#define PARQUETK_THRIFT_BYTE 3u
#define PARQUETK_THRIFT_I16 4u
#define PARQUETK_THRIFT_I32 5u
#define PARQUETK_THRIFT_I64 6u
#define PARQUETK_THRIFT_DOUBLE 7u
#define PARQUETK_THRIFT_BINARY 8u
#define PARQUETK_THRIFT_LIST 9u
#define PARQUETK_THRIFT_SET 10u
#define PARQUETK_THRIFT_MAP 11u
#define PARQUETK_THRIFT_STRUCT 12u
#define PARQUETK_THRIFT_UUID 13u

#define PARQUETK_THRIFT_MAX_DEPTH 32u
#define PARQUETK_DEFAULT_MAX_BYTES ((size_t)256u << 20)
#define PARQUETK_DEFAULT_ROW_GROUP_SIZE 65536u

typedef struct {
    uint8_t* p;
    size_t len;
    size_t cap;
} parquetk_buf_t;

typedef struct {
    const uint8_t* p;
    size_t len;
    size_t pos;
    int16_t last_id[PARQUETK_THRIFT_MAX_DEPTH];
    uint32_t depth;
} parquetk_treader_t;

typedef struct {
    parquetk_buf_t buf;
    int16_t last_id[PARQUETK_THRIFT_MAX_DEPTH];
    uint32_t depth;
} parquetk_twriter_t;

typedef struct {
    char* name;
    parquetk_phys_t phys;
    parquetk_logical_t logical;
    int32_t fixed_len;
    int nullable;
} parquetk_col_schema_t;

typedef struct {
    union {
        uint8_t* bools;
        int32_t* i32;
        int64_t* i64;
        float* f32;
        double* f64;
        uint8_t* fixed;
        void* raw;
    } v;
    uint32_t* offsets;
    uint8_t* bytes;
    size_t bytes_len;
    uint8_t* validity;
    uint64_t null_count;
    uint64_t nrows;
} parquetk_col_data_t;

typedef struct {
    int64_t compressed_size;
    int64_t uncompressed_size;
    int64_t num_values;
    int64_t null_count;
    int64_t data_page_offset;
    int64_t dict_page_offset;
    parquetk_codec_t codec;
    int has_null_count;
    int has_dict_page;
} parquetk_chunk_meta_t;

typedef struct {
    parquetk_chunk_meta_t* cols;
    uint64_t num_rows;
    uint64_t total_byte_size;
    uint32_t num_cols;
} parquetk_rg_meta_t;

typedef struct {
    parquetk_col_schema_t* schema;
    parquetk_rg_meta_t* row_groups;
    uint64_t num_rows;
    int32_t version;
    uint32_t num_cols;
    uint32_t num_row_groups;
} parquetk_meta_t;

typedef struct {
    parquetk_codec_t codec;
    uint32_t row_group_size;
    int use_dictionary;
} parquetk_write_opts_t;

typedef struct {
    const char* const* columns;
    const uint32_t* row_groups;
    size_t max_bytes;
    uint32_t ncolumns;
    uint32_t nrow_groups;
} parquetk_read_opts_t;

/* Buffer helpers; caller owns buf.p and must call parquetk_buf_free. */
void parquetk_buf_init(parquetk_buf_t* b);
void parquetk_buf_free(parquetk_buf_t* b);
parquetk_err_t parquetk_buf_reserve(parquetk_buf_t* b, size_t extra);
parquetk_err_t parquetk_buf_put_u8(parquetk_buf_t* b, uint8_t v);
parquetk_err_t parquetk_buf_put_u32_le(parquetk_buf_t* b, uint32_t v);
parquetk_err_t parquetk_buf_put_u64_le(parquetk_buf_t* b, uint64_t v);
parquetk_err_t parquetk_buf_put_bytes(parquetk_buf_t* b, const void* data, size_t len);

/* Thrift Compact zigzag and unsigned varint primitives. */
uint64_t parquetk_zigzag_enc64(int64_t v);
int64_t parquetk_zigzag_dec64(uint64_t u);
uint32_t parquetk_zigzag_enc32(int32_t v);
int32_t parquetk_zigzag_dec32(uint32_t u);
parquetk_err_t parquetk_varint_enc(uint64_t u, uint8_t out[10], size_t* out_len);
parquetk_err_t parquetk_varint_dec(const uint8_t* p, size_t len, uint64_t* out_u, size_t* consumed);

/* Thrift Compact reader; borrows p[0..len-1] without taking ownership. */
void parquetk_treader_init(parquetk_treader_t* r, const uint8_t* p, size_t len);
parquetk_err_t parquetk_treader_struct_begin(parquetk_treader_t* r);
parquetk_err_t parquetk_treader_struct_end(parquetk_treader_t* r);
parquetk_err_t parquetk_treader_next_field(parquetk_treader_t* r, int16_t* field_id, uint8_t* type);
parquetk_err_t parquetk_treader_read_byte(parquetk_treader_t* r, int8_t* out);
parquetk_err_t parquetk_treader_read_i16(parquetk_treader_t* r, int16_t* out);
parquetk_err_t parquetk_treader_read_i32(parquetk_treader_t* r, int32_t* out);
parquetk_err_t parquetk_treader_read_i64(parquetk_treader_t* r, int64_t* out);
parquetk_err_t parquetk_treader_read_double(parquetk_treader_t* r, double* out);
parquetk_err_t parquetk_treader_read_binary(parquetk_treader_t* r, const uint8_t** out_p, size_t* out_len);
parquetk_err_t parquetk_treader_read_list_hdr(parquetk_treader_t* r, uint8_t* elem_type, uint32_t* count);
parquetk_err_t parquetk_treader_skip(parquetk_treader_t* r, uint8_t type);

/* Thrift Compact writer; caller owns w.buf and must call parquetk_twriter_free. */
void parquetk_twriter_init(parquetk_twriter_t* w);
void parquetk_twriter_free(parquetk_twriter_t* w);
parquetk_err_t parquetk_twriter_struct_begin(parquetk_twriter_t* w);
parquetk_err_t parquetk_twriter_struct_end(parquetk_twriter_t* w);
parquetk_err_t parquetk_twriter_field_bool(parquetk_twriter_t* w, int16_t field_id, int val);
parquetk_err_t parquetk_twriter_field_byte(parquetk_twriter_t* w, int16_t field_id, int8_t val);
parquetk_err_t parquetk_twriter_field_i16(parquetk_twriter_t* w, int16_t field_id, int16_t val);
parquetk_err_t parquetk_twriter_field_i32(parquetk_twriter_t* w, int16_t field_id, int32_t val);
parquetk_err_t parquetk_twriter_field_i64(parquetk_twriter_t* w, int16_t field_id, int64_t val);
parquetk_err_t parquetk_twriter_field_double(parquetk_twriter_t* w, int16_t field_id, double val);
parquetk_err_t parquetk_twriter_field_binary(parquetk_twriter_t* w, int16_t field_id,
    const uint8_t* data, size_t len);
parquetk_err_t parquetk_twriter_field_str(parquetk_twriter_t* w, int16_t field_id, const char* s);
parquetk_err_t parquetk_twriter_field_struct_begin(parquetk_twriter_t* w, int16_t field_id);
parquetk_err_t parquetk_twriter_field_list_begin(parquetk_twriter_t* w, int16_t field_id,
    uint8_t elem_type, uint32_t count);
parquetk_err_t parquetk_twriter_write_i32(parquetk_twriter_t* w, int32_t val);
parquetk_err_t parquetk_twriter_write_binary(parquetk_twriter_t* w, const uint8_t* data, size_t len);
parquetk_err_t parquetk_twriter_write_str(parquetk_twriter_t* w, const char* s);

/* Hybrid RLE / Bit-Packed codec for bit_width in 0..32. */
parquetk_err_t parquetk_rle_encode(const uint32_t* vals, size_t count, unsigned bit_width,
    parquetk_buf_t* out);
parquetk_err_t parquetk_rle_decode(const uint8_t* data, size_t len, unsigned bit_width,
    uint32_t* out, size_t count, size_t* consumed);

/* PLAIN encoding helpers for Parquet physical types. */
parquetk_err_t parquetk_plain_encode_bool(const uint8_t* vals, size_t count, parquetk_buf_t* out);
parquetk_err_t parquetk_plain_decode_bool(const uint8_t* data, size_t len,
    uint8_t* out, size_t count, size_t* consumed);
parquetk_err_t parquetk_plain_encode_i32(const int32_t* vals, size_t count, parquetk_buf_t* out);
parquetk_err_t parquetk_plain_decode_i32(const uint8_t* data, size_t len,
    int32_t* out, size_t count, size_t* consumed);
parquetk_err_t parquetk_plain_encode_i64(const int64_t* vals, size_t count, parquetk_buf_t* out);
parquetk_err_t parquetk_plain_decode_i64(const uint8_t* data, size_t len,
    int64_t* out, size_t count, size_t* consumed);
parquetk_err_t parquetk_plain_encode_f32(const float* vals, size_t count, parquetk_buf_t* out);
parquetk_err_t parquetk_plain_decode_f32(const uint8_t* data, size_t len,
    float* out, size_t count, size_t* consumed);
parquetk_err_t parquetk_plain_encode_f64(const double* vals, size_t count, parquetk_buf_t* out);
parquetk_err_t parquetk_plain_decode_f64(const uint8_t* data, size_t len,
    double* out, size_t count, size_t* consumed);
parquetk_err_t parquetk_plain_encode_fixed(const uint8_t* vals, size_t count, uint32_t fixed_len,
    parquetk_buf_t* out);
parquetk_err_t parquetk_plain_decode_fixed(const uint8_t* data, size_t len, uint32_t fixed_len,
    uint8_t* out, size_t count, size_t* consumed);
parquetk_err_t parquetk_plain_encode_byte_array(const uint32_t* offsets, const uint8_t* bytes,
    size_t count, parquetk_buf_t* out);

/* DELTA_BINARY_PACKED decoders for INT32 and INT64. */
parquetk_err_t parquetk_delta_bp_decode_i32(const uint8_t* data, size_t len,
    int32_t* out, size_t count, size_t* consumed);
parquetk_err_t parquetk_delta_bp_decode_i64(const uint8_t* data, size_t len,
    int64_t* out, size_t count, size_t* consumed);

/* Validity bitmap helpers (LSB-first; 1 = valid, 0 = null). */
static inline int parquetk_validity_get(const uint8_t* validity, size_t idx)
{
    if (!validity)
        return 1;
    return (int)((validity[idx >> 3] >> (idx & 7u)) & 1u);
}

static inline void parquetk_validity_set(uint8_t* validity, size_t idx, int is_valid)
{
    if (is_valid)
        validity[idx >> 3] |= (uint8_t)(1u << (idx & 7u));
    else
        validity[idx >> 3] &= (uint8_t)~(1u << (idx & 7u));
}

/* Free metadata or decoded table structures owned by caller. */
void parquetk_meta_free(parquetk_meta_t* meta);
void parquetk_table_free(parquetk_col_schema_t* schema, parquetk_col_data_t* cols, uint32_t ncols);

/* Read Parquet file footer metadata without decoding column data pages. */
parquetk_err_t parquetk_read_metadata(const uint8_t* data, size_t len, parquetk_meta_t* out);

/* Write columnar table into a Parquet v1 buffer; caller owns *out and must free it. */
parquetk_err_t parquetk_write(const parquetk_col_schema_t* schema,
    const parquetk_col_data_t* cols, uint32_t ncols, uint64_t nrows,
    const parquetk_write_opts_t* opts, uint8_t** out, size_t* out_len);

/* Read Parquet v1/v2 buffer into columnar arrays; caller frees via parquetk_table_free. */
parquetk_err_t parquetk_read(const uint8_t* data, size_t len,
    const parquetk_read_opts_t* opts,
    parquetk_col_schema_t** out_schema, parquetk_col_data_t** out_cols,
    uint32_t* out_ncols, uint64_t* out_nrows);

#ifdef __cplusplus
}
#endif

#endif
