#include "jobqk.h"

#ifdef CONFIG_SQLITE

#include <limits.h>
#include <sqlite3.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "../dyn-cronk.h"

#define JQ_TZ_CACHE 8

enum {
    Q_EXPIRE_REQUEUE,
    Q_PROMOTE,
    Q_LEASE_ONE,
    Q_LEASE,
    Q_ADD,
    Q_BYKEY,
    Q_COMPLETE,
    Q_EXTEND,
    Q_PEEK,
    Q_FAIL,
    Q_RETRY,
    Q_RETRY_DEAD,
    Q_DEAD,
    Q_PURGE,
    Q_COUNTS,
    Q_COUNT_DUE_DELAYED,
    Q_GET,
    Q_REMOVE,
    Q_RELEASE,
    Q_REPEAT,
    Q_UNREPEAT,
    Q_LIST_REPEATS,
    Q_DUE,
    Q_FIRE,
    Q_ADVANCE,
    Q_NEXT,
    Q_BEGIN,
    Q_BEGIN_IMM,
    Q_COMMIT,
    Q_ROLLBACK,
    Q_SP,
    Q_SP_REL,
    Q_SP_RB,
    Q_DATA_VER,
    Q_N
};

static const char* const jq_sql_base[Q_N] = {
    "UPDATE dyn_jobs_v1 SET"
    " state=CASE WHEN attempts>=max_attempts THEN 3 ELSE 0 END,"
    " at=CASE WHEN attempts>=max_attempts THEN ?2 ELSE at END,"
    " seq=CASE WHEN attempts>=max_attempts THEN seq+1 ELSE seq END,"
    " error=CASE WHEN attempts>=max_attempts THEN 'lease expired' ELSE error END"
    " WHERE queue=?1 AND state=2 AND state>0 AND at<=?2",
    "UPDATE dyn_jobs_v1 SET state=0 WHERE queue=?1 AND state=1 AND state>0 AND at<=?2",
    "UPDATE dyn_jobs_v1 SET state=2,at=?2,attempts=attempts+1,seq=seq+1 WHERE id="
    " (SELECT id FROM dyn_jobs_v1 WHERE queue=?1 AND state=0 ORDER BY priority DESC,id LIMIT 1)"
    " RETURNING id,seq,attempts,max_attempts,priority,at,payload,key,error",
    "UPDATE dyn_jobs_v1 SET state=2,at=?2,attempts=attempts+1,seq=seq+1 WHERE id IN"
    " (SELECT id FROM dyn_jobs_v1 WHERE queue=?1 AND state=0 ORDER BY priority DESC,id LIMIT ?3)"
    " RETURNING id,seq,attempts,max_attempts,priority,at,payload,key,error",
    "INSERT INTO dyn_jobs_v1(queue,state,priority,at,seq,attempts,max_attempts,key,payload)"
    " VALUES(?1,?2,?3,?4,0,0,?5,?6,?7) ON CONFLICT DO NOTHING RETURNING id",
    "SELECT id FROM dyn_jobs_v1 WHERE queue=?1 AND key=?2",
    "DELETE FROM dyn_jobs_v1 WHERE id=?2 AND queue=?1 AND seq=?3 AND state<>3 RETURNING state,at",
    "UPDATE dyn_jobs_v1 SET at=?4 WHERE id=?2 AND queue=?1 AND seq=?3 AND state=2",
    "SELECT attempts,max_attempts,state,at FROM dyn_jobs_v1 WHERE id=?2 AND queue=?1 AND seq=?3 AND state IN(0,2)",
    "UPDATE dyn_jobs_v1 SET state=?3,at=?4,seq=seq+1,error=?5 WHERE id=?2 AND queue=?1",
    "UPDATE dyn_jobs_v1 SET state=0,attempts=0,at=?3,seq=seq+1,error=NULL WHERE id=?2 AND queue=?1 AND state=3",
    "UPDATE dyn_jobs_v1 SET state=0,attempts=0,at=?3,seq=seq+1,error=NULL WHERE id IN"
    " (SELECT id FROM dyn_jobs_v1 WHERE queue=?1 AND state=3 AND id>?2 ORDER BY id LIMIT ?4)",
    "SELECT id,seq,attempts,max_attempts,priority,at,payload,key,error FROM dyn_jobs_v1"
    " WHERE queue=?1 AND state=3 AND id>?2 ORDER BY id LIMIT ?3",
    "DELETE FROM dyn_jobs_v1 WHERE queue=?1 AND state=3 AND state>0 AND at<=?2",
    "SELECT"
    "(SELECT count(*) FROM dyn_jobs_v1 WHERE queue=?1 AND state=0),"
    "(SELECT count(*) FROM dyn_jobs_v1 WHERE queue=?1 AND state=1 AND state>0 AND at<=?2),"
    "(SELECT count(*) FROM dyn_jobs_v1 WHERE queue=?1 AND state=1 AND state>0 AND at>?2),"
    "(SELECT count(*) FROM dyn_jobs_v1 WHERE queue=?1 AND state=2 AND state>0),"
    "(SELECT count(*) FROM dyn_jobs_v1 WHERE queue=?1 AND state=3)",
    "SELECT count(*) FROM dyn_jobs_v1 WHERE queue=?1 AND state=1 AND state>0 AND at<=?2",
    "SELECT id,seq,attempts,max_attempts,priority,at,payload,key,error,"
    "CASE WHEN state=1 AND at<=?3 THEN 0 ELSE state END FROM dyn_jobs_v1 WHERE id=?2 AND queue=?1",
    "DELETE FROM dyn_jobs_v1 WHERE id=?2 AND queue=?1 RETURNING state,at",
    "UPDATE dyn_jobs_v1 SET state=0,attempts=attempts-1,seq=seq+1,at=?4 WHERE id=?2 AND queue=?1 AND seq=?3 AND state=2",
    "INSERT INTO dyn_jobs_repeat_v1(queue,name,every,expr,tz,due,wake,priority,max_attempts,payload)"
    " VALUES(?1,?2,?3,?4,?5,?6,?6,?7,?8,?9) ON CONFLICT(queue,name) DO UPDATE SET"
    " due=CASE WHEN expr=excluded.expr AND tz=excluded.tz THEN due ELSE excluded.due END,"
    " wake=CASE WHEN expr=excluded.expr AND tz=excluded.tz THEN wake ELSE excluded.wake END,"
    " every=excluded.every,expr=excluded.expr,tz=excluded.tz,priority=excluded.priority,"
    " max_attempts=excluded.max_attempts,payload=excluded.payload RETURNING due",
    "DELETE FROM dyn_jobs_repeat_v1 WHERE queue=?1 AND name=?2",
    "SELECT name,expr,tz,due,priority,max_attempts,payload FROM dyn_jobs_repeat_v1 WHERE queue=?1 ORDER BY name",
    "SELECT name,every,expr,tz,due FROM dyn_jobs_repeat_v1 WHERE queue=?1 AND wake<=?2 ORDER BY wake LIMIT 1",
    "INSERT INTO dyn_jobs_v1(queue,state,priority,at,seq,attempts,max_attempts,key,payload)"
    " SELECT queue,0,priority,?3,0,0,max_attempts,?4,payload FROM dyn_jobs_repeat_v1 WHERE queue=?1 AND name=?2"
    " ON CONFLICT DO NOTHING",
    "UPDATE dyn_jobs_repeat_v1 SET due=?3,wake=?4 WHERE queue=?1 AND name=?2",
    "SELECT"
    "(SELECT min(at) FROM dyn_jobs_v1 WHERE queue=?1 AND state=1 AND state>0),"
    "(SELECT min(at) FROM dyn_jobs_v1 WHERE queue=?1 AND state=2 AND state>0),"
    "(SELECT min(wake) FROM dyn_jobs_repeat_v1 WHERE queue=?1)",
    "BEGIN",
    "BEGIN IMMEDIATE",
    "COMMIT",
    "ROLLBACK",
    "SAVEPOINT jq_op",
    "RELEASE SAVEPOINT jq_op",
    "ROLLBACK TO SAVEPOINT jq_op",
    "PRAGMA data_version",
};

static const char jq_sql_expire_strict[] =
    "UPDATE dyn_jobs_v1 SET"
    " state=CASE WHEN attempts>=max_attempts THEN 3 ELSE 0 END,"
    " at=CASE WHEN attempts>=max_attempts THEN ?2 ELSE at END,"
    " seq=seq+1,"
    " error=CASE WHEN attempts>=max_attempts THEN 'lease expired' ELSE error END"
    " WHERE queue=?1 AND state=2 AND state>0 AND at<=?2";

static const char jq_sql_complete_strict[] =
    "DELETE FROM dyn_jobs_v1 WHERE id=?2 AND queue=?1 AND seq=?3 AND state=2 AND at>?4 RETURNING state,at";

static const char jq_sql_extend_strict[] =
    "UPDATE dyn_jobs_v1 SET at=?4 WHERE id=?2 AND queue=?1 AND seq=?3 AND state=2 AND at>?5";

static const char jq_sql_peek_strict[] =
    "SELECT attempts,max_attempts,state,at FROM dyn_jobs_v1 WHERE id=?2 AND queue=?1 AND seq=?3 AND state=2 AND at>?4";

static const char jq_sql_release_strict[] =
    "UPDATE dyn_jobs_v1 SET state=0,attempts=attempts-1,seq=seq+1,at=?4 WHERE id=?2 AND queue=?1 AND seq=?3 AND state=2 AND at>?4";

static const char jq_schema[] =
    "BEGIN IMMEDIATE;"
    "CREATE TABLE IF NOT EXISTS dyn_jobs_v1(id INTEGER PRIMARY KEY AUTOINCREMENT,"
    "queue TEXT NOT NULL CHECK(length(queue)>0),"
    "state INTEGER NOT NULL CHECK(state BETWEEN 0 AND 3),priority INTEGER NOT NULL,at INTEGER NOT NULL,"
    "seq INTEGER NOT NULL CHECK(seq>=0),attempts INTEGER NOT NULL CHECK(attempts>=0),"
    "max_attempts INTEGER NOT NULL CHECK(max_attempts>=1),key TEXT,error TEXT,"
    "payload ANY NOT NULL) STRICT;"
    "CREATE INDEX IF NOT EXISTS dyn_jobs_v1_ready ON dyn_jobs_v1(queue,priority DESC,id) WHERE state=0;"
    "CREATE INDEX IF NOT EXISTS dyn_jobs_v1_at ON dyn_jobs_v1(queue,state,at) WHERE state>0;"
    "CREATE INDEX IF NOT EXISTS dyn_jobs_v1_dead ON dyn_jobs_v1(queue,id) WHERE state=3;"
    "CREATE UNIQUE INDEX IF NOT EXISTS dyn_jobs_v1_key ON dyn_jobs_v1(queue,key) WHERE key IS NOT NULL;"
    "CREATE TABLE IF NOT EXISTS dyn_jobs_repeat_v1(queue TEXT NOT NULL CHECK(length(queue)>0),"
    "name TEXT NOT NULL CHECK(length(name)>0),every INTEGER NOT NULL CHECK(every>=0),"
    "expr TEXT NOT NULL,tz TEXT NOT NULL,due INTEGER NOT NULL,wake INTEGER NOT NULL,priority INTEGER NOT NULL,"
    "max_attempts INTEGER NOT NULL CHECK(max_attempts>=1),payload ANY NOT NULL,PRIMARY KEY(queue,name)) STRICT;"
    "CREATE INDEX IF NOT EXISTS dyn_jobs_repeat_v1_wake ON dyn_jobs_repeat_v1(queue,wake);"
    "COMMIT";

typedef struct {
    int64_t data_version;
    int64_t counts[JQ_NSTATES];
    int64_t min_delayed_at;
    int64_t min_active_at;
    int64_t min_repeat_wake;
    int has_dv;
    int counts_valid;
    int ready_empty;
    int min_valid;
    int exact_mins;
    uint8_t has_delayed;
    uint8_t has_active;
    uint8_t has_repeat;
} jq_cache_t;

typedef struct {
    char name[JQ_TZ_MAX + 1];
    size_t len;
    cronk_tz_t* tz;
} jq_tz_ent_t;

// Owns db, prepared statements, path/queue copies, and cached timezone handles; freed by jq_free.
struct jq_store {
    sqlite3* db;
    sqlite3_stmt* st[Q_N];
    char *path, *queue;
    size_t queue_len;
    int busy_ms, waited, durable, strict_lease, is_memory, no_wait, closed;
    uint64_t rng;
    atomic_int cancel;
    jq_cache_t cache;
    jq_tz_ent_t tzs[JQ_TZ_CACHE];
    int tz_next;
};

static int64_t jq_sat_add(int64_t a, int64_t b)
{
    if (b > 0 && a > INT64_MAX - b)
        return INT64_MAX;
    if (b < 0 && a < INT64_MIN - b)
        return INT64_MIN;
    return a + b;
}

static int64_t jq_sat_sub(int64_t a, int64_t b)
{
    if (b < 0 && a > INT64_MAX + b)
        return INT64_MAX;
    if (b > 0 && a < INT64_MIN + b)
        return INT64_MIN;
    return a - b;
}

static uint64_t jq_rand64(jq_store_t* s)
{
    uint64_t x = s->rng;
    if (!x) {
        sqlite3_randomness((int)sizeof x, &x);
        if (!x)
            x = 0x9E3779B97F4A7C15ULL;
    }
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    s->rng = x;
    return x * 0x2545F4914F6CDD1DULL;
}

static int64_t jq_wall_ms(void)
{
    struct timespec ts = { 0, 0 };
    timespec_get(&ts, TIME_UTC);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void jq_cache_invalidate(jq_store_t* s)
{
    s->cache.counts_valid = 0;
    s->cache.ready_empty = 0;
    s->cache.min_valid = 0;
    s->cache.exact_mins = 0;
    s->cache.has_delayed = 0;
    s->cache.has_active = 0;
    s->cache.has_repeat = 0;
    s->cache.min_delayed_at = INT64_MAX;
    s->cache.min_active_at = INT64_MAX;
    s->cache.min_repeat_wake = INT64_MAX;
}

static void jq_tz_clear(jq_store_t* s)
{
    int i;
    for (i = 0; i < JQ_TZ_CACHE; i++) {
        if (s->tzs[i].tz) {
            cronk_tz_unref(s->tzs[i].tz);
            s->tzs[i].tz = NULL;
            s->tzs[i].len = 0;
        }
    }
    s->tz_next = 0;
}

// Borrowed pointer owned by s->tzs until evicted or jq_free.
static cronk_tz_t* jq_tz_get(jq_store_t* s, const char* tz, size_t tz_len, char* err, size_t errcap)
{
    int i;
    cronk_tz_t* z;
    if (tz_len > JQ_TZ_MAX) {
        snprintf(err, errcap, "time zone name too long");
        return NULL;
    }
    for (i = 0; i < JQ_TZ_CACHE; i++) {
        if (s->tzs[i].tz && s->tzs[i].len == tz_len && !memcmp(s->tzs[i].name, tz, tz_len))
            return s->tzs[i].tz;
    }
    z = cronk_tz_load(tz, tz_len, err, errcap);
    if (!z)
        return NULL;
    i = s->tz_next;
    s->tz_next = (s->tz_next + 1) % JQ_TZ_CACHE;
    if (s->tzs[i].tz)
        cronk_tz_unref(s->tzs[i].tz);
    memcpy(s->tzs[i].name, tz, tz_len);
    s->tzs[i].name[tz_len] = 0;
    s->tzs[i].len = tz_len;
    s->tzs[i].tz = z;
    return z;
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

int jq_repeat_check(const char* expr, size_t expr_len, const char* tz, size_t tz_len, char* err, size_t errcap)
{
    int64_t every = 0;
    cronk_tz_t* z;
    if (!tz || !tz_len || tz_len > JQ_TZ_MAX || memchr(tz, 0, tz_len)) {
        snprintf(err, errcap, "time zone name must be 1..%d bytes without NUL", JQ_TZ_MAX);
        return -1;
    }
    if (jq_schedule_check(expr, expr_len, &every, err, errcap))
        return -1;
    z = cronk_tz_load(tz, tz_len, err, errcap);
    if (!z)
        return !strcmp(err, "out of memory") ? -2 : -1;
    if (!every) {
        cronk_t c;
        int64_t now = jq_wall_ms();
        int64_t sec = now / 1000 - (now % 1000 < 0);
        int64_t next;
        if (cronk_parse(expr, expr_len, 0, &c, err, errcap) < 0) {
            cronk_tz_unref(z);
            return -1;
        }
        next = cronk_next(&c, z, sec);
        if (next == CRONK_NONE || next > INT64_MAX / 1000) {
            cronk_tz_unref(z);
            snprintf(err, errcap, "the schedule never fires");
            return -1;
        }
    }
    cronk_tz_unref(z);
    return 0;
}

static int64_t jq_next_fire(jq_store_t* s, const char* expr, size_t expr_len, const char* tz, size_t tz_len, int64_t now,
    char* err, size_t errcap)
{
    cronk_t c;
    cronk_tz_t* z;
    int64_t sec, next;
    if (cronk_parse(expr, expr_len, 0, &c, err, errcap) < 0)
        return -1;
    z = jq_tz_get(s, tz, tz_len, err, errcap);
    if (!z)
        return !strcmp(err, "out of memory") ? -2 : -1;
    sec = now / 1000 - (now % 1000 < 0);
    next = cronk_next(&c, z, sec);
    if (next == CRONK_NONE || next > INT64_MAX / 1000) {
        snprintf(err, errcap, "the schedule never fires");
        return -1;
    }
    return next * 1000;
}

static int jq_busy(void* ud, int n)
{
    jq_store_t* s = ud;
    int rem, cap, ms;
    if (n == 0)
        s->waited = 0;
    if (s->no_wait || atomic_load_explicit(&s->cancel, memory_order_relaxed) || s->waited >= s->busy_ms)
        return 0;
    rem = s->busy_ms - s->waited;
    cap = n < 4 ? 2 : n < 10 ? 5 : 15;
    ms = 1 + (int)(jq_rand64(s) % (uint64_t)cap);
    if (ms > rem)
        ms = rem;
    sqlite3_sleep(ms);
    s->waited += ms;
    return 1;
}

static int jq_progress(void* ud)
{
    return atomic_load_explicit(&((jq_store_t*)ud)->cancel, memory_order_relaxed);
}

static char* jq_dup(const char* s)
{
    size_t n = strlen(s) + 1;
    char* c = malloc(n);
    if (c)
        memcpy(c, s, n);
    return c;
}

jq_store_t* jq_new_ex(const char* path, const char* queue, int busy_ms, int durable, int strict_lease)
{
    jq_store_t* s = calloc(1, sizeof(*s));
    if (!s)
        return NULL;
    s->path = jq_dup(path);
    s->queue = jq_dup(queue);
    s->busy_ms = busy_ms;
    s->durable = durable ? 1 : 0;
    s->strict_lease = strict_lease ? 1 : 0;
    s->is_memory = !strcmp(path, ":memory:");
    atomic_init(&s->cancel, 0);
    jq_cache_invalidate(s);
    if (!s->path || !s->queue) {
        jq_free(s);
        return NULL;
    }
    s->queue_len = strlen(s->queue);
    return s;
}

jq_store_t* jq_new(const char* path, const char* queue, int busy_ms, int durable)
{
    return jq_new_ex(path, queue, busy_ms, durable, 0);
}

int jq_is_memory(const jq_store_t* s)
{
    return s ? s->is_memory : 0;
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
    s->cache.has_dv = 0;
    jq_cache_invalidate(s);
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
    jq_tz_clear(s);
    free(s->path);
    free(s->queue);
    free(s);
}

void jq_cancel(jq_store_t* s)
{
    atomic_store_explicit(&s->cancel, 1, memory_order_relaxed);
}

struct sqlite3* jq_db(jq_store_t* s)
{
    return s->db;
}

static const char* jq_sql_for(const jq_store_t* s, int which)
{
    if (s->strict_lease) {
        if (which == Q_EXPIRE_REQUEUE)
            return jq_sql_expire_strict;
        if (which == Q_COMPLETE)
            return jq_sql_complete_strict;
        if (which == Q_EXTEND)
            return jq_sql_extend_strict;
        if (which == Q_PEEK)
            return jq_sql_peek_strict;
        if (which == Q_RELEASE)
            return jq_sql_release_strict;
    }
    return jq_sql_base[which];
}

static int jq_schema_ready(sqlite3* db, int is_memory)
{
    sqlite3_stmt* st = NULL;
    int rc, ready = 0;
    if (!is_memory) {
        rc = sqlite3_prepare_v2(db, "PRAGMA journal_mode", -1, &st, NULL);
        if (rc != SQLITE_OK)
            return 0;
        rc = sqlite3_step(st);
        if (rc == SQLITE_ROW) {
            const unsigned char* jm = sqlite3_column_text(st, 0);
            ready = jm && !strcmp((const char*)jm, "wal");
        }
        sqlite3_finalize(st);
        st = NULL;
        if (!ready)
            return 0;
    }
    rc = sqlite3_prepare_v2(db,
        "SELECT count(*) FROM sqlite_master WHERE name IN"
        " ('dyn_jobs_v1','dyn_jobs_v1_ready','dyn_jobs_v1_at','dyn_jobs_v1_dead',"
        "'dyn_jobs_v1_key','dyn_jobs_repeat_v1','dyn_jobs_repeat_v1_wake')",
        -1, &st, NULL);
    if (rc != SQLITE_OK)
        return 0;
    ready = sqlite3_step(st) == SQLITE_ROW && sqlite3_column_int(st, 0) == 7;
    sqlite3_finalize(st);
    return ready;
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
    if (s->is_memory) {
        rc = sqlite3_exec(s->db, "PRAGMA page_size=8192;PRAGMA synchronous=OFF;PRAGMA temp_store=MEMORY;PRAGMA cache_size=-4096",
            NULL, NULL, NULL);
        if (rc == SQLITE_OK)
            rc = sqlite3_exec(s->db, jq_schema, NULL, NULL, NULL);
    } else {
        int ready = jq_schema_ready(s->db, 0);
        if (!ready)
            rc = sqlite3_exec(s->db, "PRAGMA page_size=8192;PRAGMA journal_mode=WAL", NULL, NULL, NULL);
        if (rc == SQLITE_OK)
            rc = sqlite3_exec(s->db,
                s->durable ? "PRAGMA synchronous=FULL;PRAGMA temp_store=MEMORY;PRAGMA cache_size=-16384;"
                             "PRAGMA mmap_size=67108864;PRAGMA wal_autocheckpoint=4000;PRAGMA journal_size_limit=67108864"
                           : "PRAGMA synchronous=NORMAL;PRAGMA temp_store=MEMORY;PRAGMA cache_size=-16384;"
                             "PRAGMA mmap_size=67108864;PRAGMA wal_autocheckpoint=4000;PRAGMA journal_size_limit=67108864",
                NULL, NULL, NULL);
        if (rc == SQLITE_OK && !ready)
            rc = sqlite3_exec(s->db, jq_schema, NULL, NULL, NULL);
    }
    for (i = 0; rc == SQLITE_OK && i < Q_N; i++) {
        rc = sqlite3_prepare_v3(s->db, jq_sql_for(s, i), -1, SQLITE_PREPARE_PERSISTENT, &s->st[i], NULL);
        if (rc == SQLITE_OK && i < Q_BEGIN)
            rc = sqlite3_bind_text64(s->st[i], 1, s->queue, (sqlite3_uint64)s->queue_len, SQLITE_STATIC, SQLITE_UTF8);
    }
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
        int rem, ms;
        jq_fail_op(s, op, "open");
        jq_disconnect(s);
        if ((rc & 0xff) != SQLITE_BUSY || atomic_load_explicit(&s->cancel, memory_order_relaxed) || waited >= s->busy_ms)
            return -1;
        rem = s->busy_ms - waited;
        ms = 1 + (int)(jq_rand64(s) % 8u);
        if (ms > rem)
            ms = rem;
        sqlite3_sleep(ms);
        waited += ms;
    }
    op->err[0] = 0;
    return 0;
}

static int jq_ctrl(jq_store_t* s, int which)
{
    sqlite3_stmt* st = s->st[which];
    int rc = sqlite3_step(st);
    sqlite3_reset(st);
    return rc == SQLITE_DONE ? SQLITE_OK : rc;
}

static int jq_cache_sync(jq_store_t* s)
{
    sqlite3_stmt* st;
    int rc;
    if (s->is_memory)
        return 0;
    st = s->st[Q_DATA_VER];
    rc = sqlite3_step(st);
    if (rc == SQLITE_ROW) {
        int64_t dv = sqlite3_column_int64(st, 0);
        sqlite3_reset(st);
        if (!s->cache.has_dv || dv != s->cache.data_version) {
            jq_cache_invalidate(s);
            s->cache.data_version = dv;
            s->cache.has_dv = 1;
        }
        return 0;
    }
    sqlite3_reset(st);
    jq_cache_invalidate(s);
    return -1;
}

static sqlite3_stmt* jq_stmt(jq_store_t* s, int which)
{
    sqlite3_stmt* st = s->st[which];
    sqlite3_reset(st);
    return st;
}

static int jq_exec_stmt(sqlite3_stmt* st, int bound)
{
    int rc = bound == SQLITE_OK ? sqlite3_step(st) : bound;
    sqlite3_reset(st);
    return rc == SQLITE_DONE ? 0 : -1;
}

// Appends n bytes plus NUL to op->arena and stores the 1-based byte offset in *out_off.
static int jq_arena_put(jq_op_t* op, const void* p, size_t n, size_t* out_off)
{
    size_t need;
    if (n > SIZE_MAX - 1 - op->arena_len)
        return -1;
    need = op->arena_len + n + 1;
    if (need > op->arena_cap) {
        size_t ncap = op->arena_cap ? op->arena_cap : 256;
        char* buf;
        while (ncap < need) {
            if (ncap > SIZE_MAX / 2) {
                ncap = need;
                break;
            }
            ncap *= 2;
        }
        buf = realloc(op->arena, ncap);
        if (!buf)
            return -1;
        op->arena = buf;
        op->arena_cap = ncap;
    }
    *out_off = op->arena_len + 1;
    if (n > 0)
        memcpy(op->arena + op->arena_len, p, n);
    op->arena[op->arena_len + n] = 0;
    op->arena_len = need;
    return 0;
}

static int jq_col_arena(jq_op_t* op, sqlite3_stmt* st, int i, size_t* off, size_t* len)
{
    int type = sqlite3_column_type(st, i), n;
    const void* p;
    *off = 0;
    *len = 0;
    if (type == SQLITE_NULL)
        return 0;
    p = type == SQLITE_BLOB ? sqlite3_column_blob(st, i) : (const void*)sqlite3_column_text(st, i);
    n = sqlite3_column_bytes(st, i);
    if (n < 0 || (!p && (n > 0 || type != SQLITE_BLOB)))
        return -1;
    if (jq_arena_put(op, p, (size_t)n, off))
        return -1;
    *len = (size_t)n;
    return 0;
}

typedef struct {
    size_t payload, key, error;
} jq_row_offs_t;

static int jq_collect(jq_store_t* s, jq_op_t* op, sqlite3_stmt* st, int bound, size_t init_cap)
{
    jq_row_offs_t stack_offs[64];
    jq_row_offs_t* offs = stack_offs;
    size_t cap = 0, nrows = 0, i;
    int states = sqlite3_column_count(st) > 9;
    int rc = bound == SQLITE_OK ? sqlite3_step(st) : bound;
    for (; rc == SQLITE_ROW; rc = sqlite3_step(st)) {
        jq_row_t* r;
        jq_row_offs_t* o;
        if (nrows == cap) {
            size_t ncap;
            jq_row_t* nr;
            if (cap > SIZE_MAX / 2 / sizeof(*nr) || cap > SIZE_MAX / 2 / sizeof(*offs))
                break;
            ncap = cap ? cap * 2 : (init_cap > 0 && init_cap <= 64 ? init_cap : 8);
            nr = realloc(op->rows, ncap * sizeof(*nr));
            if (!nr)
                break;
            op->rows = nr;
            if (ncap > 64) {
                jq_row_offs_t* no;
                if (offs == stack_offs) {
                    no = malloc(ncap * sizeof(*no));
                    if (no && nrows > 0)
                        memcpy(no, stack_offs, nrows * sizeof(*no));
                } else {
                    no = realloc(offs, ncap * sizeof(*no));
                }
                if (!no)
                    break;
                offs = no;
            }
            cap = ncap;
        }
        r = &op->rows[nrows];
        o = &offs[nrows];
        nrows++;
        memset(r, 0, sizeof(*r));
        r->id = sqlite3_column_int64(st, 0);
        r->token = sqlite3_column_int64(st, 1);
        r->attempts = sqlite3_column_int64(st, 2);
        r->max_attempts = sqlite3_column_int64(st, 3);
        r->priority = sqlite3_column_int64(st, 4);
        r->at = sqlite3_column_int64(st, 5);
        r->binary = sqlite3_column_type(st, 6) == SQLITE_BLOB;
        r->state = states ? sqlite3_column_int(st, 9) : 0;
        if (jq_col_arena(op, st, 6, &o->payload, &r->payload_len)
            || jq_col_arena(op, st, 7, &o->key, &r->key_len)
            || jq_col_arena(op, st, 8, &o->error, &r->error_len))
            break;
    }
    if (rc == SQLITE_DONE) {
        for (i = 0; i < nrows; i++) {
            op->rows[i].payload = offs[i].payload ? op->arena + (offs[i].payload - 1) : NULL;
            op->rows[i].key = offs[i].key ? op->arena + (offs[i].key - 1) : NULL;
            op->rows[i].error = offs[i].error ? op->arena + (offs[i].error - 1) : NULL;
        }
        op->nrows = nrows;
    } else if (rc == SQLITE_ROW) {
        snprintf(op->err, sizeof op->err, "read: out of memory");
    } else {
        jq_fail_op(s, op, "read");
    }
    if (offs != stack_offs)
        free(offs);
    sqlite3_reset(st);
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
    int b = sqlite3_bind_text64(st, 2, name, (sqlite3_uint64)name_len, SQLITE_TRANSIENT, SQLITE_UTF8);
    if (b == SQLITE_OK)
        b = sqlite3_bind_int64(st, 3, due);
    if (b == SQLITE_OK)
        b = sqlite3_bind_int64(st, 4, wake);
    return jq_exec_stmt(st, b);
}

static int jq_tick(jq_store_t* s, jq_op_t* op, int64_t now, int* fired)
{
    char name[JQ_NAME_MAX + 1], expr[JQ_EXPR_MAX + 1], tz[JQ_TZ_MAX + 1], why[120];
    char key[sizeof JQ_REPEAT_PREFIX + JQ_NAME_MAX + 24];
    size_t name_len = 0, expr_len = 0, tz_len = 0;
    int n;
    *fired = 0;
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
                snprintf(op->err, sizeof op->err, "repeat: a stored name is unreadable");
                return -1;
            }
            usable = !jq_text_col(st, 2, expr, sizeof expr, &expr_len) && !jq_text_col(st, 3, tz, sizeof tz, &tz_len);
        }
        sqlite3_reset(st);
        if (rc == SQLITE_DONE)
            return 0;
        if (rc != SQLITE_ROW)
            return jq_fail_op(s, op, "repeat");
        *fired = 1;
        next = -1;
        if (usable && every >= JQ_EVERY_MIN_MS && every <= JQ_EVERY_MAX_MS && due >= -JQ_EVERY_MAX_MS && due <= now) {
            uint64_t diff = (uint64_t)now - (uint64_t)due;
            uint64_t steps = diff / (uint64_t)every + 1;
            uint64_t max_add = (uint64_t)INT64_MAX - (uint64_t)due;
            if (steps <= max_add / (uint64_t)every)
                next = (int64_t)((uint64_t)due + steps * (uint64_t)every);
        } else if (usable && !every) {
            next = jq_next_fire(s, expr, expr_len, tz, tz_len, now, why, sizeof why);
        }
        if (next == -2) {
            snprintf(op->err, sizeof op->err, "repeat: out of memory");
            return -1;
        }
        if (next < 0) {
            int64_t wake = jq_sat_add(now, JQ_RETRY_REPEAT_MS);
            if (jq_advance(s, name, name_len, due, wake))
                return jq_fail_op(s, op, "repeat");
            continue;
        }
        snprintf(key, sizeof key, JQ_REPEAT_PREFIX "%.*s:%lld", (int)name_len, name, (long long)due);
        st = jq_stmt(s, Q_FIRE);
        rc = sqlite3_bind_text64(st, 2, name, (sqlite3_uint64)name_len, SQLITE_TRANSIENT, SQLITE_UTF8);
        if (rc == SQLITE_OK)
            rc = sqlite3_bind_int64(st, 3, now);
        if (rc == SQLITE_OK)
            rc = sqlite3_bind_text(st, 4, key, -1, SQLITE_TRANSIENT);
        if (jq_exec_stmt(st, rc) || jq_advance(s, name, name_len, next, next))
            return jq_fail_op(s, op, "repeat");
    }
    return 0;
}

static int jq_refresh_mins(jq_store_t* s, jq_op_t* op)
{
    sqlite3_stmt* st = jq_stmt(s, Q_NEXT);
    int rc = sqlite3_step(st);
    if (rc == SQLITE_ROW) {
        s->cache.has_delayed = sqlite3_column_type(st, 0) != SQLITE_NULL;
        s->cache.has_active = sqlite3_column_type(st, 1) != SQLITE_NULL;
        s->cache.has_repeat = sqlite3_column_type(st, 2) != SQLITE_NULL;
        s->cache.min_delayed_at = s->cache.has_delayed ? sqlite3_column_int64(st, 0) : INT64_MAX;
        s->cache.min_active_at = s->cache.has_active ? sqlite3_column_int64(st, 1) : INT64_MAX;
        s->cache.min_repeat_wake = s->cache.has_repeat ? sqlite3_column_int64(st, 2) : INT64_MAX;
        s->cache.min_valid = 1;
        s->cache.exact_mins = 1;
    }
    sqlite3_reset(st);
    return rc == SQLITE_ROW ? 0 : jq_fail_op(s, op, "lease");
}

static int64_t jq_compute_next_in(const jq_store_t* s, int64_t now)
{
    int has = 0;
    int64_t best = INT64_MAX;
    if (s->cache.has_delayed) {
        best = s->cache.min_delayed_at;
        has = 1;
    }
    if (s->cache.has_active && (!has || s->cache.min_active_at < best)) {
        best = s->cache.min_active_at;
        has = 1;
    }
    if (s->cache.has_repeat && (!has || s->cache.min_repeat_wake < best)) {
        best = s->cache.min_repeat_wake;
        has = 1;
    }
    if (!has)
        return -1;
    return best > now ? jq_sat_sub(best, now) : 0;
}

static int jq_lease_is_empty_fast(const jq_store_t* s, int64_t now)
{
    return (s->cache.ready_empty || (s->cache.counts_valid && s->cache.counts[JQ_READY] == 0)) && s->cache.min_valid
        && (!s->cache.has_repeat || now < s->cache.min_repeat_wake)
        && (!s->cache.has_active || now < s->cache.min_active_at)
        && (!s->cache.has_delayed || now < s->cache.min_delayed_at);
}

static int jq_lease(jq_store_t* s, jq_op_t* op, int64_t now)
{
    sqlite3_stmt* st;
    int b, fired = 0;
    int64_t lease_end;
    if (!s->cache.min_valid || (s->cache.has_repeat && now >= s->cache.min_repeat_wake)) {
        if (jq_tick(s, op, now, &fired))
            return -1;
        if (fired) {
            s->cache.counts_valid = 0;
            s->cache.ready_empty = 0;
            s->cache.min_valid = 0;
            s->cache.exact_mins = 0;
        } else if (s->cache.min_valid && s->cache.has_repeat && now >= s->cache.min_repeat_wake) {
            s->cache.min_repeat_wake = jq_sat_add(now, 1);
            s->cache.exact_mins = 0;
        }
    }
    if (!s->cache.min_valid || (s->cache.has_active && now >= s->cache.min_active_at)) {
        st = jq_stmt(s, Q_EXPIRE_REQUEUE);
        if (jq_exec_stmt(st, sqlite3_bind_int64(st, 2, now)))
            return jq_fail_op(s, op, "lease");
        if (sqlite3_changes64(s->db) > 0) {
            s->cache.counts_valid = 0;
            s->cache.ready_empty = 0;
            s->cache.min_valid = 0;
            s->cache.exact_mins = 0;
        } else if (s->cache.min_valid && s->cache.has_active && now >= s->cache.min_active_at) {
            s->cache.min_active_at = jq_sat_add(now, 1);
            s->cache.exact_mins = 0;
        }
    }
    if (!s->cache.min_valid || (s->cache.has_delayed && now >= s->cache.min_delayed_at)) {
        st = jq_stmt(s, Q_PROMOTE);
        if (jq_exec_stmt(st, sqlite3_bind_int64(st, 2, now)))
            return jq_fail_op(s, op, "lease");
        if (sqlite3_changes64(s->db) > 0) {
            s->cache.counts_valid = 0;
            s->cache.ready_empty = 0;
            s->cache.min_valid = 0;
            s->cache.exact_mins = 0;
        } else if (s->cache.min_valid && s->cache.has_delayed && now >= s->cache.min_delayed_at) {
            s->cache.min_delayed_at = jq_sat_add(now, 1);
            s->cache.exact_mins = 0;
        }
    }
    if (!s->cache.min_valid || (op->want_next == 1 && !s->cache.exact_mins)) {
        if (jq_refresh_mins(s, op))
            return -1;
    }
    if (op->want_next == 1)
        op->next_in = jq_compute_next_in(s, now);
    if (s->cache.ready_empty || (s->cache.counts_valid && s->cache.counts[JQ_READY] == 0)) {
        if (op->want_next == 2) {
            if (!s->cache.exact_mins && jq_refresh_mins(s, op))
                return -1;
            op->next_in = jq_compute_next_in(s, now);
        }
        return 0;
    }
    lease_end = jq_sat_add(now, op->lease_ms);
    if (op->limit == 1) {
        st = jq_stmt(s, Q_LEASE_ONE);
        b = sqlite3_bind_int64(st, 2, lease_end);
    } else {
        st = jq_stmt(s, Q_LEASE);
        b = sqlite3_bind_int64(st, 2, lease_end);
        if (b == SQLITE_OK)
            b = sqlite3_bind_int64(st, 3, op->limit);
    }
    if (jq_collect(s, op, st, b, (size_t)op->limit))
        return -1;
    if (op->nrows > 1)
        qsort(op->rows, op->nrows, sizeof(*op->rows), jq_row_order);
    if ((int64_t)op->nrows < op->limit)
        s->cache.ready_empty = 1;
    if (s->cache.counts_valid) {
        s->cache.counts[JQ_READY] -= (int64_t)op->nrows;
        s->cache.counts[JQ_ACTIVE] += (int64_t)op->nrows;
        if (s->cache.counts[JQ_READY] < 0)
            s->cache.counts_valid = 0;
        else if (s->cache.counts[JQ_READY] == 0)
            s->cache.ready_empty = 1;
    }
    if (op->nrows > 0 && s->cache.min_valid) {
        if (!s->cache.has_active || lease_end < s->cache.min_active_at)
            s->cache.min_active_at = lease_end;
        s->cache.has_active = 1;
    }
    if (op->want_next == 2 && (int64_t)op->nrows < op->limit) {
        if (!s->cache.exact_mins && jq_refresh_mins(s, op))
            return -1;
        op->next_in = jq_compute_next_in(s, now);
    }
    return 0;
}

static int jq_add_one(jq_store_t* s, int64_t now, int64_t delay_ms, int64_t priority, int64_t max_attempts,
    const char* key, size_t key_len, const char* data, size_t data_len, int binary, int64_t* out_id, int* out_added,
    jq_op_t* op)
{
    sqlite3_stmt* st = jq_stmt(s, Q_ADD);
    int64_t at = jq_sat_add(now, delay_ms);
    int state = delay_ms > 0 ? JQ_DELAYED : JQ_READY;
    int rc, added = 0;
    *out_id = 0;
    *out_added = 0;
    rc = sqlite3_bind_int(st, 2, state);
    if (rc == SQLITE_OK)
        rc = sqlite3_bind_int64(st, 3, priority);
    if (rc == SQLITE_OK)
        rc = sqlite3_bind_int64(st, 4, at);
    if (rc == SQLITE_OK)
        rc = sqlite3_bind_int64(st, 5, max_attempts);
    if (rc == SQLITE_OK)
        rc = key ? sqlite3_bind_text64(st, 6, key, (sqlite3_uint64)key_len, SQLITE_STATIC, SQLITE_UTF8)
                 : sqlite3_bind_null(st, 6);
    if (rc == SQLITE_OK)
        rc = binary ? sqlite3_bind_blob64(st, 7, data, (sqlite3_uint64)data_len, SQLITE_STATIC)
                    : sqlite3_bind_text64(st, 7, data, (sqlite3_uint64)data_len, SQLITE_STATIC, SQLITE_UTF8);
    if (rc == SQLITE_OK)
        rc = sqlite3_step(st);
    if (rc == SQLITE_ROW) {
        *out_id = sqlite3_column_int64(st, 0);
        added = 1;
        rc = sqlite3_step(st);
    }
    sqlite3_reset(st);
    if (rc != SQLITE_DONE) {
        jq_fail_op(s, op, "add");
        sqlite3_bind_null(st, 6);
        sqlite3_bind_null(st, 7);
        return -1;
    }
    sqlite3_bind_null(st, 6);
    sqlite3_bind_null(st, 7);
    if (added) {
        *out_added = 1;
        if (state == JQ_READY)
            s->cache.ready_empty = 0;
        if (s->cache.counts_valid)
            s->cache.counts[state]++;
        if (state == JQ_DELAYED && s->cache.min_valid) {
            if (!s->cache.has_delayed || at < s->cache.min_delayed_at)
                s->cache.min_delayed_at = at;
            s->cache.has_delayed = 1;
        }
        return 0;
    }
    st = jq_stmt(s, Q_BYKEY);
    rc = key ? sqlite3_bind_text64(st, 2, key, (sqlite3_uint64)key_len, SQLITE_STATIC, SQLITE_UTF8) : SQLITE_MISUSE;
    if (rc == SQLITE_OK)
        rc = sqlite3_step(st);
    if (rc == SQLITE_ROW)
        *out_id = sqlite3_column_int64(st, 0);
    sqlite3_reset(st);
    if (rc != SQLITE_ROW) {
        jq_fail_op(s, op, "add: no row inserted and no job holds the key");
        sqlite3_bind_null(st, 2);
        return -1;
    }
    sqlite3_bind_null(st, 2);
    return 0;
}

static int jq_add(jq_store_t* s, jq_op_t* op, int64_t now)
{
    return jq_add_one(s, now, op->delay_ms, op->priority, op->max_attempts, op->key, op->key_len, op->data, op->data_len,
        op->binary, &op->result, &op->added, op);
}

static int jq_delete_ret(jq_store_t* s, jq_op_t* op, sqlite3_stmt* st, int bound, const char* what, int64_t* out_res)
{
    int rc = bound == SQLITE_OK ? sqlite3_step(st) : bound;
    int deleted = 0, state = 0;
    int64_t at = 0;
    if (rc == SQLITE_ROW) {
        deleted = 1;
        state = sqlite3_column_int(st, 0);
        at = sqlite3_column_int64(st, 1);
        rc = sqlite3_step(st);
    }
    sqlite3_reset(st);
    if (rc != SQLITE_DONE)
        return jq_fail_op(s, op, what);
    *out_res = deleted ? 1 : 0;
    if (deleted) {
        if (s->cache.counts_valid && state >= 0 && state < JQ_NSTATES) {
            s->cache.counts[state]--;
            if (s->cache.counts[state] < 0)
                s->cache.counts_valid = 0;
        }
        if (s->cache.min_valid) {
            if (state == JQ_DELAYED && at <= s->cache.min_delayed_at)
                s->cache.exact_mins = 0;
            else if (state == JQ_ACTIVE && at <= s->cache.min_active_at)
                s->cache.exact_mins = 0;
        }
    }
    return 0;
}

static int jq_bind_job_vals(sqlite3_stmt* st, int64_t id, int64_t token)
{
    int rc = sqlite3_bind_int64(st, 2, id);
    return rc == SQLITE_OK ? sqlite3_bind_int64(st, 3, token > 0 ? token : -1) : rc;
}

static int jq_complete_one(jq_store_t* s, jq_op_t* op, int64_t now, int64_t id, int64_t token, int64_t* out_res)
{
    sqlite3_stmt* st = jq_stmt(s, Q_COMPLETE);
    int b = jq_bind_job_vals(st, id, token);
    if (s->strict_lease && b == SQLITE_OK)
        b = sqlite3_bind_int64(st, 4, now);
    return jq_delete_ret(s, op, st, b, "complete", out_res);
}

static int jq_extend_one(jq_store_t* s, jq_op_t* op, int64_t now, int64_t id, int64_t token, int64_t lease_ms,
    int64_t* out_res)
{
    sqlite3_stmt* st = jq_stmt(s, Q_EXTEND);
    int64_t new_at = jq_sat_add(now, lease_ms);
    int b = jq_bind_job_vals(st, id, token);
    if (b == SQLITE_OK)
        b = sqlite3_bind_int64(st, 4, new_at);
    if (s->strict_lease && b == SQLITE_OK)
        b = sqlite3_bind_int64(st, 5, now);
    if (jq_exec_stmt(st, b))
        return jq_fail_op(s, op, "extend");
    *out_res = sqlite3_changes64(s->db);
    if (*out_res > 0 && s->cache.min_valid) {
        if (!s->cache.has_active || new_at < s->cache.min_active_at)
            s->cache.min_active_at = new_at;
        s->cache.has_active = 1;
        s->cache.exact_mins = 0;
    }
    return 0;
}

static int jq_nack_one(jq_store_t* s, jq_op_t* op, int64_t now, int64_t id, int64_t token, int no_retry, int has_delay,
    int64_t delay_ms, const char* err_data, size_t err_len, int64_t* out_res)
{
    sqlite3_stmt* st = jq_stmt(s, Q_PEEK);
    int64_t attempts = 0, max_attempts = 0, old_at = 0, delay = 0, new_at;
    int old_state = 0, rc = jq_bind_job_vals(st, id, token), retry, state;
    if (s->strict_lease && rc == SQLITE_OK)
        rc = sqlite3_bind_int64(st, 4, now);
    if (rc == SQLITE_OK)
        rc = sqlite3_step(st);
    if (rc == SQLITE_ROW) {
        attempts = sqlite3_column_int64(st, 0);
        max_attempts = sqlite3_column_int64(st, 1);
        old_state = sqlite3_column_int(st, 2);
        old_at = sqlite3_column_int64(st, 3);
    }
    sqlite3_reset(st);
    if (rc == SQLITE_DONE) {
        *out_res = JQ_FAIL_STALE;
        return 0;
    }
    if (rc != SQLITE_ROW)
        return jq_fail_op(s, op, "fail");
    retry = !no_retry && attempts < max_attempts;
    if (retry) {
        if (has_delay) {
            delay = delay_ms;
        } else {
            uint64_t rnd = (op->jitter > 0 && op->backoff_ms > 0 && op->backoff_max_ms > 0) ? jq_rand64(s) : 0;
            delay = jq_backoff_ms(attempts, op->backoff_ms, op->backoff_max_ms, op->jitter, rnd);
        }
    }
    state = !retry ? JQ_DEADLETTER : delay > 0 ? JQ_DELAYED : JQ_READY;
    new_at = jq_sat_add(now, delay);
    st = jq_stmt(s, Q_FAIL);
    rc = sqlite3_bind_int64(st, 2, id);
    if (rc == SQLITE_OK)
        rc = sqlite3_bind_int(st, 3, state);
    if (rc == SQLITE_OK)
        rc = sqlite3_bind_int64(st, 4, new_at);
    if (rc == SQLITE_OK)
        rc = err_data ? sqlite3_bind_text64(st, 5, err_data, (sqlite3_uint64)err_len, SQLITE_STATIC, SQLITE_UTF8)
                      : sqlite3_bind_null(st, 5);
    rc = jq_exec_stmt(st, rc);
    if (rc) {
        jq_fail_op(s, op, "fail");
        sqlite3_bind_null(st, 5);
        return -1;
    }
    sqlite3_bind_null(st, 5);
    if (state == JQ_READY)
        s->cache.ready_empty = 0;
    if (s->cache.counts_valid && old_state >= 0 && old_state < JQ_NSTATES) {
        s->cache.counts[old_state]--;
        s->cache.counts[state]++;
        if (s->cache.counts[old_state] < 0)
            s->cache.counts_valid = 0;
    }
    if (s->cache.min_valid) {
        if (old_state == JQ_ACTIVE && old_at <= s->cache.min_active_at)
            s->cache.exact_mins = 0;
        if (state == JQ_DELAYED) {
            if (!s->cache.has_delayed || new_at < s->cache.min_delayed_at)
                s->cache.min_delayed_at = new_at;
            s->cache.has_delayed = 1;
        }
    }
    *out_res = retry ? JQ_FAIL_RETRY : JQ_FAIL_DEAD;
    return 0;
}

static int jq_nack(jq_store_t* s, jq_op_t* op, int64_t now)
{
    return jq_nack_one(s, op, now, op->id, op->token, op->no_retry, op->has_delay, op->delay_ms, op->data, op->data_len,
        &op->result);
}

static int jq_retry_one(jq_store_t* s, jq_op_t* op, int64_t now, int64_t id, int64_t* out_res)
{
    sqlite3_stmt* st = jq_stmt(s, Q_RETRY);
    int b = sqlite3_bind_int64(st, 2, id);
    if (b == SQLITE_OK)
        b = sqlite3_bind_int64(st, 3, now);
    if (jq_exec_stmt(st, b))
        return jq_fail_op(s, op, "retry");
    *out_res = sqlite3_changes64(s->db);
    if (*out_res > 0) {
        s->cache.ready_empty = 0;
        if (s->cache.counts_valid) {
            s->cache.counts[JQ_DEADLETTER]--;
            s->cache.counts[JQ_READY]++;
            if (s->cache.counts[JQ_DEADLETTER] < 0)
                s->cache.counts_valid = 0;
        }
    }
    return 0;
}

static int jq_remove_one(jq_store_t* s, jq_op_t* op, int64_t id, int64_t* out_res)
{
    sqlite3_stmt* st = jq_stmt(s, Q_REMOVE);
    return jq_delete_ret(s, op, st, sqlite3_bind_int64(st, 2, id), "remove", out_res);
}

static int jq_release_one(jq_store_t* s, jq_op_t* op, int64_t now, int64_t id, int64_t token, int64_t* out_res)
{
    sqlite3_stmt* st = jq_stmt(s, Q_RELEASE);
    int b = jq_bind_job_vals(st, id, token);
    if (b == SQLITE_OK)
        b = sqlite3_bind_int64(st, 4, now);
    if (jq_exec_stmt(st, b))
        return jq_fail_op(s, op, "release");
    *out_res = sqlite3_changes64(s->db);
    if (*out_res > 0) {
        s->cache.ready_empty = 0;
        if (s->cache.counts_valid) {
            s->cache.counts[JQ_ACTIVE]--;
            s->cache.counts[JQ_READY]++;
            if (s->cache.counts[JQ_ACTIVE] < 0)
                s->cache.counts_valid = 0;
        }
        if (s->cache.min_valid)
            s->cache.exact_mins = 0;
    }
    return 0;
}

static int jq_counts(jq_store_t* s, jq_op_t* op, int64_t now)
{
    sqlite3_stmt* st;
    int rc;
    if (s->cache.counts_valid) {
        if (s->cache.counts[JQ_DELAYED] == 0
            || (s->cache.min_valid && (!s->cache.has_delayed || now < s->cache.min_delayed_at))) {
            memcpy(op->counts, s->cache.counts, sizeof op->counts);
            return 0;
        }
        st = jq_stmt(s, Q_COUNT_DUE_DELAYED);
        rc = sqlite3_bind_int64(st, 2, now);
        if (rc == SQLITE_OK)
            rc = sqlite3_step(st);
        if (rc == SQLITE_ROW) {
            int64_t due = sqlite3_column_int64(st, 0);
            sqlite3_reset(st);
            op->counts[JQ_READY] = s->cache.counts[JQ_READY] + due;
            op->counts[JQ_DELAYED] = s->cache.counts[JQ_DELAYED] - due;
            op->counts[JQ_ACTIVE] = s->cache.counts[JQ_ACTIVE];
            op->counts[JQ_DEADLETTER] = s->cache.counts[JQ_DEADLETTER];
            return 0;
        }
        sqlite3_reset(st);
        return jq_fail_op(s, op, "counts");
    }
    st = jq_stmt(s, Q_COUNTS);
    rc = sqlite3_bind_int64(st, 2, now);
    if (rc == SQLITE_OK)
        rc = sqlite3_step(st);
    if (rc == SQLITE_ROW) {
        int64_t raw_ready = sqlite3_column_int64(st, 0);
        int64_t due_del = sqlite3_column_int64(st, 1);
        int64_t fut_del = sqlite3_column_int64(st, 2);
        int64_t active = sqlite3_column_int64(st, 3);
        int64_t dead = sqlite3_column_int64(st, 4);
        sqlite3_reset(st);
        s->cache.counts[JQ_READY] = raw_ready;
        s->cache.counts[JQ_DELAYED] = due_del + fut_del;
        s->cache.counts[JQ_ACTIVE] = active;
        s->cache.counts[JQ_DEADLETTER] = dead;
        s->cache.counts_valid = 1;
        s->cache.ready_empty = raw_ready == 0;
        op->counts[JQ_READY] = raw_ready + due_del;
        op->counts[JQ_DELAYED] = fut_del;
        op->counts[JQ_ACTIVE] = active;
        op->counts[JQ_DEADLETTER] = dead;
        return 0;
    }
    sqlite3_reset(st);
    return jq_fail_op(s, op, "counts");
}

static int jq_repeat(jq_store_t* s, jq_op_t* op, int64_t now)
{
    sqlite3_stmt* st;
    int64_t every = 0, due;
    int rc;
    if (!op->name || !op->name_len || op->name_len > JQ_NAME_MAX || !op->tz || !op->tz_len || op->tz_len > JQ_TZ_MAX) {
        snprintf(op->err, sizeof op->err, "repeat: bad name or time zone");
        return -1;
    }
    if (jq_schedule_check(op->expr, op->expr_len, &every, op->err, sizeof op->err))
        return -1;
    if (every) {
        if (!jq_tz_get(s, op->tz, op->tz_len, op->err, sizeof op->err))
            return -1;
        if (now > INT64_MAX - every) {
            snprintf(op->err, sizeof op->err, "repeat: next fire time overflows");
            return -1;
        }
        due = now + every;
    } else if ((due = jq_next_fire(s, op->expr, op->expr_len, op->tz, op->tz_len, now, op->err, sizeof op->err)) < 0)
        return -1;
    st = jq_stmt(s, Q_REPEAT);
    rc = sqlite3_bind_text64(st, 2, op->name, (sqlite3_uint64)op->name_len, SQLITE_STATIC, SQLITE_UTF8);
    if (rc == SQLITE_OK)
        rc = sqlite3_bind_int64(st, 3, every);
    if (rc == SQLITE_OK)
        rc = sqlite3_bind_text64(st, 4, op->expr, (sqlite3_uint64)op->expr_len, SQLITE_STATIC, SQLITE_UTF8);
    if (rc == SQLITE_OK)
        rc = sqlite3_bind_text64(st, 5, op->tz, (sqlite3_uint64)op->tz_len, SQLITE_STATIC, SQLITE_UTF8);
    if (rc == SQLITE_OK)
        rc = sqlite3_bind_int64(st, 6, due);
    if (rc == SQLITE_OK)
        rc = sqlite3_bind_int64(st, 7, op->priority);
    if (rc == SQLITE_OK)
        rc = sqlite3_bind_int64(st, 8, op->max_attempts);
    if (rc == SQLITE_OK)
        rc = op->binary ? sqlite3_bind_blob64(st, 9, op->data, (sqlite3_uint64)op->data_len, SQLITE_STATIC)
                        : sqlite3_bind_text64(st, 9, op->data, (sqlite3_uint64)op->data_len, SQLITE_STATIC, SQLITE_UTF8);
    if (rc == SQLITE_OK)
        rc = sqlite3_step(st);
    if (rc == SQLITE_ROW) {
        op->result = sqlite3_column_int64(st, 0);
        rc = sqlite3_step(st);
    }
    sqlite3_reset(st);
    if (rc != SQLITE_DONE) {
        jq_fail_op(s, op, "repeat");
        sqlite3_bind_null(st, 2);
        sqlite3_bind_null(st, 4);
        sqlite3_bind_null(st, 5);
        sqlite3_bind_null(st, 9);
        return -1;
    }
    sqlite3_bind_null(st, 2);
    sqlite3_bind_null(st, 4);
    sqlite3_bind_null(st, 5);
    sqlite3_bind_null(st, 9);
    if (s->cache.min_valid) {
        if (!s->cache.has_repeat || op->result < s->cache.min_repeat_wake)
            s->cache.min_repeat_wake = op->result;
        s->cache.has_repeat = 1;
        s->cache.exact_mins = 0;
    }
    return 0;
}

typedef struct {
    size_t name, expr, tz, payload;
} jq_rep_offs_t;

static int jq_list_repeats(jq_store_t* s, jq_op_t* op)
{
    jq_rep_offs_t stack_offs[64];
    jq_rep_offs_t* offs = stack_offs;
    sqlite3_stmt* st = jq_stmt(s, Q_LIST_REPEATS);
    size_t cap = 0, nrepeats = 0, i;
    int rc = sqlite3_step(st);
    for (; rc == SQLITE_ROW; rc = sqlite3_step(st)) {
        jq_repeat_row_t* r;
        jq_rep_offs_t* o;
        if (nrepeats == cap) {
            size_t ncap;
            jq_repeat_row_t* nr;
            if (cap > SIZE_MAX / 2 / sizeof(*nr) || cap > SIZE_MAX / 2 / sizeof(*offs))
                break;
            ncap = cap ? cap * 2 : 8;
            nr = realloc(op->repeats, ncap * sizeof(*nr));
            if (!nr)
                break;
            op->repeats = nr;
            if (ncap > 64) {
                jq_rep_offs_t* no;
                if (offs == stack_offs) {
                    no = malloc(ncap * sizeof(*no));
                    if (no && nrepeats > 0)
                        memcpy(no, stack_offs, nrepeats * sizeof(*no));
                } else {
                    no = realloc(offs, ncap * sizeof(*no));
                }
                if (!no)
                    break;
                offs = no;
            }
            cap = ncap;
        }
        r = &op->repeats[nrepeats];
        o = &offs[nrepeats];
        nrepeats++;
        memset(r, 0, sizeof(*r));
        r->next = sqlite3_column_int64(st, 3);
        r->priority = sqlite3_column_int64(st, 4);
        r->max_attempts = sqlite3_column_int64(st, 5);
        r->binary = sqlite3_column_type(st, 6) == SQLITE_BLOB;
        if (jq_col_arena(op, st, 0, &o->name, &r->name_len) || jq_col_arena(op, st, 1, &o->expr, &r->expr_len)
            || jq_col_arena(op, st, 2, &o->tz, &r->tz_len) || jq_col_arena(op, st, 6, &o->payload, &r->payload_len))
            break;
    }
    if (rc == SQLITE_DONE) {
        for (i = 0; i < nrepeats; i++) {
            op->repeats[i].name = offs[i].name ? op->arena + (offs[i].name - 1) : NULL;
            op->repeats[i].expr = offs[i].expr ? op->arena + (offs[i].expr - 1) : NULL;
            op->repeats[i].tz = offs[i].tz ? op->arena + (offs[i].tz - 1) : NULL;
            op->repeats[i].payload = offs[i].payload ? op->arena + (offs[i].payload - 1) : NULL;
        }
        op->nrepeats = nrepeats;
    } else if (rc == SQLITE_ROW) {
        snprintf(op->err, sizeof op->err, "listRepeats: out of memory");
    } else {
        jq_fail_op(s, op, "listRepeats");
    }
    if (offs != stack_offs)
        free(offs);
    sqlite3_reset(st);
    return rc == SQLITE_DONE ? 0 : -1;
}

static int jq_add_many(jq_store_t* s, jq_op_t* op, int64_t now)
{
    size_t i;
    if (op->nitems == 0)
        return 0;
    op->item_res = calloc(op->nitems, sizeof(*op->item_res));
    if (!op->item_res) {
        snprintf(op->err, sizeof op->err, "addMany: out of memory");
        return -1;
    }
    for (i = 0; i < op->nitems; i++) {
        const jq_item_t* it = &op->items[i];
        int64_t id = 0;
        int added = 0;
        int64_t max_att = it->max_attempts > 0 ? it->max_attempts : op->max_attempts;
        if ((i & 63u) == 63u && atomic_load_explicit(&s->cancel, memory_order_relaxed)) {
            snprintf(op->err, sizeof op->err, "the queue is closed");
            return -1;
        }
        if (jq_add_one(s, now, it->delay_ms, it->priority, max_att, it->key, it->key_len, it->data, it->data_len,
                it->binary, &id, &added, op))
            return -1;
        op->item_res[i].id = id;
        op->item_res[i].added = added;
        if (added)
            op->added = 1;
    }
    return 0;
}

static int jq_complete_many(jq_store_t* s, jq_op_t* op, int64_t now)
{
    size_t i;
    if (op->nitems == 0)
        return 0;
    op->item_res = calloc(op->nitems, sizeof(*op->item_res));
    if (!op->item_res) {
        snprintf(op->err, sizeof op->err, "completeMany: out of memory");
        return -1;
    }
    for (i = 0; i < op->nitems; i++) {
        int64_t res = 0;
        if ((i & 63u) == 63u && atomic_load_explicit(&s->cancel, memory_order_relaxed)) {
            snprintf(op->err, sizeof op->err, "the queue is closed");
            return -1;
        }
        if (jq_complete_one(s, op, now, op->items[i].id, op->items[i].token, &res))
            return -1;
        op->item_res[i].result = res > 0 ? 1 : 0;
    }
    return 0;
}

static int jq_extend_many(jq_store_t* s, jq_op_t* op, int64_t now)
{
    size_t i;
    if (op->nitems == 0)
        return 0;
    op->item_res = calloc(op->nitems, sizeof(*op->item_res));
    if (!op->item_res) {
        snprintf(op->err, sizeof op->err, "extendMany: out of memory");
        return -1;
    }
    for (i = 0; i < op->nitems; i++) {
        int64_t res = 0;
        int64_t lms = op->items[i].lease_ms > 0 ? op->items[i].lease_ms : op->lease_ms;
        if ((i & 63u) == 63u && atomic_load_explicit(&s->cancel, memory_order_relaxed)) {
            snprintf(op->err, sizeof op->err, "the queue is closed");
            return -1;
        }
        if (jq_extend_one(s, op, now, op->items[i].id, op->items[i].token, lms, &res))
            return -1;
        op->item_res[i].result = res > 0 ? 1 : 0;
    }
    return 0;
}

static int jq_fail_many(jq_store_t* s, jq_op_t* op, int64_t now)
{
    size_t i;
    if (op->nitems == 0)
        return 0;
    op->item_res = calloc(op->nitems, sizeof(*op->item_res));
    if (!op->item_res) {
        snprintf(op->err, sizeof op->err, "failMany: out of memory");
        return -1;
    }
    for (i = 0; i < op->nitems; i++) {
        const jq_item_t* it = &op->items[i];
        int64_t res = 0;
        if ((i & 63u) == 63u && atomic_load_explicit(&s->cancel, memory_order_relaxed)) {
            snprintf(op->err, sizeof op->err, "the queue is closed");
            return -1;
        }
        if (jq_nack_one(s, op, now, it->id, it->token, it->no_retry, it->has_delay, it->delay_ms, it->data, it->data_len,
                &res))
            return -1;
        op->item_res[i].result = (int)res;
        if (res == JQ_FAIL_RETRY)
            op->added = 1;
    }
    return 0;
}

static int jq_remove_many(jq_store_t* s, jq_op_t* op)
{
    size_t i;
    if (op->nitems == 0)
        return 0;
    op->item_res = calloc(op->nitems, sizeof(*op->item_res));
    if (!op->item_res) {
        snprintf(op->err, sizeof op->err, "removeMany: out of memory");
        return -1;
    }
    for (i = 0; i < op->nitems; i++) {
        int64_t res = 0;
        if ((i & 63u) == 63u && atomic_load_explicit(&s->cancel, memory_order_relaxed)) {
            snprintf(op->err, sizeof op->err, "the queue is closed");
            return -1;
        }
        if (jq_remove_one(s, op, op->items[i].id, &res))
            return -1;
        op->item_res[i].result = res > 0 ? 1 : 0;
    }
    return 0;
}

static int jq_retry_many(jq_store_t* s, jq_op_t* op, int64_t now)
{
    size_t i;
    if (op->nitems == 0)
        return 0;
    op->item_res = calloc(op->nitems, sizeof(*op->item_res));
    if (!op->item_res) {
        snprintf(op->err, sizeof op->err, "retryMany: out of memory");
        return -1;
    }
    for (i = 0; i < op->nitems; i++) {
        int64_t res = 0;
        if ((i & 63u) == 63u && atomic_load_explicit(&s->cancel, memory_order_relaxed)) {
            snprintf(op->err, sizeof op->err, "the queue is closed");
            return -1;
        }
        if (jq_retry_one(s, op, now, op->items[i].id, &res))
            return -1;
        op->item_res[i].result = res > 0 ? 1 : 0;
        if (res > 0)
            op->added = 1;
    }
    return 0;
}

static int jq_release_many(jq_store_t* s, jq_op_t* op, int64_t now)
{
    size_t i;
    if (op->nitems == 0)
        return 0;
    op->item_res = calloc(op->nitems, sizeof(*op->item_res));
    if (!op->item_res) {
        snprintf(op->err, sizeof op->err, "releaseMany: out of memory");
        return -1;
    }
    for (i = 0; i < op->nitems; i++) {
        int64_t res = 0;
        if ((i & 63u) == 63u && atomic_load_explicit(&s->cancel, memory_order_relaxed)) {
            snprintf(op->err, sizeof op->err, "the queue is closed");
            return -1;
        }
        if (jq_release_one(s, op, now, op->items[i].id, op->items[i].token, &res))
            return -1;
        op->item_res[i].result = res > 0 ? 1 : 0;
    }
    return 0;
}

static int jq_get_many(jq_store_t* s, jq_op_t* op, int64_t now)
{
    size_t i;
    jq_row_offs_t* offs;
    if (op->nitems == 0)
        return 0;
    op->rows = calloc(op->nitems, sizeof(*op->rows));
    offs = calloc(op->nitems, sizeof(*offs));
    if (!op->rows || !offs) {
        free(offs);
        snprintf(op->err, sizeof op->err, "getMany: out of memory");
        return -1;
    }
    op->nrows = op->nitems;
    for (i = 0; i < op->nitems; i++) {
        sqlite3_stmt* st = jq_stmt(s, Q_GET);
        int rc;
        if ((i & 63u) == 63u && atomic_load_explicit(&s->cancel, memory_order_relaxed)) {
            free(offs);
            snprintf(op->err, sizeof op->err, "the queue is closed");
            return -1;
        }
        rc = sqlite3_bind_int64(st, 2, op->items[i].id);
        if (rc == SQLITE_OK)
            rc = sqlite3_bind_int64(st, 3, now);
        if (rc == SQLITE_OK)
            rc = sqlite3_step(st);
        if (rc == SQLITE_ROW) {
            jq_row_t* r = &op->rows[i];
            jq_row_offs_t* o = &offs[i];
            r->id = sqlite3_column_int64(st, 0);
            r->token = sqlite3_column_int64(st, 1);
            r->attempts = sqlite3_column_int64(st, 2);
            r->max_attempts = sqlite3_column_int64(st, 3);
            r->priority = sqlite3_column_int64(st, 4);
            r->at = sqlite3_column_int64(st, 5);
            r->binary = sqlite3_column_type(st, 6) == SQLITE_BLOB;
            r->state = sqlite3_column_int(st, 9);
            if (jq_col_arena(op, st, 6, &o->payload, &r->payload_len)
                || jq_col_arena(op, st, 7, &o->key, &r->key_len)
                || jq_col_arena(op, st, 8, &o->error, &r->error_len)) {
                sqlite3_reset(st);
                free(offs);
                snprintf(op->err, sizeof op->err, "getMany: out of memory");
                return -1;
            }
        } else if (rc != SQLITE_DONE) {
            sqlite3_reset(st);
            free(offs);
            return jq_fail_op(s, op, "getMany");
        }
        sqlite3_reset(st);
    }
    for (i = 0; i < op->nrows; i++) {
        op->rows[i].payload = offs[i].payload ? op->arena + (offs[i].payload - 1) : NULL;
        op->rows[i].key = offs[i].key ? op->arena + (offs[i].key - 1) : NULL;
        op->rows[i].error = offs[i].error ? op->arena + (offs[i].error - 1) : NULL;
    }
    free(offs);
    return 0;
}

static int jq_verify_db(jq_store_t* s, jq_op_t* op)
{
    sqlite3_stmt* st = NULL;
    int rc = sqlite3_prepare_v2(s->db, "PRAGMA integrity_check(1)", -1, &st, NULL);
    if (rc != SQLITE_OK)
        return jq_fail_op(s, op, "verify");
    rc = sqlite3_step(st);
    if (rc == SQLITE_ROW) {
        const unsigned char* msg = sqlite3_column_text(st, 0);
        if (msg && !strcmp((const char*)msg, "ok")) {
            op->verify_ok = 1;
            snprintf(op->verify_detail, sizeof op->verify_detail, "ok");
        } else {
            op->verify_ok = 0;
            snprintf(op->verify_detail, sizeof op->verify_detail, "%s", msg ? (const char*)msg : "corrupt");
        }
        sqlite3_finalize(st);
        return 0;
    }
    sqlite3_finalize(st);
    return jq_fail_op(s, op, "verify");
}

static int jq_checkpoint_db(jq_store_t* s, jq_op_t* op)
{
    int mode = SQLITE_CHECKPOINT_PASSIVE, log_f = 0, ckpt_f = 0, rc;
    if (s->is_memory) {
        op->ckpt_busy = 0;
        op->ckpt_log = 0;
        op->ckpt_done = 0;
        return 0;
    }
    switch (op->ckpt_mode) {
    case JQ_CKPT_FULL:
        mode = SQLITE_CHECKPOINT_FULL;
        break;
    case JQ_CKPT_RESTART:
        mode = SQLITE_CHECKPOINT_RESTART;
        break;
    case JQ_CKPT_TRUNCATE:
        mode = SQLITE_CHECKPOINT_TRUNCATE;
        break;
    default:
        mode = SQLITE_CHECKPOINT_PASSIVE;
        break;
    }
    rc = sqlite3_wal_checkpoint_v2(s->db, "main", mode, &log_f, &ckpt_f);
    if (rc != SQLITE_OK && rc != SQLITE_BUSY)
        return jq_fail_op(s, op, "checkpoint");
    op->ckpt_busy = rc == SQLITE_BUSY ? 1 : 0;
    op->ckpt_log = log_f >= 0 ? log_f : 0;
    op->ckpt_done = ckpt_f >= 0 ? ckpt_f : 0;
    return 0;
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
        return jq_complete_one(s, op, now, op->id, op->token, &op->result);
    case JQ_EXTEND:
        return jq_extend_one(s, op, now, op->id, op->token, op->lease_ms, &op->result);
    case JQ_RETRY:
        return jq_retry_one(s, op, now, op->id, &op->result);
    case JQ_RETRY_DEAD:
        st = jq_stmt(s, Q_RETRY_DEAD);
        b = sqlite3_bind_int64(st, 2, op->after);
        if (b == SQLITE_OK)
            b = sqlite3_bind_int64(st, 3, now);
        if (b == SQLITE_OK)
            b = sqlite3_bind_int64(st, 4, op->limit);
        if (jq_exec_stmt(st, b))
            return jq_fail_op(s, op, "retryDead");
        op->result = sqlite3_changes64(s->db);
        if (op->result > 0) {
            s->cache.ready_empty = 0;
            if (s->cache.counts_valid) {
                s->cache.counts[JQ_DEADLETTER] -= op->result;
                s->cache.counts[JQ_READY] += op->result;
                if (s->cache.counts[JQ_DEADLETTER] < 0)
                    s->cache.counts_valid = 0;
            }
        }
        return 0;
    case JQ_DEAD:
        st = jq_stmt(s, Q_DEAD);
        b = sqlite3_bind_int64(st, 2, op->after);
        if (b == SQLITE_OK)
            b = sqlite3_bind_int64(st, 3, op->limit);
        return jq_collect(s, op, st, b, (size_t)op->limit);
    case JQ_PURGE:
        st = jq_stmt(s, Q_PURGE);
        if (jq_exec_stmt(st, sqlite3_bind_int64(st, 2, jq_sat_sub(now, op->older_ms))))
            return jq_fail_op(s, op, "purge");
        op->result = sqlite3_changes64(s->db);
        if (op->result > 0 && s->cache.counts_valid) {
            s->cache.counts[JQ_DEADLETTER] -= op->result;
            if (s->cache.counts[JQ_DEADLETTER] < 0)
                s->cache.counts_valid = 0;
        }
        return 0;
    case JQ_GET:
        st = jq_stmt(s, Q_GET);
        b = sqlite3_bind_int64(st, 2, op->id);
        if (b == SQLITE_OK)
            b = sqlite3_bind_int64(st, 3, now);
        return jq_collect(s, op, st, b, 1);
    case JQ_REMOVE:
        return jq_remove_one(s, op, op->id, &op->result);
    case JQ_RELEASE:
        return jq_release_one(s, op, now, op->id, op->token, &op->result);
    case JQ_REPEAT:
        return jq_repeat(s, op, now);
    case JQ_UNREPEAT:
        st = jq_stmt(s, Q_UNREPEAT);
        b = sqlite3_bind_text64(st, 2, op->name, (sqlite3_uint64)op->name_len, SQLITE_STATIC, SQLITE_UTF8);
        b = jq_exec_stmt(st, b);
        if (b) {
            jq_fail_op(s, op, "unrepeat");
            sqlite3_bind_null(st, 2);
            return -1;
        }
        sqlite3_bind_null(st, 2);
        op->result = sqlite3_changes64(s->db);
        if (op->result > 0 && s->cache.min_valid)
            s->cache.exact_mins = 0;
        return 0;
    case JQ_ADD_MANY:
        return jq_add_many(s, op, now);
    case JQ_COMPLETE_MANY:
        return jq_complete_many(s, op, now);
    case JQ_EXTEND_MANY:
        return jq_extend_many(s, op, now);
    case JQ_FAIL_MANY:
        return jq_fail_many(s, op, now);
    case JQ_REMOVE_MANY:
        return jq_remove_many(s, op);
    case JQ_RETRY_MANY:
        return jq_retry_many(s, op, now);
    case JQ_GET_MANY:
        return jq_get_many(s, op, now);
    case JQ_RELEASE_MANY:
        return jq_release_many(s, op, now);
    case JQ_LIST_REPEATS:
        return jq_list_repeats(s, op);
    case JQ_VERIFY:
        return jq_verify_db(s, op);
    case JQ_CHECKPOINT:
        return jq_checkpoint_db(s, op);
    }
    snprintf(op->err, sizeof op->err, "unknown operation");
    return -1;
}

void jq_op_clear(jq_op_t* op)
{
    free(op->rows);
    free(op->item_res);
    free(op->repeats);
    free(op->arena);
    op->rows = NULL;
    op->nrows = 0;
    op->item_res = NULL;
    op->repeats = NULL;
    op->nrepeats = 0;
    op->arena = NULL;
    op->arena_len = 0;
    op->arena_cap = 0;
}

static int jq_op_readonly(const jq_op_t* op)
{
    switch (op->kind) {
    case JQ_DEAD:
    case JQ_COUNTS:
    case JQ_GET:
    case JQ_GET_MANY:
    case JQ_LIST_REPEATS:
    case JQ_VERIFY:
        return 1;
    case JQ_ADD:
    case JQ_LEASE:
    case JQ_COMPLETE:
    case JQ_EXTEND:
    case JQ_FAIL:
    case JQ_RETRY:
    case JQ_PURGE:
    case JQ_REMOVE:
    case JQ_RELEASE:
    case JQ_REPEAT:
    case JQ_UNREPEAT:
    case JQ_ADD_MANY:
    case JQ_COMPLETE_MANY:
    case JQ_EXTEND_MANY:
    case JQ_FAIL_MANY:
    case JQ_REMOVE_MANY:
    case JQ_RETRY_MANY:
    case JQ_RELEASE_MANY:
    case JQ_RETRY_DEAD:
    case JQ_CHECKPOINT:
        return 0;
    }
    return 0;
}

static int jq_op_needs_savepoint(const jq_op_t* op)
{
    switch (op->kind) {
    case JQ_LEASE:
    case JQ_FAIL:
    case JQ_ADD_MANY:
    case JQ_COMPLETE_MANY:
    case JQ_EXTEND_MANY:
    case JQ_FAIL_MANY:
    case JQ_REMOVE_MANY:
    case JQ_RETRY_MANY:
    case JQ_RELEASE_MANY:
        return 1;
    case JQ_ADD:
    case JQ_COMPLETE:
    case JQ_EXTEND:
    case JQ_RETRY:
    case JQ_RETRY_DEAD:
    case JQ_DEAD:
    case JQ_PURGE:
    case JQ_COUNTS:
    case JQ_GET:
    case JQ_GET_MANY:
    case JQ_REMOVE:
    case JQ_RELEASE:
    case JQ_REPEAT:
    case JQ_UNREPEAT:
    case JQ_LIST_REPEATS:
    case JQ_VERIFY:
    case JQ_CHECKPOINT:
        return 0;
    }
    return 1;
}

static void jq_op_reset_out(jq_op_t* op)
{
    op->err[0] = 0;
    op->verify_detail[0] = 0;
    op->result = 0;
    op->next_in = -1;
    op->added = 0;
    op->verify_ok = 0;
    op->ckpt_busy = 0;
    op->ckpt_log = 0;
    op->ckpt_done = 0;
    op->rows = NULL;
    op->nrows = 0;
    op->item_res = NULL;
    op->repeats = NULL;
    op->nrepeats = 0;
    op->arena = NULL;
    op->arena_len = 0;
    op->arena_cap = 0;
    memset(op->counts, 0, sizeof op->counts);
}

int jq_try_fast_read(jq_store_t* s, jq_op_t* op)
{
    int64_t now;
    int hit = 0;
    if (!s || !s->db || s->closed || atomic_load_explicit(&s->cancel, memory_order_relaxed))
        return 0;
    if (op->kind != JQ_COUNTS && op->kind != JQ_LEASE)
        return 0;
    now = op->now >= 0 ? op->now : jq_wall_ms();
    if (op->kind == JQ_COUNTS) {
        if (!s->cache.counts_valid
            || (s->cache.counts[JQ_DELAYED] != 0
                && (!s->cache.min_valid || (s->cache.has_delayed && now >= s->cache.min_delayed_at))))
            return 0;
        s->no_wait = 1;
        if (!jq_cache_sync(s) && s->cache.counts_valid
            && (s->cache.counts[JQ_DELAYED] == 0
                || (s->cache.min_valid && (!s->cache.has_delayed || now < s->cache.min_delayed_at)))) {
            jq_op_reset_out(op);
            memcpy(op->counts, s->cache.counts, sizeof op->counts);
            hit = 1;
        }
        s->no_wait = 0;
        return hit;
    }
    if (!jq_lease_is_empty_fast(s, now) || (op->want_next && !s->cache.exact_mins))
        return 0;
    s->no_wait = 1;
    if (!jq_cache_sync(s) && jq_lease_is_empty_fast(s, now) && (!op->want_next || s->cache.exact_mins)) {
        jq_op_reset_out(op);
        if (op->want_next)
            op->next_in = jq_compute_next_in(s, now);
        hit = 1;
    }
    s->no_wait = 0;
    return hit;
}

int jq_run(jq_store_t* s, jq_op_t* op)
{
    int readonly = jq_op_readonly(op);
    int64_t now;
    jq_op_reset_out(op);
    if (s->closed || atomic_load_explicit(&s->cancel, memory_order_relaxed)) {
        snprintf(op->err, sizeof op->err, "the queue is closed");
        return -1;
    }
    if (!s->db && jq_open(s, op))
        return -1;
    if (op->kind == JQ_CHECKPOINT)
        return jq_checkpoint_db(s, op);
    now = op->now >= 0 ? op->now : jq_wall_ms();
    if (s->is_memory) {
        if (op->kind == JQ_COUNTS && s->cache.counts_valid
            && (s->cache.counts[JQ_DELAYED] == 0
                || (s->cache.min_valid && (!s->cache.has_delayed || now < s->cache.min_delayed_at)))) {
            memcpy(op->counts, s->cache.counts, sizeof op->counts);
            return 0;
        }
        if (op->kind == JQ_LEASE && jq_lease_is_empty_fast(s, now) && (!op->want_next || s->cache.exact_mins)) {
            if (op->want_next)
                op->next_in = jq_compute_next_in(s, now);
            return 0;
        }
    } else if (op->kind == JQ_COUNTS && s->cache.counts_valid
        && (s->cache.counts[JQ_DELAYED] == 0
            || (s->cache.min_valid && (!s->cache.has_delayed || now < s->cache.min_delayed_at)))) {
        if (!jq_cache_sync(s) && s->cache.counts_valid
            && (s->cache.counts[JQ_DELAYED] == 0
                || (s->cache.min_valid && (!s->cache.has_delayed || now < s->cache.min_delayed_at)))) {
            memcpy(op->counts, s->cache.counts, sizeof op->counts);
            return 0;
        }
    } else if (op->kind == JQ_LEASE && jq_lease_is_empty_fast(s, now)) {
        if ((!op->want_next || s->cache.exact_mins) && !jq_cache_sync(s) && jq_lease_is_empty_fast(s, now)
            && (!op->want_next || s->cache.exact_mins)) {
            if (op->want_next)
                op->next_in = jq_compute_next_in(s, now);
            return 0;
        }
        if (jq_ctrl(s, Q_BEGIN) == SQLITE_OK) {
            if (!jq_cache_sync(s) && jq_lease_is_empty_fast(s, now)) {
                int ok = 1;
                if (op->want_next && !s->cache.exact_mins)
                    ok = jq_refresh_mins(s, op) == 0;
                if (ok) {
                    if (op->want_next)
                        op->next_in = jq_compute_next_in(s, now);
                    if (jq_ctrl(s, Q_COMMIT) == SQLITE_OK)
                        return 0;
                }
            }
            if (!sqlite3_get_autocommit(s->db))
                (void)jq_ctrl(s, Q_ROLLBACK);
            op->err[0] = 0;
            op->next_in = -1;
        }
    }
    if (jq_ctrl(s, readonly ? Q_BEGIN : Q_BEGIN_IMM) != SQLITE_OK)
        return jq_fail_op(s, op, "begin");
    if (jq_cache_sync(s)) {
        jq_fail_op(s, op, "sync");
        if (!sqlite3_get_autocommit(s->db))
            (void)jq_ctrl(s, Q_ROLLBACK);
        return -1;
    }
    if (!jq_dispatch(s, op, now)) {
        if (jq_ctrl(s, Q_COMMIT) == SQLITE_OK)
            return 0;
        jq_fail_op(s, op, "commit");
    }
    if (!sqlite3_get_autocommit(s->db))
        (void)jq_ctrl(s, Q_ROLLBACK);
    jq_cache_invalidate(s);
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
        if (ops[i]->kind == JQ_CHECKPOINT) {
            for (size_t k = 0; k < n; k++)
                statuses[k] = jq_run(s, ops[k]);
            return;
        }
        if (!jq_op_readonly(ops[i]))
            all_ro = 0;
    }
    if (s->closed || atomic_load_explicit(&s->cancel, memory_order_relaxed)) {
        for (i = 0; i < n; i++)
            snprintf(ops[i]->err, sizeof ops[i]->err, "the queue is closed");
        return;
    }
    if (!s->db && jq_open(s, ops[0])) {
        for (i = 1; i < n; i++)
            snprintf(ops[i]->err, sizeof ops[i]->err, "%s", ops[0]->err);
        return;
    }
    if (jq_ctrl(s, all_ro ? Q_BEGIN : Q_BEGIN_IMM) != SQLITE_OK) {
        jq_fail_op(s, ops[0], "begin");
        for (i = 1; i < n; i++)
            snprintf(ops[i]->err, sizeof ops[i]->err, "%s", ops[0]->err);
        return;
    }
    if (jq_cache_sync(s)) {
        jq_fail_op(s, ops[0], "sync");
        for (i = 1; i < n; i++)
            snprintf(ops[i]->err, sizeof ops[i]->err, "%s", ops[0]->err);
        if (!sqlite3_get_autocommit(s->db))
            (void)jq_ctrl(s, Q_ROLLBACK);
        return;
    }
    {
        int64_t batch_now = jq_wall_ms();
        for (i = 0; i < n; i++) {
            jq_op_t* op = ops[i];
            int sp = jq_op_needs_savepoint(op);
            int64_t now = op->now >= 0 ? op->now : batch_now;
            if (s->closed || atomic_load_explicit(&s->cancel, memory_order_relaxed)) {
                snprintf(op->err, sizeof op->err, "the queue is closed");
                snprintf(abort_err, sizeof abort_err, "the queue is closed");
                tx_aborted = 1;
                break;
            }
            if (sp && jq_ctrl(s, Q_SP) != SQLITE_OK) {
                jq_fail_op(s, op, "savepoint");
                jq_cache_invalidate(s);
                if (sqlite3_get_autocommit(s->db)) {
                    snprintf(abort_err, sizeof abort_err, "%s", op->err);
                    tx_aborted = 1;
                    break;
                }
                continue;
            }
            if (!jq_dispatch(s, op, now)) {
                if (sp && jq_ctrl(s, Q_SP_REL) != SQLITE_OK) {
                    jq_fail_op(s, op, "savepoint");
                    jq_op_clear(op);
                    op->result = 0;
                    op->added = 0;
                    jq_cache_invalidate(s);
                    if (sqlite3_get_autocommit(s->db) || jq_ctrl(s, Q_SP_RB) != SQLITE_OK
                        || jq_ctrl(s, Q_SP_REL) != SQLITE_OK || sqlite3_get_autocommit(s->db)) {
                        snprintf(abort_err, sizeof abort_err, "%s", op->err);
                        tx_aborted = 1;
                        break;
                    }
                    continue;
                }
                statuses[i] = 0;
            } else {
                jq_op_clear(op);
                op->result = 0;
                op->added = 0;
                jq_cache_invalidate(s);
                if (sqlite3_get_autocommit(s->db)) {
                    snprintf(abort_err, sizeof abort_err, "%s", op->err);
                    tx_aborted = 1;
                    break;
                }
                if (sp) {
                    if (jq_ctrl(s, Q_SP_RB) != SQLITE_OK || jq_ctrl(s, Q_SP_REL) != SQLITE_OK
                        || sqlite3_get_autocommit(s->db)) {
                        snprintf(abort_err, sizeof abort_err, "%s", op->err);
                        tx_aborted = 1;
                        break;
                    }
                }
            }
        }
    }
    if (!tx_aborted) {
        if (jq_ctrl(s, Q_COMMIT) == SQLITE_OK)
            return;
        snprintf(abort_err, sizeof abort_err, "commit: %s", s->db ? sqlite3_errmsg(s->db) : "out of memory");
    }
    if (!sqlite3_get_autocommit(s->db))
        (void)jq_ctrl(s, Q_ROLLBACK);
    jq_cache_invalidate(s);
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
