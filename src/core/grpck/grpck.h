#ifndef GRPCK_H
#define GRPCK_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    GRPCK_OK = 0,
    GRPCK_MORE = 1,
    GRPCK_ERR_PROTO = -1,
    GRPCK_ERR_OVERFLOW = -2,
    GRPCK_ERR_NOMEM = -3,
    GRPCK_ERR_INVAL = -4,
    GRPCK_ERR_LIMIT = -5,
    GRPCK_ERR_COMPRESS = -6,
    GRPCK_ERR_UNIMPL = -7,
    GRPCK_ERR_FLOW = -8,
    GRPCK_ERR_FRAME_SIZE = -9,
    GRPCK_ERR_HPACK = -10
} grpck_err_t;

typedef enum {
    GRPCK_STATUS_OK = 0,
    GRPCK_STATUS_CANCELLED = 1,
    GRPCK_STATUS_UNKNOWN = 2,
    GRPCK_STATUS_INVALID_ARGUMENT = 3,
    GRPCK_STATUS_DEADLINE_EXCEEDED = 4,
    GRPCK_STATUS_NOT_FOUND = 5,
    GRPCK_STATUS_ALREADY_EXISTS = 6,
    GRPCK_STATUS_PERMISSION_DENIED = 7,
    GRPCK_STATUS_RESOURCE_EXHAUSTED = 8,
    GRPCK_STATUS_FAILED_PRECONDITION = 9,
    GRPCK_STATUS_ABORTED = 10,
    GRPCK_STATUS_OUT_OF_RANGE = 11,
    GRPCK_STATUS_UNIMPLEMENTED = 12,
    GRPCK_STATUS_INTERNAL = 13,
    GRPCK_STATUS_UNAVAILABLE = 14,
    GRPCK_STATUS_DATA_LOSS = 15,
    GRPCK_STATUS_UNAUTHENTICATED = 16
} grpck_status_t;

const char* grpck_status_name(int code);
grpck_status_t grpck_http_to_status(int http_status);
grpck_status_t grpck_rst_to_status(uint32_t h2_err);

typedef struct {
    const uint8_t* p;
    size_t len;
} grpck_str_t;

typedef struct {
    uint8_t* p;
    size_t len;
    size_t cap;
} grpck_buf_t;

void grpck_buf_init(grpck_buf_t* b);
void grpck_buf_free(grpck_buf_t* b);
void grpck_buf_reset(grpck_buf_t* b);
grpck_err_t grpck_buf_reserve(grpck_buf_t* b, size_t extra);
grpck_err_t grpck_buf_put_u8(grpck_buf_t* b, uint8_t v);
grpck_err_t grpck_buf_put_u16be(grpck_buf_t* b, uint16_t v);
grpck_err_t grpck_buf_put_u24be(grpck_buf_t* b, uint32_t v);
grpck_err_t grpck_buf_put_u32be(grpck_buf_t* b, uint32_t v);
grpck_err_t grpck_buf_put_bytes(grpck_buf_t* b, const void* data, size_t len);

/* RFC 7541 HPACK */

typedef struct {
    char* name;
    size_t name_len;
    char* value;
    size_t value_len;
} grpck_header_t;

typedef struct {
    grpck_header_t* items;
    size_t len;
    size_t cap;
    size_t total_bytes;
} grpck_hlist_t;

typedef struct {
    grpck_header_t* entries;
    size_t cap;
    size_t head;
    size_t count;
    size_t size;
    size_t max_size;
    size_t settings_max_size;
} grpck_hpack_t;

void grpck_hlist_init(grpck_hlist_t* l);
void grpck_hlist_free(grpck_hlist_t* l);
grpck_err_t grpck_hlist_add(grpck_hlist_t* l, const char* name, size_t name_len,
    const char* value, size_t value_len);

void grpck_hpack_init(grpck_hpack_t* h, size_t max_table_size);
void grpck_hpack_free(grpck_hpack_t* h);
void grpck_hpack_set_max_size(grpck_hpack_t* h, size_t sz);

grpck_err_t grpck_hpack_int_encode(grpck_buf_t* out, uint8_t prefix_mask,
    uint8_t prefix_bits, uint64_t val);
grpck_err_t grpck_hpack_int_decode(const uint8_t* p, size_t len,
    uint8_t prefix_bits, uint64_t* out_val, size_t* consumed);

grpck_err_t grpck_hpack_huffman_decode(const uint8_t* in, size_t in_len,
    grpck_buf_t* out);
grpck_err_t grpck_hpack_huffman_encode(const uint8_t* in, size_t in_len,
    grpck_buf_t* out);

grpck_err_t grpck_hpack_encode(grpck_hpack_t* h, const grpck_header_t* hdrs,
    size_t nhdrs, grpck_buf_t* out);
grpck_err_t grpck_hpack_decode(grpck_hpack_t* h, const uint8_t* block,
    size_t len, size_t max_list_bytes, grpck_hlist_t* out);

/* RFC 9113 HTTP/2 Framing */

#define GRPCK_H2_PREFACE "PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n"
#define GRPCK_H2_PREFACE_LEN 24u
#define GRPCK_H2_FRAME_HDR_LEN 9u
#define GRPCK_H2_DEFAULT_MAX_FRAME_SIZE 16384u
#define GRPCK_H2_MAX_FRAME_SIZE_LIMIT 16777215u
#define GRPCK_H2_DEFAULT_WINDOW_SIZE 65535u
#define GRPCK_H2_MAX_WINDOW_SIZE 2147483647u

#define GRPCK_H2_DATA 0x00u
#define GRPCK_H2_HEADERS 0x01u
#define GRPCK_H2_PRIORITY 0x02u
#define GRPCK_H2_RST_STREAM 0x03u
#define GRPCK_H2_SETTINGS 0x04u
#define GRPCK_H2_PUSH_PROMISE 0x05u
#define GRPCK_H2_PING 0x06u
#define GRPCK_H2_GOAWAY 0x07u
#define GRPCK_H2_WINDOW_UPDATE 0x08u
#define GRPCK_H2_CONTINUATION 0x09u

#define GRPCK_H2_FLAG_END_STREAM 0x01u
#define GRPCK_H2_FLAG_ACK 0x01u
#define GRPCK_H2_FLAG_END_HEADERS 0x04u
#define GRPCK_H2_FLAG_PADDED 0x08u
#define GRPCK_H2_FLAG_PRIORITY 0x20u

#define GRPCK_H2_SET_HEADER_TABLE_SIZE 0x01u
#define GRPCK_H2_SET_ENABLE_PUSH 0x02u
#define GRPCK_H2_SET_MAX_CONCURRENT_STREAMS 0x03u
#define GRPCK_H2_SET_INITIAL_WINDOW_SIZE 0x04u
#define GRPCK_H2_SET_MAX_FRAME_SIZE 0x05u
#define GRPCK_H2_SET_MAX_HEADER_LIST_SIZE 0x06u

#define GRPCK_H2_NO_ERROR 0x0u
#define GRPCK_H2_PROTOCOL_ERROR 0x1u
#define GRPCK_H2_INTERNAL_ERROR 0x2u
#define GRPCK_H2_FLOW_CONTROL_ERROR 0x3u
#define GRPCK_H2_SETTINGS_TIMEOUT 0x4u
#define GRPCK_H2_STREAM_CLOSED 0x5u
#define GRPCK_H2_FRAME_SIZE_ERROR 0x6u
#define GRPCK_H2_REFUSED_STREAM 0x7u
#define GRPCK_H2_CANCEL 0x8u
#define GRPCK_H2_COMPRESSION_ERROR 0x9u
#define GRPCK_H2_CONNECT_ERROR 0xau
#define GRPCK_H2_ENHANCE_YOUR_CALM 0xbu
#define GRPCK_H2_INADEQUATE_SECURITY 0xcu
#define GRPCK_H2_HTTP_1_1_REQUIRED 0xdu

typedef struct {
    uint32_t length;
    uint8_t type;
    uint8_t flags;
    uint32_t stream_id;
    const uint8_t* payload;
} grpck_h2_frame_t;

typedef struct {
    uint16_t id;
    uint32_t val;
} grpck_h2_setting_t;

/* Extract one HTTP/2 frame; returns GRPCK_MORE if incomplete, GRPCK_ERR_FRAME_SIZE if too large. */
grpck_err_t grpck_h2_frame_next(const uint8_t* buf, size_t len,
    uint32_t max_frame_size, size_t* consumed, grpck_h2_frame_t* out);

/* Strip PADDED and HEADERS PRIORITY prefix; rejects pad_len >= payload_len. */
grpck_err_t grpck_h2_strip_padding(const grpck_h2_frame_t* f,
    const uint8_t** data, size_t* data_len);

grpck_err_t grpck_h2_write_frame(grpck_buf_t* out, uint8_t type, uint8_t flags,
    uint32_t stream_id, const uint8_t* payload, uint32_t length);
grpck_err_t grpck_h2_write_settings(grpck_buf_t* out,
    const grpck_h2_setting_t* settings, size_t count);
grpck_err_t grpck_h2_write_settings_ack(grpck_buf_t* out);
grpck_err_t grpck_h2_write_ping(grpck_buf_t* out, uint8_t ack,
    const uint8_t opaque[8]);
grpck_err_t grpck_h2_write_window_update(grpck_buf_t* out, uint32_t stream_id,
    uint32_t increment);
grpck_err_t grpck_h2_write_rst_stream(grpck_buf_t* out, uint32_t stream_id,
    uint32_t err_code);
grpck_err_t grpck_h2_write_goaway(grpck_buf_t* out, uint32_t last_stream_id,
    uint32_t err_code, const uint8_t* debug, size_t debug_len);
grpck_err_t grpck_h2_write_headers(grpck_buf_t* out, uint32_t stream_id,
    uint8_t end_stream, const uint8_t* block, size_t block_len,
    uint32_t max_frame_size);
grpck_err_t grpck_h2_write_data(grpck_buf_t* out, uint32_t stream_id,
    uint8_t end_stream, const uint8_t* data, size_t data_len,
    uint32_t max_frame_size);

grpck_err_t grpck_h2_window_add(int64_t* win, uint32_t inc);

/* gRPC Wire Layer */

typedef struct {
    grpck_buf_t buf;
    size_t pos;
    uint32_t max_msg_bytes;
} grpck_lpm_stream_t;

grpck_err_t grpck_lpm_encode(grpck_buf_t* out, uint8_t compressed,
    const uint8_t* payload, size_t len, uint32_t max_msg_bytes);
grpck_err_t grpck_lpm_decode_one(const uint8_t* buf, size_t len,
    uint32_t max_msg_bytes, uint8_t* out_compressed,
    const uint8_t** out_payload, uint32_t* out_len, size_t* consumed);

void grpck_lpm_stream_init(grpck_lpm_stream_t* s, uint32_t max_msg_bytes);
void grpck_lpm_stream_free(grpck_lpm_stream_t* s);
void grpck_lpm_stream_reset(grpck_lpm_stream_t* s);
grpck_err_t grpck_lpm_stream_push(grpck_lpm_stream_t* s, const uint8_t* data,
    size_t len);
/* Returns GRPCK_OK with zero-copy view valid until next push/reset/free, or GRPCK_MORE. */
grpck_err_t grpck_lpm_stream_next(grpck_lpm_stream_t* s,
    uint8_t* out_compressed, const uint8_t** out_payload, uint32_t* out_len);

typedef enum {
    GRPCK_ENC_IDENTITY = 0,
    GRPCK_ENC_GZIP = 1,
    GRPCK_ENC_DEFLATE = 2
} grpck_enc_t;

grpck_err_t grpck_parse_encoding(const char* s, size_t len, grpck_enc_t* out);

/* Caller frees *out with free(). */
grpck_err_t grpck_compress(grpck_enc_t enc, const uint8_t* in, size_t in_len,
    uint8_t** out, size_t* out_len);
/* Caller frees *out with free(); rejects decompressed output larger than max_out. */
grpck_err_t grpck_decompress(grpck_enc_t enc, const uint8_t* in, size_t in_len,
    size_t max_out, uint8_t** out, size_t* out_len);

grpck_err_t grpck_timeout_encode_ms(uint64_t ms, char out[16], size_t* out_len);
grpck_err_t grpck_timeout_decode_ns(const char* s, size_t len,
    uint64_t* out_ns);

grpck_err_t grpck_msg_encode(const uint8_t* in, size_t len, grpck_buf_t* out);
grpck_err_t grpck_msg_decode(const uint8_t* in, size_t len, grpck_buf_t* out);

int grpck_path_valid(const char* s, size_t len);
int grpck_meta_key_valid(const char* s, size_t len);
int grpck_meta_is_bin(const char* s, size_t len);
int grpck_meta_val_ascii_valid(const char* s, size_t len);
grpck_err_t grpck_meta_b64_encode(const uint8_t* in, size_t in_len,
    grpck_buf_t* out);
grpck_err_t grpck_meta_b64_decode(const char* in, size_t in_len,
    grpck_buf_t* out);

#ifdef __cplusplus
}
#endif

#endif
