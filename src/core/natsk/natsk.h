#ifndef NATSK_H
#define NATSK_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    NATSK_OK = 0,
    NATSK_MORE = 1,
    NATSK_ERR_PROTO = -1,
    NATSK_ERR_OVERFLOW = -2,
    NATSK_ERR_NOMEM = -3,
    NATSK_ERR_INVAL = -4,
    NATSK_ERR_LIMIT = -5
} natsk_err_t;

typedef enum {
    NATSK_OP_INFO = 0,
    NATSK_OP_MSG,
    NATSK_OP_HMSG,
    NATSK_OP_PING,
    NATSK_OP_PONG,
    NATSK_OP_OK,
    NATSK_OP_ERR
} natsk_op_t;

#define NATSK_DEFAULT_PORT 4222u
#define NATSK_MAX_CONTROL_LINE 65536u

typedef struct {
    const char* p;
    size_t len;
} natsk_str_t;

typedef struct {
    uint8_t* p;
    size_t len;
    size_t cap;
} natsk_buf_t;

typedef struct {
    natsk_str_t key;
    natsk_str_t val;
} natsk_hdr_t;

typedef struct {
    natsk_op_t op;
    natsk_str_t info_json;
    natsk_str_t err_msg;
    natsk_str_t subject;
    natsk_str_t sid;
    natsk_str_t reply_to;
    const uint8_t* hdr_bytes;
    size_t hdr_len;
    const uint8_t* payload;
    size_t payload_len;
} natsk_frame_t;

typedef struct {
    int verbose;
    int pedantic;
    int tls_required;
    int headers;
    int no_responders;
    int echo;
    int protocol;
    const char* name;
    const char* auth_token;
    const char* user;
    const char* pass;
    const char* jwt;
    const char* sig;
    const char* nkey;
    const char* lang;
    const char* version;
} natsk_connect_opts_t;

/* Growable byte buffer; caller owns backing memory and must call natsk_buf_free. */
void natsk_buf_init(natsk_buf_t* b);
void natsk_buf_free(natsk_buf_t* b);
void natsk_buf_reset(natsk_buf_t* b);
natsk_err_t natsk_buf_reserve(natsk_buf_t* b, size_t extra);
natsk_err_t natsk_buf_put_bytes(natsk_buf_t* b, const void* data, size_t len);
natsk_err_t natsk_buf_put_cstr(natsk_buf_t* b, const char* s);
natsk_err_t natsk_buf_put_u64(natsk_buf_t* b, uint64_t v);

/* Returns 1 if s is a valid concrete NATS subject (no wildcards), 0 otherwise. */
int natsk_subject_valid(const char* s, size_t len);

/* Returns 1 if s is a valid NATS subscription pattern (* whole token, > final token), 0 otherwise. */
int natsk_pattern_valid(const char* s, size_t len);

/* Returns 1 if concrete subject matches pattern under NATS wildcard rules, 0 otherwise. */
int natsk_subject_match(const char* pat, size_t plen, const char* subj, size_t slen);

/* Encode NATS/1.0 header block; rejects CR, LF, NUL, colon, or space in keys and CR, LF, NUL in values. */
natsk_err_t natsk_encode_headers(natsk_buf_t* out, const natsk_hdr_t* hdrs, size_t nhdrs);

/* Zero-copy parse of a NATS/1.0 header block into caller-owned out_hdrs[max_hdrs]. */
natsk_err_t natsk_parse_headers(const uint8_t* p, size_t len,
    int* out_status, natsk_str_t* out_desc,
    natsk_hdr_t* out_hdrs, size_t max_hdrs, size_t* out_nhdrs);

/* Zero-copy parse of one NATS server frame; returns NATSK_MORE if incomplete. */
natsk_err_t natsk_parse_frame(const uint8_t* buf, size_t len, size_t max_payload,
    size_t* consumed, natsk_frame_t* out);

/* Client command encoders; all append complete CRLF-terminated frames to out. */
natsk_err_t natsk_encode_connect(natsk_buf_t* out, const natsk_connect_opts_t* opts);
natsk_err_t natsk_encode_pub(natsk_buf_t* out,
    const char* subj, size_t slen,
    const char* reply, size_t rlen,
    const uint8_t* payload, size_t plen);
natsk_err_t natsk_encode_hpub(natsk_buf_t* out,
    const char* subj, size_t slen,
    const char* reply, size_t rlen,
    const natsk_hdr_t* hdrs, size_t nhdrs,
    const uint8_t* payload, size_t plen);
natsk_err_t natsk_encode_sub(natsk_buf_t* out,
    const char* pat, size_t plen,
    const char* queue, size_t qlen,
    uint64_t sid);
natsk_err_t natsk_encode_unsub(natsk_buf_t* out, uint64_t sid, uint64_t max_msgs);
natsk_err_t natsk_encode_ping(natsk_buf_t* out);
natsk_err_t natsk_encode_pong(natsk_buf_t* out);

#ifdef __cplusplus
}
#endif

#endif
