#ifndef GRPC_INTERNAL_H
#define GRPC_INTERNAL_H

#include "dyna-nat.h"
#include "core/dyn-harden.h"
#include "cutils.h"
#include "dyna-aio.h"
#include "core/dyn-timer.h"
#include "core/grpck/grpck.h"

#ifdef CONFIG_TLS
#include "dyna-tls.h"
#endif

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_GRPC)
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifndef countof
#define countof(x) (sizeof(x) / sizeof((x)[0]))
#endif

#define GRPC_DEFAULT_MAX_MSG (4u * 1024u * 1024u)
#define GRPC_MAX_MSG_CAP (256u * 1024u * 1024u)
#define GRPC_DEFAULT_CONNECT_MS 10000u
#define GRPC_DEFAULT_MAX_STREAMS 128u
#define GRPC_MAX_HEADER_LIST_BYTES (256u * 1024u)
#define GRPC_CONN_RECV_WINDOW (1024u * 1024u)
#define GRPC_STREAM_RECV_WINDOW (512u * 1024u)
#define GRPC_STREAM_MSG_QUEUE_CAP (4u * 1024u * 1024u)
#define GRPC_FLUSH_COALESCE_BYTES (64u * 1024u)
#define GRPC_OUTBOUND_QUEUE_CAP (4u * 1024u * 1024u)
#define GRPC_DEFAULT_MAX_CONNS 4096u
#define GRPC_MAX_CONNS_CAP 65535u
#define GRPC_DEFAULT_PREFACE_MS 10000u
#define GRPC_DEFAULT_IDLE_MS 60000u
#define GRPC_RST_WINDOW_SEC 10u
#define GRPC_RST_MAX_PER_WINDOW 100u

#define GRPC_CONN_CONNECTING 0
#define GRPC_CONN_TLS_HS 1
#define GRPC_CONN_PREFACE 2
#define GRPC_CONN_OPEN 3
#define GRPC_CONN_GOAWAY 4
#define GRPC_CONN_CLOSED 5

#define GRPC_KIND_UNARY 0
#define GRPC_KIND_SERVER_STREAM 1
#define GRPC_KIND_CLIENT_STREAM 2
#define GRPC_KIND_BIDI_STREAM 3

typedef struct grpc_meta_entry {
    char* key;
    size_t key_len;
    uint8_t* val;
    size_t val_len;
    int is_bin;
} grpc_meta_entry_t;

// Backing store for GrpcMetadata; owned by JS object of class grpc_meta_class_id
typedef struct grpc_meta {
    grpc_meta_entry_t* items;
    size_t len;
    size_t cap;
} grpc_meta_t;

typedef struct grpc_waiter {
    JSValue resolve;
    JSValue reject;
    int is_return;
} grpc_waiter_t;

typedef struct grpc_msg_item {
    JSValue val;
    uint32_t wire_len;
} grpc_msg_item_t;

typedef struct grpc_h2_conn grpc_h2_conn_t;
typedef struct grpc_client grpc_client_t;
typedef struct grpc_server grpc_server_t;

// Refcounted stream shared between grpc_h2_conn_t and JS stream/context wrappers
typedef struct grpc_stream {
    int refcnt;
    uint32_t id;
    int kind;
    int is_server;
    int in_conn;
    int req_sent;
    int local_end;
    int remote_end;
    int closed;
    int headers_received;
    int headers_sent;
    int trailers_sent;
    int cancelled;
    int handler_started;
    int handler_done;
    int has_unary_msg;
    int hdr_settled;
    int trl_settled;
    int iter_done;
    int iter_has_err;

    int64_t send_win;
    int64_t recv_win;
    uint32_t recv_unacked;
    uint32_t rx_held_bytes;
    uint32_t lpm_unreleased;
    uint64_t deadline_ms;
    uint64_t req_timeout_ms;

    int pending_trailers;
    int pending_status;
    char* pending_details;
    grpc_meta_t* pending_trailers_md;

    grpck_enc_t send_enc;
    grpck_enc_t recv_enc;
    grpck_lpm_stream_t lpm;
    grpck_buf_t send_q;
    size_t send_q_pos;
    int send_q_end;

    char* path;
    size_t path_len;
    grpc_meta_t* req_meta_copy;
    uint8_t* init_payload;
    size_t init_payload_len;
    int has_init_payload;

    grpc_h2_conn_t* conn;
    JSContext* ctx;
    JSRuntime* rt;

    JSValue resolve;
    JSValue reject;
    JSValue hdr_prom;
    JSValue hdr_resolve;
    JSValue hdr_reject;
    JSValue trl_prom;
    JSValue trl_resolve;
    JSValue trl_reject;
    JSValue resp_headers;
    JSValue resp_trailers;
    JSValue req_headers;
    JSValue unary_msg;
    JSValue iter_err;
    JSValue codec_encode;
    JSValue codec_decode;
    JSValue method_handler;
    JSValue owner_obj;

    grpc_msg_item_t* msgs;
    uint32_t mhead;
    uint32_t mtail;
    uint32_t mcap;
    uint64_t msgs_bytes;

    grpc_waiter_t* waiters;
    uint32_t whead;
    uint32_t wtail;
    uint32_t wcap;
} grpc_stream_t;

// HTTP/2 connection engine; owned by grpc_client_t or grpc_server_t connection list, deferred while cb_depth > 0
struct grpc_h2_conn {
    JSContext* ctx;
    JSRuntime* rt;
    dyn_aio_t* aio;
    int fd;
    int is_server;
    int state;
    int cb_depth;
    int closing;
    int in_parse;
    int use_tls;
    int has_reactor_ref;
    int peer_settings_seen;
    int flush_scheduled;
    int flush_pending;
    JSValue flush_box;

    uint64_t preface_deadline_ms;
    uint64_t last_activity_ms;
    uint32_t rst_buckets[GRPC_RST_WINDOW_SEC];
    uint64_t rst_last_sec;
    uint32_t rst_total;

    uint32_t max_msg_bytes;
    uint32_t peer_max_frame_size;
    uint32_t peer_init_stream_win;
    uint32_t local_init_stream_win;
    uint32_t peer_max_concurrent;
    uint32_t local_max_concurrent;
    int64_t send_conn_win;
    int64_t recv_conn_win;
    uint32_t recv_conn_unacked;
    uint32_t next_stream_id;
    uint32_t last_peer_stream_id;
    size_t preface_pos;

    grpck_hpack_t hpack_enc;
    grpck_hpack_t hpack_dec;

    uint8_t* rbuf;
    size_t rlen;
    size_t rcap;
    size_t rpos;
    grpck_buf_t obuf;

    int cont_active;
    uint32_t cont_stream_id;
    uint8_t cont_end_stream;
    grpck_buf_t cont_buf;

    grpc_stream_t** streams;
    size_t nstreams;
    size_t cap_streams;

    grpc_client_t* client;
    grpc_server_t* server;
    struct grpc_h2_conn* next_sconn;
    struct grpc_h2_conn* prev_sconn;

#ifdef CONFIG_TLS
    dyn_tls_conn_t* tls_conn;
#endif
};

// Client: owned by DynResource (grpc_client_dispose); holds conn and self while active streams exist
struct grpc_client {
    JSContext* ctx;
    JSRuntime* rt;
    dyn_aio_t* aio;
    int released;
    int hooked;
    int closing;
    int self_held;
    JSValue self;

    char* host;
    char* unix_path;
    char* authority;
    uint16_t port;
    int use_tls;
    int insecure;
    uint32_t max_msg_bytes;
    uint64_t connect_timeout_ms;
    uint64_t connect_deadline_ms;
    uint64_t default_timeout_ms;
    grpck_enc_t encoding;

    grpc_h2_conn_t* conn;

#ifdef CONFIG_TLS
    char* tls_ca;
    char* tls_cert;
    char* tls_key;
    dyn_tls_ctx_t* tls_ctx;
#endif
};

typedef struct grpc_route {
    char* path;
    size_t path_len;
    int kind;
    JSValue handler;
    JSValue codec_encode;
    JSValue codec_decode;
} grpc_route_t;

// Server: owned by DynResource (grpc_server_dispose); pinned via dyn_res_pin while listening
struct grpc_server {
    JSContext* ctx;
    JSRuntime* rt;
    dyn_aio_t* aio;
    int listen_fd;
    int listening;
    int released;
    int hooked;
    int closing;
    int pinned;
    JSValue self;

    char* host;
    char* unix_path;
    uint16_t port;
    int use_tls;
    int request_cert;
    uint32_t max_msg_bytes;
    uint32_t max_concurrent_streams;
    uint32_t max_conns;
    uint32_t nconns;
    uint64_t preface_timeout_ms;
    uint64_t idle_timeout_ms;
    grpck_enc_t encoding;

    grpc_route_t* routes;
    size_t nroutes;
    size_t cap_routes;

    grpc_h2_conn_t* conns;

#ifdef CONFIG_TLS
    char* tls_cert;
    char* tls_key;
    char* tls_ca;
    dyn_tls_ctx_t* tls_ctx;
#endif
};

extern JSClassID grpc_meta_class_id;
extern JSClassID grpc_err_holder_id;
extern JSClassID grpc_client_class_id;
extern JSClassID grpc_server_class_id;
extern JSClassID grpc_rstream_class_id;
extern JSClassID grpc_wcall_class_id;
extern JSClassID grpc_bidi_class_id;
extern JSClassID grpc_sctx_class_id;
extern JSClassID grpc_sstream_class_id;
extern JSClassID grpc_settled_cb_class_id;
extern JSClassID grpc_flush_box_class_id;
extern _Thread_local int grpc_in_final;

void grpc_meta_free_fields(grpc_meta_t* m);
int grpc_meta_copy(grpc_meta_t* dst, const grpc_meta_t* src);
int grpc_meta_add_raw(grpc_meta_t* m, const char* k, size_t klen,
    const uint8_t* v, size_t vlen, int is_bin);
int grpc_meta_set_raw(grpc_meta_t* m, const char* k, size_t klen,
    const uint8_t* v, size_t vlen, int is_bin);
JSValue grpc_meta_new_js(JSContext* ctx, grpc_meta_t** out_m);
grpc_meta_t* grpc_meta_get(JSValueConst val);

JSValue grpc_make_error(JSContext* ctx, int code, const char* details, JSValueConst meta);
int grpc_extract_error(JSContext* ctx, JSValueConst err, int* out_code,
    char** out_details, grpc_meta_t** out_meta);

int grpc_get_byte_view(JSContext* ctx, JSValueConst val,
    const uint8_t** out_ptr, size_t* out_len, JSValue* out_keep);
int grpc_encode_msg_val(JSContext* ctx, JSValueConst val, JSValueConst codec_encode,
    uint8_t** out_buf, size_t* out_len);
JSValue grpc_decode_msg_val(JSContext* ctx, const uint8_t* data, size_t len,
    JSValueConst codec_decode);

grpc_stream_t* grpc_stream_new(JSContext* ctx, grpc_h2_conn_t* conn, uint32_t id,
    int kind, int is_server, uint32_t max_msg_bytes);
void grpc_stream_ref(grpc_stream_t* st);
void grpc_stream_unref(grpc_stream_t* st);
void grpc_stream_unref_rt(JSRuntime* rt, grpc_stream_t* st);
void grpc_stream_mark(JSRuntime* rt, grpc_stream_t* st, JS_MarkFunc* mark_func);
int grpc_stream_iter_push_msg(grpc_stream_t* st, JSValue msg, uint32_t wire_len);
void grpc_stream_iter_finish(grpc_stream_t* st, JSValue err);
JSValue grpc_stream_iter_next(JSContext* ctx, grpc_stream_t* st);
JSValue grpc_stream_iter_return(JSContext* ctx, grpc_stream_t* st);

grpc_h2_conn_t* grpc_conn_new(JSContext* ctx, dyn_aio_t* aio, int is_server,
    uint32_t max_msg_bytes, uint32_t max_concurrent);
void grpc_conn_close(grpc_h2_conn_t* c, uint32_t goaway_err, int fail_code, const char* fail_msg);
void grpc_conn_destroy(grpc_h2_conn_t* c);
void grpc_conn_mark(JSRuntime* rt, grpc_h2_conn_t* c, JS_MarkFunc* mark_func);

void grpc_client_hold(JSContext* ctx, JSValueConst obj, grpc_client_t* cl);
void grpc_client_release_if_idle(grpc_client_t* cl);
void grpc_client_on_connect(dyn_aio_t* aio, int res, const uint8_t* buf, unsigned len, void* ud);
void grpc_client_tick(void* ud);

void grpc_server_on_accept(dyn_aio_t* aio, int res, const uint8_t* buf, unsigned len, void* ud);
void grpc_server_tick(void* ud);
grpc_route_t* grpc_server_find_route(grpc_server_t* sv, const char* path, size_t len);
JSValue grpc_server_make_ctx_obj(JSContext* ctx, grpc_stream_t* st);
JSValue grpc_server_make_stream_obj(JSContext* ctx, grpc_stream_t* st);

int grpc_conn_start_client_stream(grpc_h2_conn_t* c, grpc_stream_t* st);
int grpc_stream_send_message(grpc_stream_t* st, const uint8_t* payload, size_t len);
int grpc_stream_send_end(grpc_stream_t* st);
void grpc_stream_cancel(grpc_stream_t* st, int status_code, const char* reason);
int grpc_server_send_headers(grpc_stream_t* st);
int grpc_server_send_trailers(grpc_stream_t* st, int status_code, const char* details,
    const grpc_meta_t* extra_meta);
int grpc_server_finish_handler(grpc_stream_t* st, int is_reject, JSValueConst val);

#endif
#endif
