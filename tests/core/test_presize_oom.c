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
// Every failed compile also leaves each source name's atom with at least the references it had before it (RELEASE_CASES and the growth units): the label
// pass releases an atom once even when a jump record or a string fold is refused. set-prototype-shared-shape: a refused shape clone keeps no prototype reference.
// EXACT_CASES keep every reference count as it was: a pass whose output buffer is refused must stop before it takes a name over from its input,
// and every append that takes a name over (parser emit, resolve rewrite, instruction copy) releases it when the buffer refuses it.
// A DynBuf refuses every put after its first failure, so a bytecode stream is always an exact prefix (a later small put would shift the operands).
// The destructuring cases move the byte_code growth over the "with" pattern: a failed lvalue lookup there releases the bound name once.
// The switch with a default clause: after a refused put the offset noted for the default jump points into earlier instructions, so no patch may land.
// Also swept (the regexp pattern changes per run, or the compile cache hides it): eval var hoisting releases each name once, regexp string lists patch nothing after a refused growth, and bytecode
// serialization returns an image only when it is whole and throws otherwise. A loop with a let head covers the label pass's head rewrite.
// Debug knobs: PRESIZE_CASE=<name> PRESIZE_N=<allocation> reruns one case at one allocation; PRESIZE_CSRC=<substring> PRESIZE_CN=<allocation> does the same for the compile sweep.
// Usage: test_presize_oom (run from the repo root; built against the configured engine objects).
#include "../../src/engine-internal.h"
#include "../../src/core/dyn-sat.h"
#include "../lib/dyn-oomrt.h"
#include <stdio.h>
#include <ctype.h>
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
    { "set-prototype-shared-shape", "(function(){ var p = {q:5}; var keep = {a:1}; var o = {a:2}; Object.setPrototypeOf(o, p); return o.q + keep.a - 1; })", 5 },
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
    "zb.zea = za.length + 'zq' + 'wk'; if (za.zk === 'zz2') zb.zeb = zc.length; with (za) { zed = zee; } ",
};

#define WATCH_MAX 96

typedef struct {
    JSAtom atom[WATCH_MAX];
    int base[WATCH_MAX];
    int n;
} Watch;

static int atom_refs(JSContext* ctx, JSAtom a)
{
    JSAtomStruct* p = ctx->rt->atom_array[a];
    return ((uintptr_t)p & 1) ? 0 : js_rc(p)->ref_count;
}

static void watch_start(JSContext* ctx, const char* src, Watch* w)
{
    const char* p = src;
    w->n = 0;
    while (*p && w->n < WATCH_MAX) {
        const char* q = p;
        JSAtom a;
        int i;
        while (isalnum((unsigned char)*q) || *q == '_')
            q++;
        if (q == p) {
            p++;
            continue;
        }
        if (q - p < 2 || !isalpha((unsigned char)*p)) {
            p = q;
            continue;
        }
        a = JS_NewAtomLen(ctx, p, (size_t)(q - p));
        p = q;
        for (i = 0; i < w->n && w->atom[i] != a; i++) {
        }
        if (i < w->n || a < JS_ATOM_END || (a & (1U << 31)))
            JS_FreeAtom(ctx, a);
        else
            w->atom[w->n++] = a;
    }
    JS_RunGC(JS_GetRuntime(ctx));
    for (int i = 0; i < w->n; i++)
        w->base[i] = atom_refs(ctx, w->atom[i]);
}

static int watch_exact;

static int watch_check(JSContext* ctx, Watch* w, const char* src, long n)
{
    int i, kept = 1;
    for (i = 0; i < w->n; i++) {
        int refs = atom_refs(ctx, w->atom[i]);
        kept &= watch_exact ? refs == w->base[i] : refs >= w->base[i];
        w->base[i] = refs;
    }
    check(kept, watch_exact ? "a failed compile keeps every name's reference count" : "a failed compile releases no atom twice", n);
    if (!kept)
        printf("  source: %.160s\n", src);
    return kept;
}

static void watch_end(JSContext* ctx, Watch* w)
{
    while (w->n > 0)
        JS_FreeAtom(ctx, w->atom[--w->n]);
}

static const char* const RELEASE_CASES[] = {
    "(function(za){ var zb = 'zq' + 'wk' + 'jv'; if (za.length) zb = za.zc.length; return zb; })",
    "(function(za, zb){ if (za.zk === 'zz2') { zb = 'zz3'; } if (zb === 'zz4') { za = zb.length; } return typeof za === 'zz5'; })",
    "(function(za){ with (za) { if (zs) zt(); zu = zv; delete zw; ++zx; zy.length += 1; } if (za) return 'zr'; })",
    "(function(za){ for (;;) { if (za.zk === 'zz6') return 'zz7' + za.length; if (za.zm) break; za = 'zz8' + 'zz9'; } })",
    "const T = await import('dyna:term'); const A = T.ansi; let s = 0; const txt = ('t' + 'x').repeat(40); const r = A.paint(txt, { get fg() { for (let i = 0; i < 25; i++) s += i; return [1, 2, 3]; } }); if (r === '\\x1b[0;38;2;1;2;3m' + txt + '\\x1b[0m') ok();",
    ("const zq_o = { zq_a: 1, zq_b: 2 }; function zq_f(zq_x) { switch (zq_x) { case zq_o.zq_a: return zq_x.zq_c; "
    "case zq_o.zq_b: return zq_x.zq_d; default: return zq_o.zq_a + zq_o.zq_b; } } zq_f(1);"),
    "(function (zq_g) { let zq_x = zq_g(); while (zq_x) { zq_x = zq_g(zq_x); } return zq_x; })",
};

static void run_release_flags(JSRuntime* rt, JSContext* ctx, const char* src, int flags)
{
    long n, quiet = 0;
    Watch w;
    watch_start(ctx, src, &w);
    for (n = 1; n < 2000 && quiet < 3; n++) {
        JSValue v;
        long before = (long)oomrt_refused;
        oomrt_fail_at = n;
        v = JS_Eval(ctx, src, strlen(src), "<presize-oom-release>", flags);
        oomrt_fail_at = 0;
        if (JS_IsException(v))
            check_oom_error(ctx, "a refused allocation fails the compile with out of memory", src, n);
        else
            check(!JS_HasException(ctx), "a compile that succeeded left an exception pending", n);
        JS_FreeValue(ctx, v);
        if (JS_HasException(ctx))
            JS_FreeValue(ctx, JS_GetException(ctx));
        JS_RunGC(rt);
        if (!watch_check(ctx, &w, src, n))
            break;
        if ((long)oomrt_refused == before)
            quiet++;
        else {
            quiet = 0;
            fired_total++;
        }
    }
    watch_end(ctx, &w);
}

static void run_release_case(JSRuntime* rt, JSContext* ctx, const char* src)
{
    run_release_flags(rt, ctx, src, (strstr(src, "await ") ? JS_EVAL_TYPE_MODULE : JS_EVAL_TYPE_GLOBAL) | JS_EVAL_FLAG_COMPILE_ONLY);
}

static void run_hoisted_case(JSRuntime* rt, JSContext* ctx)
{
    static const char setup[] = "globalThis.zq_f = function (zq_s) { var zq_k = 1; eval(zq_s); return zq_k; };";
    JS_FreeValue(ctx, JS_Eval(ctx, setup, sizeof setup - 1, "<hoisted-setup>", JS_EVAL_TYPE_GLOBAL));
    run_release_flags(rt, ctx, "zq_f('var zq_a, zq_b, zq_c, zq_d, zq_e, zq_g, zq_h; var zq_i, zq_j')", JS_EVAL_TYPE_GLOBAL);
}

static void run_regexp_case(JSRuntime* rt, JSContext* ctx)
{
    char src[256], pad[80];
    int len;
    for (len = 1; len < 70; len++) {
        long n, quiet = 0;
        memset(pad, 'a', (size_t)len);
        pad[len] = 0;
        for (n = 1; n < 2000 && quiet < 3; n++) {
            long before = (long)oomrt_refused;
            JSValue v;
            snprintf(src, sizeof src, "new RegExp('[\\\\q{%s|%.*s|cd}x]{2}|(?:ee|f){3,5}|n%04ld', 'v')", pad, len % 13 + 2, "bbbbbbbbbbbbbbbbbbbb", n);
            oomrt_fail_at = n;
            v = JS_Eval(ctx, src, strlen(src), "<regexp>", JS_EVAL_TYPE_GLOBAL);
            oomrt_fail_at = 0;
            if (!JS_IsException(v))
                check(!JS_HasException(ctx), "a regexp that compiled left an exception pending", n);
            JS_FreeValue(ctx, v);
            if (JS_HasException(ctx))
                JS_FreeValue(ctx, JS_GetException(ctx));
            JS_RunGC(rt);
            if ((long)oomrt_refused == before)
                quiet++;
            else {
                quiet = 0;
                fired_total++;
            }
        }
    }
}

static void run_serialize_case(JSContext* ctx)
{
    static char src[8192];
    long n, quiet = 0;
    int i;
    size_t len;
    JSValue fn;
    len = dyn_snp_adv(0, sizeof src, snprintf(src, sizeof src, "(function () { return {"));
    for (i = 0; i < 120; i++)
        len = dyn_snp_adv(len, sizeof src, snprintf(src + len, sizeof src - len, "zq_serialized_property_%d: %d,", i, i));
    len = dyn_snp_adv(len, sizeof src, snprintf(src + len, sizeof src - len, "}; })"));
    fn = JS_Eval(ctx, src, len, "<serialize>", JS_EVAL_FLAG_COMPILE_ONLY);
    check(!JS_IsException(fn), "the function to serialize compiles", 0);
    for (n = 1; n < 2000 && quiet < 3; n++) {
        long before = (long)oomrt_refused;
        size_t size = 0;
        uint8_t* image;
        oomrt_fail_at = n;
        image = JS_WriteObject(ctx, &size, fn, JS_WRITE_OBJ_BYTECODE);
        oomrt_fail_at = 0;
        if (image) {
            JSValue back;
            check(!JS_HasException(ctx), "a serialization that succeeded left an exception pending", n);
            if (JS_HasException(ctx))
                JS_FreeValue(ctx, JS_GetException(ctx));
            back = JS_ReadObject(ctx, image, size, JS_READ_OBJ_BYTECODE);
            check(!JS_IsException(back), "an image returned under a refused allocation reads back", n);
            JS_FreeValue(ctx, back);
            js_free(ctx, image);
        } else {
            check(JS_HasException(ctx), "a refused serialization throws", n);
        }
        if (JS_HasException(ctx))
            JS_FreeValue(ctx, JS_GetException(ctx));
        if ((long)oomrt_refused == before)
            quiet++;
        else {
            quiet = 0;
            fired_total++;
        }
    }
    JS_FreeValue(ctx, fn);
}

static const char* const EXACT_CASES[] = {
    "globalThis.zq_one.zq_two.zq_three",
    "zq_a.zq_b(zq_c.zq_d); zq_a.zq_b(zq_c.zq_d); zq_a.zq_b(zq_c.zq_d); zq_a.zq_b(zq_c.zq_d); zq_a.zq_b(zq_c.zq_d); "
    "zq_a.zq_b(zq_c.zq_d); zq_a.zq_b(zq_c.zq_d); zq_a.zq_b(zq_c.zq_d); zq_a.zq_b(zq_c.zq_d); zq_a.zq_b(zq_c.zq_d); "
    "zq_a.zq_b(zq_c.zq_d); zq_a.zq_b(zq_c.zq_d);",
    "var zq_v0, zq_v1, zq_v2, zq_v3, zq_v4, zq_v5, zq_v6, zq_v7, zq_v8, zq_v9, zq_v10, zq_v11, zq_v12, zq_v13, zq_v"
    "14, zq_v15, zq_v16, zq_v17, zq_v18, zq_v19, zq_v20, zq_v21, zq_v22, zq_v23, zq_v24, zq_v25, zq_v26, zq_v27, zq"
    "_v28, zq_v29, zq_v30, zq_v31, zq_v32, zq_v33, zq_v34, zq_v35, zq_v36, zq_v37, zq_v38, zq_v39;",
    "(function(zq_o){ with (zq_o) { zq_a; zq_b; zq_c; zq_d; } return [zq_o.zq_x, zq_o.zq_y, zq_o.zq_z, zq_o.zq_w]; })",
    "(function(zq_o){ with (zq_o) { zq_x += 3; zq_y++; zq_z = 1; } })",
    "(function(zq_o){ with (zq_o) { var zq_x = 1; var zq_y = 2; } })",
};

static int dbuf_refuse;

static void* dbuf_test_realloc(void* opaque, void* ptr, size_t size)
{
    (void)opaque;
    if (size == 0) {
        free(ptr);
        return NULL;
    }
    return dbuf_refuse ? NULL : realloc(ptr, size);
}

static void run_dbuf_case(void)
{
    static const uint8_t big[256];
    int mode;

    for (mode = 0; mode < 2; mode++) {
        DynBuf b;
        size_t size;
        dbuf_init2(&b, NULL, dbuf_test_realloc);
        check(dbuf_put_u32(&b, 1) == 0 && b.size == 4, "dbuf: the first put succeeds", mode);
        size = b.size;
        if (mode == 0) {
            dbuf_refuse = 1;
            check(dbuf_put(&b, big, sizeof big) != 0, "dbuf: a refused growth fails the put", mode);
            dbuf_refuse = 0;
        } else {
            dbuf_set_error(&b);
        }
        check(dbuf_putc(&b, 2) != 0, "dbuf: a byte that fits is refused after a failure", mode);
        check(dbuf_put_u16(&b, 3) != 0 && dbuf_put_u32(&b, 4) != 0 && dbuf_put_u64(&b, 5) != 0, "dbuf: wider puts are refused after a failure", mode);
        check(dbuf_put(&b, big, 1) != 0 && dbuf_claim(&b, 1) != 0, "dbuf: put and claim are refused after a failure", mode);
        check(b.size == size && dbuf_error(&b), "dbuf: the content stays as it was at the failure", mode);
        dbuf_free(&b);
    }
}

static void run_destructuring_case(JSRuntime* rt, JSContext* ctx)
{
    static char src[1024];
    unsigned k;

    for (k = 0; k < 96; k++) {
        size_t len = (size_t)snprintf(src, sizeof(src), "(function(zo, zv){ with (zo) { [");
        unsigned i;
        for (i = 0; i < k; i++)
            len = dyn_snp_adv(len, sizeof(src), snprintf(src + len, sizeof(src) - len, "null,"));
        snprintf(src + len, sizeof(src) - len, "]; var {x: zea, y: zeb} = zv; } })");
        run_release_case(rt, ctx, src);
    }
}

static void run_parser_growth_case(JSRuntime* rt, JSContext* ctx)
{
    static char src[16384];
    unsigned u, r;

    for (u = 0; u < sizeof GROW_UNITS / sizeof GROW_UNITS[0]; u++) {
        size_t len = (size_t)snprintf(src, sizeof(src), "(function(za, zb, zc){ ");
        long n, quiet = 0;
        for (r = 0; r < 24; r++)
            len = dyn_snp_adv(len, sizeof(src), snprintf(src + len, sizeof(src) - len, "%s", GROW_UNITS[u]));
        len = dyn_snp_adv(len, sizeof(src), snprintf(src + len, sizeof(src) - len, "})"));
        Watch w;
        watch_start(ctx, src, &w);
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
            if (JS_HasException(ctx))
                JS_FreeValue(ctx, JS_GetException(ctx));
            if (!watch_check(ctx, &w, src, n))
                ok = 0;
            if ((long)oomrt_refused == before)
                quiet++;
            else {
                quiet = 0;
                fired_total++;
            }
            if (!ok)
                break;
        }
        watch_end(ctx, &w);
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
    len = dyn_snp_adv(len, sizeof(src), snprintf(src + len, sizeof(src) - len, "%s, zs2 = 2); var zt", close));
    for (i = 0; i < SCAN_TAIL; i++)
        len = dyn_snp_adv(len, sizeof(src), snprintf(src + len, sizeof(src) - len, ", zt%d", i));
    len = dyn_snp_adv(len, sizeof(src), snprintf(src + len, sizeof(src) - len, ";"));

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
    len = dyn_snp_adv(len, sizeof(src), snprintf(src + len, sizeof(src) - len, "%s", tail));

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
        len = dyn_snp_adv(len, sizeof(src), snprintf(src + len, sizeof(src) - len, " zr += zo.za;"));
    len = dyn_snp_adv(len, sizeof(src), snprintf(src + len, sizeof(src) - len, " zr"));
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
    setvbuf(stdout, NULL, _IOLBF, 0);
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
    for (i = 0; i < sizeof RELEASE_CASES / sizeof RELEASE_CASES[0]; i++)
        run_release_case(rt, ctx, RELEASE_CASES[i]);
    watch_exact = 1;
    for (i = 0; i < sizeof EXACT_CASES / sizeof EXACT_CASES[0]; i++)
        run_release_case(rt, ctx, EXACT_CASES[i]);
    watch_exact = 0;
    run_dbuf_case();
    run_destructuring_case(rt, ctx);
    run_hoisted_case(rt, ctx);
    run_regexp_case(rt, ctx);
    run_serialize_case(ctx);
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
