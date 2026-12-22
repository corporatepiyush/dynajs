// covers: c:src/modules/sql/sql-module.c -- dyna:sql under a one-shot interrupt and failing allocations (dyn-isweep.h).
// Usage: test_sql_isweep (ISWEEP_ONLY, OOM_POINTS, OOM_N, OOM_VERBOSE); run from the repo root.
#define ISWEEP_OOM_ONCE oom_once
#include "../lib/dyn-isweep.h"
#include "../lib/dyn-oomrt.h"

#include <limits.h>
#include <signal.h>
#include <unistd.h>

#define SQ                                                                                                         \
    "const S = await import('dyna:sql');\n"                                                                        \
    "const { select, insertInto, update, deleteFrom, id, val, op, and, or, not, fn, exists, alias, unsafeRaw } = S;\n" \
    "const same = (q, d, n) => { const r = q.compile(d); if (r.params.length !== n) leak(r.params.length + \" \" + r.sql); };\n" \
    "const bad = (f, E) => { try { f(); leak('no throw'); } catch (e) { if (!(e instanceof E)) leak(e); } };\n"

static const char* const cases[][2] = {
    { "select with every clause", SQ
        "const q = select('a', alias(fn('count', id('*')), 'n'), id('t', '*')).distinct().from(alias('t', 'x')).join('u', op(id('u', 'k'), '=', id('x', 'k')))\n"
        "  .leftJoin('v', op('z', '=', 1)).where(op('a', 'in', [1, 'b', new Uint8Array(3)])).where(op('b', 'is', null)).where(or(not(exists(select(val(1)))), and(op('c', '>', 2n))))\n"
        "  .groupBy('a', 'b').groupBy('c').having(op(fn('max', 'q'), '<', 3)).orderBy('a').orderBy('b', 'desc').limit(1).offset(2);\n"
        "same(q, 'postgres', 10); same(q, 'sqlite', 10); same(q, 'mysql', 10); ok(); ok();\n" },
    { "insert, update, delete", SQ
        "const i = insertInto(id('s', 't')).values([{ a: 1, b: 'x' }, { b: new Uint8Array(2), a: op('n', '+', 1) }]).returning('a');\n"
        "same(i, 'postgres', 4); same(i, 'sqlite', 4);\n"
        "const u = update('t').set({ a: 1 }).set({ b: select('c').from('d') }).where(op('id', '=', 1)).returning();\n"
        "same(u, 'postgres', 2); same(u.allRows(), 'sqlite', 2);\n"
        "const d = deleteFrom('t').where(op('a', 'not in', [])).returning('a', 'b'); same(d, 'sqlite', 0); same(deleteFrom('t').allRows(), 'mysql', 0); ok(); ok();\n" },
    { "raw, getters and proxies", SQ
        "const row = { get a() { return 's'; }, b: 2 };\n"
        "same(insertInto('t').values(new Proxy(row, {})), 'sqlite', 2);\n"
        "const r = unsafeRaw`x = ${1} AND y IN (${'two'}, ${id('c')}) ${unsafeRaw('z')}`;\n"
        "same(select().from('t').where(r).orderBy(unsafeRaw('1')), 'postgres', 2);\n"
        "same(select().from('t').where(op('a', 'in', new Proxy([1, 2], {}))), 'mysql', 2); ok(); ok();\n" },
    { "errors", SQ
        "bad(() => op('a', '=', {}), TypeError); bad(() => op('a', 'nope', 1), TypeError); bad(() => op('a', 'in', 1), TypeError);\n"
        "bad(() => insertInto('t').values([{ a: 1 }, { b: 1 }]), TypeError); bad(() => select().limit(-1), RangeError);\n"
        "bad(() => update('t').set({ a: 1 }).compile('sqlite'), TypeError); bad(() => select('').compile('sqlite'), TypeError);\n"
        "bad(() => select('x'.repeat(70)).compile('postgres'), RangeError); bad(() => select().compile('db2'), TypeError);\n"
        "const boom = new Error('boom'); bad(() => insertInto('t').values({ get a() { throw boom; } }), Error); ok(); ok();\n" },
};

static int oom_fails, oom_runs;

static int oom_once(const char* src, long n, long* used)
{
    JSRuntime* rt = oomrt_new();
    JSContext* ctx;
    JSValue v, g;
    int rc;
    memset(&isw, 0, sizeof(isw));
    js_std_set_worker_new_context_func(isweep_new_ctx);
    js_std_init_handlers(rt);
    ctx = isweep_new_ctx(rt);
    if (!ctx)
        return 3;
    JS_SetModuleLoaderFunc2(rt, NULL, js_module_loader, js_module_check_attributes, NULL);
    js_std_add_helpers(ctx, 0, NULL);
    g = JS_GetGlobalObject(ctx);
    JS_SetPropertyStr(ctx, g, "__isweep_leak", JS_NewCFunction(ctx, isweep_leak, "__isweep_leak", 1));
    JS_SetPropertyStr(ctx, g, "__isweep_ok", JS_NewCFunction(ctx, isweep_ok, "__isweep_ok", 0));
    JS_FreeValue(ctx, g);
    JS_SetHostPromiseRejectionTracker(rt, isweep_tracker, NULL);
    oomrt_fail_at = n ? n : LONG_MAX;
    v = JS_Eval(ctx, src, strlen(src), "<oomsweep>", JS_EVAL_TYPE_MODULE);
    v = js_std_await(ctx, v);
    rc = JS_IsException(v) ? 1 : 0;
    JS_FreeValue(ctx, v);
    if (rc)
        JS_FreeValue(ctx, JS_GetException(ctx));
    else if (js_std_loop(ctx))
        rc = 1;
    else if (JS_HasException(ctx))
        rc = 2;
    if (rc && getenv("OOM_VERBOSE")) {
        JSValue e = JS_GetException(ctx);
        const char* s = JS_ToCString(ctx, e);
        fprintf(stderr, "oom N=%ld rc=%d pending: %s\n", n, rc, s ? s : "?");
        if (s)
            JS_FreeCString(ctx, s);
        else
            JS_FreeValue(ctx, JS_GetException(ctx));
        JS_Throw(ctx, e);
    }
    if (used)
        *used = LONG_MAX - oomrt_fail_at;
    oomrt_fail_at = 0;
    if (JS_HasException(ctx))
        JS_FreeValue(ctx, JS_GetException(ctx));
    js_std_free_handlers(rt);
    JS_FreeContext(ctx);
    JS_SetExitTeardown(rt, 1);
    JS_FreeRuntime(rt);
    return rc;
}

static void oom_case(const char* name, const char* body)
{
    const char* only = getenv("ISWEEP_ONLY");
    long points = getenv("OOM_POINTS") ? atol(getenv("OOM_POINTS")) : 200, total = 0, step, n, stale = 0, crash = 0, ran = 0, failed = 0;
    size_t len = strlen(ISWEEP_PRE) + strlen(body) + 1;
    char* src;
    long firstbad = 0;
    int rc;
    if (only && !strstr(name, only))
        return;
    double c0;
    if (isweep_shard_skip())
        return;
    if (isweep_case_cached("o", name, body, 0))
        return;
    c0 = isweep_now_ms();
    src = malloc(len);
    if (!src)
        return;
    snprintf(src, len, "%s%s", ISWEEP_PRE, body);
    if (getenv("OOM_N")) {
        rc = isweep_oom_once(src, atol(getenv("OOM_N")), &total);
        printf("  oom [%s] N=%s rc=%d\n", name, getenv("OOM_N"), rc);
        free(src);
        return;
    }
    if (!getenv("ISWEEP_NOFORK") && isweep_write_src(src) != 0) {
        printf("  FAIL: [oom %s] cannot write %s\n", name, ISWEEP_SRC);
        oom_fails++;
        free(src);
        return;
    }
    rc = isweep_oom_run(src, 0, &total);
    if (rc != 0 || total <= 0) {
        printf("  FAIL: [oom %s] control run rc=%d allocations=%ld\n", name, rc, total);
        oom_fails++;
        free(src);
        isweep_timeline(ISWEEP_PROG, name, "oom fail", isweep_now_ms() - c0);
        return;
    }
    step = points > 0 && total > points ? total / points : 1;
    for (n = 1; n <= total; n += step) {
        rc = isweep_oom_run(src, n, NULL);
        oom_runs++;
        ran++;
        if (rc == 1)
            failed++;
        else if (rc == 2 || rc >= 3) {
            if (!firstbad)
                firstbad = n;
            if (rc == 2)
                stale++;
            else
                crash++;
            if (getenv("OOM_VERBOSE"))
                printf("  bad N=%ld rc=%d\n", n, rc);
            if (getenv("OOM_STOP"))
                break;
        }
    }
    free(src);
    if (stale || crash) {
        oom_fails++;
        printf("  FAIL: [oom %s] %ld runs over %ld allocations: %ld crashed, %ld left an exception pending (first N=%ld)\n", name, ran, total, crash, stale, firstbad);
    } else {
        printf("  ok: [oom %s] %ld runs over %ld allocations (step %ld), %ld failed cleanly\n", name, ran, total, step, failed);
    }
    if (stale || crash)
        isweep_case_done(0, "%ld crashed, %ld left an exception pending", crash, stale);
    else
        isweep_case_done(1, "%ld runs over %ld allocations (step %ld), %ld failed cleanly", ran, total, step, failed);
    isweep_timeline(ISWEEP_PROG, name, stale || crash ? "oom fail" : "oom ok", isweep_now_ms() - c0);
    fflush(stdout);
}

int main(int argc, char** argv)
{
    size_t i;
    long max_n = getenv("ISWEEP_MAX") ? atol(getenv("ISWEEP_MAX")) : 20000;
    int rc;
    rc = isweep_enter(argc, argv);
    if (rc != ISWEEP_PARENT)
        return rc;
    alarm(1200);
    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
        isweep_case(cases[i][0], cases[i][1], max_n);
    if (!getenv("ISWEEP_NO_OOM"))
        for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
            oom_case(cases[i][0], cases[i][1]);
    isweep_leave_workdir();
    rc = isweep_report("sql_isweep");
    printf("sql_isweep oom: %d runs, %d failed\n", oom_runs, oom_fails);
    return rc || oom_fails ? 1 : 0;
}
