// covers: c:src/modules/fts/fts-index.c c:src/modules/fts/fts-module.c -- dyna:fts under a one-shot interrupt and failing allocations (dyn-isweep.h).
// Usage: test_fts_isweep (ISWEEP_ONLY, OOM_POINTS, OOM_N, OOM_VERBOSE); run from the repo root.
#define ISWEEP_OOM_ONCE oom_once
#include "../lib/dyn-isweep.h"
#include "../lib/dyn-oomrt.h"

#include <limits.h>
#include <signal.h>
#include <unistd.h>

#define FTS_PRE \
    "const { Index, TermDictionary } = await import('dyna:fts');\n"

static const char* const cases[][2] = {
    { "index lifecycle", FTS_PRE
        "const idx = new Index({ title: { weight: 2 }, body: {} }, { k1: 1.2, b: 0.75 });\n"
        "idx.add({ id: '1', title: 'Rust Engine', body: 'fast full text search' });\n"
        "idx.add({ id: '2', title: 'Block Max WAND', body: 'compressed postings blocks' });\n"
        "await idx.commit();\n"
        "const h1 = idx.search('rust OR wand', { limit: 5 });\n"
        "if (h1.length !== 2) leak('h1 ' + h1.length);\n"
        "idx.remove('1');\n"
        "await idx.merge();\n"
        "const bytes = idx.serialize();\n"
        "const idx2 = await Index.open(bytes);\n"
        "const h2 = idx2.search('wand');\n"
        "if (h2.length !== 1 || h2[0].id !== '2') leak('h2');\n"
        "idx2.close(); idx.close(); ok(); ok();\n" },
    { "index queries and options", FTS_PRE
        "const idx = new Index({ title: {}, body: { weight: 0.5 } });\n"
        "idx.add({ id: 'a', title: 'apple apricot', body: 'fruit basket' });\n"
        "idx.add({ id: 'b', title: 'banana', body: 'yellow fruit' });\n"
        "await idx.commit();\n"
        "idx.search('ap*');\n"
        "idx.search('aple~1');\n"
        "idx.search('(apple OR banana) -yellow', { fields: ['title', 'body'], operator: 'or', k1: 1.5, b: 0.5 });\n"
        "idx.close(); ok(); ok();\n" },
    { "index errors and getters", FTS_PRE
        "const idx = new Index({ body: {} });\n"
        "try { new Index({}); leak('empty'); } catch (e) { if (!(e instanceof RangeError)) leak(e); }\n"
        "try { idx.add({ id: '1', nope: 'x' }); leak('unk'); } catch (e) { if (!(e instanceof TypeError)) leak(e); }\n"
        "try { idx.search('bad:term'); leak('fld'); } catch (e) { if (!(e instanceof SyntaxError)) leak(e); }\n"
        "idx.add({ get id() { return 'g1'; }, get body() { return 'hello'; } });\n"
        "await idx.commit(); idx.close(); ok(); ok();\n" },
    { "term dictionary", FTS_PRE
        "const d = await TermDictionary.build([['cat', 1], ['car', 2], ['dog', 3]]);\n"
        "if (d.get('cat') !== 1 || d.prefix('ca').length !== 2 || d.fuzzy('cta', { maxEdits: 1 }).length < 1) leak('td');\n"
        "const d2 = await TermDictionary.open(d.serialize());\n"
        "d2.close(); d.close(); ok(); ok();\n" },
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
    rc = isweep_oom_once(src, 0, &total);
    if (rc) {
        printf("  FAIL oom [%s] baseline rc=%d\n", name, rc);
        oom_fails++;
        free(src);
        return;
    }
    step = total / points;
    if (step < 1)
        step = 1;
    for (n = 1; n <= total; n += step) {
        int r = isweep_oom_once(src, n, NULL);
        ran++;
        if (r == 1)
            failed++;
        else if (r == 2) {
            stale++;
            if (!firstbad)
                firstbad = n;
        } else if (r == 3 || r >= 128) {
            crash++;
            if (!firstbad)
                firstbad = n;
        }
    }
    free(src);
    oom_runs += ran;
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
    rc = isweep_report("fts_isweep");
    printf("fts_isweep oom: %d runs, %d failed\n", oom_runs, oom_fails);
    return rc || oom_fails ? 1 : 0;
}
