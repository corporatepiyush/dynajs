#ifndef MYSQLK_H
#define MYSQLK_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    MYSQLK_OK = 0,
    MYSQLK_MORE = 1,
    MYSQLK_ERR_PROTO = -1,
    MYSQLK_ERR_OVERFLOW = -2,
    MYSQLK_ERR_NOMEM = -3,
    MYSQLK_ERR_INVAL = -4,
    MYSQLK_ERR_AUTH = -5,
    MYSQLK_ERR_LIMIT = -6
} mysqlk_err_t;

#define MYSQLK_MAX_PKT_PAYLOAD 0xffffffu
#define MYSQLK_DEFAULT_PORT 3306u

#define MYSQLK_CAP_LONG_PASSWORD 0x00000001u
#define MYSQLK_CAP_FOUND_ROWS 0x00000002u
#define MYSQLK_CAP_LONG_FLAG 0x00000004u
#define MYSQLK_CAP_CONNECT_WITH_DB 0x00000008u
#define MYSQLK_CAP_PROTOCOL_41 0x00000200u
#define MYSQLK_CAP_SSL 0x00000800u
#define MYSQLK_CAP_TRANSACTIONS 0x00002000u
#define MYSQLK_CAP_SECURE_CONN 0x00008000u
#define MYSQLK_CAP_MULTI_STATEMENTS 0x00010000u
#define MYSQLK_CAP_MULTI_RESULTS 0x00020000u
#define MYSQLK_CAP_PS_MULTI_RESULTS 0x00040000u
#define MYSQLK_CAP_PLUGIN_AUTH 0x00080000u
#define MYSQLK_CAP_PLUGIN_AUTH_LENENC 0x00200000u
#define MYSQLK_CAP_SESSION_TRACK 0x00800000u
#define MYSQLK_CAP_DEPRECATE_EOF 0x01000000u

#define MYSQLK_STATUS_IN_TRANS 0x0001u
#define MYSQLK_STATUS_AUTOCOMMIT 0x0002u
#define MYSQLK_STATUS_MORE_RESULTS 0x0008u
#define MYSQLK_STATUS_CURSOR_EXISTS 0x0040u
#define MYSQLK_STATUS_LAST_ROW_SENT 0x0080u
#define MYSQLK_STATUS_SESSION_STATE 0x4000u

#define MYSQLK_COM_QUIT 0x01u
#define MYSQLK_COM_QUERY 0x03u
#define MYSQLK_COM_PING 0x0eu
#define MYSQLK_COM_STMT_PREPARE 0x16u
#define MYSQLK_COM_STMT_EXECUTE 0x17u
#define MYSQLK_COM_STMT_CLOSE 0x19u
#define MYSQLK_COM_STMT_RESET 0x1au
#define MYSQLK_COM_STMT_FETCH 0x1cu
#define MYSQLK_COM_RESET_CONNECTION 0x1fu

#define MYSQLK_TYPE_DECIMAL 0x00u
#define MYSQLK_TYPE_TINY 0x01u
#define MYSQLK_TYPE_SHORT 0x02u
#define MYSQLK_TYPE_LONG 0x03u
#define MYSQLK_TYPE_FLOAT 0x04u
#define MYSQLK_TYPE_DOUBLE 0x05u
#define MYSQLK_TYPE_NULL 0x06u
#define MYSQLK_TYPE_TIMESTAMP 0x07u
#define MYSQLK_TYPE_LONGLONG 0x08u
#define MYSQLK_TYPE_INT24 0x09u
#define MYSQLK_TYPE_DATE 0x0au
#define MYSQLK_TYPE_TIME 0x0bu
#define MYSQLK_TYPE_DATETIME 0x0cu
#define MYSQLK_TYPE_YEAR 0x0du
#define MYSQLK_TYPE_VARCHAR 0x0fu
#define MYSQLK_TYPE_BIT 0x10u
#define MYSQLK_TYPE_JSON 0xf5u
#define MYSQLK_TYPE_NEWDECIMAL 0xf6u
#define MYSQLK_TYPE_ENUM 0xf7u
#define MYSQLK_TYPE_SET 0xf8u
#define MYSQLK_TYPE_TINY_BLOB 0xf9u
#define MYSQLK_TYPE_MEDIUM_BLOB 0xfau
#define MYSQLK_TYPE_LONG_BLOB 0xfbu
#define MYSQLK_TYPE_BLOB 0xfcu
#define MYSQLK_TYPE_VAR_STRING 0xfdu
#define MYSQLK_TYPE_STRING 0xfeu
#define MYSQLK_TYPE_GEOMETRY 0xffu

#define MYSQLK_FLAG_NOT_NULL 0x0001u
#define MYSQLK_FLAG_PRI_KEY 0x0002u
#define MYSQLK_FLAG_UNSIGNED 0x0020u
#define MYSQLK_FLAG_BINARY 0x0080u

#define MYSQLK_CHARSET_UTF8MB4_GENERAL_CI 45u
#define MYSQLK_CHARSET_BINARY 63u
#define MYSQLK_CHARSET_UTF8MB4_0900_AI_CI 255u

typedef struct {
    const uint8_t* p;
    size_t len;
} mysqlk_str_t;

typedef struct {
    uint8_t* p;
    size_t len;
    size_t cap;
} mysqlk_buf_t;

typedef struct {
    mysqlk_buf_t buf;
    size_t max_bytes;
    uint8_t expect_seq;
    uint8_t active;
} mysqlk_reasm_t;

typedef struct {
    uint8_t protocol_version;
    mysqlk_str_t server_version;
    uint32_t connection_id;
    uint32_t capabilities;
    uint8_t charset;
    uint16_t status_flags;
    uint8_t scramble[20];
    size_t scramble_len;
    mysqlk_str_t auth_plugin;
} mysqlk_handshake_t;

typedef struct {
    uint64_t affected_rows;
    uint64_t last_insert_id;
    uint16_t status_flags;
    uint16_t warnings;
    mysqlk_str_t info;
    mysqlk_str_t session_state;
} mysqlk_ok_t;

typedef struct {
    uint16_t code;
    char sqlstate[6];
    mysqlk_str_t message;
} mysqlk_server_err_t;

typedef struct {
    uint16_t warnings;
    uint16_t status_flags;
} mysqlk_eof_t;

typedef struct {
    mysqlk_str_t catalog;
    mysqlk_str_t schema;
    mysqlk_str_t table;
    mysqlk_str_t org_table;
    mysqlk_str_t name;
    mysqlk_str_t org_name;
    uint16_t charset;
    uint32_t col_len;
    uint8_t type;
    uint16_t flags;
    uint8_t decimals;
} mysqlk_col_t;

typedef struct {
    uint32_t stmt_id;
    uint16_t num_cols;
    uint16_t num_params;
    uint16_t warning_count;
} mysqlk_stmt_ok_t;

typedef struct {
    uint16_t year;
    uint8_t month;
    uint8_t day;
    uint8_t hour;
    uint8_t min;
    uint8_t sec;
    uint8_t is_neg;
    uint32_t usec;
    uint32_t days;
} mysqlk_dt_t;

typedef struct {
    uint8_t is_null;
    uint8_t type;
    uint16_t flags;
    uint16_t charset;
    union {
        int64_t i64;
        uint64_t u64;
        float f32;
        double f64;
        mysqlk_str_t str;
        mysqlk_dt_t dt;
    } v;
} mysqlk_cell_t;

typedef enum {
    MYSQLK_PARAM_NULL = 0,
    MYSQLK_PARAM_INT64,
    MYSQLK_PARAM_UINT64,
    MYSQLK_PARAM_DOUBLE,
    MYSQLK_PARAM_STRING,
    MYSQLK_PARAM_BLOB,
    MYSQLK_PARAM_DATETIME
} mysqlk_param_kind_t;

typedef struct {
    mysqlk_param_kind_t kind;
    union {
        int64_t i64;
        uint64_t u64;
        double f64;
        mysqlk_str_t str;
        mysqlk_dt_t dt;
    } v;
} mysqlk_param_t;

typedef struct {
    char* host;
    uint16_t port;
    char* user;
    char* password;
    char* database;
    char* socket_path;
    char* charset;
    uint8_t tls;
    uint8_t tls_verify;
    uint32_t connect_timeout_ms;
} mysqlk_uri_t;

void mysqlk_buf_init(mysqlk_buf_t* b);
void mysqlk_buf_free(mysqlk_buf_t* b);
void mysqlk_buf_reset(mysqlk_buf_t* b);
mysqlk_err_t mysqlk_buf_reserve(mysqlk_buf_t* b, size_t extra);
mysqlk_err_t mysqlk_buf_put_u8(mysqlk_buf_t* b, uint8_t v);
mysqlk_err_t mysqlk_buf_put_u16(mysqlk_buf_t* b, uint16_t v);
mysqlk_err_t mysqlk_buf_put_u24(mysqlk_buf_t* b, uint32_t v);
mysqlk_err_t mysqlk_buf_put_u32(mysqlk_buf_t* b, uint32_t v);
mysqlk_err_t mysqlk_buf_put_u64(mysqlk_buf_t* b, uint64_t v);
mysqlk_err_t mysqlk_buf_put_bytes(mysqlk_buf_t* b, const void* data, size_t len);
mysqlk_err_t mysqlk_buf_put_lenenc_int(mysqlk_buf_t* b, uint64_t v);
mysqlk_err_t mysqlk_buf_put_lenenc_bytes(mysqlk_buf_t* b, const void* data, size_t len);

/* Extract one 4-byte-header MySQL packet; returns MYSQLK_MORE if incomplete. */
mysqlk_err_t mysqlk_pkt_next(const uint8_t* buf, size_t len, size_t* consumed,
    uint8_t* seq, const uint8_t** payload, size_t* payload_len);

/* Frame payload into one or more MySQL packets, auto-splitting >= 0xffffff. */
mysqlk_err_t mysqlk_pkt_write(mysqlk_buf_t* out, uint8_t* seq,
    const uint8_t* payload, size_t len);

void mysqlk_reasm_init(mysqlk_reasm_t* r, size_t max_bytes);
void mysqlk_reasm_free(mysqlk_reasm_t* r);
void mysqlk_reasm_reset(mysqlk_reasm_t* r);

/* Feed a packet payload; returns MYSQLK_MORE while 0xffffff chunks continue. */
mysqlk_err_t mysqlk_reasm_feed(mysqlk_reasm_t* r, uint8_t seq,
    const uint8_t* payload, size_t payload_len,
    const uint8_t** full_payload, size_t* full_len);

mysqlk_err_t mysqlk_read_lenenc_int(const uint8_t* p, size_t len, size_t* pos, uint64_t* out);
mysqlk_err_t mysqlk_read_lenenc_str(const uint8_t* p, size_t len, size_t* pos,
    mysqlk_str_t* out, int* is_null);

mysqlk_err_t mysqlk_parse_handshake(const uint8_t* p, size_t len, mysqlk_handshake_t* out);

void mysqlk_caching_sha2_scramble(const uint8_t* pass, size_t pass_len,
    const uint8_t scramble[20], uint8_t out[32]);
void mysqlk_native_scramble(const uint8_t* pass, size_t pass_len,
    const uint8_t scramble[20], uint8_t out[20]);

mysqlk_err_t mysqlk_build_ssl_request(mysqlk_buf_t* out, uint8_t* seq,
    uint32_t caps, uint32_t max_pkt, uint8_t charset);
mysqlk_err_t mysqlk_build_handshake_resp(mysqlk_buf_t* out, uint8_t* seq,
    uint32_t caps, uint32_t max_pkt, uint8_t charset,
    const char* user, const uint8_t* auth_resp, size_t auth_len,
    const char* database, const char* auth_plugin);
mysqlk_err_t mysqlk_parse_auth_switch(const uint8_t* p, size_t len,
    mysqlk_str_t* plugin_name, uint8_t scramble_out[20], size_t* scramble_len);

mysqlk_err_t mysqlk_parse_ok(const uint8_t* p, size_t len, uint32_t caps, mysqlk_ok_t* out);
mysqlk_err_t mysqlk_parse_err(const uint8_t* p, size_t len, mysqlk_server_err_t* out);
mysqlk_err_t mysqlk_parse_eof(const uint8_t* p, size_t len, mysqlk_eof_t* out);
mysqlk_err_t mysqlk_parse_col_def(const uint8_t* p, size_t len, mysqlk_col_t* out);
mysqlk_err_t mysqlk_parse_stmt_prepare_ok(const uint8_t* p, size_t len, mysqlk_stmt_ok_t* out);

/* Zero-copy text row decoder; writes into caller-owned cells[ncols]. */
mysqlk_err_t mysqlk_decode_text_row(const uint8_t* p, size_t len,
    const mysqlk_col_t* cols, uint16_t ncols, mysqlk_cell_t* cells);

/* Zero-copy binary row decoder; writes into caller-owned cells[ncols]. */
mysqlk_err_t mysqlk_decode_bin_row(const uint8_t* p, size_t len,
    const mysqlk_col_t* cols, uint16_t ncols, mysqlk_cell_t* cells);

mysqlk_err_t mysqlk_build_stmt_execute(mysqlk_buf_t* out, uint8_t* seq,
    uint32_t stmt_id, uint8_t flags,
    const mysqlk_param_t* params, uint16_t nparams);

/* Format mysqlk_dt_t as ISO-8601 into buf; returns bytes written or 0 if cap too small. */
size_t mysqlk_format_datetime(const mysqlk_dt_t* dt, uint8_t type, char* buf, size_t cap);

/* Parse mysql:// or mysqls:// URI; caller owns strings and must call mysqlk_uri_free. */
mysqlk_err_t mysqlk_parse_uri(const char* uri, mysqlk_uri_t* out);
void mysqlk_uri_free(mysqlk_uri_t* out);

#ifdef __cplusplus
}
#endif

#endif
