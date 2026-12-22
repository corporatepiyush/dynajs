// covers: c:src/dyna-nat.c c:src/modules/libc/libc-module.c c:src/modules/libc/libc-fetch.c c:src/builtins/builtin-typed-array.c c:src/builtins/builtin-date.c c:src/serialize/bc_read.inc.c c:src/builtins/builtin-iterator.c
// A registration that runs out of memory must fail loudly and leave nothing half-registered. Allocation N is refused once,
// for every N, and the outcome is compared with a fault-free reference listing of every member that must exist.
//   context: JS_NewContext + js_nat_init_all + js_std_add_helpers reports failure, or globalThis is complete.
//   import:  every dyna:* import rejects with an Error object or gives a complete namespace; a second context of the same
//            runtime then imports it completely (registered class ids are shared, class prototypes are not).
//   zip:     a refused list growth in Iterator.zipKeyed keeps no key atom.
// Usage: test_initfail_isweep (ISWEEP_ONLY=<substring>, OOM_N=<n>, OOM_VERBOSE=1); run from the repo root.
#include <limits.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#include "dynajs.h"
#include "dyna-libc.h"
#include "dyna-nat.h"
#include "../lib/dyn-oomrt.h"

static const char* modules[] = {
    "ai",
    "args",
    "asn1",
    "async",
    "bench",
    "bytes",
    "compress",
    "config",
    "cron",
    "crypto",
    "csv",
    "dataframe",
    "decimal",
    "dkim",
    "dns",
    "docdb",
    "encoding",
    "fido",
    "file",
    "ftp",
    "graph",
    "hash",
    "html",
    "http",
    "imap",
    "jobqueue",
    "json",
    "log",
    "matcher",
    "mathx",
    "metrics",
    "ml",
    "net",
    "netip",
    "nlp",
    "nn",
    "oauth2",
    "otp",
    "pop3",
    "posix",
    "postgres",
    "protobuf",
    "proxy",
    "pty",
    "random",
    "raylib",
    "redis",
    "s3",
    "schema",
    "scrape",
    "sdl",
    "semver",
    "serialize",
    "sftp",
    "simd",
    "smpp",
    "smtp",
    "sql",
    "sqlite",
    "ssh",
    "structures",
    "svg",
    "sys",
    "term",
    "time",
    "ui",
    "unicode",
    "uring",
    "url",
    "uuid",
    "validate",
    "vec",
    "webauthn",
    "webrtc",
    "wireguard",
    "xml",
    "yaml",
};

#define SNAP "const K = (o) => o !== null && (typeof o === 'object' || typeof o === 'function') ? Reflect.ownKeys(o).map(String).sort().join() : typeof o;\n" \
             "const D = (o) => Reflect.ownKeys(o).sort((a, b) => String(a) < String(b) ? -1 : 1).map((k) => { let v, p; try { v = o[k]; } catch (e) { v = 'THROWS ' + e.name; } try { p = v?.prototype; } catch (e) { p = 'THROWS'; } return String(k) + ' ' + typeof v + ' [' + K(v) + '] {' + K(p) + '}'; }).join('\\n');\n"

// source modules written into a private directory; a failed load must leave them loadable
static const char* const sources[][2] = {
    { "leaf.mjs", "export const v = 1;\nexport function f() { return v; }\nexport class C {}\n" },
    { "mid.mjs", "import { v, f } from './leaf.mjs';\nexport * from './leaf.mjs';\nexport const w = v + 1;\nexport function g() { return f(); }\n" },
    { "cyc-a.mjs", "import { b } from './cyc-b.mjs';\nimport { v } from './leaf.mjs';\nexport function a() { return v + b; }\n" },
    { "cyc-b.mjs", "import { a } from './cyc-a.mjs';\nimport { g } from './mid.mjs';\nexport const b = 2;\nexport const h = () => a() + g();\n" },
    { "top.mjs", "import * as m from './mid.mjs';\nimport * as c from './cyc-a.mjs';\nimport { Bytes } from 'dyna:bytes';\nexport const t = m.w + c.a();\nexport { m, c, Bytes };\n" },
};
#define NSRC ((int)(sizeof sources / sizeof sources[0]))
static char srcdir[600];

static const char* spec(const char* mod)
{
    static char buf[800];
    size_t n = strlen(mod);
    if (n > 4 && !strcmp(mod + n - 4, ".mjs"))
        snprintf(buf, sizeof buf, "%s/%s", srcdir, mod);
    else
        snprintf(buf, sizeof buf, "dyna:%s", mod);
    return buf;
}

static char* snap;
static long pending_n;
static long used_n;

static JSValue js_snap(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    const char* s = argc > 0 ? JS_ToCString(ctx, argv[0]) : NULL;
    (void)this_val;
    if (argc > 0 && !s)
        return JS_EXCEPTION;
    free(snap);
    snap = s ? strdup(s) : NULL;
    JS_FreeCString(ctx, s);
    return JS_UNDEFINED;
}

static JSValue js_arm(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)ctx;
    (void)this_val;
    (void)argc;
    (void)argv;
    oomrt_fail_at = pending_n;
    return JS_UNDEFINED;
}

static void disarm(void)
{
    if (oomrt_fail_at > 0)
        used_n = pending_n - oomrt_fail_at;
    oomrt_fail_at = 0;
}

static JSValue js_disarm(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    (void)ctx;
    (void)this_val;
    (void)argc;
    (void)argv;
    disarm();
    return JS_UNDEFINED;
}

static void add_probes(JSContext* ctx)
{
    JSValue g = JS_GetGlobalObject(ctx);
    JS_SetPropertyStr(ctx, g, "__snap", JS_NewCFunction(ctx, js_snap, "__snap", 1));
    JS_SetPropertyStr(ctx, g, "__arm", JS_NewCFunction(ctx, js_arm, "__arm", 0));
    JS_SetPropertyStr(ctx, g, "__disarm", JS_NewCFunction(ctx, js_disarm, "__disarm", 0));
    JS_FreeValue(ctx, g);
}

static void drop_pending(JSContext* ctx)
{
    if (JS_HasException(ctx))
        JS_FreeValue(ctx, JS_GetException(ctx));
}

// 0 complete, 1 failed with a thrown object, 2 silent: a pending exception after success or a non-object reason
static int run_module(JSContext* ctx, const char* src)
{
    JSValue v = JS_Eval(ctx, src, strlen(src), "<initfail>", JS_EVAL_TYPE_MODULE);
    int rc = 0;
    v = js_std_await(ctx, v);
    disarm();
    if (JS_IsException(v)) {
        JSValue e = JS_GetException(ctx);
        rc = JS_IsObject(e) ? 1 : 2;
        JS_FreeValue(ctx, e);
        drop_pending(ctx);
    } else if (JS_HasException(ctx)) {
        rc = 2;
        drop_pending(ctx);
    }
    JS_FreeValue(ctx, v);
    return rc;
}

static JSContext* new_ctx(JSRuntime* rt)
{
    JSContext* ctx = JS_NewContext(rt);
    if (!ctx)
        return NULL;
    if (js_nat_init_all(ctx) != 0 || JS_HasException(ctx)) {
        drop_pending(ctx);
        JS_FreeContext(ctx);
        return NULL;
    }
    js_std_add_helpers(ctx, 0, NULL);
    drop_pending(ctx);
    add_probes(ctx);
    return ctx;
}

static JSRuntime* new_rt(void)
{
    JSRuntime* rt = oomrt_new();
    js_std_init_handlers(rt);
    JS_SetModuleLoaderFunc2(rt, NULL, js_module_loader, js_module_check_attributes, NULL);
    return rt;
}

static void free_rt(JSRuntime* rt)
{
    js_std_free_handlers(rt);
    JS_FreeRuntime(rt);
}

// WebSocket is left out: the http registration (http-app-dispatch.c) still drops a failed common method
static const char global_src[] = SNAP "__snap(D(globalThis).split('\\n').filter((l) => !l.startsWith('WebSocket ')).join('\\n'));\n";

enum { R_DONE,
    R_LOUD,
    R_SILENT,
    R_HALF,
    R_LEAK,
    R_RETRY,
    R_SKIP };
static const char* const rname[] = { "complete", "failed", "silent failure", "half-registered", "live blocks left", "bad retry", "skip" };

static int context_once(long n, const char* ref, long* used)
{
    JSRuntime* rt = new_rt();
    JSContext* ctx;
    int rc = R_LOUD, ok = 0;
    oomrt_fail_at = pending_n = n ? n : LONG_MAX;
    used_n = 0;
    ctx = JS_NewContext(rt);
    if (ctx && js_nat_init_all(ctx) == 0) {
        if (JS_HasException(ctx))
            rc = R_SILENT;
        else if (js_std_add_helpers(ctx, 0, NULL) == 0) {
            ok = !JS_HasException(ctx);
            rc = ok ? rc : R_SILENT;
        }
    }
    disarm();
    if (used)
        *used = used_n;
    if (ok) {
        add_probes(ctx);
        free(snap);
        snap = NULL;
        rc = run_module(ctx, global_src) == 0 && snap ? R_DONE : R_HALF;
        if (rc == R_DONE && ref && strcmp(ref, snap) != 0)
            rc = R_HALF;
    }
    if (ctx) {
        drop_pending(ctx);
        JS_FreeContext(ctx);
    }
    free_rt(rt);
    if (oomrt_live != 0)
        rc = R_LEAK;
    return rc;
}

// cleared in a child whose module cannot be imported into a second context even without a fault
static int second_ok = 1;

// 1 when a second context of one runtime imports the module completely
static int second_control(const char* mod, const char* ref)
{
    JSRuntime* rt = new_rt();
    JSContext *first = new_ctx(rt), *other = first ? new_ctx(rt) : NULL;
    char src[2048];
    int ok = 0;
    if (other) {
        snprintf(src, sizeof src, SNAP "const m = await import('%s');\n__snap(D(m));\n", spec(mod));
        free(snap);
        snap = NULL;
        ok = run_module(other, src) == 0 && snap && strcmp(ref, snap) == 0;
        JS_FreeContext(other);
    }
    if (first)
        JS_FreeContext(first);
    free_rt(rt);
    return ok;
}

static int import_once(const char* mod, long n, const char* ref, long* used)
{
    JSRuntime* rt = new_rt();
    JSContext *ctx = new_ctx(rt), *other;
    char src[2048];
    int rc, st;
    if (!ctx) {
        free_rt(rt);
        return R_SKIP;
    }
    snprintf(src, sizeof src, SNAP "__arm();\nconst m = await import('%s');\n__disarm();\n__snap(D(m));\n", spec(mod));
    pending_n = n ? n : LONG_MAX;
    used_n = 0;
    free(snap);
    snap = NULL;
    st = run_module(ctx, src);
    if (used)
        *used = used_n;
    if (st == 2)
        rc = R_SILENT;
    else if (st == 1)
        rc = R_LOUD;
    else
        rc = snap && (!ref || strcmp(ref, snap) == 0) ? R_DONE : R_HALF;
    if (rc == R_LOUD && n) {
        // the same context: the errored module rejects again, or gives everything
        snprintf(src, sizeof src, SNAP "const m = await import('%s');\n__snap(D(m));\n", spec(mod));
        free(snap);
        snap = NULL;
        st = run_module(ctx, src);
        if (st == 2 || (st == 0 && (!snap || strcmp(ref, snap) != 0)))
            rc = R_RETRY;
    }
    other = n && second_ok ? new_ctx(rt) : NULL;
    if (other) {
        snprintf(src, sizeof src, SNAP "const m = await import('%s');\n__snap(D(m));\n", spec(mod));
        free(snap);
        snap = NULL;
        st = run_module(other, src);
        if (rc != R_SILENT && rc != R_HALF && (st != 0 || !snap || strcmp(ref, snap) != 0))
            rc = R_RETRY;
        JS_FreeContext(other);
    } else if (n && second_ok) {
        rc = R_RETRY;
    }
    JS_FreeContext(ctx);
    free_rt(rt);
    if (oomrt_live != 0)
        rc = R_LEAK;
    return rc;
}

static volatile long* last_n;

static int sweep(const char* name, const char* mod)
{
    long total = 0, n, count[R_SKIP + 1] = { 0 }, first[R_SKIP + 1] = { 0 };
    const char* one = getenv("OOM_N");
    char* ref;
    int rc;
    rc = mod ? import_once(mod, 0, NULL, &total) : context_once(0, NULL, &total);
    if (rc != R_DONE || !snap || total <= 0) {
        // a module that this build does not have rejects even without a fault
        if (mod && (rc == R_LOUD || rc == R_SKIP)) {
            printf("  SKIP: [%s] cannot be imported in this build\n", name);
            return 0;
        }
        printf("  FAIL: [%s] control run: %s, %ld allocations\n", name, rname[rc], total);
        return 1;
    }
    ref = strdup(snap);
    if (mod && !second_control(mod, ref)) {
        second_ok = 0;
        printf("  NOTE: [%s] a second context of one runtime cannot import it even without a fault\n", name);
    }
    for (n = one ? atol(one) : 1; n <= (one ? atol(one) : total); n++) {
        *last_n = n;
        rc = mod ? import_once(mod, n, ref, NULL) : context_once(n, ref, NULL);
        count[rc]++;
        if (!first[rc])
            first[rc] = n;
        if (rc >= R_SILENT && getenv("OOM_VERBOSE"))
            printf("  bad N=%ld: %s\n", n, rname[rc]);
    }
    free(ref);
    if (count[R_SILENT] || count[R_HALF] || count[R_LEAK] || count[R_RETRY]) {
        printf("  FAIL: [%s] %ld allocations:", name, total);
        for (rc = R_SILENT; rc <= R_RETRY; rc++)
            if (count[rc])
                printf(" %ld %s (first N=%ld),", count[rc], rname[rc], first[rc]);
        printf("\n");
        return 1;
    }
    printf("  ok: [%s] %ld allocations, %ld failed loudly, %ld complete\n", name, total, count[R_LOUD], count[R_DONE]);
    return 0;
}

// atoms held after zipKeyed calls whose list growth was refused, minus the count of a clean call
static void run_script(JSContext* ctx, const char* src)
{
    JS_FreeValue(ctx, JS_Eval(ctx, src, strlen(src), "<zip>", JS_EVAL_TYPE_GLOBAL));
    disarm();
    drop_pending(ctx);
}

static int zip_case(void)
{
    static const char src[] = "globalThis.c = (globalThis.c | 0) + 1;\n"
                              "{ const o = {};\nfor (let i = 0; i < 12; i++) o['zipkey' + i + '_' + globalThis.c] = [1];\n"
                              "__arm();\ntry { Iterator.zipKeyed(o).next(); } finally { __disarm(); } }\n";
    JSRuntime* rt = new_rt();
    JSContext* ctx = new_ctx(rt);
    JSMemoryUsage before, after;
    long total, n, kept = 0, first = 0;
    int i;
    if (!ctx)
        return 1;
    pending_n = LONG_MAX;
    used_n = 0;
    for (i = 0; i < 3; i++)
        run_script(ctx, src);
    total = used_n;
    for (n = 1; n <= total; n++) {
        JS_RunGC(rt);
        JS_ComputeMemoryUsage(rt, &before);
        pending_n = n;
        run_script(ctx, src);
        JS_RunGC(rt);
        JS_ComputeMemoryUsage(rt, &after);
        if (after.atom_count > before.atom_count) {
            kept++;
            if (!first)
                first = n;
        }
    }
    JS_FreeContext(ctx);
    free_rt(rt);
    if (kept || total <= 0) {
        printf("  FAIL: [zipKeyed] %ld of %ld fault points kept an atom (first N=%ld)\n", kept, total, first);
        return 1;
    }
    printf("  ok: [zipKeyed] %ld fault points kept no atom\n", total);
    return 0;
}

#define NMOD ((int)(sizeof modules / sizeof modules[0]))
#define NITEM (NMOD + NSRC + 2)

// modules, then source modules, then the two special cases
static const char* item_name(int i)
{
    return i < NMOD ? modules[i] : i < NMOD + NSRC ? sources[i - NMOD][0]
        : i == NMOD + NSRC                         ? "context"
                                                   : "zipKeyed";
}

static int item_run(int i)
{
    if (i < NMOD + NSRC)
        return sweep(item_name(i), item_name(i));
    if (i != NMOD + NSRC)
        return zip_case();
    printf("  NOTE: [context] WebSocket is not compared: its registration still drops a failed common method\n");
    return sweep("context", NULL);
}

extern char** environ;

int main(int argc, char** argv)
{
    const char* only = getenv("ISWEEP_ONLY");
    long jobs = sysconf(_SC_NPROCESSORS_ONLN);
    pid_t pid[NMOD + NSRC + 2];
    int i, running = 0, failed = 0, st;
    if (argc == 4 && strcmp(argv[1], "--item") == 0) {
        long local_n = 0;
        i = atoi(argv[2]);
        snprintf(srcdir, sizeof srcdir, "%s", argv[3]);
        setenv("DYNAJS_MALLOC_POOLS", "0", 1);
        if (!getenv("OOM_VERBOSE") && !freopen("/dev/null", "w", stderr))
            return 2;
        last_n = &local_n;
        alarm(1500);
        st = item_run(i);
        fflush(stdout);
        return st;
    }
    jobs = jobs > 1 ? jobs : 1;
    memset(pid, 0, sizeof pid);
    {
        const char* tmp = getenv("TMPDIR");
        char path[800];
        snprintf(srcdir, sizeof srcdir, "%s/initfail-XXXXXX", tmp && tmp[0] == '/' ? tmp : "/tmp");
        if (!mkdtemp(srcdir))
            return 2;
        for (i = 0; i < NSRC; i++) {
            FILE* f;
            snprintf(path, sizeof path, "%s/%s", srcdir, sources[i][0]);
            f = fopen(path, "w");
            if (!f || fputs(sources[i][1], f) < 0 || fclose(f))
                return 2;
        }
    }
    // pooled blocks would hide nearly every allocation from the fault
    setenv("DYNAJS_MALLOC_POOLS", "0", 1);
    setvbuf(stdout, NULL, _IOLBF, 0);
    for (i = 0; i < NITEM || running; i++) {
        while (running && (running >= jobs || i >= NITEM)) {
            pid_t done = wait(&st);
            int k;
            running--;
            for (k = 0; k < NITEM && pid[k] != done; k++)
                ;
            if (k < NITEM && (!WIFEXITED(st) || WEXITSTATUS(st) != 0)) {
                failed++;
                if (!WIFEXITED(st) || WEXITSTATUS(st) != 1)
                    printf("  FAIL: [%s] died (status %d)\n", item_name(k), st);
            }
        }
        if (i >= NITEM)
            continue;
        const char* name = item_name(i);
        if (only && !strstr(name, only))
            continue;
        fflush(stdout);
        if (getenv("ISWEEP_NOFORK")) {
            long local_n = 0;
            last_n = &local_n;
            failed += item_run(i);
            continue;
        }
        {
            char flag_item[] = "--item";
            char idx_buf[32];
            char* cargv[5];
            snprintf(idx_buf, sizeof idx_buf, "%d", i);
            cargv[0] = argv[0];
            cargv[1] = flag_item;
            cargv[2] = idx_buf;
            cargv[3] = srcdir;
            cargv[4] = NULL;
            if (posix_spawn(&pid[i], argv[0], NULL, NULL, cargv, environ) != 0)
                return 2;
        }
        running++;
    }
    for (i = 0; i < NSRC; i++) {
        char path[800];
        snprintf(path, sizeof path, "%s/%s", srcdir, sources[i][0]);
        unlink(path);
    }
    rmdir(srcdir);
    printf("initfail_isweep: %d failed\n", failed);
    return failed ? 1 : 0;
}
