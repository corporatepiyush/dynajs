// covers: c:src/modules/args/args-module.c c:src/modules/args/args-jsspec.c c:src/modules/args/args-jsres.c c:src/core/args/args-spec.c c:src/core/args/args-parse.c c:src/core/args/args-text.c c:src/core/args/args-man.c c:src/core/args/args-comp.c -- dyna:args under a one-shot interrupt and failing allocations
// Two sweeps per case (tests/term/test_term_isweep.c is the template):
//  interrupt: tests/lib/dyn-isweep.h fires the interrupt once at poll N for every N; the cases run JS getters that loop between argument conversions
//             (spec fields, argv entries, env and config lookups, option bags), so a conversion that swallows the interrupt and goes on with a half-built spec or a freed string fails;
//  oom:       tests/lib/dyn-oomrt.h refuses allocation N once (about 200 points per case); each run must end without a crash and, when it ends normally, with no exception left pending.
// "wide spec and long argv" builds its 5000 positionals natively: a JS loop adds two interrupt points per element and the sweep outlives the
// parent alarm; more than 4096 elements are still needed to cross the parser's periodic poll.
// "... at every point" cases refuse every allocation (not a sample) and call leak('unsound') when a result or error that did arrive lacks a field.
// Under a refused allocation any leak() call but a caught out-of-memory error fails the run, so a wrong success cannot hide a later one.
// Usage: test_args_isweep (ISWEEP_ONLY=<substring>, ISWEEP_VERBOSE=1, OOM_POINTS=<n>, OOM_VERBOSE=1, OOM_N=<n>); run from the repo root.
// Allocator pools are off: with them on the release engine hands out almost every block without asking the refusing allocator.
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <unistd.h>

#include "dynajs.h"

#define ISWEEP_OOM_ONCE oom_once
#include "../lib/dyn-isweep.h"
#include "../lib/dyn-oomrt.h"

#define AM "const A = await import('dyna:args'); const spin = () => { let s = 0; for (let i = 0; i < 25; i++) s += i; return s; };\n" \
           "const SPEC = { name: 'prog', version: '1.2', description: 'd', options: [ { name: 'num', short: 'n', type: 'int', min: 0, max: 99, env: 'PROG_NUM' }, { name: 'tag', type: 'list', delimiter: ',' }, { name: 'color', type: 'enum', choices: ['red', 'green'] }, { name: 'quiet', short: 'q' }, { name: 'verbose', short: 'v', type: 'count' } ], positionals: [{ name: 'file', required: true }, { name: 'more', variadic: true }] };\n" \
           "const SUBS = { name: 'prog', version: '1.2', options: [{ name: 'quiet', short: 'q', global: true }], commands: [{ name: 'sub', description: 's', options: [{ name: 'x', type: 'float' }], positionals: [{ name: 'f' }] }] };\n"

#define SOUND "const sound = (f) => { let good = false; try { good = f(); } catch (x) {} if (!good) leak('unsound'); };\n"

static const char* const cases[][2] = {
    { "parse typed options", AM "const c = new A.Command(SPEC); const r = c.parse(['-qvv', '-n5', '--tag=a,b', '--color', 'red', 'f', 'g']); if (r.options.num === 5 && r.options.verbose === 2 && r.positionals.more[0] === 'g' && r.options.tag.length === 2) ok();\n" },
    { "parse with spinning env and config getters", AM "const c = new A.Command(SPEC); const env = { get PROG_NUM() { spin(); return '7'; } }; const cfg = { get tag() { spin(); return ['x', 'y']; }, get color() { spin(); return 'green'; } }; const r = c.parse(['f'], { env, config: cfg }); if (r.options.num === 7 && r.options.color === 'green' && r.sources.num === 'env' && r.sources.tag === 'config') ok();\n" },
    { "parse with spinning options bag", AM "const c = new A.Command(SPEC); const r = c.parse(['--nu=3', 'f'], { get abbrev() { spin(); return true; }, get env() { spin(); return {}; }, get config() { spin(); return {}; }, get posix() { spin(); return false; } }); if (r.options.num === 3) ok();\n" },
    { "parse with spinning argv getters", AM "const c = new A.Command(SPEC); const argv = ['-n', '4', 'f']; Object.defineProperty(argv, 0, { get() { spin(); return '-n'; } }); Object.defineProperty(argv, 2, { get() { spin(); return 'f'; } }); const r = c.parse(argv); if (r.options.num === 4 && r.positionals.file === 'f') ok();\n" },
    { "spec with spinning getters", AM "const o = { get name() { spin(); return 'num'; }, get type() { spin(); return 'int'; }, get min() { spin(); return 1; }, get max() { spin(); return 5; }, get description() { spin(); return 'n'; } }; const c = new A.Command({ get name() { spin(); return 'p'; }, get options() { spin(); return [o]; }, get positionals() { spin(); return [{ get name() { spin(); return 'f'; } }]; } }); const r = c.parse(['--num=3', 'x']); if (r.options.num === 3) ok();\n" },
    { "spec arrays with spinning elements", AM "const ch = ['red']; Object.defineProperty(ch, 0, { get() { spin(); return 'red'; } }); const al = ['n2']; Object.defineProperty(al, 0, { get() { spin(); return 'n2'; } }); const c = new A.Command({ name: 'p', options: [{ name: 'c', type: 'enum', choices: ch, aliases: al }] }); const r = c.parse(['--n2=red']); if (r.options.c === 'red') ok();\n" },
    { "errors carry code and suggestions", AM "const c = new A.Command(SPEC); let n = 0; for (const a of [['--nmu=1', 'f'], ['--num=abc', 'f'], ['--num=100', 'f'], ['--color=blue', 'f'], ['-n'], ['--quiet=maybe', 'f'], [], ['--bogus'], ['--tag']]) { try { c.parse(a); leak('no throw ' + a); } catch (e) { if (e instanceof A.ArgsError && e.exitCode === 2 && typeof e.code === 'string') n++; else leak(e); } } if (n === 9) ok();\n" },
    { "formatError help usage man completion", AM "const c = new A.Command(SPEC); let e; try { c.parse(['--nmu=1']); } catch (x) { e = x; } let n = c.formatError(e, { width: 30 }).length + c.help({ width: 25 }).length + c.usage().length + c.man({ date: '2026' }).length; for (const sh of ['bash', 'zsh', 'fish']) n += c.completion(sh).length; n += new A.Command(SUBS).help({ command: ['sub'], width: 40 }).length; if (n > 1000) ok();\n" },
    { "text options with spinning getters", AM "const c = new A.Command(SPEC); const h = new A.Command(SUBS).help({ get width() { spin(); return 33; }, get command() { spin(); return ['sub']; } }); const m = c.man({ get date() { spin(); return '2026'; }, get command() { spin(); return []; } }); const k = c.completion('bash', { get name() { spin(); return 'prog2'; } }); if (h.length > 20 && m.length > 20 && k.includes('prog2')) ok();\n" },
    { "validation errors", AM "const f = [() => new A.Command(), () => new A.Command('x'), () => new A.Command({}), () => new A.Command({ name: 'a b' }), () => new A.Command({ name: 'p', options: [{ name: 'x', type: 'nope' }] }), () => new A.Command({ name: 'p', options: [{ name: 'x' }, { name: 'x' }] }), () => new A.Command({ name: 'p', bogus: 1 }), () => new A.Command(SPEC).parse([1]), () => new A.Command(SPEC).parse(['a\\0b']), () => new A.Command(SPEC).parse('x'), () => new A.Command(SPEC).help({ command: ['nope'] }), () => new A.Command(SPEC).completion('csh'), () => A.Command(SPEC)]; let n = 0; for (const g of f) { try { g(); leak('no throw'); } catch (e) { if (e instanceof TypeError || e instanceof RangeError) n++; else leak(e); } } if (n === f.length) ok();\n" },
    { "hostile valueOf is never called", AM "const h = { valueOf() { leak('valueOf ran'); return 1; }, toString() { leak('toString ran'); return 'x'; } }; let n = 0; for (const g of [() => new A.Command({ name: h }), () => new A.Command({ name: 'p', options: [{ name: h }] }), () => new A.Command({ name: 'p', options: [{ name: 'x', min: h, type: 'int' }] }), () => new A.Command(SPEC).parse([h]), () => new A.Command(SPEC).parse(['f'], { env: h, abbrev: h }), () => new A.Command(SPEC).help({ width: h })]) { try { g(); leak('no throw'); } catch (e) { if (e instanceof TypeError || e instanceof RangeError) n++; else leak(e); } } if (n === 6) ok();\n" },
    { "proxy inputs", AM "const px = new Proxy({}, { get() { spin(); return 1; }, ownKeys() { spin(); return []; }, getOwnPropertyDescriptor() { spin(); return undefined; } }); let n = 0; for (const g of [() => new A.Command(px), () => new A.Command({ name: 'p', options: px }), () => new A.Command(SPEC).parse(px), () => new A.Command(SPEC).parse(['f'], { env: px })]) { try { g(); } catch (e) { if (e instanceof TypeError || e instanceof RangeError) n++; } } ok();\n" },
    { "wide spec and long argv", AM "const options = []; for (let i = 0; i < 300; i++) options.push({ name: 'opt' + i, type: 'int' }); const c = new A.Command({ name: 'big', options, positionals: [{ name: 'rest', variadic: true }] }); const argv = []; for (let i = 0; i < 300; i++) argv.push('--opt' + i + '=' + i); const r = c.parse(argv.concat(new Array(5000).fill('p'))); if (r.options.opt299 === 299 && r.positionals.rest.length === 5000 && c.help().length > 1000) ok();\n" },
    { "ArgsError class misuse", AM "let n = 0; for (const g of [() => A.ArgsError.prototype.code, () => new A.Command(SPEC).parse.call({}, []), () => A.Command.prototype.help.call(null), () => new A.Command(SPEC).formatError({}), () => new A.Command(SPEC).formatError(new Error('x'))]) { try { g(); } catch (e) { if (e instanceof TypeError) n++; else leak(e); } } if (n >= 3) ok();\n" },
    { "usage errors are whole ArgsErrors at every point", AM SOUND "const shared = Object.create(Error.prototype); const c = new A.Command(SPEC); for (const a of [['--nmu=1', 'f'], ['--bogus'], ['--num=abc', 'f'], ['--tag'], ['-n'], []]) { let e; try { c.parse(a); leak('unsound'); } catch (x) { e = x; } sound(() => !shared || !e || e.exitCode === undefined || (e instanceof A.ArgsError && typeof e.code === 'string' && typeof e.suggestions === 'object')); } ok();\n" },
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
    rc = isweep_report("args_isweep");
    printf("args_isweep oom: %d runs, %d failed\n", oom_runs, oom_fails);
    return rc || oom_fails ? 1 : 0;
}
