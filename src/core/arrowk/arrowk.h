#ifndef ARROWK_H
#define ARROWK_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    ARROWK_OK = 0,
    ARROWK_ERR_PROTO = -1,
    ARROWK_ERR_OVERFLOW = -2,
    ARROWK_ERR_NOMEM = -3,
    ARROWK_ERR_INVAL = -4,
    ARROWK_ERR_LIMIT = -5,
    ARROWK_ERR_COMPRESS = -6,
    ARROWK_ERR_UNSUP = -7
} arrowk_err_t;

typedef enum {
    ARROWK_NULL = 0,
    ARROWK_BOOL = 1,
    ARROWK_INT8 = 2,
    ARROWK_INT16 = 3,
    ARROWK_INT32 = 4,
    ARROWK_INT64 = 5,
    ARROWK_UINT8 = 6,
    ARROWK_UINT16 = 7,
    ARROWK_UINT32 = 8,
    ARROWK_UINT64 = 9,
    ARROWK_FLOAT32 = 10,
    ARROWK_FLOAT64 = 11,
    ARROWK_UTF8 = 12,
    ARROWK_LARGE_UTF8 = 13,
    ARROWK_BINARY = 14,
    ARROWK_LARGE_BINARY = 15,
    ARROWK_DATE32 = 16,
    ARROWK_DATE64 = 17,
    ARROWK_TIMESTAMP = 18
} arrowk_type_t;

typedef enum {
    ARROWK_UNIT_SECOND = 0,
    ARROWK_UNIT_MILLISECOND = 1,
    ARROWK_UNIT_MICROSECOND = 2,
    ARROWK_UNIT_NANOSECOND = 3
} arrowk_time_unit_t;

typedef enum {
    ARROWK_COMP_NONE = 0,
    ARROWK_COMP_LZ4_FRAME = 1,
    ARROWK_COMP_ZSTD = 2
} arrowk_comp_t;

#define ARROWK_DEFAULT_MAX_BYTES ((size_t)256u * 1024u * 1024u)
#define ARROWK_MAX_FIELDS 65536u
#define ARROWK_MAX_BATCHES 65536u

typedef struct {
    char* name;
    arrowk_type_t type;
    int nullable;
    arrowk_time_unit_t unit;
    char* timezone;
} arrowk_field_t;

typedef struct {
    arrowk_field_t* fields;
    uint32_t nfields;
    uint32_t cap;
} arrowk_schema_t;

typedef struct {
    arrowk_type_t type;
    uint64_t len;
    uint64_t null_count;
    uint8_t* validity;
    size_t validity_bytes;
    uint8_t* values;
    size_t values_bytes;
    uint8_t* offsets;
    size_t offsets_bytes;
} arrowk_array_t;

typedef struct {
    arrowk_schema_t schema;
    arrowk_array_t* cols;
    uint64_t nrows;
} arrowk_batch_t;

typedef struct {
    arrowk_schema_t schema;
    arrowk_batch_t* batches;
    uint32_t nbatches;
    uint32_t cap;
    uint64_t total_rows;
} arrowk_table_t;

/* Round n up to the next 8-byte boundary (saturates to 0 on wrap). */
size_t arrowk_align8(size_t n);

/* Minimum number of bytes to hold an n-bit Arrow validity/boolean bitmap. */
size_t arrowk_bitmap_bytes(uint64_t n);

/* Return 1 if bit i is set (valid/true), 0 otherwise; NULL bm means all valid. */
int arrowk_bitmap_get(const uint8_t* bm, uint64_t i);

/* Set or clear bit i in LSB-first Arrow bitmap bm. */
void arrowk_bitmap_set(uint8_t* bm, uint64_t i, int valid);

/* Count zero bits in the first n bits of bm; NULL bm has 0 nulls. */
uint64_t arrowk_bitmap_count_nulls(const uint8_t* bm, uint64_t n);

/* Element byte width for fixed-size scalar types, or 0 for NULL/BOOL/varlen. */
size_t arrowk_type_fixed_size(arrowk_type_t type);

/* Return 1 for UTF8/LARGE_UTF8/BINARY/LARGE_BINARY, 0 otherwise. */
int arrowk_type_is_varlen(arrowk_type_t type);

/* Return 1 for LARGE_UTF8/LARGE_BINARY (64-bit offsets), 0 otherwise. */
int arrowk_type_is_large_varlen(arrowk_type_t type);

void arrowk_schema_init(arrowk_schema_t* s);
void arrowk_schema_free(arrowk_schema_t* s);
arrowk_err_t arrowk_schema_add(arrowk_schema_t* s, const char* name,
    arrowk_type_t type, int nullable, arrowk_time_unit_t unit, const char* timezone);
arrowk_err_t arrowk_schema_clone(const arrowk_schema_t* src, arrowk_schema_t* dst);
int arrowk_schema_equal(const arrowk_schema_t* a, const arrowk_schema_t* b);

void arrowk_array_init(arrowk_array_t* a, arrowk_type_t type);
void arrowk_array_free(arrowk_array_t* a);
arrowk_err_t arrowk_array_clone(const arrowk_array_t* src, arrowk_array_t* dst);
arrowk_err_t arrowk_array_slice(const arrowk_array_t* src, uint64_t offset,
    uint64_t length, arrowk_array_t* dst);

void arrowk_batch_init(arrowk_batch_t* b);
void arrowk_batch_free(arrowk_batch_t* b);
arrowk_err_t arrowk_batch_alloc(arrowk_batch_t* b, const arrowk_schema_t* schema, uint64_t nrows);
arrowk_err_t arrowk_batch_clone(const arrowk_batch_t* src, arrowk_batch_t* dst);
arrowk_err_t arrowk_batch_slice(const arrowk_batch_t* src, uint64_t offset,
    uint64_t length, arrowk_batch_t* dst);
arrowk_err_t arrowk_batch_select(const arrowk_batch_t* src, const uint32_t* col_indices,
    uint32_t ncols, arrowk_batch_t* dst);

void arrowk_table_init(arrowk_table_t* t);
void arrowk_table_free(arrowk_table_t* t);

/* Append batch to table; on ARROWK_OK ownership of batch moves into t and *batch is reset. */
arrowk_err_t arrowk_table_add_batch(arrowk_table_t* t, arrowk_batch_t* batch);

/* Concatenate two tables with identical schemas into out (caller frees out). */
arrowk_err_t arrowk_table_concat(const arrowk_table_t* a, const arrowk_table_t* b,
    arrowk_table_t* out);

/* Slice rows [offset, offset + length) across batches into out (caller frees out). */
arrowk_err_t arrowk_table_slice(const arrowk_table_t* src, uint64_t offset,
    uint64_t length, arrowk_table_t* out);

/* Project columns col_indices[0..ncols-1] across all batches into out (caller frees out). */
arrowk_err_t arrowk_table_select(const arrowk_table_t* src, const uint32_t* col_indices,
    uint32_t ncols, arrowk_table_t* out);

/* Encode table as Arrow IPC Stream; caller frees *out with free(). */
arrowk_err_t arrowk_ipc_write_stream(const arrowk_table_t* tbl, arrowk_comp_t comp,
    uint8_t** out, size_t* out_len);

/* Decode Arrow IPC Stream into out (caller frees out); max_bytes==0 uses ARROWK_DEFAULT_MAX_BYTES. */
arrowk_err_t arrowk_ipc_read_stream(const uint8_t* data, size_t len,
    size_t max_bytes, arrowk_table_t* out);

/* Encode table as Arrow IPC File (ARROW1...Footer...ARROW1); caller frees *out with free(). */
arrowk_err_t arrowk_ipc_write_file(const arrowk_table_t* tbl, arrowk_comp_t comp,
    uint8_t** out, size_t* out_len);

/* Decode Arrow IPC File into out (caller frees out); max_bytes==0 uses ARROWK_DEFAULT_MAX_BYTES. */
arrowk_err_t arrowk_ipc_read_file(const uint8_t* data, size_t len,
    size_t max_bytes, arrowk_table_t* out);

#ifdef __cplusplus
}
#endif

#endif
