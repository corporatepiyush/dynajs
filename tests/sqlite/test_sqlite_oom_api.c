// covers: c:src/modules/sqlite/sqlite-exec.c -- a failed copy of the SQL text does not leak the prepared statement
// sqlite-exec.c is built with malloc, sqlite3_prepare_v2 and sqlite3_finalize renamed to the sq_t_ functions below.
#include "../lib/dyn-oomat.h"

#include <sqlite3.h>
#include <stdlib.h>
#include <unistd.h>

void* sq_t_malloc(size_t n);
int sq_t_prepare(sqlite3* db, const char* sql, int n, sqlite3_stmt** st, const char** tail);
int sq_t_finalize(sqlite3_stmt* st);

static long sq_live;
static size_t sq_fail_size;
static long sq_refused;

void* sq_t_malloc(size_t n)
{
    if (sq_fail_size && n == sq_fail_size) {
        sq_fail_size = 0;
        sq_refused++;
        return NULL;
    }
    return malloc(n);
}

int sq_t_prepare(sqlite3* db, const char* sql, int n, sqlite3_stmt** st, const char** tail)
{
    int rc = sqlite3_prepare_v2(db, sql, n, st, tail);
    if (*st)
        sq_live++;
    return rc;
}

int sq_t_finalize(sqlite3_stmt* st)
{
    if (st)
        sq_live--;
    return sqlite3_finalize(st);
}

static JSValue js_fail_size(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    int32_t n = 0;
    (void)this_val;
    if (argc > 0 && JS_ToInt32(ctx, &n, argv[0]))
        return JS_EXCEPTION;
    sq_fail_size = (size_t)n;
    return JS_UNDEFINED;
}

static JSValue js_live(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    (void)argc;
    (void)argv;
    return JS_NewInt64(ctx, sq_live);
}

static JSValue js_refused(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)this_val;
    (void)argc;
    (void)argv;
    return JS_NewInt64(ctx, sq_refused);
}

static const char* const script =
    "const S = await import('dyna:sqlite');\n"
    "const db = new S.SQLite(':memory:');\n"
    "db.exec('create table t(a, b)');\n"
    "const bad = []; let calls = 0;\n"
    "for (let i = 0; i < 20; i++) {\n"
    "    for (const [how, sql, params] of [['query', 'select a, b from t where a = ' + (1000000 + i)],\n"
    "        ['exec', 'insert into t values (?, ?) /* ' + (1000000 + i) + ' */', [i, 'x']]]) {\n"
    "        const before = __live();\n"
    "        let threw = false;\n"
    "        __failSize(sql.length + 1);\n"
    "        try { db[how](sql, params); } catch { threw = true; }\n"
    "        __failSize(0);\n"
    "        calls++;\n"
    "        if (!threw) bad.push(how + ' did not throw');\n"
    "        if (__live() !== before) bad.push(how + ' left ' + (__live() - before) + ' statement(s)');\n"
    "        db[how](sql, params);\n"
    "    }\n"
    "}\n"
    "db.close();\n"
    "globalThis.__report = (__refused() === calls && !bad.length ? 'ok' : 'FAIL') + ' refused=' + __refused() + '/' + calls + ' '\n"
    "    + bad.slice(0, 4).join('; ');\n";

int main(void)
{
    static const oomat_fn_t extra[] = { { "__failSize", js_fail_size }, { "__live", js_live }, { "__refused", js_refused } };
    alarm(900);
    return oomat_run("sqlite key allocation failure", script, extra, 3);
}
