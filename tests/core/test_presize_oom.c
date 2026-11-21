// covers: c:src/object/shapes_objects_gc.inc.c c:src/vm/interpreter.inc.c c:src/vm/tailcall.inc.c -- optional allocations must not leave an exception pending
// An allocation that only feeds an optimisation (the object-literal presize site and its field table, the tail-call argument copy, the property-array
// shrink after compaction, an object template) falls back to the slow path when it fails. It must do that silently: a throwing allocator (js_malloc with a
// context) leaves "out of memory" pending while the call goes on and returns a value, so the NEXT statement or call throws a stale error. This sweeps
// the Nth allocation of a call (every N), on a fresh function each time so the site is recorded under the failure, on the tailcall interpreter (JS_Call)
// and on the switch interpreter (a global script), and requires: result ok XOR exception, never both; an ok result is the right value; no exception
// stays pending after an ok result; the runtime frees clean. Mutants killed here: js_malloc for the presize site table and its field list, the tail-call argument copy on the
// switch interpreter (the tailcall interpreter has none reachable: js_call_tc_entry always sets TC_FR_ENTRY), the compile-time literal analysis, the slow-array vals table and its
// compaction, JS_NewObjectTemplate leaving its OOM pending. Not provable here (tests/lib/dyn-oomrt.h never refuses a shrink; the sweep rule A28/A29 is their proof): the property-array
// shrink after compaction, the BigInt normalise shrink, the constructor presize table (a parser sweep over it also trips unrelated parser paths: class expressions, add_global_variables).
// The parser's lookahead scan must fail the parse at once on an out-of-memory error: a scan that drops it can miss a default value and miscompile (the compile
// sweep evaluates what compiled), and a scan that keeps it pending and goes on parses the whole rest of the source before failing (the scan-stop cases refuse the
// scan's first allocation of a 3000 byte name, template or regexp, by size, and count the allocations made after it). A refused constant-propagation site
// (cp_site_add) is optional: the compile must succeed (the site table growth is refused by size).
// Debug knobs: PRESIZE_CASE=<name> PRESIZE_N=<allocation> reruns one case at one allocation; PRESIZE_CSRC=<substring> PRESIZE_CN=<allocation> does the same for the compile sweep.
// Usage: test_presize_oom (run from the repo root; built against the configured engine objects).
#include "../../src/engine-internal.h"
#include "../lib/dyn-oomrt.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails, checks;
static long fired_total;

static void check(int ok, const char* what, long n)
{
    checks++;
    if (!ok) {
        fails++;
        printf("FAIL: %s (allocation %ld)\n", what, n);
    }
}

static void settle(JSContext* ctx, JSValue v, int want, const char* what, long n)
{
    if (JS_IsException(v)) {
        JS_FreeValue(ctx, JS_GetException(ctx));
        return;
    }
    {
        int32_t got = -1;
        int pending = JS_HasException(ctx);
        if (JS_ToInt32(ctx, &got, v) < 0) {
            JS_FreeValue(ctx, JS_GetException(ctx));
            got = -2;
        }
        check(!pending, what, n);
        if (pending)
            JS_FreeValue(ctx, JS_GetException(ctx));
        if (got != want)
            printf("FAIL: %s: got %d want %d\n", what, (int)got, want);
        check(got == want, what, n);
    }
    JS_FreeValue(ctx, v);
}

typedef struct {
    const char* name;
    const char* src;
    int want;
} Case;

static const Case CASES[] = {
    { "literal", "(function(){ var x = 1; var o = {a:x+0,b:x+1,c:x+2,d:x+3}; return o.a + o.d; })", 5 },
    { "literal-twice", "(function(){ var s = 0; for (var i = 0; i < 3; i++) { var o = {p:i+0,q:i*2,r:i+3}; s += o.q; } return s; })", 6 },
    { "nested-literals", "(function(){ var x = 1; var o = {a:{x:1,y:2},b:x+3,c:x+4,d:{u:5,v:6}}; return o.a.y + o.b + o.c - 4; })", 7 },
    { "tail-call", "(function(){ function g(a,b){ return a + b; } function f(a,b){ return g(a,b); } return f(2,3); })", 5 },
    { "tail-call-method", "(function(){ var o = { g: function(a,b){ return a + b; }, f: function(a,b){ return this.g(a,b); } }; return o.f(2,3); })", 5 },
    { "slow-array-reverse", "(function(){ var z = [1,2,3,4]; delete z[1]; z[1] = 2; var a = [1,2,3,4]; delete a[1]; a[1] = 2; a.reverse(); return a[0] * 10 + a[3] + z.length - 4; })", 41 },
    { "slow-array-slice", "(function(){ var z = [1,2,3,4]; delete z[1]; z[1] = 2; var a = [1,2,3,4]; delete a[1]; a[1] = 2; return a.slice(1).length * 10 + a.concat([5]).length + z.length - 4; })", 35 },
};

static void run_function_case(JSRuntime* rt, JSContext* ctx, const Case* c)
{
    long n, quiet = 0;
    const char* only = getenv("PRESIZE_CASE");
    const char* only_n = getenv("PRESIZE_N");
    int phase;
    if (only && strcmp(only, c->name))
        return;
    for (n = only_n ? atol(only_n) : 1; n < 400 && quiet < 3; n++) {
        long before;
        int any = 0;
        for (phase = 0; phase < 2; phase++) {
            JSValue fn, v;
            fn = JS_Eval(ctx, c->src, strlen(c->src), "<presize-oom>", JS_EVAL_TYPE_GLOBAL);
            if (JS_IsException(fn)) {
                printf("FAIL: %s does not compile without a limit\n", c->name);
                fails++;
                return;
            }
            if (phase == 1)
                settle(ctx, JS_Call(ctx, fn, JS_UNDEFINED, 0, NULL), c->want, c->name, 0);
            before = (long)oomrt_refused;
            oomrt_fail_at = n;
            v = JS_Call(ctx, fn, JS_UNDEFINED, 0, NULL);
            oomrt_fail_at = 0;
            if ((long)oomrt_refused != before)
                any = 1;
            settle(ctx, v, c->want, c->name, n);
            JS_FreeValue(ctx, fn);
        }
        fired_total += any;
        quiet = any ? 0 : quiet + 1;
        if (only_n)
            break;
    }
    JS_RunGC(rt);
}

typedef struct {
    const char* src;
    int want;
} CompileCase;

static const CompileCase COMPILE_CASES[] = {
    { "(function P(a, b){ this.a = a; this.b = b; this.c = a + b; })", -1 },
    { "class P { constructor(a, b){ this.a = a; this.b = b; this.c = a; } }", -1 },
    { "(class { constructor(a, b){ this.a = a; this.b = b; this.c = a; } })", -1 },
    { "(function P(a, b){ this.a = a; this.b = b; this.c = a; (() => this); })", -1 },
    { "(function(){ var x = 1; return {a:x, b:x, c:x}; })", -1 },
    { "(function(){ var x = 1; var o = {a:x, b:x}; var p = {c:x, d:x, e:x}; return o.a + p.e; })", -1 },
    { "(function(x = 1, f = () => x){ var x = 5; return f(); })", 1 },
    { "(function(a = 1, b = a + 1, c){ return a + b; })", 3 },
    { "(function(zq1, zq2 = 7, zq3 = () => zq2){ var zq2 = 5; return zq3(); })", 7 },
    { "(function(zv1 = 3, zv2 = `a${zv1}b`, zv3 = /q+/, zv4 = () => zv2){ var zv2 = 'x'; return zv4() === 'a3b' && zv3.test('q') ? 1 : 0; })", 1 },
    { "(function(){ var [zw1, zw2 = 4] = [1]; var {zw3, ...zw4} = {zw3: 2, zw5: 3}; for (var [zw6] of [[5]]) {} return zw1 + zw2 + zw3 + zw4.zw5 + zw6; })", 15 },
    { "(function(){ var zy1, zy2; [zy1, [zy2]] = [1, [2]]; ({zy3: zy1} = {zy3: 4}); for ([zy2] of [[3]]) {} for (let [zy4] = [0]; zy4 < 1; zy4++) {} return zy1 + zy2; })", 7 },
    { "(function(){ var zc1 = 0; try { throw [1] } catch ([zc2, zc3 = 2]) { zc1 = zc2 + zc3 } finally { zc1 += 4 } try { throw {zc4: 1} } catch ({zc4, ...zc5}) { zc1 += zc4 } return zc1; })", 8 },
    { "(function(){ function* zd1() { for (const [zd2 = yield 1, zd3 = yield 2] of [[]]) {} } var zd4 = zd1(); zd4.next(); zd4.next(); return zd4.return(3).value; })", 3 },
    { "(function(){ var zz1 = async (zz2, zz3 = 2) => zz3; var zz4 = (zz5, zz6 = () => zz5) => { var zz5 = 9; return zz6(); }; return zz4(8); })", 8 },
};

static void check_compiled(JSContext* ctx, JSValue code, int want, const char* src, long n)
{
    JSValue fn = JS_EvalFunction(ctx, code), r;
    int32_t got = -1;

    r = JS_IsException(fn) ? JS_EXCEPTION : JS_Call(ctx, fn, JS_UNDEFINED, 0, NULL);
    if (JS_IsException(r) || JS_ToInt32(ctx, &got, r) < 0)
        JS_FreeValue(ctx, JS_GetException(ctx));
    check(got == want, "a compile that succeeded under a refused allocation gives the right result", n);
    if (got != want)
        printf("  source: %s\n  got %d want %d\n", src, (int)got, want);
    JS_FreeValue(ctx, r);
    JS_FreeValue(ctx, fn);
}

static int check_oom_error(JSContext* ctx, const char* what, const char* src, long n)
{
    JSValue e = JS_GetException(ctx);
    const char* m = JS_IsNull(e) ? NULL : JS_ToCString(ctx, e);
    int ok = JS_IsNull(e) || (m && !strcmp(m, "InternalError: out of memory"));

    check(ok, what, n);
    if (!ok)
        printf("  got: %s\n  source: %.120s\n", m ? m : "?", src);
    if (m)
        JS_FreeCString(ctx, m);
    else if (!JS_IsNull(e))
        JS_FreeValue(ctx, JS_GetException(ctx));
    JS_FreeValue(ctx, e);
    return ok;
}

static const char* const GROW_UNITS[] = {
    "za.p = zb[0]; zb[za.p] += 2; ++za.q; zb[1]++; ",
    "[za.p, zb[2], ...za.r] = zc; ({x: za.s, y: zb[3] = 4, ...za.t} = zc); ",
    "za.u ||= 1; za.v &&= 2; za.w ?\?= 3; zb?.[0]; za?.p?.(); ",
    "for (let zi = 0; zi < 2; zi++) { za.p = () => zi; } while (zb.x < 0) { zb.x++; } ",
    "for (za.k in zb) {} for (zb[0] of zc) {} for (var [zd] of zc) {} ",
    "{ function zf() {} } { class zk { static x = 1; #y; ['z' + 1]() {} } } za.c = class {}; za.d = function () {}; ",
    "try { zb.y = 1; } catch ({message}) { za.m = message; } finally { zb.z = 0; } ",
    "switch (za.p) { case 1: zb.a = 1; break; default: zb.b = 2; } zl: { break zl; } za.e = `t${zb}u`; za.f = /re/g; ",
    "{ { function zh() {} } let zh = 1; } { { function zi() {} } const zi = 2; } ",
    "for (var zj = 0; zj < 3; zj += 1) { zb[zj] = za[zj] + za[zj + 1] * za[zj + 2]; } while (za.p-- > 0) { zb.push(za.p + za.q); } ",
};

static void run_parser_growth_case(JSRuntime* rt, JSContext* ctx)
{
    static char src[16384];
    unsigned u, r;

    for (u = 0; u < sizeof GROW_UNITS / sizeof GROW_UNITS[0]; u++) {
        size_t len = (size_t)snprintf(src, sizeof(src), "(function(za, zb, zc){ ");
        long n, quiet = 0;
        for (r = 0; r < 24; r++)
            len += (size_t)snprintf(src + len, sizeof(src) - len, "%s", GROW_UNITS[u]);
        len += (size_t)snprintf(src + len, sizeof(src) - len, "})");
        {
            JSValue warm = JS_Eval(ctx, src, len, "<presize-oom-growth>", JS_EVAL_TYPE_GLOBAL | JS_EVAL_FLAG_COMPILE_ONLY);
            check(!JS_IsException(warm), "the growth source compiles when nothing is refused", (long)u);
            if (JS_IsException(warm))
                check_oom_error(ctx, "growth source", src, (long)u);
            JS_FreeValue(ctx, warm);
        }
        for (n = 1; n < 20000 && quiet < 3; n++) {
            JSValue v;
            long before = (long)oomrt_refused;
            int ok = 1;
            oomrt_fail_at = n;
            v = JS_Eval(ctx, src, len, "<presize-oom-growth>", JS_EVAL_TYPE_GLOBAL | JS_EVAL_FLAG_COMPILE_ONLY);
            oomrt_fail_at = 0;
            if (JS_IsException(v))
                ok = check_oom_error(ctx, "a refused allocation in a large compile reports out of memory", src, n);
            else
                check(!JS_HasException(ctx), "a compile that succeeded left an exception pending", n);
            JS_FreeValue(ctx, v);
            if ((long)oomrt_refused == before)
                quiet++;
            else {
                quiet = 0;
                fired_total++;
            }
            if (!ok)
                break;
        }
        JS_RunGC(rt);
    }
}

#define SCAN_TAIL 300
#define SCAN_BIG 3000
#define SCAN_REGEXP_GROWTH 2784

static void run_scan_stop_case(JSContext* ctx, const char* open, char fill, const char* close, size_t refuse_size, const char* what)
{
    static char src[16384];
    size_t len;
    JSValue v;
    size_t after;
    long before = (long)oomrt_refused;
    int i;

    len = (size_t)snprintf(src, sizeof(src), "(%s", open);
    memset(src + len, fill, SCAN_BIG);
    len += SCAN_BIG;
    len += (size_t)snprintf(src + len, sizeof(src) - len, "%s, zs2 = 2); var zt", close);
    for (i = 0; i < SCAN_TAIL; i++)
        len += (size_t)snprintf(src + len, sizeof(src) - len, ", zt%d", i);
    len += (size_t)snprintf(src + len, sizeof(src) - len, ";");

    v = JS_Eval(ctx, src, len, "<presize-oom-scan>", JS_EVAL_TYPE_GLOBAL | JS_EVAL_FLAG_COMPILE_ONLY);
    check(!JS_IsException(v), "the scan source compiles when nothing is refused", 0);
    if (JS_IsException(v))
        JS_FreeValue(ctx, JS_GetException(ctx));
    JS_FreeValue(ctx, v);
    JS_RunGC(JS_GetRuntime(ctx));

    oomrt_size_lo = refuse_size;
    oomrt_size_nth = 1;
    v = JS_Eval(ctx, src, len, "<presize-oom-scan>", JS_EVAL_TYPE_GLOBAL | JS_EVAL_FLAG_COMPILE_ONLY);
    oomrt_size_nth = 0;
    after = oomrt_attempts - oomrt_refused_attempt;
    check((long)oomrt_refused == before + 1, what, 1);
    fired_total++;
    check(JS_IsException(v), "an allocation refused in the lookahead scan fails the compile", 0);
    check(after < 60, "the compile stops at the allocation refused in the scan", (long)after);
    if (JS_IsException(v)) {
        JSValue e = JS_GetException(ctx);
        const char* m = JS_ToCString(ctx, e);
        check(m && !strcmp(m, "InternalError: out of memory"), "the scan reports out of memory", 0);
        if (m)
            JS_FreeCString(ctx, m);
        else
            JS_FreeValue(ctx, JS_GetException(ctx));
        JS_FreeValue(ctx, e);
    }
    JS_FreeValue(ctx, v);
}

#define SCAN_DEPTH 300
#define SCAN_GROWTH 512

static void run_scan_grow_case(JSContext* ctx, const char* head, char fill_open, char fill_close, const char* tail, const char* what)
{
    static char src[4096];
    size_t len, after;
    long before;
    JSValue v;

    len = (size_t)snprintf(src, sizeof(src), "%s", head);
    memset(src + len, fill_open, SCAN_DEPTH);
    len += SCAN_DEPTH;
    memset(src + len, fill_close, SCAN_DEPTH);
    len += SCAN_DEPTH;
    len += (size_t)snprintf(src + len, sizeof(src) - len, "%s", tail);

    v = JS_Eval(ctx, src, len, "<presize-oom-scan-grow>", JS_EVAL_TYPE_GLOBAL | JS_EVAL_FLAG_COMPILE_ONLY);
    check(!JS_IsException(v), "the deep head compiles when nothing is refused", 0);
    if (JS_IsException(v))
        JS_FreeValue(ctx, JS_GetException(ctx));
    JS_FreeValue(ctx, v);
    JS_RunGC(JS_GetRuntime(ctx));

    before = (long)oomrt_refused;
    oomrt_size_lo = SCAN_GROWTH;
    oomrt_size_nth = 1;
    v = JS_Eval(ctx, src, len, "<presize-oom-scan-grow>", JS_EVAL_TYPE_GLOBAL | JS_EVAL_FLAG_COMPILE_ONLY);
    oomrt_size_nth = 0;
    after = oomrt_attempts - oomrt_refused_attempt;
    check((long)oomrt_refused == before + 1, what, 1);
    fired_total++;
    check(JS_IsException(v), "a refused bracket stack fails the compile", 0);
    check(after < 60, "the compile stops at the refused bracket stack", (long)after);
    if (JS_IsException(v))
        check_oom_error(ctx, "a refused bracket stack reports out of memory", src, 0);
    JS_FreeValue(ctx, v);
}

#define CP_SITES 200
#define CP_SITE_GROWTH 135

static void run_cp_site_case(JSContext* ctx)
{
    static char src[8192];
    size_t len;
    long before = (long)oomrt_refused;
    int32_t got = -1;
    JSValue v;
    int i;

    len = (size_t)snprintf(src, sizeof(src), "const zo = Object.freeze({ za: 1, zb: 2 }); var zr = 0;");
    for (i = 0; i < CP_SITES; i++)
        len += (size_t)snprintf(src + len, sizeof(src) - len, " zr += zo.za;");
    len += (size_t)snprintf(src + len, sizeof(src) - len, " zr");
    oomrt_size_lo = CP_SITE_GROWTH * sizeof(CPSite);
    oomrt_size_nth = 1;
    v = JS_Eval(ctx, src, len, "<presize-oom-cpsite>", JS_EVAL_TYPE_GLOBAL | JS_EVAL_FLAG_COMPILE_ONLY);
    oomrt_size_nth = 0;
    check((long)oomrt_refused > before, "the constant-propagation site table growth was refused", 0);
    fired_total += (long)oomrt_refused - before;
    check(!JS_IsException(v), "a refused constant-propagation site does not fail the compile", 0);
    if (!JS_IsException(v)) {
        check(!JS_HasException(ctx), "cp_site_add left an exception pending", 0);
        v = JS_EvalFunction(ctx, v);
    }
    if (JS_IsException(v) || JS_ToInt32(ctx, &got, v) < 0)
        JS_FreeValue(ctx, JS_GetException(ctx));
    check(got == CP_SITES, "the script with a dropped site gives the right result", got);
    JS_FreeValue(ctx, v);
}

static void run_compile_case(JSRuntime* rt, JSContext* ctx, const char* src, int want)
{
    long n, quiet = 0;
    const char* cn = getenv("PRESIZE_CN");
    const char* cs = getenv("PRESIZE_CSRC");
    if (cs && !strstr(src, cs))
        return;
    {
        JSValue warm = JS_Eval(ctx, src, strlen(src), "<presize-oom-compile>", JS_EVAL_TYPE_GLOBAL | JS_EVAL_FLAG_COMPILE_ONLY);
        JS_FreeValue(ctx, warm);
    }
    for (n = cn ? atol(cn) : 1; n < 400 && quiet < 3; n++) {
        JSValue v;
        long before = (long)oomrt_refused;
        oomrt_fail_at = n;
        v = JS_Eval(ctx, src, strlen(src), "<presize-oom-compile>", JS_EVAL_TYPE_GLOBAL | JS_EVAL_FLAG_COMPILE_ONLY);
        oomrt_fail_at = 0;
        if (JS_IsException(v))
            check_oom_error(ctx, "a refused allocation fails the compile with out of memory", src, n);
        else {
            check(!JS_HasException(ctx), "a compile that succeeded left an exception pending", n);
            if (JS_HasException(ctx))
                printf("  source: %s\n", src);
            if (JS_HasException(ctx))
                JS_FreeValue(ctx, JS_GetException(ctx));
            if (want >= 0)
                check_compiled(ctx, v, want, src, n);
            else
                JS_FreeValue(ctx, v);
        }
        if ((long)oomrt_refused == before)
            quiet++;
        else {
            quiet = 0;
            fired_total++;
        }
        if (cn)
            break;
    }
    JS_RunGC(rt);
}

static void run_global_case(JSRuntime* rt, JSContext* ctx)
{
    static const char SRC[] = "var x = 1; var o = {a:x+0,b:x+1,c:x+2,d:x+3}; function g(a,b){ return a + b; } function f(a,b){ return g(a,b); } "
                              "var h = { g: function(a,b){ return a + b; }, f: function(a,b){ return this.g(a,b); } }; o.a + o.d + f(1,1) + h.f(0,0);";
    long n, quiet = 0;
    for (n = 1; n < 400 && quiet < 3; n++) {
        JSValue code, v;
        long before = (long)oomrt_refused;
        code = JS_Eval(ctx, SRC, sizeof SRC - 1, "<presize-oom-global>", JS_EVAL_TYPE_GLOBAL | JS_EVAL_FLAG_COMPILE_ONLY);
        if (JS_IsException(code)) {
            printf("FAIL: global script does not compile without a limit\n");
            fails++;
            return;
        }
        oomrt_fail_at = n;
        v = JS_EvalFunction(ctx, code);
        oomrt_fail_at = 0;
        settle(ctx, v, 7, "global", n);
        if ((long)oomrt_refused == before)
            quiet++;
        else {
            quiet = 0;
            fired_total++;
        }
    }
    JS_RunGC(rt);
}

static void run_template_case(JSRuntime* rt, JSContext* ctx)
{
    static const char* const NAMES[] = { "id", "name", "kind" };
    long n, quiet = 0;
    for (n = 1; n < 200 && quiet < 3; n++) {
        JSAtom at[3];
        JSObjectTemplate* t;
        long before = (long)oomrt_refused;
        int k;
        for (k = 0; k < 3; k++)
            at[k] = JS_NewAtom(ctx, NAMES[k]);
        oomrt_fail_at = n;
        t = JS_NewObjectTemplate(ctx, at, 3);
        oomrt_fail_at = 0;
        check(!JS_HasException(ctx), "JS_NewObjectTemplate left an exception pending", n);
        if (JS_HasException(ctx))
            JS_FreeValue(ctx, JS_GetException(ctx));
        if (t) {
            JSValue o = JS_NewObjectFromTemplate(ctx, t);
            check(!JS_IsException(o), "object from a built template", n);
            JS_FreeValue(ctx, o);
            JS_FreeObjectTemplate(ctx, t);
        }
        for (k = 0; k < 3; k++)
            JS_FreeAtom(ctx, at[k]);
        if ((long)oomrt_refused == before)
            quiet++;
        else {
            quiet = 0;
            fired_total++;
        }
    }
    JS_RunGC(rt);
}

int main(void)
{
    JSRuntime* rt;
    JSContext* ctx;
    size_t i;

    setenv("DYNAJS_MALLOC_POOLS", "0", 1);
    rt = oomrt_new();

    if (!rt || !(ctx = JS_NewContext(rt))) {
        fprintf(stderr, "test_presize_oom: no runtime\n");
        return 1;
    }
    for (i = 0; i < sizeof CASES / sizeof CASES[0]; i++)
        run_function_case(rt, ctx, &CASES[i]);
    for (i = 0; i < sizeof COMPILE_CASES / sizeof COMPILE_CASES[0]; i++)
        run_compile_case(rt, ctx, COMPILE_CASES[i].src, COMPILE_CASES[i].want);
    run_global_case(rt, ctx);
    run_template_case(rt, ctx);
    run_parser_growth_case(rt, ctx);
    run_scan_stop_case(ctx, "", 'z', "", SCAN_BIG, "the scan's identifier atom was refused");
    run_scan_stop_case(ctx, "`", 't', "${zs4}`", SCAN_BIG, "the scan's template string was refused");
    run_scan_stop_case(ctx, "/", 'r', "/g", SCAN_REGEXP_GROWTH, "the scan's regexp body was refused");
    run_cp_site_case(ctx);
    run_scan_grow_case(ctx, "var zo; for (zo[", '[', ']', "] of []) ;", "the for head bracket stack was refused");
    run_scan_grow_case(ctx, "(function ({[", '[', ']', "]: zv}) {})", "the parameter list bracket stack was refused");
    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);
    printf("test_presize_oom: %d checks, %d failed, %ld swept allocations refused\n", checks, fails, fired_total);
    if (fired_total < 50) {
        fprintf(stderr, "test_presize_oom: the sweep refused too few allocations\n");
        return 1;
    }
    return fails ? 1 : 0;
}
