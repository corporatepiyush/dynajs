#include "jobqk.h"

#ifdef CONFIG_SQLITE

#include <sqlite3.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../dyn-cronk.h"

enum { Q_EXPIRE, Q_REQUEUE, Q_PROMOTE, Q_LEASE, Q_ADD, Q_BYKEY, Q_COMPLETE, Q_EXTEND, Q_PEEK, Q_FAIL, Q_RETRY,
    Q_DEAD, Q_PURGE, Q_COUNTS, Q_GET, Q_REMOVE, Q_RELEASE, Q_REPEAT, Q_UNREPEAT, Q_DUE, Q_FIRE, Q_ADVANCE, Q_NEXT,
    Q_N };

static const char* const jq_sql[Q_N] = {
    "UPDATE dyn_jobs_v1 SET state=3,at=?2,seq=seq+1,error='lease expired'"
    " WHERE queue=?1 AND state=2 AND at<=?2 AND attempts>=max_attempts",
    "UPDATE dyn_jobs_v1 SET state=0 WHERE queue=?1 AND state=2 AND at<=?2",
    "UPDATE dyn_jobs_v1 SET state=0 WHERE queue=?1 AND state=1 AND at<=?2",
    "UPDATE dyn_jobs_v1 SET state=2,at=?2,attempts=attempts+1,seq=seq+1 WHERE id IN"
    " (SELECT id FROM dyn_jobs_v1 WHERE queue=?1 AND state=0 ORDER BY priority DESC,id LIMIT ?3)"
    " RETURNING id,seq,attempts,max_attempts,priority,at,payload,key,error",
    "INSERT INTO dyn_jobs_v1(queue,state,priority,at,seq,attempts,max_attempts,key,payload)"
    " VALUES(?1,?2,?3,?4,0,0,?5,?6,?7) ON CONFLICT DO NOTHING RETURNING id",
    "SELECT id FROM dyn_jobs_v1 WHERE queue=?1 AND key=?2",
    "DELETE FROM dyn_jobs_v1 WHERE id=?2 AND queue=?1 AND seq=?3 AND state<>3",
    "UPDATE dyn_jobs_v1 SET at=?4 WHERE id=?2 AND queue=?1 AND seq=?3 AND state=2",
    "SELECT attempts,max_attempts FROM dyn_jobs_v1 WHERE id=?2 AND queue=?1 AND seq=?3 AND state IN(0,2)",
    "UPDATE dyn_jobs_v1 SET state=?3,at=?4,seq=seq+1,error=?5 WHERE id=?2 AND queue=?1",
    "UPDATE dyn_jobs_v1 SET state=0,attempts=0,at=?3,seq=seq+1,error=NULL WHERE id=?2 AND queue=?1 AND state=3",
    "SELECT id,seq,attempts,max_attempts,priority,at,payload,key,error FROM dyn_jobs_v1"
    " WHERE queue=?1 AND state=3 AND id>?2 ORDER BY id LIMIT ?3",
    "DELETE FROM dyn_jobs_v1 WHERE queue=?1 AND state=3 AND at<=?2",
    "SELECT CASE WHEN state=1 AND at<=?2 THEN 0 ELSE state END,count(*) FROM dyn_jobs_v1 WHERE queue=?1 GROUP BY 1",
    "SELECT id,seq,attempts,max_attempts,priority,at,payload,key,error,"
    "CASE WHEN state=1 AND at<=?3 THEN 0 ELSE state END FROM dyn_jobs_v1 WHERE id=?2 AND queue=?1",
    "DELETE FROM dyn_jobs_v1 WHERE id=?2 AND queue=?1",
    "UPDATE dyn_jobs_v1 SET state=0,attempts=attempts-1,seq=seq+1,at=?4 WHERE id=?2 AND queue=?1 AND seq=?3 AND state=2",
    "INSERT INTO dyn_jobs_repeat_v1(queue,name,every,expr,tz,due,wake,priority,max_attempts,payload)"
    " VALUES(?1,?2,?3,?4,?5,?6,?6,?7,?8,?9) ON CONFLICT(queue,name) DO UPDATE SET"
    " due=CASE WHEN expr=excluded.expr AND tz=excluded.tz THEN due ELSE excluded.due END,"
    " wake=CASE WHEN expr=excluded.expr AND tz=excluded.tz THEN wake ELSE excluded.wake END,"
    " every=excluded.every,expr=excluded.expr,tz=excluded.tz,priority=excluded.priority,"
    " max_attempts=excluded.max_attempts,payload=excluded.payload RETURNING due",
    "DELETE FROM dyn_jobs_repeat_v1 WHERE queue=?1 AND name=?2",
    "SELECT name,every,expr,tz,due FROM dyn_jobs_repeat_v1 WHERE queue=?1 AND wake<=?2 ORDER BY wake LIMIT 1",
    "INSERT INTO dyn_jobs_v1(queue,state,priority,at,seq,attempts,max_attempts,key,payload)"
    " SELECT queue,0,priority,?3,0,0,max_attempts,?4,payload FROM dyn_jobs_repeat_v1 WHERE queue=?1 AND name=?2"
    " ON CONFLICT DO NOTHING",
    "UPDATE dyn_jobs_repeat_v1 SET due=?3,wake=?4 WHERE queue=?1 AND name=?2",
    "SELECT min(x) FROM (SELECT min(at) AS x FROM dyn_jobs_v1 WHERE queue=?1 AND state=1"
    " UNION ALL SELECT min(at) FROM dyn_jobs_v1 WHERE queue=?1 AND state=2"
    " UNION ALL SELECT min(wake) FROM dyn_jobs_repeat_v1 WHERE queue=?1)",
};

static const char jq_schema[] =
    "BEGIN IMMEDIATE;"
    "CREATE TABLE IF NOT EXISTS dyn_jobs_v1(id INTEGER PRIMARY KEY AUTOINCREMENT,queue TEXT NOT NULL,"
    "state INTEGER NOT NULL CHECK(state BETWEEN 0 AND 3),priority INTEGER NOT NULL,at INTEGER NOT NULL,"
    "seq INTEGER NOT NULL,attempts INTEGER NOT NULL,max_attempts INTEGER NOT NULL,key TEXT,payload ANY NOT NULL,"
    "error TEXT) STRICT;"
    "CREATE INDEX IF NOT EXISTS dyn_jobs_v1_ready ON dyn_jobs_v1(queue,priority DESC,id) WHERE state=0;"
    "CREATE INDEX IF NOT EXISTS dyn_jobs_v1_at ON dyn_jobs_v1(queue,state,at);"
    "CREATE INDEX IF NOT EXISTS dyn_jobs_v1_dead ON dyn_jobs_v1(queue,id) WHERE state=3;"
    "CREATE UNIQUE INDEX IF NOT EXISTS dyn_jobs_v1_key ON dyn_jobs_v1(queue,key) WHERE key IS NOT NULL;"
    "CREATE TABLE IF NOT EXISTS dyn_jobs_repeat_v1(queue TEXT NOT NULL,name TEXT NOT NULL,every INTEGER NOT NULL,"
    "expr TEXT NOT NULL,tz TEXT NOT NULL,due INTEGER NOT NULL,wake INTEGER NOT NULL,priority INTEGER NOT NULL,"
    "max_attempts INTEGER NOT NULL,payload ANY NOT NULL,PRIMARY KEY(queue,name)) STRICT;"
    "CREATE INDEX IF NOT EXISTS dyn_jobs_repeat_v1_wake ON dyn_jobs_repeat_v1(queue,wake);"
    "COMMIT";

struct jq_store {
    sqlite3* db;
    sqlite3_stmt* st[Q_N];
    char *path, *queue;
    int busy_ms, waited, durable, closed;
    atomic_int cancel;
};

static int64_t jq_wall_ms(void)
{
    struct timespec ts = { 0, 0 };
    timespec_get(&ts, TIME_UTC);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

int64_t jq_backoff_ms(int64_t attempt, int64_t base, int64_t max, double jitter, uint64_t rnd)
{
    int64_t d, i, span;
    if (base <= 0 || max <= 0)
        return 0;
    d = base < max ? base : max;
    for (i = 1; i < attempt && d < max; i++)
        d = d > max / 2 ? max : d * 2;
    if (!(jitter > 0))
        return d;
    span = jitter >= 1 ? d : (int64_t)((double)d * jitter);
    return d - (int64_t)(rnd % ((uint64_t)span + 1));
}

static int64_t jq_unit_ms(const char* s, size_t n, size_t* used)
{
    static const struct {
        const char* u;
        int64_t ms;
    } units[] = { { "ms", 1 }, { "s", 1000 }, { "m", 60000 }, { "h", 3600000 }, { "d", 86400000 } };
    size_t i;
    for (i = 0; i < sizeof units / sizeof units[0]; i++) {
        size_t len = strlen(units[i].u);
        if (len <= n && !memcmp(s, units[i].u, len)) {
            *used = len;
            return units[i].ms;
        }
    }
    return 0;
}

static int64_t jq_duration_ms(const char* s, size_t n)
{
    int64_t total = 0;
    size_t i = 0, used = 0;
    while (i < n) {
        int64_t v = 0, unit;
        size_t start = i;
        for (; i < n && s[i] >= '0' && s[i] <= '9'; i++) {
            v = v * 10 + (s[i] - '0');
            if (v > JQ_EVERY_MAX_MS)
                return -1;
        }
        unit = jq_unit_ms(s + i, n - i, &used);
        if (i == start || !unit || v > (JQ_EVERY_MAX_MS - total) / unit)
            return -1;
        total += v * unit;
        i += used;
    }
    return total >= JQ_EVERY_MIN_MS ? total : -1;
}

int jq_schedule_check(const char* expr, size_t n, int64_t* every_ms, char* err, size_t errcap)
{
    static const char every[] = "@every ";
    cronk_t c;
    *every_ms = 0;
    if (!n || n > JQ_EXPR_MAX || memchr(expr, 0, n)) {
        snprintf(err, errcap, "a schedule is 1..%d bytes without NUL", JQ_EXPR_MAX);
        return -1;
    }
    if (n > sizeof every - 1 && !memcmp(expr, every, sizeof every - 1)) {
        int64_t ms = jq_duration_ms(expr + sizeof every - 1, n - (sizeof every - 1));
        if (ms < 0) {
            snprintf(err, errcap, "@every takes a duration of at least %d ms, such as 500ms, 30s, 1h30m or 2d", JQ_EVERY_MIN_MS);
            return -1;
        }
        *every_ms = ms;
        return 0;
    }
    if (cronk_parse(expr, n, 0, &c, err, errcap) < 0)
        return -1;
    if (c.reboot) {
        snprintf(err, errcap, "@reboot is not a repeat schedule");
        return -1;
    }
    return 0;
}

static int64_t jq_next_fire(const char* expr, size_t expr_len, const char* tz, size_t tz_len, int64_t now, char* err,
    size_t errcap)
{
    cronk_t c;
    cronk_tz_t* z;
    int64_t sec, next;
    if (cronk_parse(expr, expr_len, 0, &c, err, errcap) < 0)
        return -1;
    z = cronk_tz_load(tz, tz_len, err, errcap);
    if (!z)
        return !strcmp(err, "out of memory") ? -2 : -1;
    sec = now / 1000 - (now % 1000 < 0);
    next = cronk_next(&c, z, sec);
    cronk_tz_unref(z);
    if (next == CRONK_NONE || next > INT64_MAX / 1000) {
        snprintf(err, errcap, "the schedule never fires");
        return -1;
    }
    return next * 1000;
}

static int jq_busy(void* ud, int n)
{
    jq_store_t* s = ud;
    int ms = n < 20 ? 1 : 10;
    if (n == 0)
        s->waited = 0;
    if (atomic_load(&s->cancel) || s->waited >= s->busy_ms)
        return 0;
    sqlite3_sleep(ms);
    s->waited += ms;
    return 1;
}

static int jq_progress(void* ud)
{
    return atomic_load(&((jq_store_t*)ud)->cancel);
}

static char* jq_dup(const char* s)
{
    size_t n = strlen(s) + 1;
    char* c = malloc(n);
    if (c)
        memcpy(c, s, n);
    return c;
}

jq_store_t* jq_new(const char* path, const char* queue, int busy_ms, int durable)
{
    jq_store_t* s = calloc(1, sizeof(*s));
    if (!s)
        return NULL;
    s->path = jq_dup(path);
    s->queue = jq_dup(queue);
    s->busy_ms = busy_ms;
    s->durable = durable;
    atomic_init(&s->cancel, 0);
    if (!s->path || !s->queue) {
        jq_free(s);
        return NULL;
    }
    return s;
}

static void jq_disconnect(jq_store_t* s)
{
    int i;
    for (i = 0; i < Q_N; i++) {
        sqlite3_finalize(s->st[i]);
        s->st[i] = NULL;
    }
    sqlite3_close_v2(s->db);
    s->db = NULL;
}

void jq_close(jq_store_t* s)
{
    jq_disconnect(s);
    s->closed = 1;
}

void jq_free(jq_store_t* s)
{
    if (!s)
        return;
    jq_disconnect(s);
    free(s->path);
    free(s->queue);
    free(s);
}

void jq_cancel(jq_store_t* s)
{
    atomic_store(&s->cancel, 1);
}

struct sqlite3* jq_db(jq_store_t* s)
{
    return s->db;
}

static int jq_connect(jq_store_t* s)
{
    int rc, i;
    rc = sqlite3_open_v2(s->path, &s->db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_NOMUTEX, NULL);
    if (rc != SQLITE_OK)
        return rc;
    sqlite3_db_config(s->db, SQLITE_DBCONFIG_DEFENSIVE, 1, (int*)NULL);
    sqlite3_db_config(s->db, SQLITE_DBCONFIG_TRUSTED_SCHEMA, 0, (int*)NULL);
    sqlite3_limit(s->db, SQLITE_LIMIT_LENGTH, 4 << 20);
    sqlite3_busy_handler(s->db, jq_busy, s);
    sqlite3_progress_handler(s->db, 4096, jq_progress, s);
    rc = sqlite3_exec(s->db, "PRAGMA journal_mode=WAL", NULL, NULL, NULL);
    if (rc == SQLITE_OK)
        rc = sqlite3_exec(s->db, s->durable ? "PRAGMA synchronous=FULL" : "PRAGMA synchronous=NORMAL", NULL, NULL, NULL);
    if (rc == SQLITE_OK)
        rc = sqlite3_exec(s->db, jq_schema, NULL, NULL, NULL);
    for (i = 0; rc == SQLITE_OK && i < Q_N; i++)
        rc = sqlite3_prepare_v3(s->db, jq_sql[i], -1, SQLITE_PREPARE_PERSISTENT, &s->st[i], NULL);
    return rc;
}

static int jq_fail_op(jq_store_t* s, jq_op_t* op, const char* what)
{
    snprintf(op->err, sizeof op->err, "%s: %s", what, s->db ? sqlite3_errmsg(s->db) : "out of memory");
    return -1;
}

static int jq_open(jq_store_t* s, jq_op_t* op)
{
    int waited = 0, rc;
    if (!sqlite3_threadsafe()) {
        snprintf(op->err, sizeof op->err, "open: SQLite was built without thread safety");
        return -1;
    }
    while ((rc = jq_connect(s)) != SQLITE_OK) {
        jq_fail_op(s, op, "open");
        jq_disconnect(s);
        if ((rc & 0xff) != SQLITE_BUSY || atomic_load(&s->cancel) || waited >= s->busy_ms)
            return -1;
        sqlite3_sleep(5);
        waited += 5;
    }
    op->err[0] = 0;
    return 0;
}

static sqlite3_stmt* jq_stmt(jq_store_t* s, int which)
{
    sqlite3_stmt* st = s->st[which];
    sqlite3_reset(st);
    sqlite3_clear_bindings(st);
    sqlite3_bind_text(st, 1, s->queue, -1, SQLITE_STATIC);
    return st;
}

static int jq_exec_stmt(sqlite3_stmt* st, int bound)
{
    int rc = bound == SQLITE_OK ? sqlite3_step(st) : bound;
    sqlite3_reset(st);
    sqlite3_clear_bindings(st);
    return rc == SQLITE_DONE ? 0 : -1;
}

static int jq_col(sqlite3_stmt* st, int i, char** out, size_t* len)
{
    int type = sqlite3_column_type(st, i), n;
    const void* p;
    if (type == SQLITE_NULL)
        return 0;
    p = type == SQLITE_BLOB ? sqlite3_column_blob(st, i) : (const void*)sqlite3_column_text(st, i);
    n = sqlite3_column_bytes(st, i);
    if (!p && (n > 0 || type != SQLITE_BLOB))
        return -1;
    *out = malloc((size_t)n + 1);
    if (!*out)
        return -1;
    if (n > 0)
        memcpy(*out, p, (size_t)n);
    (*out)[n] = 0;
    *len = (size_t)n;
    return 0;
}

static int jq_collect(jq_store_t* s, jq_op_t* op, sqlite3_stmt* st, int bound)
{
    size_t cap = 0;
    int states = sqlite3_column_count(st) > 9;
    int rc = bound == SQLITE_OK ? sqlite3_step(st) : bound;
    for (; rc == SQLITE_ROW; rc = sqlite3_step(st)) {
        jq_row_t* r;
        if (op->nrows == cap) {
            size_t ncap = cap ? cap * 2 : 8;
            jq_row_t* n = realloc(op->rows, ncap * sizeof(*n));
            if (!n)
                break;
            op->rows = n;
            cap = ncap;
        }
        r = &op->rows[op->nrows++];
        memset(r, 0, sizeof(*r));
        r->id = sqlite3_column_int64(st, 0);
        r->token = sqlite3_column_int64(st, 1);
        r->attempts = sqlite3_column_int64(st, 2);
        r->max_attempts = sqlite3_column_int64(st, 3);
        r->priority = sqlite3_column_int64(st, 4);
        r->at = sqlite3_column_int64(st, 5);
        r->binary = sqlite3_column_type(st, 6) == SQLITE_BLOB;
        r->state = states ? sqlite3_column_int(st, 9) : 0;
        if (jq_col(st, 6, &r->payload, &r->payload_len) || jq_col(st, 7, &r->key, &r->key_len)
            || jq_col(st, 8, &r->error, &r->error_len))
            break;
    }
    if (rc != SQLITE_DONE) {
        if (rc == SQLITE_ROW)
            snprintf(op->err, sizeof op->err, "read: out of memory");
        else
            jq_fail_op(s, op, "read");
    }
    sqlite3_reset(st);
    sqlite3_clear_bindings(st);
    return rc == SQLITE_DONE ? 0 : -1;
}

static int jq_row_order(const void* a, const void* b)
{
    const jq_row_t *x = a, *y = b;
    if (x->priority != y->priority)
        return x->priority < y->priority ? 1 : -1;
    return (x->id > y->id) - (x->id < y->id);
}

static int jq_text_col(sqlite3_stmt* st, int i, char* out, size_t cap, size_t* len)
{
    const unsigned char* p = sqlite3_column_text(st, i);
    int n = sqlite3_column_bytes(st, i);
    if (!p || n < 0 || (size_t)n >= cap)
        return -1;
    memcpy(out, p, (size_t)n);
    out[n] = 0;
    *len = (size_t)n;
    return 0;
}

static int jq_advance(jq_store_t* s, const char* name, size_t name_len, int64_t due, int64_t wake)
{
    sqlite3_stmt* st = jq_stmt(s, Q_ADVANCE);
    int b = sqlite3_bind_text64(st, 2, name, name_len, SQLITE_STATIC, SQLITE_UTF8);
    if (b == SQLITE_OK)
        b = sqlite3_bind_int64(st, 3, due);
    if (b == SQLITE_OK)
        b = sqlite3_bind_int64(st, 4, wake);
    return jq_exec_stmt(st, b);
}

static int jq_tick(jq_store_t* s, jq_op_t* op, int64_t now)
{
    char name[JQ_NAME_MAX + 1], expr[JQ_EXPR_MAX + 1], tz[JQ_TZ_MAX + 1], why[120];
    char key[sizeof JQ_REPEAT_PREFIX + JQ_NAME_MAX + 24];
    size_t name_len = 0, expr_len = 0, tz_len = 0;
    int n;
    for (n = 0; n < JQ_TICK_MAX; n++) {
        sqlite3_stmt* st = jq_stmt(s, Q_DUE);
        int64_t every = 0, due = 0, next;
        int rc = sqlite3_bind_int64(st, 2, now), usable = 0;
        if (rc == SQLITE_OK)
            rc = sqlite3_step(st);
        if (rc == SQLITE_ROW) {
            every = sqlite3_column_int64(st, 1);
            due = sqlite3_column_int64(st, 4);
            if (jq_text_col(st, 0, name, sizeof name, &name_len)) {
                sqlite3_reset(st);
                sqlite3_clear_bindings(st);
                snprintf(op->err, sizeof op->err, "repeat: a stored name is unreadable");
                return -1;
            }
            usable = !jq_text_col(st, 2, expr, sizeof expr, &expr_len) && !jq_text_col(st, 3, tz, sizeof tz, &tz_len);
        }
        sqlite3_reset(st);
        sqlite3_clear_bindings(st);
        if (rc == SQLITE_DONE)
            return 0;
        if (rc != SQLITE_ROW)
            return jq_fail_op(s, op, "repeat");
        next = -1;
        if (usable && every >= JQ_EVERY_MIN_MS && every <= JQ_EVERY_MAX_MS && due >= -JQ_EVERY_MAX_MS && due <= now) {
            uint64_t diff = (uint64_t)now - (uint64_t)due;
            uint64_t steps = diff / (uint64_t)every + 1;
            uint64_t max_add = (uint64_t)INT64_MAX - (uint64_t)due;
            if (steps <= max_add / (uint64_t)every)
                next = (int64_t)((uint64_t)due + steps * (uint64_t)every);
        } else if (usable && !every) {
            next = jq_next_fire(expr, expr_len, tz, tz_len, now, why, sizeof why);
        }
        if (next == -2) {
            snprintf(op->err, sizeof op->err, "repeat: out of memory");
            return -1;
        }
        if (next < 0) {
            int64_t wake = now <= INT64_MAX - JQ_RETRY_REPEAT_MS ? now + JQ_RETRY_REPEAT_MS : INT64_MAX;
            if (jq_advance(s, name, name_len, due, wake))
                return jq_fail_op(s, op, "repeat");
            continue;
        }
        snprintf(key, sizeof key, JQ_REPEAT_PREFIX "%.*s:%lld", (int)name_len, name, (long long)due);
        st = jq_stmt(s, Q_FIRE);
        rc = sqlite3_bind_text64(st, 2, name, name_len, SQLITE_STATIC, SQLITE_UTF8);
        if (rc == SQLITE_OK)
            rc = sqlite3_bind_int64(st, 3, now);
        if (rc == SQLITE_OK)
            rc = sqlite3_bind_text(st, 4, key, -1, SQLITE_STATIC);
        if (jq_exec_stmt(st, rc) || jq_advance(s, name, name_len, next, next))
            return jq_fail_op(s, op, "repeat");
    }
    return 0;
}

static int jq_next_in(jq_store_t* s, jq_op_t* op, int64_t now)
{
    sqlite3_stmt* st = jq_stmt(s, Q_NEXT);
    int rc = sqlite3_step(st);
    if (rc == SQLITE_ROW && sqlite3_column_type(st, 0) != SQLITE_NULL) {
        int64_t at = sqlite3_column_int64(st, 0);
        op->next_in = at > now ? at - now : 0;
    }
    sqlite3_reset(st);
    return rc == SQLITE_ROW ? 0 : jq_fail_op(s, op, "lease");
}

static int jq_lease(jq_store_t* s, jq_op_t* op, int64_t now)
{
    sqlite3_stmt* st;
    int i, b;
    if (jq_tick(s, op, now))
        return -1;
    for (i = Q_EXPIRE; i <= Q_PROMOTE; i++) {
        st = jq_stmt(s, i);
        if (jq_exec_stmt(st, sqlite3_bind_int64(st, 2, now)))
            return jq_fail_op(s, op, "lease");
    }
    if (op->want_next && jq_next_in(s, op, now))
        return -1;
    st = jq_stmt(s, Q_LEASE);
    b = sqlite3_bind_int64(st, 2, now + op->lease_ms);
    if (b == SQLITE_OK)
        b = sqlite3_bind_int64(st, 3, op->limit);
    if (jq_collect(s, op, st, b))
        return -1;
    if (op->nrows > 1)
        qsort(op->rows, op->nrows, sizeof(*op->rows), jq_row_order);
    return 0;
}

static int jq_add(jq_store_t* s, jq_op_t* op, int64_t now)
{
    sqlite3_stmt* st = jq_stmt(s, Q_ADD);
    int rc;
    sqlite3_bind_int(st, 2, op->delay_ms > 0 ? JQ_DELAYED : JQ_READY);
    sqlite3_bind_int64(st, 3, op->priority);
    sqlite3_bind_int64(st, 4, now + op->delay_ms);
    sqlite3_bind_int64(st, 5, op->max_attempts);
    rc = op->key ? sqlite3_bind_text64(st, 6, op->key, op->key_len, SQLITE_STATIC, SQLITE_UTF8) : SQLITE_OK;
    if (rc == SQLITE_OK)
        rc = op->binary ? sqlite3_bind_blob64(st, 7, op->data, op->data_len, SQLITE_STATIC)
                        : sqlite3_bind_text64(st, 7, op->data, op->data_len, SQLITE_STATIC, SQLITE_UTF8);
    if (rc == SQLITE_OK)
        rc = sqlite3_step(st);
    if (rc == SQLITE_ROW) {
        op->result = sqlite3_column_int64(st, 0);
        op->added = 1;
        rc = sqlite3_step(st);
    }
    sqlite3_reset(st);
    sqlite3_clear_bindings(st);
    if (rc != SQLITE_DONE)
        return jq_fail_op(s, op, "add");
    if (op->added)
        return 0;
    st = jq_stmt(s, Q_BYKEY);
    rc = op->key ? sqlite3_bind_text64(st, 2, op->key, op->key_len, SQLITE_STATIC, SQLITE_UTF8) : SQLITE_MISUSE;
    if (rc == SQLITE_OK)
        rc = sqlite3_step(st);
    if (rc == SQLITE_ROW)
        op->result = sqlite3_column_int64(st, 0);
    sqlite3_reset(st);
    sqlite3_clear_bindings(st);
    return rc == SQLITE_ROW ? 0 : jq_fail_op(s, op, "add: no row inserted and no job holds the key");
}

static int jq_change(jq_store_t* s, jq_op_t* op, sqlite3_stmt* st, int bound, const char* what)
{
    if (jq_exec_stmt(st, bound))
        return jq_fail_op(s, op, what);
    op->result = sqlite3_changes64(s->db);
    return 0;
}

static int jq_bind_job(sqlite3_stmt* st, const jq_op_t* op)
{
    int rc = sqlite3_bind_int64(st, 2, op->id);
    return rc == SQLITE_OK ? sqlite3_bind_int64(st, 3, op->token > 0 ? op->token : -1) : rc;
}

static int jq_nack(jq_store_t* s, jq_op_t* op, int64_t now)
{
    sqlite3_stmt* st = jq_stmt(s, Q_PEEK);
    int64_t attempts = 0, max_attempts = 0, delay = 0;
    int rc = jq_bind_job(st, op), retry, state;
    if (rc == SQLITE_OK)
        rc = sqlite3_step(st);
    if (rc == SQLITE_ROW) {
        attempts = sqlite3_column_int64(st, 0);
        max_attempts = sqlite3_column_int64(st, 1);
    }
    sqlite3_reset(st);
    sqlite3_clear_bindings(st);
    if (rc == SQLITE_DONE) {
        op->result = JQ_FAIL_STALE;
        return 0;
    }
    if (rc != SQLITE_ROW)
        return jq_fail_op(s, op, "fail");
    retry = !op->no_retry && attempts < max_attempts;
    if (retry) {
        uint64_t rnd = 0;
        sqlite3_randomness((int)sizeof rnd, &rnd);
        delay = op->has_delay ? op->delay_ms : jq_backoff_ms(attempts, op->backoff_ms, op->backoff_max_ms, op->jitter, rnd);
    }
    state = !retry ? JQ_DEADLETTER : delay > 0 ? JQ_DELAYED : JQ_READY;
    st = jq_stmt(s, Q_FAIL);
    sqlite3_bind_int64(st, 2, op->id);
    sqlite3_bind_int(st, 3, state);
    sqlite3_bind_int64(st, 4, now + delay);
    rc = op->data ? sqlite3_bind_text64(st, 5, op->data, op->data_len, SQLITE_STATIC, SQLITE_UTF8) : SQLITE_OK;
    if (jq_exec_stmt(st, rc))
        return jq_fail_op(s, op, "fail");
    op->result = retry ? JQ_FAIL_RETRY : JQ_FAIL_DEAD;
    return 0;
}

static int jq_counts(jq_store_t* s, jq_op_t* op, int64_t now)
{
    sqlite3_stmt* st = jq_stmt(s, Q_COUNTS);
    int rc = sqlite3_bind_int64(st, 2, now);
    if (rc == SQLITE_OK)
        rc = sqlite3_step(st);
    for (; rc == SQLITE_ROW; rc = sqlite3_step(st)) {
        int64_t k = sqlite3_column_int64(st, 0);
        if (k >= 0 && k < JQ_NSTATES)
            op->counts[k] = sqlite3_column_int64(st, 1);
    }
    sqlite3_reset(st);
    return rc == SQLITE_DONE ? 0 : jq_fail_op(s, op, "counts");
}

static int jq_repeat(jq_store_t* s, jq_op_t* op, int64_t now)
{
    sqlite3_stmt* st;
    int64_t every = 0, due;
    int rc;
    if (!op->name || !op->name_len || op->name_len > JQ_NAME_MAX || !op->tz || op->tz_len > JQ_TZ_MAX) {
        snprintf(op->err, sizeof op->err, "repeat: bad name or time zone");
        return -1;
    }
    if (jq_schedule_check(op->expr, op->expr_len, &every, op->err, sizeof op->err))
        return -1;
    if (every) {
        if (now > INT64_MAX - every) {
            snprintf(op->err, sizeof op->err, "repeat: next fire time overflows");
            return -1;
        }
        due = now + every;
    } else if ((due = jq_next_fire(op->expr, op->expr_len, op->tz, op->tz_len, now, op->err, sizeof op->err)) < 0)
        return -1;
    st = jq_stmt(s, Q_REPEAT);
    rc = sqlite3_bind_text64(st, 2, op->name, op->name_len, SQLITE_STATIC, SQLITE_UTF8);
    if (rc == SQLITE_OK)
        rc = sqlite3_bind_int64(st, 3, every);
    if (rc == SQLITE_OK)
        rc = sqlite3_bind_text64(st, 4, op->expr, op->expr_len, SQLITE_STATIC, SQLITE_UTF8);
    if (rc == SQLITE_OK)
        rc = sqlite3_bind_text64(st, 5, op->tz, op->tz_len, SQLITE_STATIC, SQLITE_UTF8);
    if (rc == SQLITE_OK)
        rc = sqlite3_bind_int64(st, 6, due);
    if (rc == SQLITE_OK)
        rc = sqlite3_bind_int64(st, 7, op->priority);
    if (rc == SQLITE_OK)
        rc = sqlite3_bind_int64(st, 8, op->max_attempts);
    if (rc == SQLITE_OK)
        rc = op->binary ? sqlite3_bind_blob64(st, 9, op->data, op->data_len, SQLITE_STATIC)
                        : sqlite3_bind_text64(st, 9, op->data, op->data_len, SQLITE_STATIC, SQLITE_UTF8);
    if (rc == SQLITE_OK)
        rc = sqlite3_step(st);
    if (rc == SQLITE_ROW) {
        op->result = sqlite3_column_int64(st, 0);
        rc = sqlite3_step(st);
    }
    sqlite3_reset(st);
    sqlite3_clear_bindings(st);
    return rc == SQLITE_DONE ? 0 : jq_fail_op(s, op, "repeat");
}

static int jq_dispatch(jq_store_t* s, jq_op_t* op, int64_t now)
{
    sqlite3_stmt* st;
    int b;
    switch (op->kind) {
    case JQ_ADD:
        return jq_add(s, op, now);
    case JQ_LEASE:
        return jq_lease(s, op, now);
    case JQ_FAIL:
        return jq_nack(s, op, now);
    case JQ_COUNTS:
        return jq_counts(s, op, now);
    case JQ_COMPLETE:
        st = jq_stmt(s, Q_COMPLETE);
        return jq_change(s, op, st, jq_bind_job(st, op), "complete");
    case JQ_EXTEND:
        st = jq_stmt(s, Q_EXTEND);
        b = jq_bind_job(st, op);
        if (b == SQLITE_OK)
            b = sqlite3_bind_int64(st, 4, now + op->lease_ms);
        return jq_change(s, op, st, b, "extend");
    case JQ_RETRY:
        st = jq_stmt(s, Q_RETRY);
        b = sqlite3_bind_int64(st, 2, op->id);
        if (b == SQLITE_OK)
            b = sqlite3_bind_int64(st, 3, now);
        return jq_change(s, op, st, b, "retry");
    case JQ_DEAD:
        st = jq_stmt(s, Q_DEAD);
        b = sqlite3_bind_int64(st, 2, op->after);
        if (b == SQLITE_OK)
            b = sqlite3_bind_int64(st, 3, op->limit);
        return jq_collect(s, op, st, b);
    case JQ_PURGE:
        st = jq_stmt(s, Q_PURGE);
        return jq_change(s, op, st, sqlite3_bind_int64(st, 2, now - op->older_ms), "purge");
    case JQ_GET:
        st = jq_stmt(s, Q_GET);
        b = sqlite3_bind_int64(st, 2, op->id);
        if (b == SQLITE_OK)
            b = sqlite3_bind_int64(st, 3, now);
        return jq_collect(s, op, st, b);
    case JQ_REMOVE:
        st = jq_stmt(s, Q_REMOVE);
        return jq_change(s, op, st, sqlite3_bind_int64(st, 2, op->id), "remove");
    case JQ_RELEASE:
        st = jq_stmt(s, Q_RELEASE);
        b = jq_bind_job(st, op);
        if (b == SQLITE_OK)
            b = sqlite3_bind_int64(st, 4, now);
        return jq_change(s, op, st, b, "release");
    case JQ_REPEAT:
        return jq_repeat(s, op, now);
    case JQ_UNREPEAT:
        st = jq_stmt(s, Q_UNREPEAT);
        b = sqlite3_bind_text64(st, 2, op->name, op->name_len, SQLITE_STATIC, SQLITE_UTF8);
        return jq_change(s, op, st, b, "unrepeat");
    }
    snprintf(op->err, sizeof op->err, "unknown operation");
    return -1;
}

void jq_op_clear(jq_op_t* op)
{
    size_t i;
    for (i = 0; i < op->nrows; i++) {
        free(op->rows[i].payload);
        free(op->rows[i].key);
        free(op->rows[i].error);
    }
    free(op->rows);
    op->rows = NULL;
    op->nrows = 0;
}

static int jq_op_readonly(const jq_op_t* op)
{
    return op->kind == JQ_DEAD || op->kind == JQ_COUNTS || op->kind == JQ_GET;
}

static void jq_op_reset_out(jq_op_t* op)
{
    op->err[0] = 0;
    op->result = 0;
    op->next_in = -1;
    op->added = 0;
    op->rows = NULL;
    op->nrows = 0;
    memset(op->counts, 0, sizeof op->counts);
}

int jq_run(jq_store_t* s, jq_op_t* op)
{
    int readonly = jq_op_readonly(op);
    jq_op_reset_out(op);
    if (s->closed || atomic_load(&s->cancel)) {
        snprintf(op->err, sizeof op->err, "the queue is closed");
        return -1;
    }
    if (!s->db && jq_open(s, op))
        return -1;
    if (sqlite3_exec(s->db, readonly ? "BEGIN" : "BEGIN IMMEDIATE", NULL, NULL, NULL) != SQLITE_OK)
        return jq_fail_op(s, op, "begin");
    if (!jq_dispatch(s, op, op->now >= 0 ? op->now : jq_wall_ms())) {
        if (sqlite3_exec(s->db, "COMMIT", NULL, NULL, NULL) == SQLITE_OK)
            return 0;
        jq_fail_op(s, op, "commit");
    }
    if (!sqlite3_get_autocommit(s->db))
        sqlite3_exec(s->db, "ROLLBACK", NULL, NULL, NULL);
    jq_op_clear(op);
    op->result = 0;
    op->added = 0;
    return -1;
}

void jq_run_batch(jq_store_t* s, jq_op_t** ops, int* statuses, size_t n)
{
    size_t i;
    int all_ro = 1, tx_aborted = 0;
    char abort_err[160];
    if (n == 0)
        return;
    if (n == 1) {
        statuses[0] = jq_run(s, ops[0]);
        return;
    }
    abort_err[0] = 0;
    for (i = 0; i < n; i++) {
        jq_op_reset_out(ops[i]);
        statuses[i] = -1;
        if (!jq_op_readonly(ops[i]))
            all_ro = 0;
    }
    if (s->closed || atomic_load(&s->cancel)) {
        for (i = 0; i < n; i++)
            snprintf(ops[i]->err, sizeof ops[i]->err, "the queue is closed");
        return;
    }
    if (!s->db && jq_open(s, ops[0])) {
        for (i = 1; i < n; i++)
            snprintf(ops[i]->err, sizeof ops[i]->err, "%s", ops[0]->err);
        return;
    }
    if (sqlite3_exec(s->db, all_ro ? "BEGIN" : "BEGIN IMMEDIATE", NULL, NULL, NULL) != SQLITE_OK) {
        jq_fail_op(s, ops[0], "begin");
        for (i = 1; i < n; i++)
            snprintf(ops[i]->err, sizeof ops[i]->err, "%s", ops[0]->err);
        return;
    }
    for (i = 0; i < n; i++) {
        jq_op_t* op = ops[i];
        int ro = jq_op_readonly(op);
        if (s->closed || atomic_load(&s->cancel)) {
            snprintf(op->err, sizeof op->err, "the queue is closed");
            snprintf(abort_err, sizeof abort_err, "the queue is closed");
            tx_aborted = 1;
            break;
        }
        if (!ro && sqlite3_exec(s->db, "SAVEPOINT jq_op", NULL, NULL, NULL) != SQLITE_OK) {
            jq_fail_op(s, op, "savepoint");
            if (sqlite3_get_autocommit(s->db)) {
                snprintf(abort_err, sizeof abort_err, "%s", op->err);
                tx_aborted = 1;
                break;
            }
            continue;
        }
        if (!jq_dispatch(s, op, op->now >= 0 ? op->now : jq_wall_ms())) {
            if (!ro && sqlite3_exec(s->db, "RELEASE SAVEPOINT jq_op", NULL, NULL, NULL) != SQLITE_OK) {
                jq_fail_op(s, op, "savepoint");
                jq_op_clear(op);
                op->result = 0;
                op->added = 0;
                if (sqlite3_get_autocommit(s->db)) {
                    snprintf(abort_err, sizeof abort_err, "%s", op->err);
                    tx_aborted = 1;
                    break;
                }
                sqlite3_exec(s->db, "ROLLBACK TO SAVEPOINT jq_op; RELEASE SAVEPOINT jq_op", NULL, NULL, NULL);
                continue;
            }
            statuses[i] = 0;
        } else {
            jq_op_clear(op);
            op->result = 0;
            op->added = 0;
            if (sqlite3_get_autocommit(s->db)) {
                snprintf(abort_err, sizeof abort_err, "%s", op->err);
                tx_aborted = 1;
                break;
            }
            if (!ro) {
                sqlite3_exec(s->db, "ROLLBACK TO SAVEPOINT jq_op; RELEASE SAVEPOINT jq_op", NULL, NULL, NULL);
                if (sqlite3_get_autocommit(s->db)) {
                    snprintf(abort_err, sizeof abort_err, "%s", op->err);
                    tx_aborted = 1;
                    break;
                }
            }
        }
    }
    if (!tx_aborted) {
        if (sqlite3_exec(s->db, "COMMIT", NULL, NULL, NULL) == SQLITE_OK)
            return;
        snprintf(abort_err, sizeof abort_err, "commit: %s", s->db ? sqlite3_errmsg(s->db) : "out of memory");
    }
    if (!sqlite3_get_autocommit(s->db))
        sqlite3_exec(s->db, "ROLLBACK", NULL, NULL, NULL);
    for (i = 0; i < n; i++) {
        if (statuses[i] == 0) {
            jq_op_clear(ops[i]);
            ops[i]->result = 0;
            ops[i]->added = 0;
            statuses[i] = -1;
            snprintf(ops[i]->err, sizeof ops[i]->err, "%s", abort_err);
        } else if (ops[i]->err[0] == 0) {
            snprintf(ops[i]->err, sizeof ops[i]->err, "%s", abort_err);
        }
    }
}

#endif
