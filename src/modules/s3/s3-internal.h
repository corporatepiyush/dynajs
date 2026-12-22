#ifndef S3_INTERNAL_H
#define S3_INTERNAL_H

#include "dyna-nat.h"
#include "dyna-class.h"
#include "core/dyn-s3k.h"
#include "core/dyn-codec.h"
#include "core/dyn-harden.h"
#include "core/dyn-httpk.h"
#include "core/dyn-sb.h"
#include "core/dyn-timer.h"
#include "modules/http/http-conn.h"
#include "cutils.h"
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdatomic.h>
#include <pthread.h>
#include <errno.h>
#include <fcntl.h>
#include <time.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/socket.h>

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_S3) && defined(CONFIG_NATIVE_MODULE_HTTP)

#define S3_PART_MIN (5ull << 20)
#define S3_PART_MAX (5ull << 30)
#define S3_PART_DEFAULT (8ull << 20)
#define S3_PARTS_MAX 10000
#define S3_PUT_MAX (5ull << 30)
#define S3_CONC_DEFAULT 4
#define S3_CONC_MAX 64
#define S3_KEY_MAX 1024
#define S3_IDLE_SLOTS 16
#define S3_IDLE_MS 4000
#define S3_XML_MAX ((uint64_t)64 << 20)
#define S3_XML_NODES 2000000u
#define S3_CHUNK ((size_t)64 << 10)
#define S3_READ_CHUNK ((size_t)256 << 10)
#define S3_BYTES_DEFAULT ((uint64_t)256 << 20)
#define S3_PRESIGN_MAX 604800
#define S3_ATTEMPTS_DEFAULT 3
#define S3_ATTEMPTS_MAX 20
#define S3_TIMEOUT_DEFAULT 30000
#define S3_BACKOFF_BASE_MS 100.0
#define S3_BACKOFF_CAP_MS 20000.0
#define S3_CRED_SKEW_S 300

enum {
    S3_CREDS_CHAIN = 0,
    S3_CREDS_STATIC,
    S3_CREDS_ENV,
    S3_CREDS_PROFILE,
    S3_CREDS_WEB,
    S3_CREDS_IMDS,
    S3_CREDS_ANON
};

enum {
    S3_E_CREDS = -50,
    S3_E_INPUT = -51,
    S3_E_JS = -52,
    S3_E_TOO_BIG = -53,
    S3_E_OOM = -54,
    S3_E_CHECKSUM = -55,
    S3_E_CLOSED = -56
};

typedef struct {
    char* ak;
    char* sk;
    char* token;
    int64_t expiry;
} s3_creds_t;

typedef struct {
    char key[320];
    hc_conn_t conn;
    uint64_t since;
} s3_idle_t;

// Shared by refs: the client object, each op (op->cl) and each body stream hold one; s3_client_unref frees at 0
typedef struct s3_client {
    // refs: 1 from creation (s3-module.c) + 1 per s3_client_ref; atomic
    _Atomic int refs;
    _Atomic int closed;
    char* region;
    char* host;
    uint16_t port;
    int https;
    int default_port;
    int path_style;
    int creds_mode;
    s3_creds_t fixed;
    char* profile;
    char* cred_file;
    char* config_file;
    char* web_token_file;
    char* role_arn;
    char* session_name;
    char* imds_url;
    char* sts_url;
    int imds_off;
    pthread_mutex_t mu;
    s3_creds_t cached;
    int64_t skew_s;
    uint64_t rng;
    int max_attempts;
    int64_t timeout_ms;
    int checksum;
    int verify;
    int unsigned_payload;
    uint64_t part_size;
    int concurrency;
#ifdef CONFIG_TLS
    dyn_tls_ctx_t* tls;
    char* ca;
    int tls_failed;
#endif
    s3_idle_t idle[S3_IDLE_SLOTS];
} s3_client_t;

enum {
    S3_BODY_NONE = 0,
    S3_BODY_BYTES,
    S3_BODY_FILE,
    S3_BODY_PULL
};

typedef long (*s3_pull_fn)(void* ud, uint8_t* dst, size_t want);

typedef struct {
    int kind;
    const uint8_t* data;
    uint8_t* own;
    uint64_t len;
    int fd;
    uint64_t off;
    s3_pull_fn pull;
    void* pull_ud;
    uint64_t pulled;
} s3_body_t;

typedef struct s3_op {
    s3_client_t* cl;
    const char* method;
    char* bucket;
    char* key;
    size_t key_len;
    dyn_sb_t query;
    dyn_sb_t headers;
    s3_body_t body;
    int sum_algo;
    int want_md5;
    int stream_out;
    int embedded_error;
    uint64_t max_resp;

    int code;
    int status;
    int attempts;
    char why[256];
    hc_head_t hd;
    hc_stream_t* st;
    dyn_sb_t resp;
    char conn_key[320];
    char sum_b64[S3K_SUM_B64_MAX];
    char sha_hex[S3K_HEX_LEN + 1];
    char md5_b64[28];
    int hashed;
    s3k_chain_t chain;
    uint8_t* scratch;
    char err_code[64];
    s3k_doc_t pdoc;
    int pstate, prc;
} s3_op_t;

s3_client_t* s3_client_ref(s3_client_t* cl);
void s3_client_unref(s3_client_t* cl);
void s3_client_drop_idle(s3_client_t* cl);

void s3_op_init(s3_op_t* op, s3_client_t* cl, const char* method);
void s3_op_free(s3_op_t* op);
void s3_op_reset(s3_op_t* op);
void s3_op_preparse(s3_op_t* op);
#ifdef CONFIG_TLS
dyn_tls_ctx_t* s3_tls_ctx(s3_client_t* cl);
#endif
DYN_MUST_USE int s3_op_ok(const s3_op_t* op);
void s3_exec(s3_op_t* op);
void s3_conn_release(s3_client_t* cl, const char* key, hc_stream_t* st, const hc_head_t* hd, int bodyless);
DYN_MUST_USE int s3_target(const s3_client_t* cl, const char* bucket, const char* key, size_t key_len, dyn_sb_t* host, dyn_sb_t* path);

void s3_creds_free(s3_creds_t* c);
DYN_MUST_USE int s3_creds_copy(s3_creds_t* dst, const s3_creds_t* src);
DYN_MUST_USE int s3_creds_get(s3_client_t* cl, s3_creds_t* out, char* why, size_t whyn);

extern JSClassID s3_client_class_id;
extern JSClassID s3_error_class_id;
extern JSClassID s3_body_class_id;
extern JSClassID s3_pager_class_id;
extern const JSCFunctionListEntry s3_client_methods[];
extern const int s3_client_nmethods;

s3_client_t* s3_client_this(JSContext* ctx, JSValueConst this_val);
DYN_MUST_USE int s3_view(JSContext* ctx, JSValueConst v, const uint8_t** p, size_t* n);
char* s3_dup_string(JSContext* ctx, JSValueConst v, const char* who, size_t* len);
char* s3_name_arg(JSContext* ctx, JSValueConst v, const char* who, size_t max, size_t* len);
int s3_part_number(JSContext* ctx, JSValueConst v, int* out);
int s3_parts_xml(JSContext* ctx, JSValueConst parts, dyn_sb_t* xml);
int s3_delete_xml(JSContext* ctx, JSValueConst list, int quiet, dyn_sb_t* xml);

enum {
    S3_O_GET = 1 << 0,
    S3_O_HEAD = 1 << 1,
    S3_O_PUT = 1 << 2,
    S3_O_DEL = 1 << 3,
    S3_O_DELMANY = 1 << 4,
    S3_O_COPY = 1 << 5,
    S3_O_CREATE = 1 << 6,
    S3_O_PART = 1 << 7,
    S3_O_PARTCOPY = 1 << 8,
    S3_O_COMPLETE = 1 << 9,
    S3_O_ABORT = 1 << 10,
    S3_O_LIST = 1 << 11,
    S3_O_LISTV = 1 << 12,
    S3_O_LISTPARTS = 1 << 13,
    S3_O_LISTMPU = 1 << 14,
    S3_O_PRESIGN = 1 << 15,
    S3_O_UPLOAD = 1 << 16,
    S3_O_BYTES = 1 << 17
};

typedef struct {
    dyn_sb_t h;
    dyn_sb_t create;
    dyn_sb_t part;
    dyn_sb_t complete;
    dyn_sb_t query;
    int sum_algo;
    int verify;
    int ssec;
    int has_range;
    int full_object;
    int quiet;
    int64_t content_length;
    uint64_t part_size;
    int concurrency;
    uint64_t max_bytes;
    int64_t expires_in;
} s3_opts_t;

void s3_opts_init(s3_opts_t* o, const s3_client_t* cl);
void s3_opts_free(s3_opts_t* o);
DYN_MUST_USE int s3_opts_parse(JSContext* ctx, JSValueConst v, int op, const char* who, const s3_client_t* cl, s3_opts_t* o);
void s3_query_join(dyn_sb_t* q, const char* s, size_t n);
void s3_query_add(dyn_sb_t* q, const char* name, const char* v, size_t n);
DYN_MUST_USE int s3_header_add(dyn_sb_t* h, const char* name, const char* v, size_t n);

JSValue s3_error_value(JSContext* ctx, s3_op_t* op);
JSValue s3_error_throw(JSContext* ctx, s3_op_t* op);
JSValue s3_error_msg(JSContext* ctx, const char* code, const char* message);
DYN_MUST_USE int s3_error_register(JSContext* ctx, JSModuleDef* m);

JSValue s3_result_head(JSContext* ctx, s3_op_t* op);
DYN_MUST_USE int s3_result_xml(JSContext* ctx, s3_op_t* op, s3k_doc_t* d, const char* root);
JSValue s3_result_page(JSContext* ctx, s3_op_t* op, int kind, dyn_sb_t* next1, dyn_sb_t* next2, int* more);
JSValue s3_result_simple(JSContext* ctx, s3_op_t* op, const char* root);
JSValue s3_result_delete(JSContext* ctx, s3_op_t* op);
DYN_MUST_USE int s3_set(JSContext* ctx, JSValueConst o, const char* k, JSValue v);

DYN_MUST_USE int s3_body_register(JSContext* ctx, JSModuleDef* m);
JSValue s3_body_stream(JSContext* ctx, s3_op_t* op, int verify);
DYN_MUST_USE int s3_pager_register(JSContext* ctx, JSModuleDef* m);
JSValue s3_pager_new(JSContext* ctx, s3_op_t* op, int kind);

typedef struct s3_upload s3_upload_t;
JSValue s3_start_put_stream(JSContext* ctx, s3_op_t* op, JSValueConst stream, s3_opts_t* o);
JSValue s3_start_upload(JSContext* ctx, s3_op_t* op, JSValueConst stream, s3_opts_t* o);

#endif
#endif
