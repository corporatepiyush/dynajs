#ifndef JOBQK_H
#define JOBQK_H

#include <stddef.h>
#include <stdint.h>

typedef struct jq_store jq_store_t;

typedef enum {
    JQ_ADD,
    JQ_LEASE,
    JQ_COMPLETE,
    JQ_EXTEND,
    JQ_FAIL,
    JQ_RETRY,
    JQ_DEAD,
    JQ_PURGE,
    JQ_COUNTS,
    JQ_GET,
    JQ_REMOVE,
    JQ_RELEASE,
    JQ_REPEAT,
    JQ_UNREPEAT
} jq_kind_t;

enum { JQ_READY, JQ_DELAYED, JQ_ACTIVE, JQ_DEADLETTER, JQ_NSTATES };

enum { JQ_FAIL_STALE, JQ_FAIL_RETRY, JQ_FAIL_DEAD };

#define JQ_EVERY_MIN_MS 100
#define JQ_EVERY_MAX_MS 315360000000LL
#define JQ_NAME_MAX 128
#define JQ_EXPR_MAX 512
#define JQ_TZ_MAX 255
/* Keys with this prefix name repeat fires: "repeat:<name>:<due ms>". */
#define JQ_REPEAT_PREFIX "repeat:"
/* Repeats fired by one lease at most, and the pause before a repeat whose schedule cannot be evaluated is retried. */
#define JQ_TICK_MAX 100
#define JQ_RETRY_REPEAT_MS 60000

typedef struct {
    int64_t id, token, attempts, max_attempts, priority, at;
    char *payload, *key, *error;
    size_t payload_len, key_len, error_len;
    int binary, state;
} jq_row_t;

typedef struct {
    /* data, key, name, expr, tz are borrowed until jq_run returns; rows belong to the op until jq_op_clear */
    jq_kind_t kind;
    int64_t now;
    int64_t id, token, limit, after, older_ms;
    int64_t delay_ms, lease_ms, priority, max_attempts, backoff_ms, backoff_max_ms;
    double jitter;
    int no_retry, has_delay, binary, want_next;
    const char *data, *key, *name, *expr, *tz;
    size_t data_len, key_len, name_len, expr_len, tz_len;
    /* next_in (JQ_LEASE with want_next): ms until the earliest delayed job, lease expiry or repeat, -1 when none */
    int64_t result, next_in, counts[JQ_NSTATES];
    int added;
    jq_row_t* rows;
    size_t nrows;
    char err[160];
} jq_op_t;

/* No I/O: the database opens on the first jq_run. busy_ms bounds every lock wait. NULL when out of memory. */
jq_store_t* jq_new(const char* path, const char* queue, int busy_ms, int durable);

/* Closes the database; later jq_run calls fail. jq_free also releases the handle. */
void jq_close(jq_store_t* s);
void jq_free(jq_store_t* s);

/* One operation in one transaction: 0, or -1 with op->err and no change made. One thread at a time per store. */
int jq_run(jq_store_t* s, jq_op_t* op);

/* Up to n operations in one transaction using savepoints so one failure does not abort other ops. */
void jq_run_batch(jq_store_t* s, jq_op_t** ops, int* statuses, size_t n);

/* Any thread: lock waits and running statements of this store give up, and later runs fail. */
void jq_cancel(jq_store_t* s);

void jq_op_clear(jq_op_t* op);

/* "@every 1h30m" (units ms s m h d) or a cron expression: 0 with *every_ms (0 for cron), else -1 with err. */
int jq_schedule_check(const char* expr, size_t n, int64_t* every_ms, char* err, size_t errcap);

/* The open connection or NULL (fault injection in tests). */
struct sqlite3* jq_db(jq_store_t* s);

/* min(max, base * 2^(attempt-1)), then uniform in [d * (1 - jitter), d] chosen by rnd. */
int64_t jq_backoff_ms(int64_t attempt, int64_t base, int64_t max, double jitter, uint64_t rnd);

#endif
