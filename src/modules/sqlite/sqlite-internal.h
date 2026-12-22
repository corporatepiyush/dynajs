#ifndef SQLITE_INTERNAL_H
#define SQLITE_INTERNAL_H

#include "dyna-nat.h"
#include "dyna-aio.h"
#include "core/dyn-harden.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_SQLITE) && defined(CONFIG_SQLITE)

#include <math.h>
#include <sqlite3.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#ifndef countof
#define countof(x) (sizeof(x) / sizeof((x)[0]))
#endif

#define SQL_CP_NULL 0
#define SQL_CP_INT 1
#define SQL_CP_DOUBLE 2
#define SQL_CP_TEXT 3
#define SQL_CP_BLOB 4
#define SQL_CP_LOCAL 8
#define SQL_MAX_PARAMS (1 << 20)
#define SQL_PROGRESS_OPS 10000
#define SQL_ASYNC_MAX_QUEUE 1024u
#define SQL_ASYNC_DEFAULT_MAX_ROWS 1000000u
#define SQL_ASYNC_MAX_RESULT_BYTES (64u * 1024u * 1024u)

typedef struct {
    uint8_t kind;
    int64_t i;
    double d;
    uint8_t* bytes;
    size_t blen;
} sqlite_cparam_t;

typedef struct {
    char* sql;
    size_t sqllen;
    uint32_t hash;
    sqlite3_stmt* st;
    uint64_t lastuse;
} sql_cache_ent_t;

typedef struct dyn_sqlite_job dyn_sqlite_job_t;
typedef struct dyn_sqlite_close_waiter dyn_sqlite_close_waiter_t;
typedef struct dyn_sqlite_s dyn_sqlite_t;

struct dyn_sqlite_s {
    JSContext* ctx;
    JSRuntime* rt;
    sqlite3* db;
    struct dyn_aio* aio;
    JSValue self;
    int bigint;
    sql_cache_ent_t* ents;
    int nents, cap_ents;
    int cache_max;
    int interrupted;
    uint64_t use_clock;
    int txn_depth;
    int held;
    int pinned;
    int in_flight;
    int pumping;
    int closing;
    int closed;
    int orphan;
    int dead;
    _Atomic int cancel_flag;
    dyn_sqlite_job_t* active;
    dyn_sqlite_job_t* q_head;
    dyn_sqlite_job_t* q_tail;
    uint32_t q_len;
    dyn_sqlite_close_waiter_t* close_head;
    dyn_sqlite_close_waiter_t* close_tail;
    dyn_sqlite_t* all_prev;
    dyn_sqlite_t* all_next;
};

extern JSClassID dyn_sqlite_class_id;
extern JSClassID dyn_sqlite_async_class_id;

sql_cache_ent_t* sql_cache_find(dyn_sqlite_t* s, const char* sql,
    size_t n, uint32_t h);

DYN_MUST_USE int sql_cache_put(dyn_sqlite_t* s, const char* sql, size_t n,
    uint32_t h, sqlite3_stmt* st);

void sql_cache_drop_stmt(dyn_sqlite_t* s, sqlite3_stmt* st);

void sql_cache_clear(dyn_sqlite_t* s);

uint32_t sql_hash(const char* s, size_t n);
int sql_tail_empty(const char* p);
int sql_is_txn_control(const char* p);

void sqlite_params_release(sqlite_cparam_t* ps, uint32_t n,
    sqlite_cparam_t* local);

DYN_MUST_USE int sqlite_params_load(JSContext* ctx, JSValueConst arr,
    sqlite_cparam_t* local, sqlite_cparam_t** out, int* nout);

DYN_MUST_USE int sqlite_bind_cparam_raw(sqlite3_stmt* st, int idx,
    const sqlite_cparam_t* p);

JSValue sqlite_bytes(JSContext* ctx, const uint8_t* p, size_t n);
JSValue sqlite_cell_to_js(JSContext* ctx, int bigint, const sqlite_cparam_t* cell);

DYN_MUST_USE int sqlite_check_sync_ready(JSContext* ctx, dyn_sqlite_t* s);
DYN_MUST_USE int sqlite_parse_max_rows(JSContext* ctx, JSValueConst opts, int64_t* out);

JSValue sqlite_run(JSContext* ctx, JSValueConst this_val, int argc,
    JSValueConst* argv, int want_rows);

JSValue sqlite_run_many(JSContext* ctx, JSValueConst this_val, int argc,
    JSValueConst* argv);

JSValue sqlite_run_transaction(JSContext* ctx, JSValueConst this_val, int argc,
    JSValueConst* argv);

DYN_MUST_USE int sqlite_progress(void* ud);

void sqlite_async_register(dyn_sqlite_t* s);
void sqlite_async_dispose(dyn_sqlite_t* s);

DYN_MUST_USE int sqlite_async_init_class(JSContext* ctx);
JSValue dyn_sqlite_get_async(JSContext* ctx, JSValueConst this_val);
JSValue dyn_sqlite_close_async(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv);

#endif

#endif
