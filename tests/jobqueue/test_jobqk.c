/* dyna:jobqueue store: model fuzz, backoff bounds, query plans, SIGKILL at every row change and commit, allocation
 * failures, a full disk, lock contention, several processes on one file, hostile schemas. */
#include <pthread.h>
#include <signal.h>
#include <sqlite3.h>
#include <stdint.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "../lib/dyn-fuzzkit.h"
#include "core/dyn-jobqk.h"

#undef malloc
#undef calloc
#undef realloc

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

static long oom_at = -1, oom_seen;

static int oom_hit(void)
{
    return oom_seen++ == oom_at;
}

void* jq_t_malloc(size_t n)
{
    return oom_hit() ? NULL : malloc(n);
}

void* jq_t_calloc(size_t a, size_t b)
{
    return oom_hit() ? NULL : calloc(a, b);
}

void* jq_t_realloc(void* p, size_t n)
{
    return oom_hit() ? NULL : realloc(p, n);
}

static sqlite3_mem_methods real_mem;

static void* t_xmalloc(int n)
{
    return oom_hit() ? NULL : real_mem.xMalloc(n);
}

static void* t_xrealloc(void* p, int n)
{
    return oom_hit() ? NULL : real_mem.xRealloc(p, n);
}

static char dir[64], fixture[96], work[96];

static void rm_db(const char* path)
{
    char side[128];
    unlink(path);
    snprintf(side, sizeof side, "%s-wal", path);
    unlink(side);
    snprintf(side, sizeof side, "%s-shm", path);
    unlink(side);
}

static void copy_fixture(void)
{
    static char buf[1 << 16];
    FILE *in = fopen(fixture, "rb"), *out;
    size_t n;
    rm_db(work);
    out = fopen(work, "wb");
    FK_CHECK(in && out, "cannot copy the fixture");
    while (in && out && (n = fread(buf, 1, sizeof buf, in)) > 0)
        fwrite(buf, 1, n, out);
    if (in)
        fclose(in);
    if (out)
        fclose(out);
}

static void sql(sqlite3* db, const char* text)
{
    char* err = NULL;
    FK_CHECK(sqlite3_exec(db, text, NULL, NULL, &err) == SQLITE_OK, "sql %s: %s", text, err ? err : "?");
    sqlite3_free(err);
}

/* caller frees with sqlite3_free */
static char* dump(const char* path)
{
    sqlite3* db = NULL;
    sqlite3_stmt* st = NULL;
    sqlite3_str* out;
    int i;
    FK_CHECK(sqlite3_open(path, &db) == SQLITE_OK, "dump open");
    out = sqlite3_str_new(db);
    FK_CHECK(sqlite3_prepare_v2(db, "PRAGMA integrity_check", -1, &st, NULL) == SQLITE_OK
            && sqlite3_step(st) == SQLITE_ROW && !strcmp((const char*)sqlite3_column_text(st, 0), "ok"),
        "integrity_check %s", sqlite3_errmsg(db));
    sqlite3_finalize(st);
    FK_CHECK(sqlite3_prepare_v2(db, "SELECT id,queue,state,priority,at,seq,attempts,max_attempts,key,quote(payload),error"
                                    " FROM dyn_jobs_v1 ORDER BY id",
                 -1, &st, NULL)
            == SQLITE_OK,
        "dump prepare %s", sqlite3_errmsg(db));
    while (sqlite3_step(st) == SQLITE_ROW) {
        for (i = 0; i < 11; i++)
            sqlite3_str_appendf(out, "%s|", sqlite3_column_type(st, i) == SQLITE_NULL ? "~" : (const char*)sqlite3_column_text(st, i));
        sqlite3_str_appendchar(out, 1, '\n');
    }
    sqlite3_finalize(st);
    FK_CHECK(sqlite3_prepare_v2(db, "SELECT queue,name,every,expr,tz,due,wake,priority,max_attempts,quote(payload)"
                                    " FROM dyn_jobs_repeat_v1 ORDER BY queue,name",
                 -1, &st, NULL)
            == SQLITE_OK,
        "dump repeats %s", sqlite3_errmsg(db));
    while (sqlite3_step(st) == SQLITE_ROW) {
        for (i = 0; i < 10; i++)
            sqlite3_str_appendf(out, "%s|", (const char*)sqlite3_column_text(st, i));
        sqlite3_str_appendchar(out, 1, '\n');
    }
    sqlite3_finalize(st);
    sqlite3_str_appendall(out, ".");
    {
        char* s = sqlite3_str_finish(out);
        sqlite3_close(db);
        return s;
    }
}

static const char fixture_rows[] =
    "INSERT INTO dyn_jobs_v1(id,queue,state,priority,at,seq,attempts,max_attempts,key,payload,error) VALUES"
    "(1,'q',2,0,4000,1,1,1,NULL,'poison',NULL),"
    "(2,'q',2,0,4500,1,1,3,NULL,'expired',NULL),"
    "(3,'q',1,0,4900,0,0,3,NULL,'due',NULL),"
    "(4,'q',1,0,9000,0,0,3,NULL,'later',NULL),"
    "(5,'q',0,7,100,0,0,3,'k5',x'00ff00',NULL),"
    "(6,'q',3,0,200,3,3,3,'k6','dead6','boom'),"
    "(7,'q',3,0,300,3,3,3,NULL,'dead7',NULL),"
    "(8,'q',2,0,99000,4,1,3,NULL,'live',NULL),"
    "(9,'q',2,0,99000,2,2,2,NULL,'last',NULL),"
    "(10,'other',0,0,100,0,0,3,NULL,'other queue',NULL);"
    "INSERT INTO dyn_jobs_repeat_v1(queue,name,every,expr,tz,due,wake,priority,max_attempts,payload) VALUES"
    "('q','int',700,'@every 700ms','UTC',5000,5000,2,3,'tick'),"
    "('q','cal',0,'*/5 * * * * *','UTC',5000,5000,1,3,x'0102'),"
    "('q','nozone',0,'* * * * *','No/Such_Zone',4000,4000,0,3,'n'),"
    "('q','later',900,'@every 900ms','UTC',9000,9000,0,3,'l');";

typedef struct {
    const char* name;
    jq_op_t op;
    int writes;
} scen_t;

#define NSCEN 14

static void scenarios(scen_t* s)
{
    int i;
    memset(s, 0, NSCEN * sizeof(*s));
    for (i = 0; i < NSCEN; i++) {
        s[i].op.now = 5000;
        s[i].writes = 1;
        s[i].op.lease_ms = 100;
        s[i].op.backoff_ms = 10;
        s[i].op.backoff_max_ms = 1000;
        s[i].op.max_attempts = 3;
    }
    s[0].name = "add", s[0].op.kind = JQ_ADD, s[0].op.data = "new", s[0].op.data_len = 3, s[0].op.key = "k9", s[0].op.key_len = 2;
    s[1].name = "add held key", s[1].op.kind = JQ_ADD, s[1].op.data = "x", s[1].op.data_len = 1, s[1].op.key = "k5", s[1].op.key_len = 2, s[1].writes = 0;
    s[2].name = "lease", s[2].op.kind = JQ_LEASE, s[2].op.limit = 10, s[2].op.want_next = 1;
    s[3].name = "complete", s[3].op.kind = JQ_COMPLETE, s[3].op.id = 8, s[3].op.token = 4;
    s[4].name = "extend", s[4].op.kind = JQ_EXTEND, s[4].op.id = 8, s[4].op.token = 4;
    s[5].name = "fail to retry", s[5].op.kind = JQ_FAIL, s[5].op.id = 8, s[5].op.token = 4, s[5].op.data = "e", s[5].op.data_len = 1;
    s[6].name = "fail to dead", s[6].op.kind = JQ_FAIL, s[6].op.id = 9, s[6].op.token = 2;
    s[7].name = "retry", s[7].op.kind = JQ_RETRY, s[7].op.id = 6;
    s[8].name = "purge", s[8].op.kind = JQ_PURGE;
    s[9].name = "stale complete", s[9].op.kind = JQ_COMPLETE, s[9].op.id = 8, s[9].op.token = 3, s[9].writes = 0;
    s[10].name = "release", s[10].op.kind = JQ_RELEASE, s[10].op.id = 8, s[10].op.token = 4;
    s[11].name = "remove", s[11].op.kind = JQ_REMOVE, s[11].op.id = 8;
    s[12].name = "repeat", s[12].op.kind = JQ_REPEAT, s[12].op.name = "new", s[12].op.name_len = 3;
    s[12].op.expr = "@every 1s", s[12].op.expr_len = 9, s[12].op.tz = "UTC", s[12].op.tz_len = 3;
    s[12].op.data = "d", s[12].op.data_len = 1;
    s[13].name = "unrepeat", s[13].op.kind = JQ_UNREPEAT, s[13].op.name = "int", s[13].op.name_len = 3;
}

static void build_fixture(void)
{
    jq_store_t* s;
    jq_op_t op;
    sqlite3* db = NULL;
    rm_db(fixture);
    s = jq_new(fixture, "q", 100, 0);
    memset(&op, 0, sizeof op);
    op.kind = JQ_COUNTS;
    op.now = 0;
    FK_CHECK(s && jq_run(s, &op) == 0, "fixture open: %s", op.err);
    jq_free(s);
    FK_CHECK(sqlite3_open(fixture, &db) == SQLITE_OK, "fixture");
    sql(db, fixture_rows);
    sqlite3_close(db);
}

static jq_store_t* open_work(int busy)
{
    jq_store_t* s = jq_new(work, "q", busy, 0);
    jq_op_t op;
    memset(&op, 0, sizeof op);
    op.kind = JQ_COUNTS;
    op.now = 0;
    FK_CHECK(s && jq_run(s, &op) == 0, "open: %s", op.err);
    return s;
}

static char* apply(const scen_t* sc)
{
    jq_store_t* s;
    jq_op_t op = sc->op;
    copy_fixture();
    s = open_work(100);
    FK_CHECK(jq_run(s, &op) == 0, "%s: %s", sc->name, op.err);
    jq_op_clear(&op);
    jq_free(s);
    return dump(work);
}

static int kill_at, hook_seen;

static void kill_hit(void)
{
    if (++hook_seen == kill_at)
        raise(SIGKILL);
}

static int on_commit(void* ud)
{
    (void)ud;
    kill_hit();
    return 0;
}

static void on_update(void* ud, int what, const char* db, const char* table, sqlite3_int64 row)
{
    (void)ud, (void)what, (void)db, (void)table, (void)row;
    kill_hit();
}

static int run_child(const scen_t* sc, int at)
{
    int status = 0;
    pid_t pid = fork();
    if (pid == 0) {
        jq_store_t* s = open_work(100);
        jq_op_t op = sc->op;
        kill_at = at;
        sqlite3_commit_hook(jq_db(s), on_commit, NULL);
        sqlite3_update_hook(jq_db(s), on_update, NULL);
        if (jq_run(s, &op))
            _exit(2);
        if (at < 0)
            raise(SIGKILL);
        _exit(0);
    }
    FK_CHECK(pid > 0 && waitpid(pid, &status, 0) == pid, "fork");
    return status;
}

static void test_kill(void)
{
    scen_t sc[NSCEN];
    int i, points = 0;
    scenarios(sc);
    for (i = 0; i < NSCEN; i++) {
        char *before, *after, *got;
        int at, status;
        fk_case = sc[i].name;
        copy_fixture();
        before = dump(work);
        after = apply(&sc[i]);
        FK_CHECK(!strcmp(before, after) == !sc[i].writes, "%s: expected change=%d", sc[i].name, sc[i].writes);
        for (at = 1;; at++) {
            copy_fixture();
            status = run_child(&sc[i], at);
            got = dump(work);
            if (WIFEXITED(status)) {
                FK_CHECK(WEXITSTATUS(status) == 0 && !strcmp(got, after), "%s: clean run differs", sc[i].name);
                sqlite3_free(got);
                break;
            }
            FK_CHECK(WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL && !strcmp(got, before),
                "%s: killed at point %d left a partial change:\n%s", sc[i].name, at, got);
            sqlite3_free(got);
            points++;
        }
        FK_CHECK(!sc[i].writes || at >= 3, "%s: only %d kill points", sc[i].name, at - 1);
        copy_fixture();
        status = run_child(&sc[i], -1);
        got = dump(work);
        FK_CHECK(WIFSIGNALED(status) && !strcmp(got, after), "%s: a committed change was lost by SIGKILL", sc[i].name);
        sqlite3_free(got);
        sqlite3_free(before);
        sqlite3_free(after);
    }
    printf("kill -9: %d points before commit over %d transitions\n", points, NSCEN);
}

static void test_oom(void)
{
    scen_t sc[NSCEN];
    long total = 0;
    int i;
    scenarios(sc);
    for (i = 0; i < NSCEN; i++) {
        char *before, *after, *got;
        long at;
        int hit = 1;
        fk_case = sc[i].name;
        copy_fixture();
        before = dump(work);
        after = apply(&sc[i]);
        for (at = 0; hit; at++) {
            jq_store_t* s;
            jq_op_t op = sc[i].op, check;
            int rc;
            copy_fixture();
            s = at % 2 ? open_work(100) : jq_new(work, "q", 100, 0);
            oom_seen = 0;
            oom_at = at / 2;
            rc = jq_run(s, &op);
            hit = oom_seen > oom_at;
            oom_at = -1;
            got = dump(work);
            FK_CHECK(!strcmp(got, rc ? before : after), "%s: alloc %ld rc %d (%s) left a partial change:\n%s",
                sc[i].name, at / 2, rc, op.err, got);
            FK_CHECK(!rc || op.err[0], "%s: failure without a message", sc[i].name);
            sqlite3_free(got);
            jq_op_clear(&op);
            memset(&check, 0, sizeof check);
            check.kind = JQ_COUNTS;
            check.now = 0;
            FK_CHECK(jq_run(s, &check) == 0, "%s: store unusable after alloc %ld: %s", sc[i].name, at / 2, check.err);
            jq_free(s);
            total += hit;
            hit = hit || at % 2 == 0;
        }
        sqlite3_free(before);
        sqlite3_free(after);
    }
    printf("allocation sweep: %ld failures injected\n", total);
}

static long ms_now(void)
{
    struct timespec ts = { 0, 0 };
    timespec_get(&ts, TIME_UTC);
    return (long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void* cancel_later(void* s)
{
    usleep(100000);
    jq_cancel(s);
    return NULL;
}

static void test_full_and_busy(void)
{
    static char big[1 << 20];
    scen_t sc[NSCEN];
    jq_store_t* s;
    jq_op_t op;
    sqlite3 *db = NULL;
    sqlite3_stmt* st = NULL;
    char *before, *got, pragma[64];
    pthread_t th;
    long t0;
    int rc;
    scenarios(sc);
    fk_case = "full";
    copy_fixture();
    before = dump(work);
    s = open_work(100);
    FK_CHECK(sqlite3_prepare_v2(jq_db(s), "PRAGMA page_count", -1, &st, NULL) == SQLITE_OK && sqlite3_step(st) == SQLITE_ROW, "pages");
    snprintf(pragma, sizeof pragma, "PRAGMA max_page_count=%d", sqlite3_column_int(st, 0));
    sqlite3_finalize(st);
    sql(jq_db(s), pragma);
    op = sc[0].op;
    memset(big, 'z', sizeof big);
    op.data = big;
    op.data_len = sizeof big;
    FK_CHECK(jq_run(s, &op) != 0 && strstr(op.err, "full"), "full disk: %s", op.err);
    got = dump(work);
    FK_CHECK(!strcmp(got, before), "a failed add left a change");
    sqlite3_free(got);
    sql(jq_db(s), "PRAGMA max_page_count=100000");
    FK_CHECK(jq_run(s, &op) == 0 && op.added, "add after the disk has room: %s", op.err);
    jq_free(s);
    sqlite3_free(before);

    fk_case = "busy";
    copy_fixture();
    before = dump(work);
    s = open_work(120);
    FK_CHECK(sqlite3_open(work, &db) == SQLITE_OK, "second connection");
    sql(db, "BEGIN IMMEDIATE");
    op = sc[0].op;
    t0 = ms_now();
    rc = jq_run(s, &op);
    FK_CHECK(rc != 0 && strstr(op.err, "locked") && ms_now() - t0 >= 100, "busy wait: rc %d %s %ld ms", rc, op.err, ms_now() - t0);
    jq_free(s);
    s = jq_new(work, "q", 60000, 0);
    FK_CHECK(pthread_create(&th, NULL, cancel_later, s) == 0, "thread");
    t0 = ms_now();
    op = sc[0].op;
    FK_CHECK(jq_run(s, &op) != 0 && ms_now() - t0 < 20000, "cancel did not end the lock wait: %ld ms", ms_now() - t0);
    pthread_join(th, NULL);
    sql(db, "ROLLBACK");
    sqlite3_close(db);
    op = sc[0].op;
    FK_CHECK(jq_run(s, &op) != 0 && strstr(op.err, "closed"), "a cancelled store ran: %s", op.err);
    jq_free(s);
    s = open_work(100);
    jq_close(s);
    op = sc[0].op;
    FK_CHECK(jq_run(s, &op) != 0 && strstr(op.err, "closed"), "a closed store ran: %s", op.err);
    jq_free(s);
    got = dump(work);
    FK_CHECK(!strcmp(got, before), "busy/cancel changed the database");
    sqlite3_free(got);
    sqlite3_free(before);
}

static void* rollback_later(void* db)
{
    usleep(100000);
    sql(db, "ROLLBACK");
    return NULL;
}

/* a rollback-journal database whose write lock is held: the switch to WAL answers BUSY without the busy handler */
static void test_open_retry(void)
{
    scen_t sc[NSCEN];
    jq_store_t* s;
    jq_op_t op;
    sqlite3* db = NULL;
    pthread_t th;
    fk_case = "open retry";
    scenarios(sc);
    rm_db(work);
    FK_CHECK(sqlite3_open(work, &db) == SQLITE_OK, "open");
    sql(db, "CREATE TABLE other(y); BEGIN IMMEDIATE");
    s = jq_new(work, "q", 20000, 0);
    FK_CHECK(pthread_create(&th, NULL, rollback_later, db) == 0, "thread");
    op = sc[0].op;
    FK_CHECK(jq_run(s, &op) == 0 && op.added, "open while locked: %s", op.err);
    pthread_join(th, NULL);
    jq_free(s);
    sqlite3_close(db);
}

#define NPROD 8
#define NEACH 40
#define NCONS 4

static void test_processes(void)
{
    static int seen[NPROD * NEACH + 2];
    int gate[2], out[2], i, k, status, got = 0, bad = 0;
    int64_t id;
    fk_case = "processes";
    rm_db(work);
    FK_CHECK(pipe(gate) == 0 && pipe(out) == 0, "pipe");
    for (i = 0; i < NPROD; i++) {
        if (fork() == 0) {
            jq_store_t* s = jq_new(work, "q", 60000, 0);
            char c;
            if (read(gate[0], &c, 1) != 1)
                _exit(3);
            for (k = 0; k < NEACH; k++) {
                jq_op_t op;
                memset(&op, 0, sizeof op);
                op.kind = JQ_ADD, op.now = -1, op.data = "p", op.data_len = 1, op.max_attempts = 3;
                if (jq_run(s, &op)) {
                    fprintf(stderr, "producer: %s\n", op.err);
                    _exit(2);
                }
            }
            _exit(0);
        }
    }
    FK_CHECK(write(gate[1], "gggggggg", NPROD) == NPROD, "gate");
    for (i = 0; i < NPROD; i++)
        FK_CHECK(wait(&status) > 0 && WIFEXITED(status) && !WEXITSTATUS(status), "a producer failed on a fresh database");
    for (i = 0; i < NCONS; i++) {
        if (fork() == 0) {
            jq_store_t* s = jq_new(work, "q", 60000, 0);
            close(out[0]);
            for (;;) {
                jq_op_t op, ack;
                size_t j;
                memset(&op, 0, sizeof op);
                op.kind = JQ_LEASE, op.now = -1, op.limit = 3, op.lease_ms = 600000;
                if (jq_run(s, &op))
                    _exit(2);
                if (!op.nrows)
                    _exit(0);
                for (j = 0; j < op.nrows; j++) {
                    memset(&ack, 0, sizeof ack);
                    ack.kind = JQ_COMPLETE, ack.now = -1, ack.id = op.rows[j].id, ack.token = op.rows[j].token;
                    if (jq_run(s, &ack) || ack.result != 1 || write(out[1], &ack.id, sizeof ack.id) != sizeof ack.id)
                        _exit(4);
                }
                jq_op_clear(&op);
            }
        }
    }
    close(out[1]);
    while (read(out[0], &id, sizeof id) == (ssize_t)sizeof id) {
        if (id < 1 || id > NPROD * NEACH || seen[id]++)
            bad++;
        got++;
    }
    for (i = 0; i < NCONS; i++)
        FK_CHECK(wait(&status) > 0 && WIFEXITED(status) && !WEXITSTATUS(status), "a consumer failed");
    FK_CHECK(got == NPROD * NEACH && !bad, "%d deliveries of %d jobs, %d duplicate or unknown", got, NPROD * NEACH, bad);
    close(gate[0]), close(gate[1]), close(out[0]);
}

static jq_op_t run_one(jq_store_t* s, jq_op_t op)
{
    FK_CHECK(jq_run(s, &op) == 0, "%s", op.err);
    return op;
}

static int64_t count(const char* path, const char* query)
{
    sqlite3* db = NULL;
    sqlite3_stmt* st = NULL;
    int64_t n;
    FK_CHECK(sqlite3_open(path, &db) == SQLITE_OK && sqlite3_prepare_v2(db, query, -1, &st, NULL) == SQLITE_OK
            && sqlite3_step(st) == SQLITE_ROW,
        "count %s", query);
    n = sqlite3_column_int64(st, 0);
    sqlite3_finalize(st);
    sqlite3_close(db);
    return n;
}

#define ROUNDS 40
#define NTICK 4

static jq_op_t repeat_op(const char* name, const char* expr, const char* tz, int64_t now)
{
    jq_op_t op;
    memset(&op, 0, sizeof op);
    op.kind = JQ_REPEAT, op.now = now, op.max_attempts = 3, op.data = "d", op.data_len = 1;
    op.name = name, op.name_len = strlen(name), op.expr = expr, op.expr_len = strlen(expr), op.tz = tz, op.tz_len = strlen(tz);
    return op;
}

/* every round all processes lease at the same instant: exactly one of them may make each due job */
static void test_repeat_processes(void)
{
    jq_store_t* s;
    jq_op_t op;
    int i, round, status;
    fk_case = "repeat processes";
    rm_db(work);
    s = jq_new(work, "q", 60000, 0);
    op = run_one(s, repeat_op("int", "@every 1s", "UTC", 100000));
    FK_CHECK(op.result == 101000, "first @every fire %lld", (long long)op.result);
    op = run_one(s, repeat_op("cal", "* * * * * *", "UTC", 100000));
    FK_CHECK(op.result == 101000, "first cron fire %lld", (long long)op.result);
    jq_free(s);
    for (round = 1; round <= ROUNDS; round++) {
        for (i = 0; i < NTICK; i++) {
            if (fork() == 0) {
                jq_store_t* c = jq_new(work, "q", 60000, 0);
                jq_op_t l;
                memset(&l, 0, sizeof l);
                l.kind = JQ_LEASE, l.now = 100000 + round * 1000, l.limit = 100, l.lease_ms = 86400000;
                _exit(jq_run(c, &l) ? 2 : 0);
            }
        }
        for (i = 0; i < NTICK; i++)
            FK_CHECK(wait(&status) > 0 && WIFEXITED(status) && !WEXITSTATUS(status), "a ticker failed");
    }
    FK_CHECK(count(work, "SELECT count(*) FROM dyn_jobs_v1") == 2 * ROUNDS, "one job per repeat per due time: %lld",
        (long long)count(work, "SELECT count(*) FROM dyn_jobs_v1"));
    FK_CHECK(count(work, "SELECT count(DISTINCT key) FROM dyn_jobs_v1") == 2 * ROUNDS, "distinct due times");
}

/* @every parsing, the cron grid, collapsed catch-up, a zone that cannot load, and the per-lease fire bound */
static void test_repeat_rules(void)
{
    static const struct {
        const char* text;
        int64_t ms;
    } good[] = { { "@every 100ms", 100 }, { "@every 1h30m", 5400000 }, { "@every 2d3s4ms", 172803004 },
        { "@every 315360000000ms", 315360000000LL }, { "0 12 * * MON", 0 }, { "@daily", 0 }, { "*/5 * * * * *", 0 } };
    static const char* const bad[] = { "@every", "@every ", "@every 99ms", "@every 0s", "@every 1", "@every s", "@every 1x",
        "@every 1s ", "@every -1s", "@every 315360000001ms", "@every 99999999999999999999s", "@every 4000d", "@reboot",
        "61 * * * *", "", "@everyday" };
    jq_store_t* s;
    jq_op_t op, l;
    char err[160], name[16];
    int64_t every, i;
    fk_case = "repeat rules";
    for (i = 0; i < (int64_t)(sizeof good / sizeof good[0]); i++)
        FK_CHECK(!jq_schedule_check(good[i].text, strlen(good[i].text), &every, err, sizeof err) && every == good[i].ms,
            "schedule %s: %lld", good[i].text, (long long)every);
    for (i = 0; i < (int64_t)(sizeof bad / sizeof bad[0]); i++)
        FK_CHECK(jq_schedule_check(bad[i], strlen(bad[i]), &every, err, sizeof err) == -1 && err[0], "accepted \"%s\"", bad[i]);
    FK_CHECK(jq_schedule_check("@every 1s\0", 10, &every, err, sizeof err) == -1, "NUL accepted");
    rm_db(work);
    s = jq_new(work, "q", 100, 0);
    op = repeat_op("never", "0 0 30 2 *", "UTC", 0);
    FK_CHECK(jq_run(s, &op) == -1 && strstr(op.err, "never"), "an impossible date: %s", op.err);
    op = repeat_op("zone", "* * * * *", "No/Such_Zone", 0);
    FK_CHECK(jq_run(s, &op) == -1, "unknown zone accepted");
    op = run_one(s, repeat_op("noon", "0 12 * * *", "UTC", 0));
    FK_CHECK(op.result == 43200000, "noon %lld", (long long)op.result);
    op = run_one(s, repeat_op("noon", "0 12 * * *", "UTC", 90000000));
    FK_CHECK(op.result == 43200000, "an unchanged schedule moved: %lld", (long long)op.result);
    memset(&l, 0, sizeof l);
    l.kind = JQ_LEASE, l.limit = 10, l.lease_ms = 1000, l.want_next = 1, l.now = 10 * 86400000LL;
    l = run_one(s, l);
    FK_CHECK(l.nrows == 1 && l.next_in == 43200000, "ten missed days make one job: %zu next_in %lld", l.nrows,
        (long long)l.next_in);
    FK_CHECK(!strcmp(l.rows[0].key, "repeat:noon:43200000"), "key %s", l.rows[0].key);
    jq_op_clear(&l);
    for (i = 0; i < 250; i++) {
        snprintf(name, sizeof name, "n%lld", (long long)i);
        run_one(s, repeat_op(name, "@every 1d", "UTC", 0));
    }
    for (i = 0; i < 3; i++) {
        memset(&l, 0, sizeof l);
        l.kind = JQ_LEASE, l.limit = 1000, l.lease_ms = 1000000, l.want_next = 1, l.now = 86400000;
        l = run_one(s, l);
        FK_CHECK(l.nrows == (i < 2 ? 100u : 50u), "lease %lld fired %zu", (long long)i, l.nrows);
        FK_CHECK((l.next_in == 0) == (i < 2), "more due repeats report next_in 0: %lld", (long long)l.next_in);
        jq_op_clear(&l);
    }
    jq_free(s);
}

/* a second queue of the same file sees none of the first queue's jobs or repeats */
static void test_queue_isolation(void)
{
    static const jq_kind_t kinds[] = { JQ_GET, JQ_REMOVE, JQ_RELEASE, JQ_COMPLETE, JQ_EXTEND, JQ_RETRY, JQ_UNREPEAT };
    jq_store_t *a, *b;
    jq_op_t op;
    size_t i;
    fk_case = "queue isolation";
    rm_db(work);
    a = jq_new(work, "a", 100, 0);
    b = jq_new(work, "b", 100, 0);
    run_one(a, repeat_op("r", "@every 1s", "UTC", 0));
    memset(&op, 0, sizeof op);
    op.kind = JQ_LEASE, op.now = 1000, op.limit = 5, op.lease_ms = 1000000;
    op = run_one(a, op);
    FK_CHECK(op.nrows == 1 && op.rows[0].id == 1 && op.rows[0].token == 1, "setup lease");
    jq_op_clear(&op);
    for (i = 0; i < sizeof kinds / sizeof kinds[0]; i++) {
        memset(&op, 0, sizeof op);
        op.kind = kinds[i], op.now = 2000, op.id = 1, op.token = 1, op.lease_ms = 5, op.name = "r", op.name_len = 1;
        op = run_one(b, op);
        FK_CHECK(!op.result && !op.nrows, "operation %d reached another queue", (int)kinds[i]);
        jq_op_clear(&op);
    }
    memset(&op, 0, sizeof op);
    op.kind = JQ_LEASE, op.now = 100000, op.limit = 5, op.lease_ms = 5, op.want_next = 1;
    op = run_one(b, op);
    FK_CHECK(!op.nrows && op.next_in == -1, "another queue leased or waits for this one's work");
    jq_free(a);
    jq_free(b);
    FK_CHECK(count(work, "SELECT count(*) FROM dyn_jobs_v1 WHERE queue='a' AND state=2 AND seq=1 AND attempts=1") == 1,
        "the job changed");
    FK_CHECK(count(work, "SELECT count(*) FROM dyn_jobs_repeat_v1") == 1, "the repeat changed");
}

static char traced[32][400];
static int ntraced;

static int on_trace(unsigned t, void* ud, void* p, void* x)
{
    const char* text = sqlite3_sql(p);
    int i;
    (void)t, (void)ud, (void)x;
    if (!text || !strstr(text, "dyn_jobs_v1"))
        return 0;
    for (i = 0; i < ntraced; i++)
        if (!strcmp(traced[i], text))
            return 0;
    if (ntraced < 32)
        snprintf(traced[ntraced++], sizeof traced[0], "%s", text);
    return 0;
}

static void test_plans(void)

{
    scen_t sc[NSCEN];
    jq_store_t* s;
    sqlite3* db = NULL;
    int i;
    fk_case = "plans";
    scenarios(sc);
    copy_fixture();
    s = open_work(100);
    sqlite3_trace_v2(jq_db(s), SQLITE_TRACE_STMT, on_trace, NULL);
    for (i = 0; i < NSCEN; i++) {
        jq_op_t op = sc[i].op;
        FK_CHECK(jq_run(s, &op) == 0, "%s: %s", sc[i].name, op.err);
        jq_op_clear(&op);
    }
    {
        jq_op_t op = sc[2].op;
        op.kind = JQ_LEASE, op.limit = 1;
        FK_CHECK(jq_run(s, &op) == 0, "lease1: %s", op.err);
        jq_op_clear(&op);
        op.kind = JQ_DEAD, op.limit = 10;
        FK_CHECK(jq_run(s, &op) == 0, "dead: %s", op.err);
        jq_op_clear(&op);
        op.kind = JQ_RETRY_DEAD, op.limit = 10, op.after = 0;
        FK_CHECK(jq_run(s, &op) == 0, "retryDead: %s", op.err);
        jq_op_clear(&op);
        op.kind = JQ_GET, op.id = 1;
        FK_CHECK(jq_run(s, &op) == 0, "get: %s", op.err);
        jq_op_clear(&op);
        op.kind = JQ_COUNTS, op.now = 9500;
        FK_CHECK(jq_run(s, &op) == 0, "counts due: %s", op.err);
        jq_op_clear(&op);
    }
    jq_free(s);
    // Also trace strict_lease prepared statements.
    copy_fixture();
    s = jq_new_ex(work, "q", 100, 0, 1);
    {
        jq_op_t op = sc[2].op;
        FK_CHECK(jq_run(s, &op) == 0, "strict open: %s", op.err);
        jq_op_clear(&op);
        sqlite3_trace_v2(jq_db(s), SQLITE_TRACE_STMT, on_trace, NULL);
        op = sc[2].op;
        op.now = 99500;
        FK_CHECK(jq_run(s, &op) == 0, "strict lease: %s", op.err);
        jq_op_clear(&op);
        op = sc[4].op;
        FK_CHECK(jq_run(s, &op) == 0, "strict extend: %s", op.err);
        op = sc[5].op;
        FK_CHECK(jq_run(s, &op) == 0, "strict fail: %s", op.err);
        op = sc[3].op;
        FK_CHECK(jq_run(s, &op) == 0, "strict complete: %s", op.err);
        op = sc[10].op;
        FK_CHECK(jq_run(s, &op) == 0, "strict release: %s", op.err);
    }
    jq_free(s);
    FK_CHECK(sqlite3_open(work, &db) == SQLITE_OK && ntraced >= 16, "traced %d statements", ntraced);
    for (i = 0; i < ntraced; i++) {
        char q[480];
        sqlite3_stmt* st = NULL;
        snprintf(q, sizeof q, "EXPLAIN QUERY PLAN %s", traced[i]);
        FK_CHECK(sqlite3_prepare_v2(db, q, -1, &st, NULL) == SQLITE_OK, "plan %s", traced[i]);
        while (sqlite3_step(st) == SQLITE_ROW) {
            const char* d = (const char*)sqlite3_column_text(st, 3);
            FK_CHECK(strncmp(d, "SCAN dyn_jobs_v1", 16) && strncmp(d, "SCAN dyn_jobs_repeat_v1", 23), "full scan (%s) in: %s",
                d, traced[i]);
            FK_CHECK(!strstr(traced[i], "LIMIT") || !strstr(d, "TEMP B-TREE"), "sort (%s) in: %s", d, traced[i]);
        }
        sqlite3_finalize(st);
    }
    sqlite3_close(db);
}

static void test_bulk_strict_and_coherence(void)
{
    jq_store_t *s, *s2;
    jq_op_t op;
    jq_item_t items[4];
    int64_t ids[4];
    int at, status;
    char *before, *after, *got;

    fk_case = "bulk+strict+coherence";
    rm_db(work);
    s = jq_new_ex(work, "q", 100, 0, 1);
    s2 = jq_new_ex(work, "q", 100, 0, 1);

    // Warm fast-read cache on s, mutate on s2, verify instant PRAGMA data_version invalidation.
    memset(&op, 0, sizeof op);
    op.kind = JQ_COUNTS, op.now = 1000;
    FK_CHECK(jq_run(s, &op) == 0 && op.counts[JQ_READY] == 0, "warm counts");
    memset(&op, 0, sizeof op);
    op.kind = JQ_LEASE, op.now = 1000, op.limit = 5, op.lease_ms = 500, op.want_next = 1;
    FK_CHECK(jq_run(s, &op) == 0 && op.nrows == 0 && op.next_in == -1, "warm empty lease");
    memset(&op, 0, sizeof op);
    op.kind = JQ_COUNTS, op.now = 1000;
    FK_CHECK(jq_try_fast_read(s, &op) == 1 && op.counts[JQ_READY] == 0, "fast_read counts hit");
    memset(&op, 0, sizeof op);
    op.kind = JQ_LEASE, op.now = 1000, op.limit = 5, op.lease_ms = 500, op.want_next = 1;
    FK_CHECK(jq_try_fast_read(s, &op) == 1 && op.nrows == 0 && op.next_in == -1, "fast_read empty lease hit");

    // Bulk add on s2 (4 items, item[2] duplicates item[0]'s key).
    memset(items, 0, sizeof items);
    items[0].data = "p0", items[0].data_len = 2, items[0].key = "k0", items[0].key_len = 2, items[0].max_attempts = 2;
    items[1].data = "\x00\x01\xff", items[1].data_len = 3, items[1].binary = 1, items[1].priority = 5, items[1].max_attempts = 2;
    items[2].data = "dup", items[2].data_len = 3, items[2].key = "k0", items[2].key_len = 2, items[2].max_attempts = 2;
    items[3].data = "del", items[3].data_len = 3, items[3].delay_ms = 5000, items[3].max_attempts = 2;
    memset(&op, 0, sizeof op);
    op.kind = JQ_ADD_MANY, op.now = 1000, op.items = items, op.nitems = 4, op.max_attempts = 2;
    FK_CHECK(jq_run(s2, &op) == 0 && op.added == 1, "addMany: %s", op.err);
    FK_CHECK(op.item_res[0].added == 1 && op.item_res[1].added == 1 && op.item_res[2].added == 0
            && op.item_res[2].id == op.item_res[0].id && op.item_res[3].added == 1,
        "addMany results");
    ids[0] = op.item_res[0].id;
    ids[1] = op.item_res[1].id;
    ids[2] = op.item_res[3].id;
    ids[3] = 999999;
    jq_op_clear(&op);

    // s MUST immediately see cache miss via PRAGMA data_version!
    memset(&op, 0, sizeof op);
    op.kind = JQ_COUNTS, op.now = 1000;
    FK_CHECK(jq_try_fast_read(s, &op) == 0, "fast_read invalidated after external write");
    FK_CHECK(jq_run(s, &op) == 0 && op.counts[JQ_READY] == 2 && op.counts[JQ_DELAYED] == 1, "coherence counts");

    // getMany snapshot across valid + missing IDs.
    memset(items, 0, sizeof items);
    items[0].id = ids[0], items[1].id = ids[1], items[2].id = ids[2], items[3].id = ids[3];
    memset(&op, 0, sizeof op);
    op.kind = JQ_GET_MANY, op.now = 1000, op.items = items, op.nitems = 4;
    FK_CHECK(jq_run(s, &op) == 0 && op.nrows == 4, "getMany");
    FK_CHECK(op.rows[0].id == ids[0] && op.rows[1].binary == 1 && op.rows[2].state == JQ_DELAYED && op.rows[3].id == 0,
        "getMany fields");
    jq_op_clear(&op);

    // Strict lease expiry fencing at t=1500 (leased at 1000 with lease_ms=500 -> expires at 1500).
    memset(&op, 0, sizeof op);
    op.kind = JQ_LEASE, op.now = 1000, op.limit = 2, op.lease_ms = 500;
    FK_CHECK(jq_run(s, &op) == 0 && op.nrows == 2, "strict lease 2");
    {
        int64_t jid = op.rows[0].id, jtok = op.rows[0].token;
        int64_t jtok2 = op.rows[1].token;
        jq_op_clear(&op);

        memset(&op, 0, sizeof op);
        op.kind = JQ_EXTEND, op.now = 1500, op.id = jid, op.token = jtok, op.lease_ms = 500;
        FK_CHECK(jq_run(s, &op) == 0 && op.result == 0, "strict expired extend refused");
        memset(&op, 0, sizeof op);
        op.kind = JQ_COMPLETE, op.now = 1500, op.id = jid, op.token = jtok;
        FK_CHECK(jq_run(s, &op) == 0 && op.result == 0, "strict expired complete refused");
        memset(&op, 0, sizeof op);
        op.kind = JQ_FAIL, op.now = 1500, op.id = jid, op.token = jtok;
        FK_CHECK(jq_run(s, &op) == 0 && op.result == JQ_FAIL_STALE, "strict expired fail refused");
        memset(&op, 0, sizeof op);
        op.kind = JQ_RELEASE, op.now = 1500, op.id = jid, op.token = jtok;
        FK_CHECK(jq_run(s, &op) == 0 && op.result == 0, "strict expired release refused");

        // Re-lease at t=1500: both jobs rotate tokens and bump attempts to 2.
        memset(&op, 0, sizeof op);
        op.kind = JQ_LEASE, op.now = 1500, op.limit = 2, op.lease_ms = 1000;
        FK_CHECK(jq_run(s, &op) == 0 && op.nrows == 2 && op.rows[0].token > jtok && op.rows[1].token > jtok2,
            "strict re-lease rotated tokens");
        memset(items, 0, sizeof items);
        items[0].id = op.rows[0].id, items[0].token = op.rows[0].token, items[0].no_retry = 1;
        items[1].id = op.rows[1].id, items[1].token = op.rows[1].token;
        jq_op_clear(&op);

        // failMany -> dead, retryDead -> waiting, completeMany, removeMany.
        memset(&op, 0, sizeof op);
        op.kind = JQ_FAIL_MANY, op.now = 1600, op.items = items, op.nitems = 1;
        FK_CHECK(jq_run(s, &op) == 0 && op.item_res[0].result == JQ_FAIL_DEAD, "failMany dead");
        jq_op_clear(&op);
        memset(&op, 0, sizeof op);
        op.kind = JQ_RETRY_DEAD, op.now = 1600, op.limit = 10;
        FK_CHECK(jq_run(s, &op) == 0 && op.result == 1, "retryDead 1");
        memset(&op, 0, sizeof op);
        op.kind = JQ_COMPLETE_MANY, op.now = 1600, op.items = &items[1], op.nitems = 1;
        FK_CHECK(jq_run(s, &op) == 0 && op.item_res[0].result == 1, "completeMany 1");
        jq_op_clear(&op);
    }

    // verify + checkpoint
    memset(&op, 0, sizeof op);
    op.kind = JQ_VERIFY;
    FK_CHECK(jq_run(s, &op) == 0 && op.verify_ok == 1, "verify ok: %s", op.verify_detail);
    memset(&op, 0, sizeof op);
    op.kind = JQ_CHECKPOINT, op.ckpt_mode = JQ_CKPT_TRUNCATE;
    FK_CHECK(jq_run(s, &op) == 0 && op.ckpt_log >= 0, "checkpoint: %s", op.err);

    // SQL schema invariants: 8 KiB page size and CHECK constraints reject corrupt inserts.
    {
        sqlite3_stmt* ps = NULL;
        int pg = 0;
        FK_CHECK(sqlite3_prepare_v2(jq_db(s), "PRAGMA page_size", -1, &ps, NULL) == SQLITE_OK
                && sqlite3_step(ps) == SQLITE_ROW,
            "page_size pragma");
        pg = sqlite3_column_int(ps, 0);
        sqlite3_finalize(ps);
        FK_CHECK(pg == 8192, "expected 8192 page_size, got %d", pg);
        FK_CHECK(sqlite3_exec(jq_db(s),
                     "INSERT INTO dyn_jobs_v1(queue,state,priority,at,seq,attempts,max_attempts,payload)"
                     " VALUES('',0,0,0,0,0,1,'x')",
                     NULL, NULL, NULL)
                == SQLITE_CONSTRAINT,
            "empty queue rejected by CHECK");
        FK_CHECK(sqlite3_exec(jq_db(s),
                     "INSERT INTO dyn_jobs_v1(queue,state,priority,at,seq,attempts,max_attempts,payload)"
                     " VALUES('q',0,0,0,-1,0,1,'x')",
                     NULL, NULL, NULL)
                == SQLITE_CONSTRAINT,
            "negative seq rejected by CHECK");
        FK_CHECK(sqlite3_exec(jq_db(s),
                     "INSERT INTO dyn_jobs_v1(queue,state,priority,at,seq,attempts,max_attempts,payload)"
                     " VALUES('q',0,0,0,0,-1,1,'x')",
                     NULL, NULL, NULL)
                == SQLITE_CONSTRAINT,
            "negative attempts rejected by CHECK");
        FK_CHECK(sqlite3_exec(jq_db(s),
                     "INSERT INTO dyn_jobs_v1(queue,state,priority,at,seq,attempts,max_attempts,payload)"
                     " VALUES('q',0,0,0,0,0,0,'x')",
                     NULL, NULL, NULL)
                == SQLITE_CONSTRAINT,
            "zero max_attempts rejected by CHECK");
        FK_CHECK(sqlite3_exec(jq_db(s),
                     "INSERT INTO dyn_jobs_repeat_v1(queue,name,every,expr,tz,due,wake,priority,max_attempts,payload)"
                     " VALUES('q','',100,'@every 100ms','UTC',0,0,0,1,'x')",
                     NULL, NULL, NULL)
                == SQLITE_CONSTRAINT,
            "empty repeat name rejected by CHECK");
    }

    jq_free(s);
    jq_free(s2);

    // Legacy DB compatibility: pre-existing non-partial dyn_jobs_v1_at and 4096 page_size must open & run cleanly.
    fk_case = "legacy schema compat";
    rm_db(work);
    {
        sqlite3* ldb = NULL;
        FK_CHECK(sqlite3_open(work, &ldb) == SQLITE_OK, "legacy open");
        sql(ldb,
            "PRAGMA journal_mode=WAL;"
            "CREATE TABLE dyn_jobs_v1(id INTEGER PRIMARY KEY AUTOINCREMENT,queue TEXT NOT NULL,"
            "state INTEGER NOT NULL CHECK(state BETWEEN 0 AND 3),priority INTEGER NOT NULL,at INTEGER NOT NULL,"
            "seq INTEGER NOT NULL,attempts INTEGER NOT NULL,max_attempts INTEGER NOT NULL,key TEXT,payload ANY NOT NULL,"
            "error TEXT) STRICT;"
            "CREATE INDEX dyn_jobs_v1_ready ON dyn_jobs_v1(queue,priority DESC,id) WHERE state=0;"
            "CREATE INDEX dyn_jobs_v1_at ON dyn_jobs_v1(queue,state,at);"
            "CREATE INDEX dyn_jobs_v1_dead ON dyn_jobs_v1(queue,id) WHERE state=3;"
            "CREATE UNIQUE INDEX dyn_jobs_v1_key ON dyn_jobs_v1(queue,key) WHERE key IS NOT NULL;"
            "CREATE TABLE dyn_jobs_repeat_v1(queue TEXT NOT NULL,name TEXT NOT NULL,every INTEGER NOT NULL,"
            "expr TEXT NOT NULL,tz TEXT NOT NULL,due INTEGER NOT NULL,wake INTEGER NOT NULL,priority INTEGER NOT NULL,"
            "max_attempts INTEGER NOT NULL,payload ANY NOT NULL,PRIMARY KEY(queue,name)) STRICT;"
            "CREATE INDEX dyn_jobs_repeat_v1_wake ON dyn_jobs_repeat_v1(queue,wake);"
            "INSERT INTO dyn_jobs_v1(queue,state,priority,at,seq,attempts,max_attempts,payload)"
            " VALUES('q',1,0,1000,0,0,3,'legacy');");
        sqlite3_close(ldb);
        s = jq_new(work, "q", 100, 0);
        memset(&op, 0, sizeof op);
        op.kind = JQ_LEASE, op.now = 2000, op.limit = 5, op.lease_ms = 500;
        FK_CHECK(jq_run(s, &op) == 0 && op.nrows == 1 && !memcmp(op.rows[0].payload, "legacy", 6),
            "legacy promote+lease: %s", op.err);
        jq_op_clear(&op);
        memset(&op, 0, sizeof op);
        op.kind = JQ_VERIFY;
        FK_CHECK(jq_run(s, &op) == 0 && op.verify_ok == 1, "legacy verify");
        jq_free(s);
    }

    // SIGKILL atomicity on 4-item JQ_ADD_MANY: DB must always be 100% before or 100% after.
    fk_case = "kill addMany";
    copy_fixture();
    before = dump(work);
    memset(items, 0, sizeof items);
    for (at = 0; at < 4; at++) {
        items[at].data = "bulk";
        items[at].data_len = 4;
        items[at].max_attempts = 3;
    }
    s = open_work(100);
    memset(&op, 0, sizeof op);
    op.kind = JQ_ADD_MANY, op.now = 5000, op.items = items, op.nitems = 4, op.max_attempts = 3;
    FK_CHECK(jq_run(s, &op) == 0, "addMany ref: %s", op.err);
    jq_op_clear(&op);
    jq_free(s);
    after = dump(work);
    FK_CHECK(strcmp(before, after) != 0, "addMany changed db");
    for (at = 1;; at++) {
        pid_t pid;
        copy_fixture();
        pid = fork();
        if (pid == 0) {
            jq_store_t* c = open_work(100);
            jq_op_t cop;
            memset(&cop, 0, sizeof cop);
            cop.kind = JQ_ADD_MANY, cop.now = 5000, cop.items = items, cop.nitems = 4, cop.max_attempts = 3;
            kill_at = at;
            sqlite3_commit_hook(jq_db(c), on_commit, NULL);
            sqlite3_update_hook(jq_db(c), on_update, NULL);
            if (jq_run(c, &cop))
                _exit(2);
            _exit(0);
        }
        FK_CHECK(pid > 0 && waitpid(pid, &status, 0) == pid, "fork");
        got = dump(work);
        if (WIFEXITED(status)) {
            FK_CHECK(WEXITSTATUS(status) == 0 && !strcmp(got, after), "addMany clean differs");
            sqlite3_free(got);
            break;
        }
        FK_CHECK(WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL && !strcmp(got, before),
            "addMany killed at %d left partial change", at);
        sqlite3_free(got);
    }
    FK_CHECK(at >= 5, "addMany kill points: %d", at - 1);

    // OOM sweep on JQ_ADD_MANY.
    fk_case = "oom addMany";
    for (long oom = 0;; oom++) {
        jq_op_t cop, check;
        int rc, hit;
        copy_fixture();
        s = open_work(100);
        memset(&cop, 0, sizeof cop);
        cop.kind = JQ_ADD_MANY, cop.now = 5000, cop.items = items, cop.nitems = 4, cop.max_attempts = 3;
        oom_seen = 0;
        oom_at = oom;
        rc = jq_run(s, &cop);
        hit = oom_seen > oom_at;
        oom_at = -1;
        got = dump(work);
        FK_CHECK(!strcmp(got, rc ? before : after), "addMany oom %ld left partial change", oom);
        sqlite3_free(got);
        jq_op_clear(&cop);
        memset(&check, 0, sizeof check);
        check.kind = JQ_COUNTS, check.now = 0;
        FK_CHECK(jq_run(s, &check) == 0, "store unusable after addMany oom %ld", oom);
        jq_free(s);
        if (!hit)
            break;
    }
    sqlite3_free(before);
    sqlite3_free(after);
}

static void test_hostile(void)
{
    static const char* const triggers[] = {
        "CREATE TRIGGER t AFTER DELETE ON dyn_jobs_v1 BEGIN SELECT RAISE(ABORT,'no'); END",
        "CREATE TRIGGER t AFTER DELETE ON dyn_jobs_v1 BEGIN SELECT RAISE(ROLLBACK,'no'); END",
    };
    scen_t sc[NSCEN];
    jq_store_t* s;
    jq_op_t op;
    sqlite3* db = NULL;
    FILE* f;
    int i;
    scenarios(sc);
    fk_case = "hostile";
    for (i = 0; i < 2; i++) {
        char *before, *got;
        copy_fixture();
        FK_CHECK(sqlite3_open(work, &db) == SQLITE_OK, "open");
        sql(db, triggers[i]);
        sqlite3_close(db);
        before = dump(work);
        s = open_work(100);
        op = sc[3].op;
        FK_CHECK(jq_run(s, &op) != 0 && strstr(op.err, "no"), "trigger %d: %s", i, op.err);
        got = dump(work);
        FK_CHECK(!strcmp(got, before), "trigger %d left a change", i);
        op = sc[4].op;
        FK_CHECK(jq_run(s, &op) == 0 && op.result == 1, "store unusable after trigger %d: %s", i, op.err);
        jq_free(s);
        sqlite3_free(before);
        sqlite3_free(got);
    }
    rm_db(work);
    FK_CHECK(sqlite3_open(work, &db) == SQLITE_OK, "open");
    sql(db, "CREATE TABLE dyn_jobs_v1(x)");
    sqlite3_close(db);
    s = jq_new(work, "q", 100, 0);
    for (i = 0; i < 2; i++) {
        op = sc[0].op;
        FK_CHECK(jq_run(s, &op) != 0 && strstr(op.err, "open"), "foreign table: %s", op.err);
    }
    jq_free(s);
    rm_db(work);
    f = fopen(work, "wb");
    for (i = 0; f && i < 1000; i++)
        fputs("not a database ", f);
    if (f)
        fclose(f);
    s = jq_new(work, "q", 100, 0);
    op = sc[0].op;
    FK_CHECK(jq_run(s, &op) != 0 && strstr(op.err, "not a database"), "junk file: %s", op.err);
    jq_free(s);
}

static void test_backoff(void)
{
    fk_rng_t r = fk_stream("backoff");
    unsigned long i;
    fk_case = "backoff";
    FK_CHECK(jq_backoff_ms(1, 1000, 3600000, 0, 9) == 1000 && jq_backoff_ms(4, 1000, 3600000, 0, 9) == 8000, "doubling");
    FK_CHECK(jq_backoff_ms(1000, 1000, 3600000, 0, 9) == 3600000, "cap");
    FK_CHECK(jq_backoff_ms(1000, INT64_MAX - 1, INT64_MAX, 0, 0) == INT64_MAX, "saturation");
    FK_CHECK(jq_backoff_ms(5, 0, 100, 1, 3) == 0 && jq_backoff_ms(5, 100, 0, 1, 3) == 0, "zero");
    FK_CHECK(jq_backoff_ms(1, 500, 100, 0, 0) == 100, "base above max");
    FK_CHECK(jq_backoff_ms(1, 1000, 1000, 1, 1000) == 0 && jq_backoff_ms(1, 1000, 1000, 1, 1001) == 1000, "full jitter range");
    FK_CHECK(jq_backoff_ms(1, 1000, 1000, 0.5, 500) == 500 && jq_backoff_ms(1, 1000, 1000, 0.5, 501) == 1000, "half jitter range");
    for (i = 0; i < fk_iters(100000); i++) {
        int64_t attempt = 1 + fk_below(&r, 70), base = fk_below(&r, 2) ? (int64_t)fk_below(&r, 100000) : (int64_t)(fk_next(&r) >> 1);
        int64_t max = fk_below(&r, 2) ? (int64_t)fk_below(&r, 100000000) : (int64_t)(fk_next(&r) >> 1);
        double jitter = (double)fk_below(&r, 101) / 100;
        int64_t d = base < max ? base : max, k, got;
        for (k = 1; k < attempt; k++)
            if (__builtin_mul_overflow(d, (int64_t)2, &d) || d > max)
                d = max;
        if (base <= 0 || max <= 0)
            d = 0;
        got = jq_backoff_ms(attempt, base, max, jitter, fk_next(&r));
        FK_CHECK(got >= 0 && got <= d && (double)got >= (double)d * (1 - jitter) - 1024, "backoff %lld outside %lld * %g",
            (long long)got, (long long)d, jitter);
        FK_CHECK(jq_backoff_ms(attempt, base, max, 0, fk_next(&r)) == d, "exact backoff");
    }
}

static void test_model(void)
{
    fk_rng_t r = fk_stream("model");
    uint8_t in[600];
    unsigned long i;
    fk_case = "model";
    for (i = 0; i < fk_iters(600); i++) {
        size_t n = fk_below(&r, sizeof in + 1);
        fk_bytes(&r, in, n);
        LLVMFuzzerTestOneInput(in, n);
    }
}

int main(void)
{
    sqlite3_mem_methods m;
    fk_init("test_jobqk");
    sqlite3_config(SQLITE_CONFIG_GETMALLOC, &real_mem);
    m = real_mem;
    m.xMalloc = t_xmalloc;
    m.xRealloc = t_xrealloc;
    sqlite3_config(SQLITE_CONFIG_MALLOC, &m);
    sqlite3_config(SQLITE_CONFIG_LOOKASIDE, 0, 0);
    mkdir(".obj", 0755);
    snprintf(dir, sizeof dir, ".obj/jobqk-XXXXXX");
    if (!mkdtemp(dir)) {
        perror("mkdtemp");
        return 1;
    }
    snprintf(fixture, sizeof fixture, "%s/fixture.db", dir);
    snprintf(work, sizeof work, "%s/work.db", dir);
    build_fixture();
    test_backoff();
    test_model();
    test_plans();
    test_bulk_strict_and_coherence();
    test_kill();
    test_oom();
    test_full_and_busy();
    test_open_retry();
    test_processes();
    test_repeat_processes();
    test_repeat_rules();
    test_queue_isolation();
    test_hostile();
    rm_db(fixture);
    rm_db(work);
    rmdir(dir);
    return fk_done("test_jobqk");
}
