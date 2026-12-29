#ifndef DYNA_JOBQUEUE_INTERNAL_H
#define DYNA_JOBQUEUE_INTERNAL_H

#include "dyna-nat.h"

#include <stdlib.h>
#include <string.h>

#include "core/dyn-jobqk.h"
#include "dyna-aio.h"
#include "dyna-arg.h"

#ifndef countof
#define countof(x) (sizeof(x) / sizeof((x)[0]))
#endif

#define JQM_BATCH 4096
#define JQM_MAX_PAYLOAD (1u << 20)
#define JQM_MAX_ERROR 4096u
#define JQM_MAX_DELAY 315360000000LL
#define JQM_MAX_LEASE 86400000LL

enum { JQW_NONE, JQW_LEASE, JQW_ACK, JQW_BEAT };

struct jqw;

/* owns the strings, item buffers, promise functions and worker ref; freed by jqm_req_free after handled or dropped */
typedef struct jqm_req {
    struct jqm_req* next;
    JSContext* ctx;
    JSValue resolve, reject, worker;
    char *data, *key, *name, *expr, *tz;
    jq_item_t* items;
    uint32_t* slots;
    char* in_arena;
    size_t in_arena_len, in_arena_cap;
    int close, status, role;
    uint32_t slot;
    uint8_t inline_used, own_data, own_key;
    jq_op_t op;
    char inline_buf[128];
} jqm_req_t;

/* freed by jqm_destroy once disposed (orphan) with no worker attached and no request or flush queued or at the pool */
typedef struct jqm_q {
    struct jqm_q *prev, *next;
    JSRuntime* rt;
    jq_store_t* store;
    /* closers are close() requests waiting for the workers to finish */
    jqm_req_t *head, *tail, *batch, *closers;
    /* workers are not counted: each holds the queue object and leaves this list before it lets go */
    struct jqw* workers;
    dyn_aio_t* aio;
    int64_t max_attempts, backoff_ms, backoff_max_ms, lease_ms;
    double jitter;
    int held, pumping, closing, orphan, dead, is_memory, flush_pending;
} jqm_q_t;

jqm_req_t* jqm_req_new(JSContext* ctx, jq_kind_t kind);
void jqm_req_free(JSRuntime* rt, jqm_req_t* r);
/* takes r; on -1 an exception is pending and r is still the caller's */
int jqm_enqueue(JSContext* ctx, jqm_q_t* q, jqm_req_t* r);
void jqm_idle_destroy(jqm_q_t* q);
int jqm_opts_bag(JSContext* ctx, int argc, JSValueConst* argv, int idx, const char* const* keys, int nkeys, const char* fn);
void jqm_flush_closers(JSContext* ctx, jqm_q_t* q);
jqm_q_t* jqm_open_queue(JSContext* ctx, JSValueConst this_val);
JSValue jqm_job(JSContext* ctx, const jq_row_t* row, int dead);
void jqm_fill_policy(const jqm_q_t* q, jq_op_t* op);
int jqm_error_text(JSContext* ctx, jqm_req_t* r, const char* s, size_t n);
int jqm_opt_int(JSContext* ctx, JSValueConst opts, const char* name, const char* fn, int64_t lo, int64_t hi,
    int64_t* out);

int jqw_init(JSContext* ctx);
JSValue jqw_process(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
void jqw_result(jqm_req_t* r);
void jqw_dropped(jqm_req_t* r);
void jqw_kick(JSContext* ctx, jqm_q_t* q);
void jqw_stop_all(JSContext* ctx, jqm_q_t* q);
void jqw_before_flush(JSContext* ctx, jqm_q_t* q);

#endif
