// covers: c:src/modules/libc/libc-wst-pipe.c c:src/modules/libc/libc-wst-misc.c c:src/modules/libc/libc-wst-ts.c c:src/modules/libc/libc-wst-rs.c c:src/modules/libc/libc-fetch.c c:src/modules/libc/libc-url-accessors.c c:src/core/urlrec/urlrec-search.c -- forced allocation failure in web streams, AbortSignal and URL.searchParams
// Every allocation after the script calls arm() fails in turn (one refusal per run, pools off, fresh runtime per run), then
// the job loop drains with allocation restored and the script's verdict() runs:
//  pipe/tee/transform: a side that reports success delivered every chunk, in order (no silent loss); with the job caches
//             dropped too (nojobs) so a refused job enqueue is reached;
//  decoder:   TextDecoderStream over valid input never rejects with a TypeError (out of memory stays what it is);
//  abort:     AbortController.abort() over signals that depend on a dependent signal is all or nothing, and a second
//             abort() then reaches every one of them.
// No script may complete and leave an exception pending (a native call that succeeded over a refused allocation).
// Usage: test_oom_web [CASE-SUBSTRING]; OOM_N=<n> runs one refusal, OOM_BT=1 prints its stack.
#include "dynajs.h"
#include "dyna-libc.h"
#include "dyna-nat.h"
#include "engine-internal.h"
#include "../lib/dyn-oomrt.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_REFUSALS 6000

static int fails, checks;
static long arm_n;
static int drop_jobs;

static void drop(JSRuntime* rt, JSJobEntry** head)
{
    while (*head) {
        JSJobEntry* e = *head;
        *head = (JSJobEntry*)e->link.next;
        js_free_rt(rt, e);
    }
}

static JSValue h_arm(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    JSRuntime* rt = JS_GetRuntime(ctx);
    (void)this_val;
    (void)argc;
    (void)argv;
    if (drop_jobs) {
        drop(rt, &rt->job_free);
        drop(rt, &rt->job_reserve);
        rt->job_free_n = JS_JOB_FREE_MAX;
        rt->job_reserve_n = JS_JOB_RESERVE;
    }
    oomrt_fail_at = arm_n;
    return JS_UNDEFINED;
}

static void drain(JSRuntime* rt)
{
    JSContext* c;
    for (;;) {
        int r = JS_ExecutePendingJob(rt, &c);
        if (r == 0)
            break;
        if (r < 0)
            JS_FreeValue(c, JS_GetException(c));
    }
}

#define HEAD "globalThis.bad = ''; const isOOM = (e) => e instanceof InternalError;\n"

#define PIPE_SRC(src)                                                                                                       \
    HEAD "const got = []; let ok = 0;\n"                                                                                    \
         "const rs = " src ";\n"                                                                                            \
         "const ws = new WritableStream({ write(v) { got.push(v); } });\n"                                                  \
         "arm(); rs.pipeTo(ws).then(() => { ok = 1; }, () => {});\n"                                                        \
         "globalThis.verdict = () => { if (ok && got.join() !== '0,1,2,3') bad = 'pipeTo fulfilled with chunks ' + got.join(); };\n"

#define START "new ReadableStream({ start(c) { for (let i = 0; i < 4; i++) c.enqueue(i); c.close(); } })"
#define PULL "(() => { let i = 0; return new ReadableStream({ pull(c) { if (i < 4) c.enqueue(i++); else c.close(); } }, { highWaterMark: 0 }); })()"
#define ASYNC "(() => { let i = 0; return new ReadableStream({ async pull(c) { await 0; if (i < 4) c.enqueue(i++); else c.close(); } }); })()"

#define READALL "const all = async (s) => { const out = []; for await (const v of s) out.push(v); return out.join(); };\n"

static const struct {
    const char* name;
    int nojobs;
    const char* src;
} cases[] = {
    { "pipe: queued source", 0, PIPE_SRC(START) },
    { "pipe: queued source, nojobs", 1, PIPE_SRC(START) },
    { "pipe: pulled source", 0, PIPE_SRC(PULL) },
    { "pipe: pulled source, nojobs", 1, PIPE_SRC(PULL) },
    { "pipe: async source, nojobs", 1, PIPE_SRC(ASYNC) },
    { "tee: both branches", 0, HEAD READALL "let a, b; const rs = " PULL ";\n"
                                           "arm(); const [x, y] = rs.tee(); all(x).then((v) => { a = v; }, () => {}); all(y).then((v) => { b = v; }, () => {});\n"
                                           "globalThis.verdict = () => { for (const v of [a, b]) if (v !== undefined && v !== '0,1,2,3') bad = 'tee branch completed with ' + v; };\n" },
    { "transform: pipeThrough", 0, HEAD READALL "let a; const rs = " PULL ";\n"
                                                "arm(); all(rs.pipeThrough(new TransformStream({ transform(v, c) { c.enqueue(v); } }))).then((v) => { a = v; }, () => {});\n"
                                                "globalThis.verdict = () => { if (a !== undefined && a !== '0,1,2,3') bad = 'pipeThrough completed with ' + a; };\n" },
    { "decoder: valid input", 0, HEAD "const errs = []; let out = '', end = 0;\n"
                                      "const ts = new TextDecoderStream(); const w = ts.writable.getWriter(), r = ts.readable.getReader();\n"
                                      "const note = (e) => { errs.push(e); };\n"
                                      "const part = new Uint8Array([104, 195, 169, 226, 130]), rest = new Uint8Array([172]);\n"
                                      "arm(); w.write(part).catch(note); w.write(rest).catch(note); w.close().catch(note);\n"
                                      "(async () => { for (;;) { const { done, value } = await r.read(); if (done) break; out += value; } end = 1; })().catch(note);\n"
                                      "globalThis.verdict = () => { for (const e of errs) if (e instanceof TypeError && !/closed|errored|clos|state|writ/i.test(e.message)) bad = 'TypeError for valid input: ' + e.message;\n"
                                      "  if (end && !errs.length && out !== 'h\\u00e9\\u20ac') bad = 'stream completed with ' + JSON.stringify(out); };\n" },
    { "abort: dependents of a dependent signal", 0, HEAD "const c = new AbortController(); const a = AbortSignal.any([c.signal]);\n"
                                                         "const b = [0, 1, 2, 3, 4].map(() => AbortSignal.any([a])); const all = [c.signal, a, ...b]; let fired = 0, threw;\n"
                                                         "for (const s of all) s.addEventListener('abort', () => fired++);\n"
                                                         "arm(); try { c.abort(); } catch (e) { threw = e; }\n"
                                                         "globalThis.verdict = () => { const n = all.filter((s) => s.aborted).length;\n"
                                                         "  if (threw !== undefined && !isOOM(threw)) bad = 'abort threw ' + threw;\n"
                                                         "  else if (n !== 0 && n !== all.length) bad = n + ' of ' + all.length + ' signals aborted';\n"
                                                         "  c.abort(); if (!bad && all.some((s) => !s.aborted)) bad = 'a second abort() left a dependent signal live'; };\n" },
    { "url: searchParams view", 0, HEAD "const u = new URL('http://a/?x=1&y=2'); let threw;\n"
                                        "arm(); try { u.searchParams.get('x'); } catch (e) { threw = e; }\n"
                                        "globalThis.verdict = () => { if (threw !== undefined && !isOOM(threw)) bad = 'searchParams threw ' + threw;\n"
                                        "  else if (u.searchParams.get('y') !== '2') bad = 'searchParams unusable after a refusal'; };\n" },
};

static int run_one(int i, long n)
{
    JSRuntime* rt;
    JSContext* ctx;
    JSValue g, v, fn, bad;
    size_t before;
    const char* s;
    int refused;

    rt = oomrt_new();
    js_std_init_handlers(rt);
    ctx = JS_NewContext(rt);
    js_nat_init_all(ctx);
    js_std_add_helpers(ctx, 0, NULL);
    g = JS_GetGlobalObject(ctx);
    JS_SetPropertyStr(ctx, g, "arm", JS_NewCFunction(ctx, h_arm, "arm", 0));
    arm_n = n;
    drop_jobs = cases[i].nojobs;
    before = oomrt_refused;
    v = JS_Eval(ctx, cases[i].src, strlen(cases[i].src), "<oom-web>", JS_EVAL_TYPE_GLOBAL);
    if (JS_IsException(v)) {
        JS_FreeValue(ctx, JS_GetException(ctx));
    } else if (JS_HasException(ctx)) {
        fails++;
        printf("FAIL: %s: n=%ld: the script returned with an exception left pending\n", cases[i].name, n);
        JS_FreeValue(ctx, JS_GetException(ctx));
    }
    JS_FreeValue(ctx, v);
    drain(rt);
    JS_RunGC(rt);
    drain(rt);
    refused = oomrt_refused != before;
    oomrt_fail_at = 0;
    fn = JS_GetPropertyStr(ctx, g, "verdict");
    if (JS_IsFunction(ctx, fn)) {
        v = JS_Call(ctx, fn, JS_UNDEFINED, 0, NULL);
        if (JS_IsException(v)) {
            fails++;
            printf("FAIL: %s: n=%ld: verdict threw\n", cases[i].name, n);
            js_std_dump_error(ctx);
        }
        JS_FreeValue(ctx, v);
        drain(rt);
        bad = JS_GetPropertyStr(ctx, g, "bad");
        s = JS_ToCString(ctx, bad);
        if (!s) {
            fails++;
            printf("FAIL: %s: n=%ld: no verdict string\n", cases[i].name, n);
            JS_FreeValue(ctx, JS_GetException(ctx));
        } else {
            if (s[0]) {
                fails++;
                printf("FAIL: %s: n=%ld: %s\n", cases[i].name, n, s);
            }
            JS_FreeCString(ctx, s);
        }
        JS_FreeValue(ctx, bad);
    } else if (!refused) {
        fails++;
        printf("FAIL: %s: the unrefused script did not run\n", cases[i].name);
    }
    JS_FreeValue(ctx, fn);
    JS_FreeValue(ctx, g);
    js_std_free_handlers(rt);
    JS_FreeContext(ctx);
    JS_SetExitTeardown(rt, 1);
    JS_FreeRuntime(rt);
    return refused;
}

int main(int argc, char** argv)
{
    const char* one = getenv("OOM_N");
    size_t i;

    setenv("DYNAJS_MALLOC_POOLS", "0", 1);
    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        long n, swept = 0;
        int before = fails;
        if (argc > 1 && !strstr(cases[i].name, argv[1]))
            continue;
        checks++;
        if (one) {
            run_one((int)i, atol(one));
            continue;
        }
        for (n = 1; n < MAX_REFUSALS && fails - before < 3; n++) {
            if (!run_one((int)i, n))
                break;
            swept++;
        }
        printf("%s: %s: %ld refusals\n", fails == before ? "ok" : "not ok", cases[i].name, swept);
        if (swept == 0 || n >= MAX_REFUSALS) {
            fails++;
            printf("FAIL: %s: the sweep did not end (%ld)\n", cases[i].name, swept);
        }
    }
    printf("test_oom_web: %d cases, %d failures\n", checks, fails);
    return fails != 0;
}
