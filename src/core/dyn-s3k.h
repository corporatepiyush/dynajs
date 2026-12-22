#ifndef DYN_S3K_H
#define DYN_S3K_H

#include <stddef.h>
#include <stdint.h>

#include "dyn-sb.h"
#include "dyn-hash.h"

enum {
    S3K_SUM_NONE = 0,
    S3K_SUM_CRC32,
    S3K_SUM_CRC32C,
    S3K_SUM_CRC64NVME,
    S3K_SUM_SHA1,
    S3K_SUM_SHA256,
    S3K_SUM_COUNT
};

#define S3K_SUM_MAX 32
#define S3K_SUM_B64_MAX 45
#define S3K_HEX_LEN 64
#define S3K_MAX_SIGNED_HEADERS 128
#define S3K_MAX_QUERY_PAIRS 128

typedef struct {
    int algo;
    uint32_t crc32;
    uint64_t crc64;
    dyn_hash_ctx_t h;
} s3k_sum_t;

/* Name ("CRC32"), request header, XML element, base64 length, and case-insensitive lookup (0 = unknown). */
const char* s3k_sum_name(int algo);
const char* s3k_sum_header(int algo);
const char* s3k_sum_xml(int algo);
size_t s3k_sum_b64_len(int algo);
int s3k_sum_by_name(const char* s, size_t n);

/* Streaming checksum; final writes the big-endian digest and returns its length. */
void s3k_sum_init(s3k_sum_t* c, int algo);
void s3k_sum_update(s3k_sum_t* c, const uint8_t* p, size_t n);
size_t s3k_sum_final(s3k_sum_t* c, uint8_t out[S3K_SUM_MAX]);
/* Final digest as NUL-terminated base64. */
void s3k_sum_b64(s3k_sum_t* c, char out[S3K_SUM_B64_MAX]);

/* AWS UriEncode: keeps A-Za-z0-9-._~ (and '/' when keep_slash), everything else %XX. */
void s3k_uri_encode(dyn_sb_t* out, const char* s, size_t n, int keep_slash);
/* %XX decoding (and '+' to space when plus); a malformed escape is copied as is. */
void s3k_uri_decode(dyn_sb_t* out, const char* s, size_t n, int plus);

typedef struct {
    const char* access_key;
    const char* secret_key;
    const char* region;
    const char* service;
} s3k_cred_t;

typedef struct {
    const char* method;
    const char* path;
    const char* query;
    const char* host;
    const char* headers;
    size_t headers_len;
    const char* payload_hash;
} s3k_req_t;

typedef struct {
    uint8_t key[32];
    char amz_date[17];
    char scope[160];
    char prev[S3K_HEX_LEN + 1];
} s3k_chain_t;

/* YYYYMMDDTHHMMSSZ for a Unix time in seconds. */
void s3k_amz_date(int64_t unix_s, char out[17]);
/* SigV4 signing key: HMAC chain over date (YYYYMMDD), region, service, "aws4_request". */
void s3k_signing_key(const char* secret, const char* date8, const char* region, const char* service, uint8_t out[32]);
/* Lowercase hex SHA-256 of p. */
void s3k_sha256_hex(const void* p, size_t n, char out[S3K_HEX_LEN + 1]);

/* Authorization header value; signs host and every "Name: value\r\n" line of r. chain (optional) seeds chunk signing.
 * Returns -1 on too many headers/query pairs, a too long scope or no memory. */
int s3k_sign(const s3k_cred_t* c, const s3k_req_t* r, const char* amz_date, dyn_sb_t* auth, s3k_chain_t* chain);
/* Full presigned query string (X-Amz-* plus r->query, signature last); r->payload_hash is ignored (UNSIGNED-PAYLOAD). */
int s3k_presign(const s3k_cred_t* c, const s3k_req_t* r, const char* token, const char* amz_date, int64_t expires_s, dyn_sb_t* out);

/* aws-chunked signature of one chunk (n 0 = final chunk); advances the chain. */
void s3k_chunk_sign(s3k_chain_t* ch, const uint8_t* data, size_t n, char sig[S3K_HEX_LEN + 1]);
/* Trailer signature over canon = "name:value\n"; advances the chain. */
void s3k_trailer_sign(s3k_chain_t* ch, const char* canon, size_t n, char sig[S3K_HEX_LEN + 1]);
/* "hex[;chunk-signature=sig]\r\n" into out (>= 100 bytes); returns its length. */
size_t s3k_chunk_head(char* out, uint64_t len, const char* sig);
/* Exact aws-chunked body length; trailer_name_len 0 = no trailer. */
uint64_t s3k_chunked_length(uint64_t decoded, uint64_t chunk, int is_signed, size_t trailer_name_len, size_t trailer_value_len);

typedef struct {
    uint32_t name, name_len, text, text_len;
    int32_t parent, child, next, last;
} s3k_node_t;

typedef struct {
    s3k_node_t* v;
    uint32_t n, cap;
    dyn_sb_t pool;
} s3k_doc_t;

enum {
    S3K_XML_OK = 0,
    S3K_XML_BAD = -1,
    S3K_XML_OOM = -2
};

/* Element tree of a response body (namespace prefixes dropped, mixed content ignored, DOCTYPE refused); root is node 0. */
int s3k_xml_parse(s3k_doc_t* d, const char* xml, size_t n, uint32_t max_nodes);
void s3k_doc_free(s3k_doc_t* d);
/* First child / next sibling called name, -1 when absent (node -1 is accepted). */
int32_t s3k_child(const s3k_doc_t* d, int32_t node, const char* name);
int32_t s3k_sibling(const s3k_doc_t* d, int32_t node, const char* name);
/* Text of a node, NUL-terminated; "" for node -1. */
const char* s3k_text(const s3k_doc_t* d, int32_t node, size_t* len);
const char* s3k_child_text(const s3k_doc_t* d, int32_t node, const char* name, size_t* len);
int s3k_name_is(const s3k_doc_t* d, int32_t node, const char* name);

/* <name>value</name> with &<>, quotes and every control byte escaped. */
void s3k_xml_elem(dyn_sb_t* out, const char* name, const char* value, size_t n);

/* Value of key in an AWS profile file; config files name sections "profile X" except "default". 1 = found. */
int s3k_ini_get(const char* ini, size_t n, const char* profile, int config_file, const char* key, const char** v, size_t* vn);
/* String member of a flat JSON object, unescaped into out: 1 found, 0 absent, -1 malformed. */
int s3k_json_get(const char* j, size_t n, const char* key, dyn_sb_t* out);
/* "2013-05-24T00:00:00[.fff](Z|+hh:mm)" to Unix seconds, INT64_MIN when malformed. */
int64_t s3k_iso8601(const char* s, size_t n);

#endif
