// covers: c:src/modules/docdb/docdb-module.c -- dyna:docdb errors and DocDBError registration under a one-shot interrupt and failing allocations
// Two sweeps per case (tests/args/test_args_isweep.c is the template):
//  interrupt: tests/lib/dyn-isweep.h fires the interrupt once at poll N for every N.
//  oom:       tests/lib/dyn-oomrt.h refuses allocation N once, for every N ("every point" cases); a run must end without a crash and with no
//             exception left pending, and calls leak('unsound') when a DocDBError that did arrive lacks its prototype or a field.
// "shared" and "keep" hold the error shapes alive, so a prototype change has to clone the shape, which can fail.
// Under a refused allocation any leak() call but a caught out-of-memory error fails the run, so a wrong success cannot hide a later one.
// Usage: test_docdb_isweep (ISWEEP_ONLY=<substring>, ISWEEP_VERBOSE=1, OOM_POINTS=<n>, OOM_VERBOSE=1, OOM_N=<n>); run from the repo root.
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <unistd.h>

#include "dynajs.h"

#define ISWEEP_OOM_ONCE oom_once
#include "../lib/dyn-isweep.h"
#include "../lib/dyn-oomrt.h"

#define DM "const gp = Object.getPrototypeOf; const own = Object.hasOwn; const D = await import('dyna:docdb');\n"

#define SOUND "const sound = (f) => { let good = false; try { good = f(); } catch (x) {} if (!good) leak('unsound'); };\n"

#define WHOLE "const whole = (e, P) => gp(e) === P && own(e, 'message') && own(e, 'code') && typeof e.code === 'number' && own(e, 'codeName') && typeof e.codeName === 'string';\n"

static const char* const cases[][2] = {
    { "registration is whole at every point", DM SOUND "const P = D.DocDBError.prototype; const E = Error.prototype; sound(() => P.constructor === D.DocDBError && gp(P) === E && own(P, 'name') && P.name === 'DocDBError' && own(P, 'code') && own(P, 'codeName') && own(P, 'writeErrors') && own(P, 'result') && own(D.Database, 'load')); ok();\n" },
    { "constructed errors are whole at every point", DM SOUND WHOLE "class X extends D.DocDBError {} const shared = Object.create(Error.prototype); const keep = new D.DocDBError('k', 1); for (const C of [D.DocDBError, X, D.DocDBError, X]) { let e; try { e = new C('m', 5); } catch (x) {} sound(() => e === undefined || (whole(e, C.prototype) && e.message === 'm' && e.code === 5)); } if (shared && keep) ok();\n" },
    { "thrown errors are whole at every point", DM SOUND WHOLE "const db = new D.Database(); const c = db.collection('c'); c.insertOne({ v: 1 }); const P = D.DocDBError.prototype; const shared = Object.create(Error.prototype); for (const f of [() => c.find({ $where: '1' }), () => db.collection('a$b'), () => c.find({}, { skip: -1 })]) { let e; try { f(); leak('no throw'); } catch (x) { e = x; } sound(() => e === null || e instanceof InternalError || whole(e, P)); } if (shared) ok();\n" },
    { "explain is whole at every point", DM SOUND "const db = new D.Database(); const c = db.collection('c'); c.insertOne({ a: 1 }); c.createIndex({ a: 1 }); let r; try { r = c.explain({ a: 1 }); } catch (x) {} sound(() => { if (r === undefined) return true; const q = r.queryPlanner, s = r.executionStats, w = q.winningPlan, i = w.inputStage; return own(q, 'namespace') && own(q, 'parsedQuery') && own(q, 'rejectedPlans') && w.stage === 'FETCH' && i.stage === 'IXSCAN' && own(i, 'indexName') && own(i, 'keyPattern') && own(i, 'isMultiKey') && own(i, 'isUnique') && own(i, 'isSparse') && own(i, 'intervals') && own(i, 'boundFields') && own(i, 'estimate') && own(s, 'nReturned') && own(s, 'totalKeysExamined') && own(s, 'totalDocsExamined') && own(s, 'executionTimeMicros'); }); ok();\n" },
    { "persist and load results are whole at every point", DM SOUND "const db = new D.Database(); const c = db.collection('c'); c.insertOne({ a: 1 }); const file = 'isweep.snap'; const whole = (r) => own(r, 'path') && own(r, 'bytes') && own(r, 'collections') && own(r, 'documents'); let a, b; try { a = await db.persist(file); } catch (x) {} sound(() => a === undefined || whole(a)); if (a) { try { b = await new D.Database().load(file); } catch (x) {} sound(() => b === undefined || whole(b)); } ok();\n" },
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
    if (rc) {
        JSValue e = JS_GetException(ctx);
        if (getenv("OOM_VERBOSE")) {
            const char* s = JS_ToCString(ctx, e);
            fprintf(stderr, "oom N=%ld rc=1: %s\n", n, s ? s : "?");
            if (s)
                JS_FreeCString(ctx, s);
            else
                JS_FreeValue(ctx, JS_GetException(ctx));
        }
        JS_FreeValue(ctx, e);
    } else if (js_std_loop(ctx))
        rc = 1;
    else if (JS_HasException(ctx))
        rc = 2;
    if (isw.pre_leaks) {
        if (getenv("OOM_VERBOSE"))
            fprintf(stderr, "oom N=%ld leak: %s\n", n, isw.leak_what);
        rc = 3;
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
    double c0;
    if (only && !strstr(name, only))
        return;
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
    step = points > 0 && total > points && !strstr(name, "every point") ? total / points : 1;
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
    rc = isweep_report("docdb_isweep");
    printf("docdb_isweep oom: %d runs, %d failed\n", oom_runs, oom_fails);
    return rc || oom_fails ? 1 : 0;
}
