#ifndef MYSQL_INTERNAL_H
#define MYSQL_INTERNAL_H

#include "dyna-nat.h"
#include "core/dyn-harden.h"
#include "cutils.h"
#include "dyna-aio.h"
#include "core/dyn-timer.h"
#include "core/mysqlk/mysqlk.h"

#ifdef CONFIG_TLS
#include "dyna-tls.h"
#endif

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_MYSQL)
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifndef countof
#define countof(x) (sizeof(x) / sizeof((x)[0]))
#endif

#define MYSQL_ST_CONNECTING 0
#define MYSQL_ST_HANDSHAKE 1
#define MYSQL_ST_TLS_HANDSHAKE 2
#define MYSQL_ST_AUTH 3
#define MYSQL_ST_AUTH_MORE 4
#define MYSQL_ST_READY 5
#define MYSQL_ST_DEAD 6

#define MYSQL_DEFAULT_MAXMSG (64u * 1024u * 1024u)
#define MYSQL_DEFAULT_MAXRES (64u * 1024u * 1024u)
#define MYSQL_DEFAULT_MAXPEND 1024
#define MYSQL_DEFAULT_STMT_CACHE 64
#define MYSQL_DEFAULT_CONNECT_MS 10000
#define MYSQL_ROW_TEMPLATE_MAX_FIELDS 32

#define MYSQL_REQ_QUERY 0
#define MYSQL_REQ_EXEC 1
#define MYSQL_REQ_PING 2
#define MYSQL_REQ_RESET 3
#define MYSQL_REQ_VOID_SQL 4
#define MYSQL_REQ_CURSOR_OPEN 5
#define MYSQL_REQ_CURSOR_FETCH 6
#define MYSQL_REQ_STMT_CLOSE 7

#define MYSQL_PHASE_INIT 0
#define MYSQL_PHASE_PREP_OK 1
#define MYSQL_PHASE_PREP_PARAMS 2
#define MYSQL_PHASE_PREP_PARAMS_EOF 3
#define MYSQL_PHASE_PREP_COLS 4
#define MYSQL_PHASE_PREP_COLS_EOF 5
#define MYSQL_PHASE_RES_FIRST 6
#define MYSQL_PHASE_RES_COLS 7
#define MYSQL_PHASE_RES_COLS_EOF 8
#define MYSQL_PHASE_RES_ROWS 9
#define MYSQL_PHASE_FETCH_ROWS 10

typedef struct dyn_mysql_stmt {
    char* sql;
    size_t sqllen;
    uint32_t hash;
    uint32_t stmt_id;
    uint16_t num_params;
    uint16_t num_cols;
    uint64_t lru_tick;
} dyn_mysql_stmt_t;

typedef struct dyn_mysql_param_buf {
    mysqlk_param_t p;
    void* owned;
} dyn_mysql_param_buf_t;

typedef struct dyn_mysql_iter dyn_mysql_iter_t;

// Queued or active MySQL command; owned by client queue and freed by mysql_req_free(_rt)
typedef struct dyn_mysql_req {
    struct dyn_mysql_req* next;
    int kind;
    int phase;
    JSValue resolve;
    JSValue reject;
    JSValue rows;
    JSValue fields;
    JSValue error;
    JSValue iter_obj;
    dyn_mysql_iter_t* iter;
    char* sql;
    size_t sqllen;
    dyn_mysql_param_buf_t* params;
    uint16_t nparams;
    uint32_t stmt_id;
    int close_stmt_after;
    int binary_rows;
    uint16_t stmt_num_params;
    uint16_t stmt_num_cols;
    uint16_t prep_params_left;
    uint16_t prep_cols_left;
    uint16_t col_total;
    uint16_t col_seen;
    mysqlk_col_t* kcols;
    JSAtom* fatom;
    JSObjectTemplate* tpl;
    uint32_t rowcount;
    int64_t max_rows;
    uint32_t fetch_batch;
    uint64_t result_bytes;
    uint64_t affected_rows;
    uint64_t insert_id;
    uint16_t warning_count;
    char* info;
    size_t info_len;
    uint64_t deadline_ms;
    int cursor_eof;
} dyn_mysql_req_t;

typedef struct dyn_mysql_waiter {
    JSValue resolve;
    JSValue reject;
    int is_return;
} dyn_mysql_waiter_t;

// Async iterator for queryIter(); owned by JS object with class mysql_iter_class_id
struct dyn_mysql_iter {
    JSContext* ctx;
    JSRuntime* rt;
    JSValue conn_obj;
    char* sql;
    size_t sqllen;
    dyn_mysql_param_buf_t* params;
    uint16_t nparams;
    uint32_t stmt_id;
    int opened;
    int in_flight;
    int eof;
    int closed;
    uint32_t batch;
    int64_t max_rows;
    int64_t emitted;
    uint16_t col_total;
    mysqlk_col_t* kcols;
    JSAtom* fatom;
    JSObjectTemplate* tpl;
    JSValue rows;
    uint32_t row_idx;
    uint32_t row_count;
    JSValue error;
    dyn_mysql_waiter_t* waiters;
    uint32_t whead;
    uint32_t wtail;
    uint32_t wcap;
};

// Client: owned by its DynResource (dyn_mysql_dispose); freed by dyn_mysql_teardown, deferred while cb_depth > 0
typedef struct {
    JSContext* ctx;
    JSRuntime* rt;
    dyn_aio_t* aio;
    int fd;
    int state;
    int hooked;
    int released;
    int closing;
    int cb_depth;
    int in_parse;

    char* host;
    char* path;
    char* user;
    char* pass;
    char* database;
    uint16_t port;

    int use_tls;
    int tls_active;
    int insecure;
    int insecure_auth;
    int raw;
    int bigint_mode;
    int dates_native;
    int json_parse;

    size_t maxmsg;
    uint64_t max_result;
    int maxpending;
    int stmt_cache_max;
    uint64_t query_timeout_ms;
    uint64_t connect_timeout_ms;
    uint64_t connect_deadline_ms;

    uint32_t server_caps;
    uint32_t client_caps;
    uint32_t connection_id;
    uint16_t status_flags;
    char* server_version;
    uint8_t scramble[20];
    size_t scramble_len;
    char auth_plugin[64];
    int auth_switched;
    uint8_t seq;

    uint8_t* rbuf;
    size_t rcap;
    size_t rlen;
    size_t rpos;
    mysqlk_reasm_t reasm;
    mysqlk_buf_t obuf;
    int obuf_sensitive;
    int flush_queued;

    dyn_mysql_req_t* active;
    dyn_mysql_req_t* qhead;
    dyn_mysql_req_t* qtail;
    int npending;

    dyn_mysql_stmt_t* stmts;
    int nstmts;
    int cap_stmts;
    uint64_t lru_clock;

    JSValue h_error;
    JSValue h_notice;
    JSValue self;
    int self_held;

#ifdef CONFIG_TLS
    char* tls_ca;
    dyn_tls_ctx_t* tls_ctx;
    dyn_tls_conn_t* tls_conn;
#endif
} dyn_mysql_t;

extern JSClassID dyn_mysql_class_id;
extern JSClassID mysql_iter_class_id;
extern JSClassID mysql_err_holder_id;
extern _Thread_local int mysql_in_final;

void mysql_wipe(void* p, size_t n);
int mysql_gone(dyn_mysql_t* g);
void mysql_cb_exit(dyn_mysql_t* g);
void mysql_hold(JSContext* ctx, JSValueConst obj, dyn_mysql_t* g);
void mysql_release_if_idle(dyn_mysql_t* g);
void dyn_mysql_teardown(dyn_mysql_t* g);

JSValue mysql_make_error(JSContext* ctx, const char* msg, uint16_t err_no,
    const char* sql_state, const char* code);
JSValue mysql_make_server_error(JSContext* ctx, const mysqlk_server_err_t* se);

dyn_mysql_req_t* mysql_req_new(int kind);
void mysql_req_free(JSContext* ctx, dyn_mysql_req_t* r);
void mysql_req_free_rt(JSRuntime* rt, dyn_mysql_req_t* r);
void mysql_params_free(dyn_mysql_param_buf_t* params, uint16_t n);

void mysql_stmt_cache_clear(dyn_mysql_t* g);
void mysql_fail_all(dyn_mysql_t* g, const char* msg, const char* code);
void mysql_fail_all_val(dyn_mysql_t* g, JSValue err);
void mysql_pump(dyn_mysql_t* g);
int mysql_enqueue_req(JSContext* ctx, JSValueConst this_val, dyn_mysql_t* g, dyn_mysql_req_t* r);

#define MYSQL_OUT_HIGH_WATER (4u * 1024u * 1024u)
#define MYSQL_FLUSH_IMMED_BYTES 65536u
#define MYSQL_MAX_FLUSH 256

int mysql_flush(dyn_mysql_t* g);
void mysql_flush_drop(dyn_mysql_t* g);
void mysql_on_connect(dyn_aio_t* aio, int res, const uint8_t* buf, unsigned len, void* ud);
void mysql_on_recv(dyn_aio_t* aio, int res, const uint8_t* buf, unsigned len, void* ud);
void mysql_tick(void* udata);

int mysql_coerce_params(JSContext* ctx, JSValueConst val,
    dyn_mysql_param_buf_t** out_params, uint16_t* out_n);

void mysql_iter_on_open_done(dyn_mysql_t* g, dyn_mysql_req_t* r, JSValue err);
void mysql_iter_on_fetch_done(dyn_mysql_t* g, dyn_mysql_req_t* r, JSValue err);
void mysql_iter_pump(dyn_mysql_iter_t* it, JSValueConst it_obj);

#endif
#endif
